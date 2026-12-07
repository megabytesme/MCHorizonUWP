// Staged inside the existing actual-backend fixture module so its controlled
// C++ dispatcher/publisher can be reused unchanged. No user storage or network.
use horizon_uwp_mcp::{
    SecretStore,
    auth_store::ProtectedPersistence,
    oauth::{AuthorizeRequest, ExecutionRegistry, OAuth, Principal, Scopes, Tokens},
};

#[derive(Clone, Default)]
struct RouteStore(Arc<std::sync::Mutex<std::collections::BTreeMap<String, String>>>);
impl SecretStore for RouteStore {
    type Error = ();
    fn get(&self, key: &str) -> Result<Option<String>, ()> {
        Ok(self.0.lock().unwrap().get(key).cloned())
    }
    fn set(&self, key: &str, value: &str) -> Result<(), ()> {
        self.0.lock().unwrap().insert(key.into(), value.into());
        Ok(())
    }
    fn remove(&self, key: &str) -> Result<(), ()> {
        self.0.lock().unwrap().remove(key);
        Ok(())
    }
}
type RouteOAuth = OAuth<ProtectedPersistence<RouteStore>>;
const ROUTE_RESOURCE: &str = "https://192.168.1.25:8443/mcp";
const ROUTE_REDIRECT: &str = "http://127.0.0.1:55171/oauth/callback";
fn route_now() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .as_secs()
}
fn route_oauth(lifecycle: bool) -> RouteOAuth {
    let storage = ProtectedPersistence::new(RouteStore::default());
    if lifecycle {
        let registry = ExecutionRegistry::new(thread::current().id(), 32, 8).unwrap();
        OAuth::open_with_execution(
            storage,
            ROUTE_RESOURCE.into(),
            registry.open_generation().unwrap(),
        )
        .unwrap()
    } else {
        OAuth::open(storage, ROUTE_RESOURCE.into()).unwrap()
    }
}
fn route_enroll(oauth: &mut RouteOAuth, scope: &str) -> (String, Tokens, Principal) {
    let now = route_now();
    oauth.open_pairing(now);
    let id = oauth
        .register(now, "route-fixture", &[ROUTE_REDIRECT.into()], true)
        .unwrap();
    let authorization = oauth
        .authorization(
            now,
            AuthorizeRequest {
                client_id: &id,
                redirect_uri: ROUTE_REDIRECT,
                scope: Some(scope),
                challenge: "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM",
                state: "route-fixture",
                resource: Some(ROUTE_RESOURCE),
            },
        )
        .unwrap();
    let pending = oauth.begin_consent(now, authorization).unwrap();
    oauth.decide(now, &pending, true).unwrap();
    let callback = oauth
        .finish(now, &pending, "https://192.168.1.25:8443")
        .unwrap()
        .unwrap();
    let code = callback
        .query_pairs()
        .find(|(key, _)| key == "code")
        .unwrap()
        .1
        .into_owned();
    let tokens = oauth
        .exchange(
            now,
            &id,
            ROUTE_REDIRECT,
            &code,
            "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk",
            Some(ROUTE_RESOURCE),
        )
        .unwrap();
    let principal = oauth.authenticate(now, &tokens.access_token).unwrap();
    (id, tokens, principal)
}
fn route_run(
    principal: Principal,
    fence: Fence,
    response: Arc<ResponseLifetime>,
    disconnected: Arc<AtomicBool>,
    enabled: bool,
    command: u32,
) -> thread::JoinHandle<Result<serde_json::Value, horizon_uwp_mcp::protocol::Fault>> {
    thread::spawn(move || {
        crate::scoped_play_route::call(
            &UwpNativeQueue,
            &principal,
            ParsedAction {
                command,
                argument: String::new(),
            },
            &fence,
            &response,
            enabled,
            route_allowed,
            &|| disconnected.load(Ordering::Acquire),
        )
    })
}
fn route_allowed() -> bool {
    allowed() && !crate::GAME_NO_AI.load(Ordering::Acquire)
}

#[test]
fn routed_play_requires_immutable_manage_scope_live_registry_and_active_token() {
    let (_old, fence, _flow, response, disconnected) = setup(0);
    let mut oauth = route_oauth(true);
    let (_, _, mut reader) = route_enroll(&mut oauth, "launcher.read");
    reader.scopes = Scopes::LAUNCHER_MANAGE;
    assert!(
        route_run(
            reader,
            fence.clone(),
            response.clone(),
            disconnected.clone(),
            true,
            4
        )
        .join()
        .unwrap()
        .is_err()
    );
    let mut legacy = route_oauth(false);
    let (_, _, legacy_principal) = route_enroll(&mut legacy, "launcher.manage");
    assert!(
        route_run(
            legacy_principal,
            fence.clone(),
            response.clone(),
            disconnected.clone(),
            true,
            4
        )
        .join()
        .unwrap()
        .is_err()
    );
    let (id, tokens, revoked) = route_enroll(&mut oauth, "launcher.manage");
    oauth
        .revoke_token_with_execution(&id, &tokens.access_token)
        .unwrap();
    assert!(
        route_run(revoked, fence, response, disconnected, true, 4)
            .join()
            .unwrap()
            .is_err()
    );
    assert_eq!(unsafe { fixture_submitted() }, 0);
    drop_captures();
    clear();
}

