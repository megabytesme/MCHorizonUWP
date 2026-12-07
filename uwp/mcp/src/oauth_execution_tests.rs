use super::*;
use crate::execution_grant::{Denied, DrainError};
use std::sync::{atomic::AtomicUsize, Mutex};
use std::thread;

type SaveHook = Box<dyn FnOnce() + Send>;
#[derive(Clone, Default)]
struct Memory {
    bytes: Arc<Mutex<Option<Zeroizing<Vec<u8>>>>>,
    fail: Arc<AtomicBool>,
    saves: Arc<AtomicUsize>,
    hook: Arc<Mutex<Option<SaveHook>>>,
}
impl Persistence for Memory {
    fn load(&self) -> io::Result<Option<Zeroizing<Vec<u8>>>> {
        Ok(self.bytes.lock().unwrap().clone())
    }
    fn save(&mut self, bytes: &[u8]) -> io::Result<()> {
        self.saves.fetch_add(1, Ordering::AcqRel);
        let hook = self.hook.lock().unwrap().take();
        if let Some(hook) = hook {
            hook();
        }
        if self.fail.load(Ordering::Acquire) {
            return Err(io::Error::other("fault-injected commit failure"));
        }
        *self.bytes.lock().unwrap() = Some(Zeroizing::new(bytes.to_vec()));
        Ok(())
    }
}
const RESOURCE: &str = "https://192.168.1.25:8443/mcp";
const REDIRECT: &str = "http://127.0.0.1:55171/oauth/callback";
const VERIFIER: &str = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
const CHALLENGE: &str = "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";
fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_secs()
}
fn registry(maximum: usize) -> ExecutionRegistry {
    ExecutionRegistry::new(thread::current().id(), maximum, 2).unwrap()
}
fn open(memory: &Memory, registry: &ExecutionRegistry) -> OAuth<Memory> {
    OAuth::open_with_execution(
        memory.clone(),
        RESOURCE.into(),
        registry.open_generation().unwrap(),
    )
    .unwrap()
}
fn enroll(oauth: &mut OAuth<Memory>, name: &str, scope: &str) -> (String, Tokens, Principal) {
    let time = now();
    oauth.open_pairing(time);
    let id = oauth
        .register(time, name, &[REDIRECT.into()], true)
        .unwrap();
    let authorization = oauth
        .authorization(
            time,
            AuthorizeRequest {
                client_id: &id,
                redirect_uri: REDIRECT,
                scope: Some(scope),
                challenge: CHALLENGE,
                state: "lifecycle-test",
                resource: Some(RESOURCE),
            },
        )
        .unwrap();
    let pending = oauth.begin_consent(time, authorization).unwrap();
    oauth.decide(time, &pending, true).unwrap();
    let callback = oauth
        .finish(time, &pending, "https://192.168.1.25:8443")
        .unwrap()
        .unwrap();
    let code = callback
        .query_pairs()
        .find(|(name, _)| name == "code")
        .unwrap()
        .1
        .into_owned();
    let tokens = oauth
        .exchange(time, &id, REDIRECT, &code, VERIFIER, Some(RESOURCE))
        .unwrap();
    let principal = oauth.authenticate(time, &tokens.access_token).unwrap();
    (id, tokens, principal)
}

