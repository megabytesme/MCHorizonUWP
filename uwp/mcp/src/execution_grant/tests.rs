use super::*;
use std::sync::{
    atomic::{AtomicBool, Ordering},
    mpsc, Barrier,
};

struct Owner {
    id: &'static str,
    valid: Arc<AtomicBool>,
    dropped: Arc<AtomicUsize>,
}
impl Authorization for Owner {
    fn client_id(&self) -> &str {
        self.id
    }
    fn is_authorized(&self) -> bool {
        self.valid.load(Ordering::Acquire)
    }
}
impl Drop for Owner {
    fn drop(&mut self) {
        self.dropped.fetch_add(1, Ordering::AcqRel);
    }
}
fn owner() -> Owner {
    Owner {
        id: "client-a",
        valid: Arc::new(AtomicBool::new(true)),
        dropped: Arc::new(AtomicUsize::new(0)),
    }
}
fn new_grant(capacity: usize) -> Grant<Owner> {
    Grant::new(
        owner(),
        Instant::now() + Duration::from_secs(5),
        thread::current().id(),
        capacity,
    )
    .ok()
    .unwrap()
}

#[test]
fn capacity_and_mark_before_admission_are_fail_closed() {
    let grant = new_grant(2);
    let first = grant.try_admit().ok().unwrap();
    let second = grant.try_admit().ok().unwrap();
    assert!(matches!(grant.try_admit(), Err(Denied::Capacity)));
    drop(first);
    let third = grant.try_admit().ok().unwrap();
    grant.mark_revoked();
    assert!(matches!(grant.try_admit(), Err(Denied::Revoked)));
    assert_eq!(
        grant.counts(),
        Counts {
            running: 0,
            queued: 0,
            cancelled_queued: 2
        }
    );
    assert_eq!(
        second.execute_on_ui(|_| panic!("revoked effect ran")),
        Err(Denied::Revoked)
    );
    drop(third);
    assert_eq!(grant.counts().cancelled_queued, 0);
}
#[test]
fn stalled_queued_callback_does_not_hold_up_revocation_drain() {
    let grant = new_grant(1);
    let ticket = grant.try_admit().ok().unwrap();
    let revocation = grant.mark_revoked();
    let report =
        thread::spawn(move || revocation.wait_drained(Instant::now() + Duration::from_secs(1)))
            .join()
            .unwrap()
            .unwrap();
    assert_eq!(
        report,
        Counts {
            running: 0,
            queued: 0,
            cancelled_queued: 1
        }
    );
    assert_eq!(
        ticket.execute_on_ui(|_| panic!("stalled cancelled callback ran")),
        Err(Denied::Revoked)
    );
}
#[test]
fn ui_execution_is_thread_bound_and_ui_drain_is_rejected() {
    let grant = new_grant(1);
    let ticket = grant.try_admit().ok().unwrap();
    assert!(matches!(
        thread::spawn(move || ticket.try_start_on_ui())
            .join()
            .unwrap(),
        Err(Denied::WrongThread)
    ));
    assert_eq!(grant.counts().queued, 0);
    let revocation = grant.mark_revoked();
    assert_eq!(
        revocation.wait_drained(Instant::now()),
        Err(DrainError::UiThread)
    );
}
#[test]
fn execution_started_before_mark_is_retained_until_effect_completion() {
    let (send, receive) = mpsc::channel();
    let (release, done) = mpsc::channel();
    let ui = thread::spawn(move || {
        let grant = new_grant(1);
        let execution = grant
            .try_admit()
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        send.send(grant).unwrap();
        done.recv().unwrap();
        assert!(execution.is_cancelled());
        drop(execution);
    });
    let grant = receive.recv().unwrap();
    let revocation = grant.mark_revoked();
    assert_eq!(
        revocation.wait_drained(Instant::now() + Duration::from_millis(10)),
        Err(DrainError::TimedOut { running: 1 })
    );
    release.send(()).unwrap();
    ui.join().unwrap();
    assert_eq!(revocation.wait_drained(Instant::now()).unwrap().running, 0);
}
#[test]
fn expiration_and_owner_invalidation_cannot_reanimate_a_grant() {
    let grant = new_grant(1);
    assert!(matches!(
        grant.admit_at(grant.inner.expires),
        Err(Denied::Expired)
    ));
    let grant = new_grant(1);
    let valid = grant.inner.owner.valid.clone();
    let ticket = grant.try_admit().ok().unwrap();
    valid.store(false, Ordering::Release);
    assert_eq!(
        ticket.execute_on_ui(|_| panic!("inactive owner ran")),
        Err(Denied::OwnerInactive)
    );
    valid.store(true, Ordering::Release);
    assert!(matches!(grant.try_admit(), Err(Denied::Revoked)));
}
#[test]
fn cancelled_tickets_keep_safe_ownership_until_job_cleanup_without_blocking_drain() {
    let owner = owner();
    let dropped = owner.dropped.clone();
    let grant = Grant::new(
        owner,
        Instant::now() + Duration::from_secs(5),
        thread::current().id(),
        1,
    )
    .ok()
    .unwrap();
    let ticket = grant.try_admit().ok().unwrap();
    let revocation = grant.mark_revoked();
    drop(grant);
    thread::spawn(move || {
        assert_eq!(revocation.wait_drained(Instant::now()).unwrap().running, 0);
    })
    .join()
    .unwrap();
    assert_eq!(dropped.load(Ordering::Acquire), 0);
    drop(ticket);
    assert_eq!(dropped.load(Ordering::Acquire), 1);
}
#[test]
fn concurrent_admission_and_mark_never_execute_a_queued_job_after_revocation() {
    for _ in 0..32 {
        let grant = new_grant(2);
        let barrier = Arc::new(Barrier::new(3));
        let actor = grant.clone();
        let ready = barrier.clone();
        let admit = thread::spawn(move || {
            ready.wait();
            actor.try_admit()
        });
        let actor = grant.clone();
        let ready = barrier.clone();
        let revoke = thread::spawn(move || {
            ready.wait();
            actor.mark_revoked()
        });
        barrier.wait();
        let ticket = admit.join().unwrap();
        let revocation = revoke.join().unwrap();
        if let Ok(ticket) = ticket {
            assert_eq!(
                ticket.execute_on_ui(|_| panic!("post-mark queued action ran")),
                Err(Denied::Revoked)
            );
        }
        let result = thread::spawn(move || revocation.wait_drained(Instant::now()))
            .join()
            .unwrap();
        assert_eq!(result.unwrap().running, 0);
    }
}
#[test]
fn new_grant_instance_does_not_resurrect_old_tickets() {
    let old = new_grant(1);
    let ticket = old.try_admit().ok().unwrap();
    old.mark_revoked();
    let fresh = new_grant(1);
    assert!(!old.same_instance(&fresh));
    assert_eq!(old.client_id(), fresh.client_id());
    assert_eq!(
        ticket.execute_on_ui(|_| panic!("old grant resurrected")),
        Err(Denied::Revoked)
    );
    assert_eq!(
        fresh.try_admit().ok().unwrap().execute_on_ui(|_| 42),
        Ok(42)
    );
}

