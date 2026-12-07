use horizon_uwp_mcp::{
    auth_store::ProtectedPersistence,
    http::{Request, Response},
    oauth::{AuthorizeRequest, Error, OAuth, Principal, Scopes, Tokens},
    protocol::Fault,
    router::{Backend, Router},
    SecretStore,
};
use serde_json::{json, Value};
use std::{
    collections::BTreeMap,
    sync::{
        atomic::{AtomicBool, AtomicUsize, Ordering},
        Arc, Mutex,
    },
    time::{SystemTime, UNIX_EPOCH},
};

const ISSUER: &str = "https://192.168.1.25:8443";
const RESOURCE: &str = "https://192.168.1.25:8443/mcp";
const REDIRECT: &str = "http://127.0.0.1:55171/oauth/callback";
const VERIFIER: &str = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
const CHALLENGE: &str = "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";

#[test]
fn response_ownership_is_routed_only_after_authentication_and_scope_checks() {
    use horizon_uwp_mcp::transport::response_lifetime::ResponseLifetime;
    struct Guard(Arc<AtomicUsize>);
    impl Drop for Guard {
        fn drop(&mut self) {
            self.0.fetch_add(1, Ordering::AcqRel);
        }
    }
    struct Retained {
        entered: Arc<AtomicUsize>,
        dropped: Arc<AtomicUsize>,
    }
    impl Backend for Retained {
        fn list(&self, _: &Principal) -> Vec<Value> {
            vec![json!({"name":"retained","inputSchema":{"type":"object"}})]
        }
        fn required(&self, name: &str) -> Option<Scopes> {
            (name == "retained").then_some(Scopes::LAUNCHER_READ)
        }
        fn call(
            &self,
            _: &Principal,
            _: &str,
            _: &Value,
            _: &dyn Fn() -> bool,
        ) -> Result<Value, Fault> {
            Err(Fault::new(
                503,
                -32000,
                "Native completion ownership required",
            ))
        }
        fn call_with_response(
            &self,
            _: &Principal,
            _: &str,
            _: &Value,
            _: &dyn Fn() -> bool,
            response: &ResponseLifetime,
        ) -> Result<Value, Fault> {
            response
                .retain(Guard(self.dropped.clone()))
                .map_err(|_| Fault::new(503, -32000, "Response already completed"))?;
            self.entered.fetch_add(1, Ordering::AcqRel);
            Ok(json!({"content":[{"type":"text","text":"retained result"}],"isError":false}))
        }
    }
    let store = Store::default();
    let mut oauth = open(&store);
    let (_, read) = enroll(&mut oauth, "reader", "launcher.read");
    let (_, observe) = enroll(&mut oauth, "observer", "game.observe");
    let entered = Arc::new(AtomicUsize::new(0));
    let dropped = Arc::new(AtomicUsize::new(0));
    let router = Router::new(
        ISSUER.into(),
        oauth,
        Retained {
            entered: entered.clone(),
            dropped: dropped.clone(),
        },
    )
    .unwrap();
    let lifetime = ResponseLifetime::new();
    let invoke = |token| {
        request(
            "/mcp",
            token,
            json!({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"retained","arguments":{}}}),
        )
    };
    assert_eq!(
        router
            .handle_with_response(invoke(None), &|| false, &lifetime)
            .0
            .status,
        401
    );
    assert_eq!(
        router
            .handle_with_response(invoke(Some(&observe.access_token)), &|| false, &lifetime)
            .0
            .status,
        403
    );
    assert_eq!(entered.load(Ordering::Acquire), 0);
    assert_eq!(
        router
            .handle_with_response(invoke(Some(&read.access_token)), &|| false, &lifetime)
            .0
            .status,
        200
    );
    assert_eq!(entered.load(Ordering::Acquire), 1);
    assert_eq!(
        dropped.load(Ordering::Acquire),
        0,
        "returning Response must not release its execution owner"
    );
    unsafe {
        horizon_uwp_mcp::transport::response_lifetime::release_native_context(
            lifetime.clone().into_native_context(),
        );
    }
    assert_eq!(dropped.load(Ordering::Acquire), 1);
    assert_eq!(
        router
            .handle_with_response(invoke(Some(&read.access_token)), &|| false, &lifetime)
            .0
            .status,
        503
    );
    assert_eq!(entered.load(Ordering::Acquire), 1);
}

