//! Adapter for the native TLS listener in `host/McpListener.h`.
use crate::{
    dispatch_mcp_secure, http,
    oauth::Persistence,
    protocol,
    router::{Backend, Router},
    SecretStore,
};
use std::ffi::c_void;
use std::io::{self, Read, Write};

pub mod response_lifetime;

pub type ReadCallback = unsafe extern "C" fn(*mut c_void, *mut u8, usize) -> i32;
pub type WriteCallback = unsafe extern "C" fn(*mut c_void, *const u8, usize) -> i32;

struct Connection {
    context: *mut c_void,
    read: ReadCallback,
    write: WriteCallback,
}
impl Read for Connection {
    fn read(&mut self, buffer: &mut [u8]) -> io::Result<usize> {
        if buffer.is_empty() {
            return Ok(0);
        }
        let n = unsafe { (self.read)(self.context, buffer.as_mut_ptr(), buffer.len()) };
        if n <= 0 || n as usize > buffer.len() {
            return Err(io::Error::new(
                io::ErrorKind::ConnectionAborted,
                "MCP TLS read failed",
            ));
        }
        Ok(n as usize)
    }
}
impl Write for Connection {
    fn write(&mut self, buffer: &[u8]) -> io::Result<usize> {
        if buffer.is_empty() {
            return Ok(0);
        }
        let n = unsafe { (self.write)(self.context, buffer.as_ptr(), buffer.len()) };
        if n <= 0 || n as usize > buffer.len() {
            return Err(io::Error::new(
                io::ErrorKind::ConnectionAborted,
                "MCP TLS write failed",
            ));
        }
        Ok(n as usize)
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

/// Read, authorize and respond to one request. The native listener flushes TLS
/// output and closes the socket when its handler returns. Returns 0 on completed
/// HTTP response, -1 on transport failure, -2 on an unwinding Rust panic.
/// Builds configured with `panic = "abort"` terminate on panic instead; this
/// boundary does not provide crash isolation for those builds.
///
/// # Safety
/// `connection` and callbacks must remain valid until return. Callbacks must
/// expose only decrypted/authenticated TLS data, enforce I/O deadlines, and must
/// never unwind. The caller must not concurrently access this connection.
pub unsafe fn serve_secure_io<S: SecretStore>(
    connection: *mut c_void,
    read: ReadCallback,
    write: WriteCallback,
    store: &S,
    tools: &impl protocol::Tools,
) -> i32 {
    serve_secure_handler_io(connection, read, write, |request| {
        dispatch_mcp_secure(store, &request, tools)
    })
}

/// Serve OAuth discovery, pairing and scoped MCP on an authenticated TLS worker.
/// No legacy credential is accepted. The backend owns application-thread
/// dispatch; this adapter contains no renderer or game references.
///
/// `disconnected` must be nonblocking and reflect cancellation during a backend
/// wait as well as at admission. The router passes it to `Backend::call`.
/// Return codes and panic behavior match [`serve_secure_io`].
///
/// # Safety
/// The connection, callbacks and TLS/deadline guarantees of [`serve_secure_io`]
/// apply. Each connection must have a single owner until this function returns.
pub unsafe fn serve_secure_oauth_io<P: Persistence, B: Backend>(
    connection: *mut c_void,
    read: ReadCallback,
    write: WriteCallback,
    router: &Router<P, B>,
    disconnected: &dyn Fn() -> bool,
) -> i32 {
    serve_secure_handler_io(connection, read, write, |request| {
        if disconnected() {
            return http::Response::empty(503);
        }
        router.handle(request, disconnected)
    })
}

/// OAuth routing with an explicit migration path for the provisioned desktop.
/// Only `/mcp` with a 64-character lowercase hex bearer uses the existing
/// protected legacy gate. Other credentials and OAuth routes use the router.
/// Legacy rejection or storage failure never retries through another gate.
/// Browser Origin requests remain forbidden on the legacy path.
///
/// Use [`serve_secure_oauth_io`] when the legacy credential has been retired.
/// The legacy tool implementation must continue enforcing its host policy.
///
/// # Safety
/// The connection, callbacks and TLS/deadline guarantees of [`serve_secure_io`]
/// apply. Neither this adapter nor the router establishes TLS itself.
pub unsafe fn serve_secure_oauth_with_legacy_io<S: SecretStore, P: Persistence, B: Backend>(
    connection: *mut c_void,
    read: ReadCallback,
    write: WriteCallback,
    store: &S,
    legacy_tools: &impl protocol::Tools,
    router: &Router<P, B>,
    disconnected: &dyn Fn() -> bool,
) -> i32 {
    serve_secure_handler_io(connection, read, write, |request| {
        if disconnected() {
            return http::Response::empty(503);
        }
        // Apply the router's origin/authority rules before considering legacy
        // migration. The legacy gate also retains its stricter no-Origin rule.
        if request.target == "/mcp" && legacy_bearer(&request) {
            let authority = router.issuer().strip_prefix("https://").unwrap_or("");
            if !request
                .header("host")
                .is_some_and(|host| host.eq_ignore_ascii_case(authority))
            {
                return http::Response::empty(400);
            }
            if request
                .header("origin")
                .is_some_and(|origin| origin != router.issuer())
            {
                return http::Response::empty(403);
            }
            let tools = ConnectedTools {
                tools: legacy_tools,
                disconnected,
            };
            return dispatch_mcp_secure(store, &request, &tools);
        }
        router.handle(request, disconnected)
    })
}

fn legacy_bearer(request: &http::Request) -> bool {
    request
        .header("authorization")
        .and_then(|value| value.strip_prefix("Bearer "))
        .is_some_and(|value| {
            value.len() == 64
                && value
                    .bytes()
                    .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
        })
}

struct ConnectedTools<'a, T> {
    tools: &'a T,
    disconnected: &'a dyn Fn() -> bool,
}
impl<T: protocol::Tools> protocol::Tools for ConnectedTools<'_, T> {
    fn list(&self) -> Vec<serde_json::Value> {
        if (self.disconnected)() {
            Vec::new()
        } else {
            self.tools.list()
        }
    }
    fn call(
        &self,
        name: &str,
        args: &serde_json::Value,
    ) -> Result<serde_json::Value, protocol::Fault> {
        if (self.disconnected)() {
            return Err(protocol::Fault::new(503, -32000, "Client disconnected"));
        }
        self.tools.call(name, args)
    }
}