#[test]
fn sampled_owner_validation_requires_the_grant_mark_to_close_revocation_race() {
    struct Sampled {
        valid: Arc<AtomicBool>,
        pause: Arc<AtomicBool>,
        sampled: Arc<Barrier>,
        resume: Arc<Barrier>,
    }
    impl Authorization for Sampled {
        fn client_id(&self) -> &str {
            "sampled-client"
        }
        fn is_authorized(&self) -> bool {
            let value = self.valid.load(Ordering::Acquire);
            if self.pause.swap(false, Ordering::AcqRel) {
                // Test-only scheduler pause after sampling, before promotion.
                // Production validation callbacks must not deliberately block.
                self.sampled.wait();
                self.resume.wait();
            }
            value
        }
    }
    for marked in [false, true] {
        let valid = Arc::new(AtomicBool::new(true));
        let pause = Arc::new(AtomicBool::new(false));
        let sampled = Arc::new(Barrier::new(2));
        let resume = Arc::new(Barrier::new(2));
        let grant = Grant::new(
            Sampled {
                valid: valid.clone(),
                pause: pause.clone(),
                sampled: sampled.clone(),
                resume: resume.clone(),
            },
            Instant::now() + Duration::from_secs(5),
            thread::current().id(),
            1,
        )
        .ok()
        .unwrap();
        let ticket = grant.try_admit().ok().unwrap();
        pause.store(true, Ordering::Release);
        let actor = grant.clone();
        let worker = thread::spawn(move || {
            sampled.wait();
            if marked {
                actor.mark_revoked();
            }
            valid.store(false, Ordering::Release);
            resume.wait();
        });
        let result = ticket.execute_on_ui(|_| 42);
        worker.join().unwrap();
        if marked {
            assert_eq!(result, Err(Denied::Revoked));
        } else {
            assert_eq!(
                result,
                Ok(42),
                "owner flag alone is not the revocation linearization point"
            );
        }
        assert_eq!(grant.counts().running, 0);
    }
}