#[derive(Clone, Default)]
struct Store {
    values: Arc<Mutex<BTreeMap<String, String>>>,
    fail: Arc<AtomicBool>,
}
impl SecretStore for Store {
    type Error = ();
    fn get(&self, key: &str) -> Result<Option<String>, ()> {
        if self.fail.load(Ordering::Acquire) {
            return Err(());
        }
        Ok(self.values.lock().unwrap().get(key).cloned())
    }
    fn set(&self, key: &str, value: &str) -> Result<(), ()> {
        if self.fail.load(Ordering::Acquire) {
            return Err(());
        }
        self.values.lock().unwrap().insert(key.into(), value.into());
        Ok(())
    }
    fn remove(&self, key: &str) -> Result<(), ()> {
        if self.fail.load(Ordering::Acquire) {
            return Err(());
        }
        self.values.lock().unwrap().remove(key);
        Ok(())
    }
}
type Authority = OAuth<ProtectedPersistence<Store>>;
fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_secs()
}
fn open(store: &Store) -> Authority {
    OAuth::open(ProtectedPersistence::new(store.clone()), RESOURCE.into()).unwrap()
}
fn consent(oauth: &mut Authority, id: &str, scopes: &str) -> String {
    let time = now();
    let authorization = oauth
        .authorization(
            time,
            AuthorizeRequest {
                client_id: id,
                redirect_uri: REDIRECT,
                scope: Some(scopes),
                challenge: CHALLENGE,
                state: "enrolled-desktop",
                resource: Some(RESOURCE),
            },
        )
        .unwrap();
    let consent = oauth.begin_consent(time, authorization).unwrap();
    assert!(oauth.finish(time, &consent, ISSUER).unwrap().is_none());
    oauth.decide(time, &consent, true).unwrap();
    let callback = oauth.finish(time, &consent, ISSUER).unwrap().unwrap();
    callback
        .query_pairs()
        .find(|(name, _)| name == "code")
        .unwrap()
        .1
        .into_owned()
}
fn enroll(oauth: &mut Authority, name: &str, scopes: &str) -> (String, Tokens) {
    let time = now();
    oauth.open_pairing(time);
    let id = oauth
        .register(time, name, &[REDIRECT.into()], true)
        .unwrap();
    let code = consent(oauth, &id, scopes);
    let tokens = oauth
        .exchange(time, &id, REDIRECT, &code, VERIFIER, Some(RESOURCE))
        .unwrap();
    (id, tokens)
}
fn request(path: &str, bearer: Option<&str>, body: Value) -> Request {
    let mut headers = BTreeMap::from([
        ("host".into(), "192.168.1.25:8443".into()),
        ("content-type".into(), "application/json".into()),
    ]);
    if let Some(token) = bearer {
        headers.insert("authorization".into(), format!("Bearer {token}"));
    }
    Request {
        method: "POST".into(),
        target: path.into(),
        headers,
        body: body.to_string().into_bytes(),
    }
}
fn body(response: Response) -> Value {
    serde_json::from_slice(&response.body).unwrap()
}

