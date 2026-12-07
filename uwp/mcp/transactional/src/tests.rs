use super::*;
use horizon_uwp_mcp::oauth::{AuthorizeRequest, OAuth, Tokens};
use std::sync::atomic::{AtomicUsize, Ordering};

const ISSUER: &str = "https://192.168.1.25:8443";
const REDIRECT: &str = "http://127.0.0.1:55171/oauth/callback";
#[derive(Clone, Copy, Debug)]
enum Fault {
    Before,
    After,
    Partial,
    PanicAfter,
}
#[derive(Clone, Default)]
struct Store {
    bytes: Arc<Mutex<Option<Vec<u8>>>>,
    count: Arc<AtomicUsize>,
    fault: Arc<Mutex<Option<(usize, Fault)>>>,
}
impl Store {
    fn fail(&self, write: usize, fault: Fault) {
        self.count.store(0, Ordering::Release);
        *self.fault.lock().unwrap() = Some((write, fault));
    }
    fn healthy(&self) {
        *self.fault.lock().unwrap() = None;
    }
}
impl RecordStore for Store {
    fn read(&self) -> io::Result<Option<Zeroizing<Vec<u8>>>> {
        Ok(self.bytes.lock().unwrap().clone().map(Zeroizing::new))
    }
    fn replace(&mut self, data: &[u8]) -> io::Result<()> {
        let count = self.count.fetch_add(1, Ordering::AcqRel) + 1;
        let fault = self
            .fault
            .lock()
            .unwrap()
            .filter(|(n, _)| *n == count)
            .map(|(_, f)| f);
        if matches!(fault, Some(Fault::Before)) {
            return Err(io::ErrorKind::Other.into());
        }
        *self.bytes.lock().unwrap() = Some(if matches!(fault, Some(Fault::Partial)) {
            data[..data.len() / 2].to_vec()
        } else {
            data.to_vec()
        });
        match fault {
            Some(Fault::PanicAfter) => panic!("injected crash after protected write"),
            Some(_) => Err(io::ErrorKind::Other.into()),
            None => Ok(()),
        }
    }
}
fn initial(store: &Store) -> Journal<Store> {
    Journal::initialize(
        store.clone(),
        Snapshot {
            enabled: true,
            issuer: ISSUER.into(),
            database: None,
        },
    )
    .unwrap()
}
fn resource() -> String {
    format!("{ISSUER}/mcp")
}
fn authorize(
    oauth: &mut OAuth<TransactionalPersistence<Store>>,
    journal: &Journal<Store>,
    name: &str,
) -> (String, Tokens) {
    let now = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .as_secs();
    oauth.open_pairing(now);
    let mutation = journal.begin(Kind::Register).unwrap();
    let id = oauth.register(now, name, &[REDIRECT.into()], true).unwrap();
    mutation.finish().unwrap();
    let authorization = oauth
        .authorization(
            now,
            AuthorizeRequest {
                client_id: &id,
                redirect_uri: REDIRECT,
                scope: Some("launcher.read game.control"),
                challenge: "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM",
                state: "state",
                resource: Some(&resource()),
            },
        )
        .unwrap();
    let pending = oauth.begin_consent(now, authorization).unwrap();
    oauth.decide(now, &pending, true).unwrap();
    let callback = oauth.finish(now, &pending, ISSUER).unwrap().unwrap();
    let code = callback
        .query_pairs()
        .find(|(key, _)| key == "code")
        .unwrap()
        .1
        .into_owned();
    let mutation = journal.begin(Kind::Token).unwrap();
    let tokens = oauth
        .exchange(
            now,
            &id,
            REDIRECT,
            &code,
            "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk",
            Some(&resource()),
        )
        .unwrap();
    mutation.finish().unwrap();
    (id, tokens)
}
fn now() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .as_secs()
}

#[test]
fn idle_forced_restart_preserves_real_oauth_access_and_refresh() {
    let store = Store::default();
    let journal = initial(&store);
    let mut oauth = OAuth::open(journal.persistence(), resource()).unwrap();
    let (id, tokens) = authorize(&mut oauth, &journal, "Ben-Desktop");
    drop(oauth);
    drop(journal); // No clean shutdown, guard clearing or trust reset.
    let reopened = Journal::open(store.clone(), ISSUER).unwrap();
    let mut oauth = OAuth::open(reopened.persistence(), resource()).unwrap();
    assert!(oauth
        .authenticate(now(), &tokens.access_token)
        .unwrap()
        .is_active());
    let mutation = reopened.begin(Kind::Token).unwrap();
    let refreshed = oauth
        .refresh(
            now(),
            &id,
            tokens.refresh_token.as_deref().unwrap(),
            Some(&resource()),
            None,
        )
        .unwrap();
    mutation.finish().unwrap();
    drop(oauth);
    drop(reopened);
    let reopened = Journal::open(store, ISSUER).unwrap();
    let mut oauth = OAuth::open(reopened.persistence(), resource()).unwrap();
    assert!(oauth.authenticate(now(), &refreshed.access_token).is_some());
}