#[test]
fn routed_play_default_off_policy_disconnect_sealed_response_and_other_actions_never_submit() {
    let (_old, fence, _flow, response, disconnected) = setup(0);
    let mut oauth = route_oauth(true);
    let (_, _, principal) = route_enroll(&mut oauth, "launcher.manage");
    assert!(
        route_run(
            principal.clone(),
            fence.clone(),
            response.clone(),
            disconnected.clone(),
            false,
            4
        )
        .join()
        .unwrap()
        .is_err()
    );
    for command in [3, 5, 11, 12, 13, 14] {
        assert!(
            route_run(
                principal.clone(),
                fence.clone(),
                response.clone(),
                disconnected.clone(),
                true,
                command
            )
            .join()
            .unwrap()
            .is_err()
        );
    }
    POLICY.store(false, Ordering::Release);
    assert!(
        route_run(
            principal.clone(),
            fence.clone(),
            response.clone(),
            disconnected.clone(),
            true,
            4
        )
        .join()
        .unwrap()
        .is_err()
    );
    POLICY.store(true, Ordering::Release);
    crate::GAME_NO_AI.store(true, Ordering::Release);
    assert!(
        route_run(
            principal.clone(),
            fence.clone(),
            response.clone(),
            disconnected.clone(),
            true,
            4
        )
        .join()
        .unwrap()
        .is_err()
    );
    crate::GAME_NO_AI.store(false, Ordering::Release);
    disconnected.store(true, Ordering::Release);
    assert!(
        route_run(
            principal.clone(),
            fence.clone(),
            response.clone(),
            disconnected.clone(),
            true,
            4
        )
        .join()
        .unwrap()
        .is_err()
    );
    disconnected.store(false, Ordering::Release);
    seal(response.clone());
    assert!(
        route_run(principal.clone(), fence, response, disconnected, true, 4)
            .join()
            .unwrap()
            .is_err()
    );
    assert_eq!(unsafe { fixture_submitted() }, 0);
    assert_eq!(principal.execution_grant().unwrap().counts().queued, 0);
    drop_captures();
    clear();
}

#[test]
fn routed_play_published_actual_access_owner_survives_tls_and_exact_revoke_without_affecting_other_client()
 {
    let (_old, fence, flow, response, disconnected) = setup(0);
    let mut oauth = route_oauth(true);
    let (id, tokens, principal) = route_enroll(&mut oauth, "launcher.manage");
    let (_, _, other) = route_enroll(&mut oauth, "launcher.manage");
    let worker = route_run(
        principal.clone(),
        fence,
        response.clone(),
        disconnected,
        true,
        4,
    );
    wait(|| unsafe { fixture_submitted() != 0 });
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 1);
    let result = worker
        .join()
        .unwrap()
        .unwrap_or_else(|_| panic!("exact routed publication failed"));
    let text = result["content"][0]["text"].as_str().unwrap();
    let value: serde_json::Value = serde_json::from_str(text).unwrap();
    assert_eq!(value["status"], "submitted");
    assert_eq!(crate::GAME_CALLS.load(Ordering::Acquire), 0);
    seal(response);
    assert_eq!(principal.execution_grant().unwrap().counts().running, 1);
    oauth
        .revoke_token_with_execution(&id, &tokens.access_token)
        .unwrap();
    assert!(!principal.is_active());
    assert!(other.is_active());
    clear();
    assert_eq!(
        principal.execution_grant().unwrap().counts().running,
        1,
        "actual C++ captures still own Shared"
    );
    drop_captures();
    assert_eq!(principal.execution_grant().unwrap().counts().running, 0);
    assert_eq!(other.execution_grant().unwrap().counts().running, 0);
}

#[test]
fn routed_queued_exact_revoke_retires_cancelled_ticket_after_actual_ui_denial() {
    let (_old, fence, flow, response, disconnected) = setup(0);
    let mut oauth = route_oauth(true);
    let (id, tokens, principal) = route_enroll(&mut oauth, "launcher.manage");
    let worker = route_run(principal.clone(), fence, response, disconnected, true, 4);
    wait(|| unsafe { fixture_submitted() != 0 });
    oauth
        .revoke_token_with_execution(&id, &tokens.access_token)
        .unwrap();
    assert_eq!(principal.execution_grant().unwrap().counts().queued, 0);
    assert_eq!(
        principal
            .execution_grant()
            .unwrap()
            .counts()
            .cancelled_queued,
        1
    );
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 0);
    assert!(worker.join().unwrap().is_err());
    // The actual UI callback consumed the admission and failed promotion.
    // Its empty native context can remain captured without retaining a grant.
    assert_eq!(principal.execution_grant().unwrap().counts().queued, 0);
    assert_eq!(
        principal
            .execution_grant()
            .unwrap()
            .counts()
            .cancelled_queued,
        0
    );
    drop_captures();
    assert_eq!(principal.execution_grant().unwrap().counts().queued, 0);
    assert_eq!(crate::GAME_CALLS.load(Ordering::Acquire), 0);
    clear();
}