#[test]
fn independent_clients_persist_and_revoke_without_touching_desktop_bootstrap() {
    let store = Store::default();
    let bootstrap = horizon_uwp_mcp::Token::parse(&"a".repeat(64)).unwrap();
    horizon_uwp_mcp::provision(&store, &bootstrap).unwrap();
    let mut oauth = open(&store);
    let (first_id, first) = enroll(&mut oauth, "Ben-Desktop", "launcher.read game.control");
    let (_, second) = enroll(&mut oauth, "Read-only client", "launcher.read");
    assert!(oauth
        .authenticate(now(), &first.access_token)
        .unwrap()
        .is_active());
    drop(oauth);
    let mut oauth = open(&store);
    assert_eq!(oauth.trusted().count(), 2);
    let active = oauth.authenticate(now(), &first.access_token).unwrap();
    oauth.revoke_client(&first_id).unwrap();
    assert!(!active.is_active());
    assert!(oauth.authenticate(now(), &first.access_token).is_none());
    assert!(oauth.authenticate(now(), &second.access_token).is_some());
    drop(oauth);
    let mut oauth = open(&store);
    assert!(oauth.authenticate(now(), &first.access_token).is_none());
    assert!(matches!(
        oauth.refresh(
            now(),
            &first_id,
            first.refresh_token.as_deref().unwrap(),
            None,
            None
        ),
        Err(Error::InvalidGrant)
    ));
    assert!(oauth.authenticate(now(), &second.access_token).is_some());
    let req = request("/mcp", Some(bootstrap.expose()), json!({}));
    assert_eq!(
        horizon_uwp_mcp::dispatch_secure(&store, &req, |_| Response::empty(204)).status,
        204
    );
}

#[test]
fn failed_storage_does_not_issue_tokens_or_presume_successful_revocation() {
    let store = Store::default();
    let mut oauth = open(&store);
    oauth.open_pairing(now());
    let id = oauth
        .register(now(), "Ben-Desktop", &[REDIRECT.into()], true)
        .unwrap();
    let code = consent(&mut oauth, &id, "game.control");
    store.fail.store(true, Ordering::Release);
    assert!(matches!(
        oauth.exchange(now(), &id, REDIRECT, &code, VERIFIER, None),
        Err(Error::Storage)
    ));
    assert_eq!(oauth.trusted().count(), 0);
    store.fail.store(false, Ordering::Release);
    let token = oauth
        .exchange(now(), &id, REDIRECT, &code, VERIFIER, None)
        .unwrap();
    let principal = oauth.authenticate(now(), &token.access_token).unwrap();
    store.fail.store(true, Ordering::Release);
    assert_eq!(oauth.revoke_client(&id), Err(Error::Storage));
    assert!(!principal.is_active());
    assert!(oauth.authenticate(now(), &token.access_token).is_none());
    assert!(matches!(
        oauth.refresh(
            now(),
            &id,
            token.refresh_token.as_deref().unwrap(),
            None,
            None
        ),
        Err(Error::Closed)
    ));
    // The caller must report this failure: durable revocation is unproven while
    // the vault is unavailable, even though the running authority fails closed.
    store.fail.store(false, Ordering::Release);
    assert!(open(&store)
        .authenticate(now(), &token.access_token)
        .is_some());
}

#[derive(Clone, Default)]
struct Tools(Arc<AtomicUsize>);
impl Backend for Tools {
    fn list(&self, _: &Principal) -> Vec<Value> {
        // Deliberately offer too much; router also filters scoped discovery.
        ["read", "move", "unknown"]
            .into_iter()
            .map(|name| json!({"name":name,"inputSchema":{"type":"object"}}))
            .collect()
    }
    fn required(&self, name: &str) -> Option<Scopes> {
        match name {
            "read" => Some(Scopes::LAUNCHER_READ),
            "move" => Some(Scopes::GAME_CONTROL),
            _ => None,
        }
    }
    fn call(
        &self,
        principal: &Principal,
        _: &str,
        _: &Value,
        disconnected: &dyn Fn() -> bool,
    ) -> Result<Value, Fault> {
        assert!(principal.is_active());
        assert!(!disconnected());
        self.0.fetch_add(1, Ordering::AcqRel);
        Ok(json!({"content":[{"type":"text","text":"executed"}]}))
    }
}