#[test]
fn completed_revocation_never_reappears_after_unclean_restart() {
    let store = Store::default();
    let journal = initial(&store);
    let mut oauth = OAuth::open(journal.persistence(), resource()).unwrap();
    let (first, revoked) = authorize(&mut oauth, &journal, "Ben-Desktop");
    let (_, other) = authorize(&mut oauth, &journal, "Other authorized client");
    let principal = oauth.authenticate(now(), &revoked.access_token).unwrap();
    let mutation = journal.begin(Kind::Revoke).unwrap();
    oauth.revoke_client(&first).unwrap();
    mutation.finish().unwrap();
    assert!(!principal.is_active());
    drop(oauth);
    drop(journal);
    let reopened = Journal::open(store, ISSUER).unwrap();
    let mut oauth = OAuth::open(reopened.persistence(), resource()).unwrap();
    assert!(oauth.authenticate(now(), &revoked.access_token).is_none());
    assert!(oauth
        .refresh(
            now(),
            &first,
            revoked.refresh_token.as_deref().unwrap(),
            None,
            None
        )
        .is_err());
    assert!(oauth.authenticate(now(), &other.access_token).is_some());
}

#[test]
fn revocation_fault_matrix_only_rolls_forward_or_blocks_after_admission() {
    for write in 1..=3 {
        for fault in [
            Fault::Before,
            Fault::After,
            Fault::Partial,
            Fault::PanicAfter,
        ] {
            let store = Store::default();
            let journal = initial(&store);
            let mut oauth = OAuth::open(journal.persistence(), resource()).unwrap();
            let (id, tokens) = authorize(&mut oauth, &journal, "Ben-Desktop");
            let principal = oauth.authenticate(now(), &tokens.access_token).unwrap();
            let mut admitted = false;
            store.fail(write, fault);
            let outcome = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let mutation = journal.begin(Kind::Revoke)?;
                admitted = true;
                // Only a successful durable begin may invoke the mutator.
                let revoked = oauth.revoke_client(&id);
                if revoked.is_ok() {
                    mutation.finish()?;
                } else {
                    drop(mutation);
                }
                Ok::<_, Error>(revoked.is_ok())
            }));
            assert!(
                !matches!(outcome, Ok(Ok(true))),
                "fault must not acknowledge completion"
            );
            if admitted {
                assert!(
                    !principal.is_active(),
                    "a revocation invalidates live principals before persistence returns"
                );
            }
            assert!(journal.check_ready().is_err());
            if outcome.is_err() {
                assert_eq!(journal.snapshot().err(), Some(Error::Failed));
            }
            drop(oauth);
            drop(journal);
            store.healthy();
            match Journal::open(store, ISSUER) {
                Ok(reopened) => {
                    let mut oauth = OAuth::open(reopened.persistence(), resource()).unwrap();
                    let valid = oauth.authenticate(now(), &tokens.access_token).is_some();
                    // A failed first write before admission never invoked revoke.
                    let not_admitted = write == 1 && matches!(fault, Fault::Before);
                    assert_eq!(valid, not_admitted, "write={write} fault={fault:?}");
                }
                Err(error) => assert!(matches!(
                    error,
                    Error::Unresolved | Error::Corrupt | Error::Storage
                )),
            }
        }
    }
}

#[test]
fn staged_next_snapshot_rolls_forward_but_intent_without_one_blocks() {
    let store = Store::default();
    let journal = initial(&store);
    let mutation = journal.begin(Kind::Policy).unwrap();
    drop(mutation);
    drop(journal);
    assert!(matches!(
        Journal::open(store.clone(), ISSUER),
        Err(Error::Unresolved)
    ));
    // Build a fresh record and interrupt between staged-next and final commit.
    let store = Store::default();
    let journal = initial(&store);
    let mutation = journal.begin(Kind::Policy).unwrap();
    let mut next = mutation.current().unwrap();
    next.enabled = false;
    store.fail(2, Fault::Before); // stage succeeds; final record replacement fails.
    assert_eq!(mutation.commit_snapshot(next), Err(Error::Storage));
    drop(mutation);
    drop(journal);
    store.healthy();
    assert!(
        !Journal::open(store, ISSUER)
            .unwrap()
            .snapshot()
            .unwrap()
            .enabled
    );
}

#[test]
fn corrupt_partial_foreign_and_invalid_epoch_records_never_fall_back() {
    for data in [b"".to_vec(), b"{".to_vec(), vec![b'x'; MAX_RECORD + 1]] {
        let store = Store::default();
        *store.bytes.lock().unwrap() = Some(data);
        assert!(matches!(Journal::open(store, ISSUER), Err(Error::Corrupt)));
    }
    let store = Store::default();
    drop(initial(&store));
    assert!(matches!(
        Journal::open(store.clone(), "https://other:8443"),
        Err(Error::WrongResource)
    ));
    let mut envelope: Envelope =
        serde_json::from_slice(store.bytes.lock().unwrap().as_ref().unwrap()).unwrap();
    envelope.pending = Some(Intent {
        base_epoch: 1,
        next_epoch: 9,
        kind: Kind::Revoke,
        next: None,
    });
    *store.bytes.lock().unwrap() = Some(serde_json::to_vec(&envelope).unwrap());
    assert!(matches!(Journal::open(store, ISSUER), Err(Error::Corrupt)));
}