#[test]
fn routed_play_reserves_worker_capacity_before_queue_and_closes_policy_while_queued() {
    let (_old, fence, flow, response, disconnected) = setup(0);
    let mut oauth = route_oauth(true);
    let (_, _, principal) = route_enroll(&mut oauth, "launcher.manage");
    let slots = [
        crate::scoped_snapshot_slot().unwrap_or_else(|_| panic!("slot")),
        crate::scoped_snapshot_slot().unwrap_or_else(|_| panic!("slot")),
        crate::scoped_snapshot_slot().unwrap_or_else(|_| panic!("slot")),
    ];
    assert!(
        route_run(
            principal.clone(),
            fence.clone(),
            response.clone(),
            disconnected.clone(),
            true,
            4
        )
        .join()
        .unwrap()
        .is_err()
    );
    assert_eq!(unsafe { fixture_submitted() }, 0);
    drop(slots);
    let worker = route_run(principal.clone(), fence, response, disconnected, true, 4);
    wait(|| unsafe { fixture_submitted() != 0 });
    crate::GAME_NO_AI.store(true, Ordering::Release);
    assert!(worker.join().unwrap().is_err());
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 0);
    assert_eq!(principal.execution_grant().unwrap().counts().queued, 1);
    drop_captures();
    assert_eq!(principal.execution_grant().unwrap().counts().queued, 0);
    crate::GAME_NO_AI.store(false, Ordering::Release);
    clear();
}

#[test]
fn routed_play_escaped_dispatch_failure_keeps_actual_access_admission_until_cpp_destruction() {
    let (_old, fence, flow, response, disconnected) = setup(3);
    let mut oauth = route_oauth(true);
    let (_, _, principal) = route_enroll(&mut oauth, "launcher.manage");
    assert!(
        route_run(principal.clone(), fence, response, disconnected, true, 4)
            .join()
            .unwrap()
            .is_err()
    );
    assert_eq!(unsafe { fixture_poisoned() }, 1);
    assert_eq!(principal.execution_grant().unwrap().counts().queued, 1);
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 0);
    drop_captures();
    assert_eq!(principal.execution_grant().unwrap().counts().queued, 0);
    clear();
}

#[test]
fn routed_whole_production_method_uses_real_policy_gate_and_exact_backend() {
    // The runner gives this case a fresh process: production UI registration
    // is a OnceLock, and earlier legacy fixture cases register another thread.
    let (_old, fence, flow, response, disconnected) = setup(0);
    assert!(crate::SCOPED_UI_FENCE.set(fence).is_ok());
    let mut oauth = route_oauth(true);
    let (_, _, principal) = route_enroll(&mut oauth, "launcher.manage");
    let invoke = |principal: Principal,
                  response: Arc<ResponseLifetime>,
                  disconnected: Arc<AtomicBool>,
                  args: serde_json::Value| {
        thread::spawn(move || {
            crate::RoutingFixture.call_with_response(
                &principal,
                "uwp_launcher_action",
                &args,
                &|| disconnected.load(Ordering::Acquire),
                &response,
            )
        })
    };
    crate::GAME_NO_AI.store(true, Ordering::Release);
    assert!(
        invoke(
            principal.clone(),
            response.clone(),
            disconnected.clone(),
            serde_json::json!({"action":"play"})
        )
        .join()
        .unwrap()
        .is_err()
    );
    crate::GAME_NO_AI.store(false, Ordering::Release);
    for args in [
        serde_json::json!({"action":"accounts"}),
        serde_json::json!({"action":"play","value":"other"}),
    ] {
        assert!(
            invoke(
                principal.clone(),
                response.clone(),
                disconnected.clone(),
                args
            )
            .join()
            .unwrap()
            .is_err()
        );
    }
    assert_eq!(unsafe { fixture_submitted() }, 0);
    let worker = invoke(
        principal.clone(),
        response.clone(),
        disconnected,
        serde_json::json!({"action":"play"}),
    );
    wait(|| unsafe { fixture_submitted() != 0 });
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 1);
    assert!(worker.join().unwrap().is_ok());
    clear();
    seal(response);
    drop_captures();
    assert_eq!(principal.execution_grant().unwrap().counts().running, 0);
}