#[test]
fn router_requires_tls_origin_authority_and_per_tool_scope() {
    let store = Store::default();
    let mut oauth = open(&store);
    let (id, tokens) = enroll(&mut oauth, "Observer", "launcher.read");
    let tools = Tools::default();
    let router = Router::new(ISSUER.into(), oauth, tools.clone()).unwrap();
    let list = json!({"jsonrpc":"2.0","id":1,"method":"tools/list"});
    assert_eq!(
        router
            .handle(request("/mcp", None, list.clone()), &|| false)
            .status,
        401
    );
    let mut req = request("/mcp", Some(&tokens.access_token), list.clone());
    req.headers.insert("host".into(), "evil.example".into());
    assert_eq!(router.handle(req, &|| false).status, 400);
    let mut req = request("/mcp", Some(&tokens.access_token), list.clone());
    req.headers
        .insert("origin".into(), "https://evil.example".into());
    assert_eq!(router.handle(req, &|| false).status, 403);
    let discovered =
        body(router.handle(request("/mcp", Some(&tokens.access_token), list), &|| false));
    assert_eq!(discovered["result"]["tools"].as_array().unwrap().len(), 1);
    assert_eq!(discovered["result"]["tools"][0]["name"], "read");
    let call = |name| json!({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":name,"arguments":{}}});
    let denied = router.handle(
        request("/mcp", Some(&tokens.access_token), call("move")),
        &|| false,
    );
    assert_eq!(denied.status, 403);
    assert!(denied
        .headers
        .iter()
        .any(|(name, value)| *name == "WWW-Authenticate" && value.contains("game.control")));
    assert_eq!(tools.0.load(Ordering::Acquire), 0);
    assert_eq!(
        router
            .handle(
                request("/mcp", Some(&tokens.access_token), call("read")),
                &|| true
            )
            .status,
        401
    );
    assert_eq!(tools.0.load(Ordering::Acquire), 0);
    assert_eq!(
        router
            .handle(
                request("/mcp", Some(&tokens.access_token), call("read")),
                &|| false
            )
            .status,
        200
    );
    assert_eq!(tools.0.load(Ordering::Acquire), 1);
    router.local(|oauth, _| oauth.revoke_client(&id).unwrap());
    assert_eq!(
        router
            .handle(
                request("/mcp", Some(&tokens.access_token), call("read")),
                &|| false
            )
            .status,
        401
    );
    assert_eq!(tools.0.load(Ordering::Acquire), 1);
}

#[test]
fn corrupt_or_wrong_endpoint_records_fail_closed() {
    let store = Store::default();
    let mut oauth = open(&store);
    enroll(&mut oauth, "Ben-Desktop", "launcher.read");
    assert!(matches!(
        OAuth::open(
            ProtectedPersistence::new(store.clone()),
            "https://other/mcp".into()
        ),
        Err(Error::Storage)
    ));
    store
        .values
        .lock()
        .unwrap()
        .insert("mcp.oauth.trust.v1".into(), "corrupt".into());
    assert!(matches!(
        OAuth::open(ProtectedPersistence::new(store), RESOURCE.into()),
        Err(Error::Storage)
    ));
}

#[test]
fn oauth_http_flow_requires_local_consent_then_pkce_and_supports_revocation() {
    let store = Store::default();
    let router = Router::new(ISSUER.into(), open(&store), Tools::default()).unwrap();
    let registration = json!({"client_name":"Ben-Desktop","redirect_uris":[REDIRECT],"grant_types":["authorization_code","refresh_token"]});
    assert_eq!(
        router
            .handle(
                request("/oauth/register", None, registration.clone()),
                &|| false
            )
            .status,
        403
    );
    router.local(|oauth, time| oauth.open_pairing(time));
    let registered = router.handle(request("/oauth/register", None, registration), &|| false);
    assert_eq!(registered.status, 201);
    let id = body(registered)["client_id"].as_str().unwrap().to_owned();
    let fields = url::form_urlencoded::Serializer::new(String::new())
        .extend_pairs([
            ("response_type", "code"),
            ("client_id", id.as_str()),
            ("redirect_uri", REDIRECT),
            ("scope", "launcher.read"),
            ("code_challenge_method", "S256"),
            ("code_challenge", CHALLENGE),
            ("state", "desktop-state"),
            ("resource", RESOURCE),
        ])
        .finish();
    let mut req = request(&format!("/oauth/authorize?{fields}"), None, json!({}));
    req.method = "GET".into();
    let page = router.handle(req, &|| false);
    assert_eq!(page.status, 200);
    let page = String::from_utf8(page.body).unwrap();
    let csrf = page
        .split("name=\"csrf\" value=\"")
        .nth(1)
        .unwrap()
        .split('"')
        .next()
        .unwrap();
    let mut req = request("/oauth/authorize", None, json!({}));
    req.headers.insert(
        "content-type".into(),
        "application/x-www-form-urlencoded".into(),
    );
    req.body = format!("csrf={csrf}").into_bytes();
    assert_eq!(router.handle(req, &|| false).status, 403);
    let mut req = request("/oauth/authorize", None, json!({}));
    req.headers.insert(
        "content-type".into(),
        "application/x-www-form-urlencoded".into(),
    );
    req.headers.insert("origin".into(), ISSUER.into());
    req.body = format!("csrf={csrf}").into_bytes();
    let waiting = router.handle(req, &|| false);
    assert_eq!(waiting.status, 303);
    let location = waiting
        .headers
        .iter()
        .find(|(name, _)| *name == "Location")
        .unwrap()
        .1
        .clone();
    router.local(|oauth, time| {
        let pending: Vec<_> = oauth.pending(time).collect();
        assert_eq!(pending.len(), 1);
        assert_eq!(pending[0].client_name, "Ben-Desktop");
        oauth.decide(time, &pending[0].id, true).unwrap();
    });
    let mut req = request(&location, None, json!({}));
    req.method = "GET".into();
    let approved = router.handle(req, &|| false);
    assert_eq!(approved.status, 303);
    let callback = url::Url::parse(
        &approved
            .headers
            .iter()
            .find(|(name, _)| *name == "Location")
            .unwrap()
            .1,
    )
    .unwrap();
    let code = callback
        .query_pairs()
        .find(|(name, _)| name == "code")
        .unwrap()
        .1
        .into_owned();
    let mut req = request("/oauth/token", None, json!({}));
    req.headers.insert(
        "content-type".into(),
        "application/x-www-form-urlencoded".into(),
    );
    req.body = url::form_urlencoded::Serializer::new(String::new())
        .extend_pairs([
            ("grant_type", "authorization_code"),
            ("client_id", id.as_str()),
            ("redirect_uri", REDIRECT),
            ("code", code.as_str()),
            ("code_verifier", VERIFIER),
            ("resource", RESOURCE),
        ])
        .finish()
        .into_bytes();
    let tokens = router.handle(req, &|| false);
    assert_eq!(tokens.status, 200);
    let tokens = body(tokens);
    let bearer = tokens["access_token"].as_str().unwrap();
    assert_eq!(
        router
            .handle(
                request(
                    "/mcp",
                    Some(bearer),
                    json!({"jsonrpc":"2.0","id":1,"method":"tools/list"})
                ),
                &|| false
            )
            .status,
        200
    );
    let mut req = request("/oauth/revoke", None, json!({}));
    req.headers.insert(
        "content-type".into(),
        "application/x-www-form-urlencoded".into(),
    );
    req.body = url::form_urlencoded::Serializer::new(String::new())
        .extend_pairs([("client_id", id.as_str()), ("token", bearer)])
        .finish()
        .into_bytes();
    assert_eq!(router.handle(req, &|| false).status, 200);
    assert_eq!(
        router
            .handle(request("/mcp", Some(bearer), json!({})), &|| false)
            .status,
        401
    );
}
