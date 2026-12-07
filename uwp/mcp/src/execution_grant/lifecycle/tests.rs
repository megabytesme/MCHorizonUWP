use super::*;
use crate::execution_grant::Denied;
use std::sync::Barrier;
use std::thread;
use std::time::Duration;

struct Owner(&'static str);
impl Authorization for Owner {
    fn client_id(&self) -> &str {
        self.0
    }
    fn is_authorized(&self) -> bool {
        true
    }
}
fn registry(maximum: usize) -> Registry<Owner> {
    Registry::new(thread::current().id(), maximum, 2).unwrap()
}
fn reserve(session: &Session<Owner>, id: &'static str) -> Reservation<Owner> {
    session
        .reserve(Owner(id), Instant::now() + Duration::from_secs(30))
        .ok()
        .unwrap()
}
fn new_grant(session: &Session<Owner>, id: &'static str) -> Grant<Owner> {
    reserve(session, id).publish().ok().unwrap()
}

#[test]
fn close_fences_reserved_publication_and_new_registration() {
    let registry = registry(4);
    let session = registry.open_generation().unwrap();
    let reserved = reserve(&session, "client");
    assert_eq!(registry.close().unwrap().len(), 1);
    assert!(matches!(reserved.publish(), Err(Error::Closed)));
    assert!(matches!(
        session.reserve(Owner("client"), Instant::now() + Duration::from_secs(5)),
        Err(Error::Closed)
    ));
}

#[test]
fn timed_out_batches_retain_registry_instances_for_retry() {
    let registry = registry(4);
    let session = registry.open_generation().unwrap();
    let grant = new_grant(&session, "client");
    let execution = grant
        .try_admit()
        .ok()
        .unwrap()
        .try_start_on_ui()
        .ok()
        .unwrap();
    let batch = registry.revoke_client("client").unwrap();
    let result = thread::spawn(move || batch.wait_drained(Instant::now()))
        .join()
        .unwrap();
    assert_eq!(result, Err(DrainError::TimedOut { running: 1 }));
    assert_eq!(registry.reap().unwrap(), 1);
    assert_eq!(registry.revoked().unwrap().len(), 1);
    let retry = registry.revoked().unwrap();
    drop(execution);
    assert_eq!(
        thread::spawn(move || retry.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
    assert_eq!(registry.reap().unwrap(), 0);
}

#[test]
fn retirement_never_uses_pre_promotion_counts_after_a_later_mark() {
    let registry = registry(2);
    let session = registry.open_generation().unwrap();
    let grant = new_grant(&session, "client");
    let ticket = grant.try_admit().ok().unwrap();
    // Deterministically reconstruct the unsafe sampling order: a stale queued
    // snapshot appears to have neither running nor cancelled work.
    let sampled = Arc::new(Barrier::new(2));
    let resume = Arc::new(Barrier::new(2));
    let actor = grant.clone();
    let reached = sampled.clone();
    let released = resume.clone();
    let reaper = thread::spawn(move || {
        actor.retired_after_snapshot(|| {
            reached.wait();
            released.wait();
        })
    });
    sampled.wait();
    let execution = ticket.try_start_on_ui().ok().unwrap();
    grant.mark_revoked();
    assert!(grant.is_revoked());
    resume.wait();
    assert!(
        !reaper.join().unwrap(),
        "a pre-promotion nonrevoked snapshot cannot retire later running work"
    );
    // The real reaper uses one atomic state snapshot, not those stale counts.
    assert_eq!(registry.reap().unwrap(), 1);
    let retry = registry.revoked().unwrap();
    assert_eq!(retry.len(), 1);
    assert_eq!(
        thread::spawn(move || retry.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Err(DrainError::TimedOut { running: 1 })
    );
    drop(execution);
    assert_eq!(registry.reap().unwrap(), 0);
}

#[test]
fn closing_waits_for_admitted_storage_before_reopening_and_stale_revoke_cannot_affect_new_grants() {
    let registry = registry(4);
    let old = registry.open_generation().unwrap();
    let write = old.begin_write().unwrap();
    let closed = registry.close().unwrap();
    let local = old.revoked_matching(|_| true).unwrap();
    assert_eq!(
        local.pending_writes(),
        0,
        "client-scoped snapshots must not inherit the global write drain"
    );
    assert_eq!(
        thread::spawn(move || local.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
    let retired_batch = closed.clone();
    assert!(!closed.is_empty());
    assert!(matches!(registry.open_generation(), Err(Error::Busy)));
    assert_eq!(
        thread::spawn(move || closed.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Err(DrainError::PersistenceTimedOut { writers: 1 })
    );
    drop(write);
    let retry = registry.revoked().unwrap();
    assert_eq!(
        thread::spawn(move || retry.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
    let fresh = registry.open_generation().unwrap();
    let fresh_write = fresh.begin_write().unwrap();
    // An old completion batch never waits on new-generation storage work.
    assert_eq!(
        thread::spawn(move || retired_batch.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
    let current = new_grant(&fresh, "same");
    assert!(matches!(old.revoke_client("same"), Err(Error::Closed)));
    assert!(matches!(old.revoke_instance(&current), Err(Error::Closed)));
    assert!(matches!(old.begin_write(), Err(Error::Closed)));
    assert!(!current.is_revoked());
    drop(fresh_write);
}

#[test]
fn reopening_requires_drain_and_stale_authority_cannot_publish_or_close_new_generation() {
    let registry = registry(4);
    let old = registry.open_generation().unwrap();
    let running = new_grant(&old, "old")
        .try_admit()
        .ok()
        .unwrap()
        .try_start_on_ui()
        .ok()
        .unwrap();
    registry.close().unwrap();
    assert!(matches!(registry.open_generation(), Err(Error::Busy)));
    drop(running);
    let fresh = registry.open_generation().unwrap();
    assert!(fresh.generation() > old.generation());
    old.close().unwrap();
    assert!(matches!(
        old.reserve(Owner("old"), Instant::now() + Duration::from_secs(5)),
        Err(Error::Closed)
    ));
    assert!(!new_grant(&fresh, "fresh").is_revoked());
}

#[test]
fn token_instance_revoke_does_not_revoke_other_tokens_but_named_client_covers_all_instances() {
    let registry = registry(4);
    let session = registry.open_generation().unwrap();
    let first = new_grant(&session, "same");
    let second = new_grant(&session, "same");
    let other = new_grant(&session, "other");
    let ticket = first.try_admit().ok().unwrap();
    assert_eq!(registry.revoke_instance(&first).unwrap().len(), 1);
    assert!(!second.is_revoked());
    assert!(!other.is_revoked());
    assert_eq!(
        ticket.execute_on_ui(|_| panic!("revoked ticket ran")),
        Err(Denied::Revoked)
    );
    assert_eq!(registry.revoke_client("same").unwrap().len(), 2);
    assert!(second.is_revoked());
    assert!(!other.is_revoked());
}

#[test]
fn cancelled_queued_tickets_keep_bounded_retirement_ownership_but_never_block_drain() {
    let registry = registry(1);
    let session = registry.open_generation().unwrap();
    let grant = new_grant(&session, "client");
    let ticket = grant.try_admit().ok().unwrap();
    let batch = registry.revoke_client("client").unwrap();
    assert_eq!(
        thread::spawn(move || batch.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
    assert_eq!(registry.reap().unwrap(), 1);
    assert!(matches!(
        session.reserve(Owner("next"), Instant::now() + Duration::from_secs(5)),
        Err(Error::Capacity)
    ));
    drop(ticket);
    assert_eq!(registry.reap().unwrap(), 0);
    assert!(!new_grant(&session, "next").is_revoked());
}

#[test]
fn dropping_unpublished_reservation_marks_and_recovers_capacity_without_principal() {
    let registry = registry(1);
    let session = registry.open_generation().unwrap();
    let reserved = reserve(&session, "client");
    assert_eq!(registry.reap().unwrap(), 1);
    drop(reserved);
    assert_eq!(registry.revoked().unwrap().len(), 1);
    assert_eq!(registry.reap().unwrap(), 0);
}

#[test]
fn registry_destruction_marks_retained_grants_without_owner_cycle() {
    let retained = {
        let registry = registry(1);
        let session = registry.open_generation().unwrap();
        new_grant(&session, "client")
    };
    assert!(retained.is_revoked());
}

#[test]
fn poisoned_registry_marks_existing_grants_and_cannot_reopen() {
    let registry = registry(2);
    let session = registry.open_generation().unwrap();
    let grant = new_grant(&session, "client");
    let actor = registry.clone();
    assert!(thread::spawn(move || {
        let _locked = actor.0.state.lock().unwrap();
        panic!("fault while worker owns registry");
    })
    .join()
    .is_err());
    assert!(matches!(registry.close(), Err(Error::Poisoned)));
    assert!(grant.is_revoked());
    assert!(matches!(registry.open_generation(), Err(Error::Poisoned)));
}

#[test]
fn concurrent_global_close_never_leaves_a_published_grant_active() {
    for _ in 0..32 {
        let registry = registry(2);
        let session = registry.open_generation().unwrap();
        let barrier = Arc::new(Barrier::new(2));
        let release = barrier.clone();
        let publisher = thread::spawn(move || {
            release.wait();
            session
                .reserve(Owner("client"), Instant::now() + Duration::from_secs(5))
                .and_then(|reservation| reservation.publish())
        });
        barrier.wait();
        registry.close().unwrap();
        match publisher.join().unwrap() {
            Ok(grant) => assert!(grant.is_revoked()),
            Err(error) => assert_eq!(error, Error::Closed),
        }
    }
}