/// Serve one bounded HTTP request through an application authorization middleware.
/// The handler must authenticate protected routes before performing effects.
/// Return values and panic behavior match [`serve_secure_io`].
///
/// # Safety
/// The connection, callbacks and authenticated-TLS/deadline guarantees of
/// [`serve_secure_io`] apply. This function does not establish TLS itself.
pub unsafe fn serve_secure_handler_io(
    connection: *mut c_void,
    read: ReadCallback,
    write: WriteCallback,
    handle: impl FnOnce(http::Request) -> http::Response,
) -> i32 {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let mut io = Connection {
            context: connection,
            read,
            write,
        };
        let response = match http::read(&mut io) {
            Ok(request) => handle(request),
            Err(http::ReadError::Http(status)) => http::Response::empty(status),
            Err(http::ReadError::Io(_)) => return -1,
        };
        if http::write(&mut io, response).is_ok() {
            0
        } else {
            -1
        }
    }))
    .unwrap_or(-2)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::{json, Value};
    use std::io::Cursor;
    struct Store;
    impl SecretStore for Store {
        type Error = ();
        fn get(&self, _: &str) -> Result<Option<String>, ()> {
            Ok(Some("a".repeat(64)))
        }
        fn set(&self, _: &str, _: &str) -> Result<(), ()> {
            Ok(())
        }
        fn remove(&self, _: &str) -> Result<(), ()> {
            Ok(())
        }
    }
    struct Tools;
    impl protocol::Tools for Tools {
        fn list(&self) -> Vec<Value> {
            vec![]
        }
        fn call(&self, _: &str, _: &Value) -> Result<Value, protocol::Fault> {
            unreachable!()
        }
    }
    struct Fixture {
        input: Cursor<Vec<u8>>,
        output: Vec<u8>,
    }
    unsafe extern "C" fn read(ctx: *mut c_void, p: *mut u8, n: usize) -> i32 {
        let fixture = &mut *ctx.cast::<Fixture>();
        fixture
            .input
            .read(std::slice::from_raw_parts_mut(p, n.min(7)))
            .unwrap() as i32
    }
    unsafe extern "C" fn write(ctx: *mut c_void, p: *const u8, n: usize) -> i32 {
        let fixture = &mut *ctx.cast::<Fixture>();
        fixture
            .output
            .extend_from_slice(std::slice::from_raw_parts(p, n.min(5)));
        n.min(5) as i32
    }
    #[test]
    fn callback_transport_handles_partial_io_and_authorizes_before_tools() {
        let body = json!({"jsonrpc":"2.0","id":1,"method":"tools/list"}).to_string();
        for (auth, status) in [
            (format!("Bearer {}", "a".repeat(64)), 200),
            ("Bearer invalid".into(), 401),
        ] {
            let mut fixture = Fixture { input: Cursor::new(format!("POST /mcp HTTP/1.1\r\nHost: device\r\nContent-Type: application/json\r\nAuthorization: {auth}\r\nContent-Length: {}\r\n\r\n{body}", body.len()).into_bytes()), output: vec![] };
            let result = unsafe {
                serve_secure_io(
                    (&mut fixture as *mut Fixture).cast(),
                    read,
                    write,
                    &Store,
                    &Tools,
                )
            };
            assert_eq!(result, 0);
            let response = String::from_utf8(fixture.output).unwrap();
            assert!(response.starts_with(&format!("HTTP/1.1 {status}")));
            if status == 200 {
                assert!(response.contains("\"tools\":[]"));
            }
        }
    }

    use crate::oauth::{AuthorizeRequest, OAuth, Principal, Scopes};
    use std::{
        cell::Cell,
        sync::{
            atomic::{AtomicUsize, Ordering},
            Arc, Mutex,
        },
        time::{SystemTime, UNIX_EPOCH},
    };
    use zeroize::Zeroizing;

    const ISSUER: &str = "https://device:8443";
    const RESOURCE: &str = "https://device:8443/mcp";
    const REDIRECT: &str = "http://127.0.0.1:55171/oauth/callback";
    #[derive(Clone, Default)]
    struct Memory(Arc<Mutex<Option<Zeroizing<Vec<u8>>>>>);
    impl Persistence for Memory {
        fn load(&self) -> io::Result<Option<Zeroizing<Vec<u8>>>> {
            Ok(self.0.lock().unwrap().clone())
        }
        fn save(&mut self, data: &[u8]) -> io::Result<()> {
            *self.0.lock().unwrap() = Some(Zeroizing::new(data.to_vec()));
            Ok(())
        }
    }
    #[derive(Clone, Default)]
    struct ScopedTools(Arc<AtomicUsize>);
    impl Backend for ScopedTools {
        fn list(&self, _: &Principal) -> Vec<Value> {
            vec![json!({"name":"observe","inputSchema":{"type":"object"}})]
        }
        fn required(&self, name: &str) -> Option<Scopes> {
            (name == "observe").then_some(Scopes::GAME_OBSERVE)
        }
        fn call(
            &self,
            _: &Principal,
            _: &str,
            _: &Value,
            _: &dyn Fn() -> bool,
        ) -> Result<Value, protocol::Fault> {
            self.0.fetch_add(1, Ordering::AcqRel);
            Ok(json!({"content":[{"type":"text","text":"scoped execution"}]}))
        }
    }
    fn router() -> (Router<Memory, ScopedTools>, String, String, ScopedTools) {
        let now = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_secs();
        let mut oauth = OAuth::open(Memory::default(), RESOURCE.into()).unwrap();
        oauth.open_pairing(now);
        let id = oauth
            .register(now, "Ben-Desktop", &[REDIRECT.into()], true)
            .unwrap();
        let authorization = oauth
            .authorization(
                now,
                AuthorizeRequest {
                    client_id: &id,
                    redirect_uri: REDIRECT,
                    scope: Some("game.observe"),
                    challenge: "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM",
                    state: "state",
                    resource: Some(RESOURCE),
                },
            )
            .unwrap();
        let pending = oauth.begin_consent(now, authorization).unwrap();
        oauth.decide(now, &pending, true).unwrap();
        let approved = oauth.finish(now, &pending, ISSUER).unwrap().unwrap();
        let code = approved
            .query_pairs()
            .find(|(key, _)| key == "code")
            .unwrap()
            .1
            .into_owned();
        let tokens = oauth
            .exchange(
                now,
                &id,
                REDIRECT,
                &code,
                "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk",
                Some(RESOURCE),
            )
            .unwrap();
        let tools = ScopedTools::default();
        (
            Router::new(ISSUER.into(), oauth, tools.clone()).unwrap(),
            id,
            tokens.access_token,
            tools,
        )
    }
    #[derive(Default)]
    struct LegacyStore {
        reads: Cell<usize>,
        fail: Cell<bool>,
        absent: Cell<bool>,
        cancel_on_read: Cell<bool>,
        cancelled: Cell<bool>,
    }
    impl SecretStore for LegacyStore {
        type Error = ();
        fn get(&self, key: &str) -> Result<Option<String>, ()> {
            assert_eq!(key, "mcp.pc.bearer.v1");
            self.reads.set(self.reads.get() + 1);
            if self.cancel_on_read.get() {
                self.cancelled.set(true);
            }
            if self.fail.get() {
                Err(())
            } else if self.absent.get() {
                Ok(None)
            } else {
                Ok(Some("a".repeat(64)))
            }
        }
        fn set(&self, _: &str, _: &str) -> Result<(), ()> {
            unreachable!()
        }
        fn remove(&self, _: &str) -> Result<(), ()> {
            unreachable!()
        }
    }
    #[derive(Default)]
    struct LegacyTools(Cell<usize>);
    impl protocol::Tools for LegacyTools {
        fn list(&self) -> Vec<Value> {
            vec![json!({"name":"legacy","inputSchema":{"type":"object"}})]
        }
        fn call(&self, _: &str, _: &Value) -> Result<Value, protocol::Fault> {
            self.0.set(self.0.get() + 1);
            Ok(json!({"content":[{"type":"text","text":"legacy execution"}]}))
        }
    }
    fn wire(
        method: &str,
        path: &str,
        host: &str,
        token: Option<&str>,
        origin: Option<&str>,
        body: Value,
    ) -> String {
        let body = if method == "POST" {
            body.to_string()
        } else {
            String::new()
        };
        let auth = token.map_or(String::new(), |token| {
            format!("Authorization: Bearer {token}\r\n")
        });
        let origin = origin.map_or(String::new(), |origin| format!("Origin: {origin}\r\n"));
        format!("{method} {path} HTTP/1.1\r\nHost: {host}\r\n{auth}{origin}Content-Type: application/json\r\nContent-Length: {}\r\n\r\n{body}",body.len())
    }
    fn routed(
        wire: String,
        router: &Router<Memory, ScopedTools>,
        store: &LegacyStore,
        tools: &LegacyTools,
        legacy: bool,
    ) -> (u16, String) {
        let mut fixture = Fixture {
            input: Cursor::new(wire.into_bytes()),
            output: Vec::new(),
        };
        let disconnected = || store.cancelled.get();
        let result = unsafe {
            if legacy {
                serve_secure_oauth_with_legacy_io(
                    (&mut fixture as *mut Fixture).cast(),
                    read,
                    write,
                    store,
                    tools,
                    router,
                    &disconnected,
                )
            } else {
                serve_secure_oauth_io(
                    (&mut fixture as *mut Fixture).cast(),
                    read,
                    write,
                    router,
                    &disconnected,
                )
            }
        };
        assert_eq!(result, 0);
        let response = String::from_utf8(fixture.output).unwrap();
        let status = response.split_whitespace().nth(1).unwrap().parse().unwrap();
        (status, response)
    }
    fn list() -> Value {
        json!({"jsonrpc":"2.0","id":1,"method":"tools/list"})
    }
    fn call(name: &str) -> Value {
        json!({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":name,"arguments":{}}})
    }

    #[test]
    fn routed_tls_selects_credentials_without_an_authentication_fallback() {
        let (router, id, token, backend) = router();
        let store = LegacyStore::default();
        let tools = LegacyTools::default();
        let legacy = "a".repeat(64);
        let (status, response) = routed(
            wire(
                "GET",
                "/.well-known/oauth-authorization-server",
                "device:8443",
                None,
                None,
                json!({}),
            ),
            &router,
            &store,
            &tools,
            true,
        );
        assert_eq!(status, 200);
        assert!(response.contains("authorization_endpoint"));
        assert_eq!(store.reads.get(), 0);
        let (status, response) = routed(
            wire("POST", "/mcp", "device:8443", Some(&token), None, list()),
            &router,
            &store,
            &tools,
            true,
        );
        assert_eq!(status, 200);
        assert!(response.contains("observe"));
        assert_eq!(store.reads.get(), 0);
        let (status, response) = routed(
            wire("POST", "/mcp", "device:8443", Some(&legacy), None, list()),
            &router,
            &store,
            &tools,
            true,
        );
        assert_eq!(status, 200);
        assert!(response.contains("legacy"));
        assert_eq!(store.reads.get(), 1);
        assert_eq!(
            routed(
                wire("POST", "/mcp", "device:8443", Some(&legacy), None, list()),
                &router,
                &store,
                &tools,
                false
            )
            .0,
            401
        );
        assert_eq!(store.reads.get(), 1);
        for invalid in [
            None,
            Some("invalid"),
            Some("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"),
        ] {
            assert_eq!(
                routed(
                    wire("POST", "/mcp", "device:8443", invalid, None, list()),
                    &router,
                    &store,
                    &tools,
                    true
                )
                .0,
                401
            );
            assert_eq!(store.reads.get(), 1);
        }
        assert_eq!(
            routed(
                wire(
                    "POST",
                    "/mcp",
                    "device:8443",
                    Some(&"b".repeat(64)),
                    None,
                    list()
                ),
                &router,
                &store,
                &tools,
                true
            )
            .0,
            401
        );
        assert_eq!(store.reads.get(), 2);
        store.fail.set(true);
        assert_eq!(
            routed(
                wire(
                    "POST",
                    "/mcp",
                    "device:8443",
                    Some(&legacy),
                    None,
                    call("legacy")
                ),
                &router,
                &store,
                &tools,
                true
            )
            .0,
            503
        );
        assert_eq!(tools.0.get(), 0);
        assert_eq!(backend.0.load(Ordering::Acquire), 0);
        // An OAuth token does not depend on the legacy store's availability.
        assert_eq!(
            routed(
                wire(
                    "POST",
                    "/mcp",
                    "device:8443",
                    Some(&token),
                    None,
                    call("observe")
                ),
                &router,
                &store,
                &tools,
                true
            )
            .0,
            200
        );
        assert_eq!(backend.0.load(Ordering::Acquire), 1);
        router.local(|oauth, _| oauth.revoke_client(&id).unwrap());
        let reads = store.reads.get();
        assert_eq!(
            routed(
                wire(
                    "POST",
                    "/mcp",
                    "device:8443",
                    Some(&token),
                    None,
                    call("observe")
                ),
                &router,
                &store,
                &tools,
                true
            )
            .0,
            401
        );
        assert_eq!(store.reads.get(), reads);
        assert_eq!(backend.0.load(Ordering::Acquire), 1);
    }

    #[test]
    fn routed_tls_enforces_authority_origin_and_exact_legacy_endpoint() {
        let (router, _, token, _) = router();
        let store = LegacyStore::default();
        let tools = LegacyTools::default();
        let legacy = "a".repeat(64);
        for credential in [&token, &legacy] {
            assert_eq!(
                routed(
                    wire("POST", "/mcp", "other:8443", Some(credential), None, list()),
                    &router,
                    &store,
                    &tools,
                    true
                )
                .0,
                400
            );
            assert_eq!(
                routed(
                    wire(
                        "POST",
                        "/mcp",
                        "device:8443",
                        Some(credential),
                        Some("https://evil.example"),
                        list()
                    ),
                    &router,
                    &store,
                    &tools,
                    true
                )
                .0,
                403
            );
        }
        assert_eq!(store.reads.get(), 0);
        assert_eq!(
            routed(
                wire(
                    "POST",
                    "/mcp",
                    "device:8443",
                    Some(&token),
                    Some(ISSUER),
                    list()
                ),
                &router,
                &store,
                &tools,
                true
            )
            .0,
            200
        );
        assert_eq!(
            routed(
                wire(
                    "POST",
                    "/mcp",
                    "device:8443",
                    Some(&legacy),
                    Some(ISSUER),
                    list()
                ),
                &router,
                &store,
                &tools,
                true
            )
            .0,
            403
        );
        assert_eq!(store.reads.get(), 0);
        for path in ["/mcp?x=1", "/mcp/", "/other"] {
            assert_eq!(
                routed(
                    wire("POST", path, "device:8443", Some(&legacy), None, list()),
                    &router,
                    &store,
                    &tools,
                    true
                )
                .0,
                404
            );
        }
        assert_eq!(store.reads.get(), 0);
        store.absent.set(true);
        assert_eq!(
            routed(
                wire("POST", "/mcp", "device:8443", Some(&legacy), None, list()),
                &router,
                &store,
                &tools,
                true
            )
            .0,
            401
        );
    }

    #[test]
    fn routed_tls_cancellation_prevents_backend_effects_even_after_legacy_auth() {
        let (router, _, token, backend) = router();
        let store = LegacyStore::default();
        let tools = LegacyTools::default();
        let legacy = "a".repeat(64);
        store.cancelled.set(true);
        for credential in [&token, &legacy] {
            assert_eq!(
                routed(
                    wire(
                        "POST",
                        "/mcp",
                        "device:8443",
                        Some(credential),
                        None,
                        call("observe")
                    ),
                    &router,
                    &store,
                    &tools,
                    true
                )
                .0,
                503
            );
        }
        assert_eq!(store.reads.get(), 0);
        assert_eq!(backend.0.load(Ordering::Acquire), 0);
        assert_eq!(tools.0.get(), 0);
        store.cancelled.set(false);
        store.cancel_on_read.set(true);
        assert_eq!(
            routed(
                wire(
                    "POST",
                    "/mcp",
                    "device:8443",
                    Some(&legacy),
                    None,
                    call("legacy")
                ),
                &router,
                &store,
                &tools,
                true
            )
            .0,
            503
        );
        assert_eq!(store.reads.get(), 1);
        assert_eq!(tools.0.get(), 0);
    }
}