#[test]
fn native_access_owner_final_retirement_has_only_qualified_value_fields() {
    // The bridge's unsafe NativeRetirementSafe implementation relies on this
    // exact shape. A new field fails this exhaustive pattern; a custom Drop
    // fails the String move; replacing a field with a callback/locking wrapper
    // fails its concrete type assertion. Changes require a fresh native audit.
    fn assert_shape(lease: AccessLease) {
        let AccessLease {
            client_id,
            scopes,
            verifier,
            valid,
            expires,
        } = lease;
        let _: String = client_id;
        fn copy_value<T: Copy>(_: T) {}
        copy_value(scopes);
        let _: [u8; 32] = verifier;
        let _: AtomicBool = valid;
        let _: u64 = expires;
    }
    fn owner() -> AccessLease {
        AccessLease {
            client_id: "retirement-fixture".into(),
            scopes: Scopes::LAUNCHER_MANAGE,
            verifier: [0; 32],
            valid: AtomicBool::new(true),
            expires: u64::MAX,
        }
    }
    assert_shape(owner());
    let lease = Arc::new(owner());
    let retired = Arc::downgrade(&lease);
    let grant = execution_grant::Grant::new(
        lease.clone(),
        Instant::now() + Duration::from_secs(30),
        thread::current().id(),
        1,
    )
    .unwrap();
    let execution = grant
        .try_admit()
        .ok()
        .unwrap()
        .try_start_on_ui()
        .ok()
        .unwrap();
    drop(lease);
    drop(grant);
    assert_eq!(retired.strong_count(), 1);
    // This final Execution drop retires the actual production owner type on
    // its UI thread, without any OAuth/database/registry owner in its graph.
    drop(execution);
    assert!(retired.upgrade().is_none());
}
#[test]
fn exact_access_revoke_and_retry_preserve_other_tokens_and_named_revoke_covers_retired_instances() {
    let memory = Memory::default();
    let registry = registry(8);
    let mut oauth = open(&memory, &registry);
    let (id, first, principal) = enroll(&mut oauth, "same", "launcher.read");
    let second = oauth
        .refresh(
            now(),
            &id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None,
        )
        .unwrap();
    let second_principal = oauth.authenticate(now(), &second.access_token).unwrap();
    let (_, _, other) = enroll(&mut oauth, "other", "launcher.read");
    let execution = principal
        .try_admit_execution(Scopes::LAUNCHER_READ)
        .ok()
        .unwrap()
        .try_start_on_ui()
        .ok()
        .unwrap();
    assert_eq!(
        oauth
            .revoke_token_with_execution(&id, &first.access_token)
            .unwrap()
            .unwrap()
            .len(),
        1
    );
    assert!(!principal.is_active());
    assert!(second_principal.is_active());
    assert!(other.is_active());
    let batch = oauth.execution_revocations().unwrap().unwrap();
    assert_eq!(batch.len(), 1);
    assert_eq!(
        thread::spawn(move || batch.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Err(DrainError::TimedOut { running: 1 })
    );
    // First token is already absent from access; retry must find its retired
    // exact grant, without revoking a different access token of this client.
    assert_eq!(
        oauth
            .revoke_token_with_execution(&id, &first.access_token)
            .unwrap()
            .unwrap()
            .len(),
        1
    );
    assert_eq!(oauth.execution_revocations().unwrap().unwrap().len(), 1);
    assert!(second_principal.is_active());
    oauth.revoke_client(&id).unwrap();
    assert!(!second_principal.is_active());
    assert_eq!(oauth.execution_revocations().unwrap().unwrap().len(), 2);
    assert!(other.is_active());
    drop(execution);
    let batch = oauth.execution_revocations().unwrap().unwrap();
    assert_eq!(
        thread::spawn(move || batch.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
}

#[test]
fn refresh_eviction_marks_retained_old_tickets_before_owner_invalidation() {
    let memory = Memory::default();
    let registry = registry(8);
    let mut oauth = open(&memory, &registry);
    let (id, first, principal) = enroll(&mut oauth, "client", "launcher.read");
    let ticket = principal
        .try_admit_execution(Scopes::LAUNCHER_READ)
        .ok()
        .unwrap();
    let second = oauth
        .refresh(
            now(),
            &id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None,
        )
        .unwrap();
    let second_principal = oauth.authenticate(now(), &second.access_token).unwrap();
    oauth
        .refresh(
            now(),
            &id,
            second.refresh_token.as_deref().unwrap(),
            None,
            None,
        )
        .unwrap();
    assert!(!principal.is_active());
    assert!(principal.execution_grant().unwrap().is_revoked());
    assert!(second_principal.is_active());
    assert_eq!(
        ticket.execute_on_ui(|_| panic!("evicted token ran")),
        Err(Denied::Revoked)
    );
}

#[test]
fn failed_commit_cannot_publish_reserved_principal_and_closes_opt_in_authority() {
    let memory = Memory::default();
    let registry = registry(4);
    let mut oauth = open(&memory, &registry);
    let (id, first, principal) = enroll(&mut oauth, "client", "launcher.read");
    let observation = registry.clone();
    *memory.hook.lock().unwrap() = Some(Box::new(move || {
        assert_eq!(
            observation.reap().unwrap(),
            2,
            "old + reserved new grant must exist before durable write"
        );
    }));
    memory.fail.store(true, Ordering::Release);
    assert!(matches!(
        oauth.refresh(
            now(),
            &id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None
        ),
        Err(Error::Storage)
    ));
    assert!(!principal.is_active());
    assert!(oauth.access.is_empty());
    assert_eq!(registry.revoked().unwrap().len(), 2);
    assert!(oauth.execution.as_ref().unwrap().check_open().is_err());
}

#[test]
fn register_storage_failure_closes_opt_in_session_and_existing_principals() {
    let memory = Memory::default();
    let registry = registry(4);
    let mut oauth = open(&memory, &registry);
    let (_, _, principal) = enroll(&mut oauth, "existing", "launcher.read");
    oauth.open_pairing(now());
    memory.fail.store(true, Ordering::Release);
    assert!(matches!(
        oauth.register(now(), "new", &[REDIRECT.into()], true),
        Err(Error::Storage)
    ));
    assert!(!principal.is_active());
    assert!(oauth.access.is_empty());
    assert!(oauth.execution.as_ref().unwrap().check_open().is_err());
    assert_eq!(registry.revoked().unwrap().len(), 1);
}

#[test]
fn oversized_serialized_database_fails_closed_before_storage_write() {
    let memory = Memory::default();
    let registry = registry(4);
    let mut oauth = open(&memory, &registry);
    let (id, _, principal) = enroll(&mut oauth, "existing", "launcher.read");
    let saves = memory.saves.load(Ordering::Acquire);
    let mut oversized = oauth.db.clone();
    oversized.clients.get_mut(&id).unwrap().name = "x".repeat(RECORD_LIMIT);
    assert!(matches!(oauth.commit(oversized), Err(Error::Storage)));
    assert_eq!(memory.saves.load(Ordering::Acquire), saves);
    assert!(!principal.is_active());
    assert!(oauth.execution.as_ref().unwrap().check_open().is_err());
}

#[test]
fn global_close_during_storage_commit_fences_principal_publication() {
    let memory = Memory::default();
    let registry = registry(4);
    let mut oauth = open(&memory, &registry);
    let (id, first, principal) = enroll(&mut oauth, "client", "launcher.read");
    let closer = registry.clone();
    *memory.hook.lock().unwrap() = Some(Box::new(move || {
        let batch = closer.close().unwrap();
        assert!(
            matches!(closer.open_generation(), Err(lifecycle::Error::Busy)),
            "new authority cannot overlap an older in-flight durable write"
        );
        assert_eq!(
            thread::spawn(move || batch.wait_drained(Instant::now()))
                .join()
                .unwrap(),
            Err(DrainError::PersistenceTimedOut { writers: 1 })
        );
    }));
    assert!(matches!(
        oauth.refresh(
            now(),
            &id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None
        ),
        Err(Error::Closed)
    ));
    assert!(oauth.access.is_empty());
    assert!(!principal.is_active());
    assert_eq!(registry.revoked().unwrap().len(), 2);
}

#[test]
fn registry_capacity_failure_precedes_token_commit_and_keeps_existing_owner() {
    let memory = Memory::default();
    let registry = registry(1);
    let mut oauth = open(&memory, &registry);
    let (id, first, principal) = enroll(&mut oauth, "client", "launcher.read");
    let saves = memory.saves.load(Ordering::Acquire);
    assert!(matches!(
        oauth.refresh(
            now(),
            &id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None
        ),
        Err(Error::Busy)
    ));
    assert_eq!(memory.saves.load(Ordering::Acquire), saves);
    assert!(principal.is_active());
    assert_eq!(oauth.access.len(), 1);
}

#[test]
fn immutable_scope_origin_blocks_mutated_public_principal_clone_fields() {
    let memory = Memory::default();
    let registry = registry(2);
    let mut oauth = open(&memory, &registry);
    let (_, _, mut principal) = enroll(&mut oauth, "client", "launcher.read");
    principal.scopes = Scopes::GAME_CONTROL;
    principal.client_id = "different".into();
    assert!(matches!(
        principal.try_admit_execution(Scopes::GAME_CONTROL),
        Err(Denied::OwnerInactive)
    ));
    assert_ne!(
        principal.execution_grant().unwrap().client_id(),
        principal.client_id
    );
    assert!(principal.try_admit_execution(Scopes::LAUNCHER_READ).is_ok());
}

#[test]
fn disable_shutdown_and_fresh_generation_never_reanimate_old_authority() {
    let memory = Memory::default();
    let registry = registry(4);
    let mut oauth = open(&memory, &registry);
    let (id, first, principal) = enroll(&mut oauth, "client", "launcher.read");
    let ticket = principal
        .try_admit_execution(Scopes::LAUNCHER_READ)
        .ok()
        .unwrap();
    oauth.set_disabled(true);
    let fresh = registry.open_generation().unwrap();
    oauth.set_disabled(false);
    assert!(matches!(
        oauth.refresh(
            now(),
            &id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None
        ),
        Err(Error::Closed)
    ));
    drop(oauth); // old Drop cannot close fresh generation.
    assert!(fresh.check_open().is_ok());
    assert_eq!(
        ticket.execute_on_ui(|_| panic!("old generation ran")),
        Err(Denied::Revoked)
    );
    let mut restored = OAuth::open_with_execution(memory, RESOURCE.into(), fresh).unwrap();
    let current = restored.authenticate(now(), &first.access_token).unwrap();
    assert!(current.execution_grant().is_some());
    drop(restored);
    assert!(!current.is_active());
}

#[test]
fn refresh_replay_marks_whole_family_and_emergency_revoke_closes_publication() {
    let memory = Memory::default();
    let registry = registry(8);
    let mut oauth = open(&memory, &registry);
    let (id, first, first_principal) = enroll(&mut oauth, "client", "launcher.read");
    let second = oauth
        .refresh(
            now(),
            &id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None,
        )
        .unwrap();
    let second_principal = oauth.authenticate(now(), &second.access_token).unwrap();
    assert!(matches!(
        oauth.refresh(
            now(),
            &id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None
        ),
        Err(Error::InvalidGrant)
    ));
    assert!(!first_principal.is_active());
    assert!(!second_principal.is_active());
    assert_eq!(registry.revoked().unwrap().len(), 2);
    let (_, _, other) = enroll(&mut oauth, "other", "launcher.read");
    oauth.revoke_access_tokens().unwrap();
    assert!(!other.is_active());
    assert!(oauth.execution.as_ref().unwrap().check_open().is_err());
}

#[test]
fn ordinary_open_remains_without_ui_authority_and_closed_session_restore_fails() {
    let mut oauth = OAuth::open(Memory::default(), RESOURCE.into()).unwrap();
    let (_, _, principal) = enroll(&mut oauth, "legacy-behavior", "launcher.read");
    assert!(principal.execution_grant().is_none());
    assert!(matches!(
        principal.try_admit_execution(Scopes::LAUNCHER_READ),
        Err(Denied::OwnerInactive)
    ));
    let registry = registry(2);
    let closed = registry.open_generation().unwrap();
    registry.close().unwrap();
    assert!(matches!(
        OAuth::open_with_execution(Memory::default(), RESOURCE.into(), closed),
        Err(Error::Closed)
    ));
}

#[test]
fn recorded_refresh_eviction_excludes_prior_unrelated_revoked_execution() {
    let memory = Memory::default();
    let registry = registry(8);
    let mut oauth = open(&memory, &registry);
    let (id, first, old) = enroll(&mut oauth, "refreshing", "launcher.read");
    let second = oauth
        .refresh(
            now(),
            &id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None,
        )
        .unwrap();
    let (_, _, other) = enroll(&mut oauth, "unrelated", "launcher.read");
    let retained = other
        .try_admit_execution(Scopes::LAUNCHER_READ)
        .ok()
        .unwrap()
        .try_start_on_ui()
        .ok()
        .unwrap();
    let (result, affected) = oauth.record_execution_changes(|oauth| {
        // Independent mark between the before/after observations is not an
        // eviction by this mutation and must not enter its drain batch.
        other.execution_grant().unwrap().mark_revoked();
        oauth.refresh(
            now(),
            &id,
            second.refresh_token.as_deref().unwrap(),
            None,
            None,
        )
    });
    assert!(result.is_ok());
    assert!(!old.is_active());
    let affected = affected.unwrap();
    assert_eq!(affected.len(), 1);
    assert_eq!(
        thread::spawn(move || affected.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
    assert_eq!(other.execution_grant().unwrap().counts().running, 1);
    drop(retained);
}

#[test]
fn signed_refresh_family_retry_keeps_retired_handles_after_client_removal() {
    let memory = Memory::default();
    let registry = registry(8);
    let mut oauth = open(&memory, &registry);
    let (id, first, principal) = enroll(&mut oauth, "revoking", "launcher.read");
    let second = oauth
        .refresh(
            now(),
            &id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None,
        )
        .unwrap();
    let (_, _, other) = enroll(&mut oauth, "unrelated", "launcher.read");
    let execution = principal
        .try_admit_execution(Scopes::LAUNCHER_READ)
        .ok()
        .unwrap()
        .try_start_on_ui()
        .ok()
        .unwrap();
    let refresh = second.refresh_token.as_deref().unwrap();
    for _ in 0..2 {
        let batch = oauth
            .revoke_token_with_execution(&id, refresh)
            .unwrap()
            .unwrap();
        assert_eq!(
            batch.len(),
            2,
            "same signed token must retain the whole revoked client's cohort"
        );
        assert_eq!(
            thread::spawn(move || batch.wait_drained(Instant::now()))
                .join()
                .unwrap(),
            Err(DrainError::TimedOut { running: 1 })
        );
        assert!(!oauth.db.clients.contains_key(&id));
        assert!(other.is_active());
    }
    assert!(oauth
        .revoke_token_with_execution(&other.client_id, refresh)
        .unwrap()
        .is_none());
    let mut corrupted = refresh.as_bytes().to_vec();
    corrupted[0] = if corrupted[0] == b'A' { b'B' } else { b'A' };
    assert!(oauth
        .revoke_token_with_execution(&id, &String::from_utf8(corrupted).unwrap())
        .unwrap()
        .is_none());
    assert!(other.is_active());
    drop(execution);
    let batch = oauth
        .revoke_token_with_execution(&id, refresh)
        .unwrap()
        .unwrap();
    assert_eq!(
        thread::spawn(move || batch.wait_drained(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
}

#[test]
fn retained_stale_oauth_cannot_revoke_fresh_instances_or_write_stale_database() {
    let memory = Memory::default();
    let registry = registry(8);
    let mut stale = open(&memory, &registry);
    let (id, tokens, _) = enroll(&mut stale, "client", "launcher.read");
    registry.close().unwrap();
    let fresh_session = registry.open_generation().unwrap();
    let mut fresh =
        OAuth::open_with_execution(memory.clone(), RESOURCE.into(), fresh_session).unwrap();
    let current = fresh.authenticate(now(), &tokens.access_token).unwrap();
    let saves = memory.saves.load(Ordering::Acquire);
    assert!(matches!(stale.revoke_client(&id), Err(Error::Closed)));
    assert!(matches!(
        stale.revoke_token(&id, &tokens.access_token),
        Err(Error::Closed)
    ));
    assert!(matches!(stale.revoke_access_tokens(), Err(Error::Closed)));
    assert!(matches!(stale.commit(stale.db.clone()), Err(Error::Closed)));
    assert_eq!(memory.saves.load(Ordering::Acquire), saves);
    assert!(current.is_active());
    assert!(!current.execution_grant().unwrap().is_revoked());
    drop(stale);
    assert!(current.is_active());
}