#[test]
fn unguarded_or_failed_saves_cannot_be_declared_unchanged() {
    let store = Store::default();
    let journal = initial(&store);
    assert!(journal.persistence().save(b"{}").is_err());
    assert_eq!(journal.snapshot().err(), Some(Error::Failed));
    let store = Store::default();
    let journal = initial(&store);
    let mutation = journal.begin(Kind::Revoke).unwrap();
    assert!(journal.persistence().save(&[0xff]).is_err());
    assert_eq!(mutation.finish_without_change(), Err(Error::Failed));
    drop(journal);
    assert!(matches!(
        Journal::open(store, ISSUER),
        Err(Error::Unresolved)
    ));
}

#[test]
fn validation_no_change_is_explicit_and_mutations_serialize() {
    let store = Store::default();
    let journal = initial(&store);
    let mutation = journal.begin(Kind::Token).unwrap();
    assert_eq!(journal.begin(Kind::Revoke).err(), Some(Error::Busy));
    mutation.finish_without_change().unwrap();
    drop(journal);
    assert!(
        Journal::open(store, ISSUER)
            .unwrap()
            .snapshot()
            .unwrap()
            .enabled
    );
}

#[test]
fn recovery_write_failure_never_exposes_the_old_snapshot() {
    for fault in [
        Fault::Before,
        Fault::After,
        Fault::Partial,
        Fault::PanicAfter,
    ] {
        let store = Store::default();
        let journal = initial(&store);
        let mutation = journal.begin(Kind::Policy).unwrap();
        let mut next = mutation.current().unwrap();
        next.enabled = false;
        store.fail(2, Fault::Before);
        assert_eq!(mutation.commit_snapshot(next), Err(Error::Storage));
        drop(mutation);
        drop(journal);
        store.fail(1, fault);
        let attempt = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            Journal::open(store.clone(), ISSUER)
        }));
        assert!(!matches!(attempt, Ok(Ok(_))));
        store.healthy();
        match Journal::open(store, ISSUER) {
            Ok(journal) => assert!(!journal.snapshot().unwrap().enabled),
            Err(error) => assert_eq!(error, Error::Corrupt),
        }
    }
}

#[test]
fn refresh_replay_error_keeps_its_committed_family_revocation() {
    let store = Store::default();
    let journal = initial(&store);
    let mut oauth = OAuth::open(journal.persistence(), resource()).unwrap();
    let (id, old) = authorize(&mut oauth, &journal, "Ben-Desktop");
    let mutation = journal.begin(Kind::Token).unwrap();
    let new = oauth
        .refresh(
            now(),
            &id,
            old.refresh_token.as_deref().unwrap(),
            None,
            None,
        )
        .unwrap();
    mutation.finish().unwrap();
    let principal = oauth.authenticate(now(), &new.access_token).unwrap();
    let mutation = journal.begin(Kind::Token).unwrap();
    assert!(oauth
        .refresh(
            now(),
            &id,
            old.refresh_token.as_deref().unwrap(),
            None,
            None
        )
        .is_err());
    assert!(
        mutation.is_committed().unwrap(),
        "InvalidGrant can persist replay revocation"
    );
    mutation.finish().unwrap();
    assert!(!principal.is_active());
    drop(oauth);
    drop(journal);
    let journal = Journal::open(store, ISSUER).unwrap();
    let mut oauth = OAuth::open(journal.persistence(), resource()).unwrap();
    assert!(oauth.authenticate(now(), &new.access_token).is_none());
}

#[test]
fn authorized_reset_failure_only_keeps_unadmitted_old_state_or_disabled_new_state() {
    for write in 1..=2 {
        for fault in [
            Fault::Before,
            Fault::After,
            Fault::Partial,
            Fault::PanicAfter,
        ] {
            let store = Store::default();
            drop(initial(&store));
            store.fail(write, fault);
            let outcome = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                Journal::reset_authorized(store.clone(), ISSUER)
            }));
            assert!(!matches!(outcome, Ok(Ok(_))));
            store.healthy();
            match Journal::open(store, ISSUER) {
                Ok(journal) => {
                    let snapshot = journal.snapshot().unwrap();
                    let not_admitted = write == 1 && matches!(fault, Fault::Before);
                    assert_eq!(snapshot.enabled, not_admitted);
                    assert!(snapshot.database.is_none());
                }
                Err(error) => assert!(matches!(error, Error::Corrupt | Error::Storage)),
            }
        }
    }
}
