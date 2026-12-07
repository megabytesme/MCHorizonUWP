//! Bounded HTTP and persistent authorization primitives for a future UWP MCP listener.
//! A caller MUST establish and authenticate TLS before invoking `dispatch_secure`.
pub mod auth_store;
pub mod execution_grant;
pub mod oauth;
pub mod router;
pub mod http;
pub mod protocol;
pub mod transport;

const KEY: &str = "mcp.pc.bearer.v1";
const TOKEN_LEN: usize = 64;

/// Secrets are 32 random bytes encoded as 64 lowercase hexadecimal characters.
/// Generation and delivery belong to a trusted out-of-band provisioning channel.
pub struct Token(String);
impl Token {
    pub fn parse(value: &str) -> Option<Self> {
        (value.len() == TOKEN_LEN
            && value
                .bytes()
                .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)))
        .then(|| Self(value.to_owned()))
    }
    pub fn expose(&self) -> &str {
        &self.0
    }
    fn matches(&self, candidate: &str) -> bool {
        let b = candidate.as_bytes();
        if b.len() != TOKEN_LEN {
            return false;
        }
        self.0.bytes().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
    }
}
impl std::fmt::Debug for Token {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("Token(<redacted>)")
    }
}

/// Abstracts protected persistence, allowing failure and missing credentials to remain distinct.
pub trait SecretStore {
    type Error;
    fn get(&self, key: &str) -> Result<Option<String>, Self::Error>;
    fn set(&self, key: &str, value: &str) -> Result<(), Self::Error>;
    fn remove(&self, key: &str) -> Result<(), Self::Error>;
}

pub fn provision<S: SecretStore>(store: &S, token: &Token) -> Result<(), S::Error> {
    store.set(KEY, token.expose())
}
pub fn revoke<S: SecretStore>(store: &S) -> Result<(), S::Error> {
    store.remove(KEY)
}

/// Invoke only after server TLS handshake and server certificate identity are verified by the PC.
/// Storage errors, absent/invalid credentials and missing or malformed bearer values fail closed.
/// The closure is the only path to the MCP protocol implementation.
pub fn dispatch_secure<S: SecretStore>(
    store: &S,
    request: &http::Request,
    dispatch: impl FnOnce(&http::Request) -> http::Response,
) -> http::Response {
    if request.header("origin").is_some() {
        return http::Response::empty(403);
    }
    let token = match store.get(KEY) {
        Ok(Some(value)) => match Token::parse(&value) {
            Some(token) => token,
            None => return http::Response::empty(503),
        },
        Ok(None) => return http::Response::empty(401),
        Err(_) => return http::Response::empty(503),
    };
    let supplied = request
        .header("authorization")
        .and_then(|h| h.strip_prefix("Bearer "));
    if !supplied.map_or(false, |candidate| token.matches(candidate)) {
        return http::Response::empty(401);
    }
    dispatch(request)
}

/// Authenticated adapter for the portable Wii U-compatible protocol dispatcher.
/// The caller MUST establish server-authenticated TLS first, as for `dispatch_secure`.
/// This function opens no socket and supplies no gameplay tools or consent policy.
pub fn dispatch_mcp_secure<S: SecretStore>(
    store: &S,
    request: &http::Request,
    tools: &impl protocol::Tools,
) -> http::Response {
    dispatch_secure(store, request, |request| {
        if request.target != "/mcp" {
            return http::Response::empty(404);
        }
        protocol::dispatch(request, tools)
    })
}

#[cfg(target_vendor = "uwp")]
pub struct CredentialLocker;
#[cfg(target_vendor = "uwp")]
impl SecretStore for CredentialLocker {
    type Error = horizon_uwp_credential_store::VaultError;
    fn get(&self, key: &str) -> Result<Option<String>, Self::Error> {
        horizon_uwp_credential_store::get(key)
            .map(|value| value.map(|secret| secret.expose().to_owned()))
    }
    fn set(&self, key: &str, value: &str) -> Result<(), Self::Error> {
        horizon_uwp_credential_store::set(key, value)
    }
    fn remove(&self, key: &str) -> Result<(), Self::Error> {
        horizon_uwp_credential_store::remove(key).map(|_| ())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::{Cell, RefCell};
    #[derive(Default)]
    struct Store {
        value: RefCell<Option<String>>,
        fail: Cell<bool>,
    }
    impl SecretStore for Store {
        type Error = ();
        fn get(&self, _: &str) -> Result<Option<String>, ()> {
            if self.fail.get() {
                Err(())
            } else {
                Ok(self.value.borrow().clone())
            }
        }
        fn set(&self, _: &str, value: &str) -> Result<(), ()> {
            *self.value.borrow_mut() = Some(value.into());
            Ok(())
        }
        fn remove(&self, _: &str) -> Result<(), ()> {
            *self.value.borrow_mut() = None;
            Ok(())
        }
    }
    fn request(auth: &str, extra: &str) -> http::Request {
        http::read(format!("POST /mcp HTTP/1.1\r\nHost: device\r\nAuthorization: {auth}\r\n{extra}Content-Length: 2\r\n\r\n{{}}").as_bytes()).unwrap()
    }
    #[test]
    fn authorization_is_persistent_revocable_and_fail_closed() {
        let store = Store::default();
        let value = "a".repeat(64);
        let token = Token::parse(&value).unwrap();
        let good = request(&format!("Bearer {value}"), "");
        let called = Cell::new(0);
        let run = |req: &http::Request| {
            dispatch_secure(&store, req, |_| {
                called.set(called.get() + 1);
                http::Response::empty(200)
            })
            .status
        };
        assert_eq!(run(&good), 401);
        provision(&store, &token).unwrap();
        assert_eq!(run(&request("Bearer wrong", "")), 401);
        assert_eq!(
            run(&request(
                &format!("Bearer {value}"),
                "Origin: https://evil.example\r\n"
            )),
            403
        );
        store.fail.set(true);
        assert_eq!(run(&good), 503);
        store.fail.set(false);
        assert_eq!(run(&good), 200);
        assert_eq!(called.get(), 1);
        revoke(&store).unwrap();
        assert_eq!(run(&good), 401);
        assert_eq!(format!("{token:?}"), "Token(<redacted>)");
        assert_eq!(format!("{good:?}"), "Request(<redacted>)");
        assert!(Token::parse(&"A".repeat(64)).is_none());
    }

    #[test]
    fn protocol_adapter_authorizes_before_routing_or_tool_dispatch() {
        use serde_json::{json, Value};
        struct Tools(Cell<usize>);
        impl protocol::Tools for Tools {
            fn list(&self) -> Vec<Value> {
                self.0.set(self.0.get() + 1);
                Vec::new()
            }
            fn call(&self, _: &str, _: &Value) -> Result<Value, protocol::Fault> {
                panic!("list request must not call tools")
            }
        }
        let store = Store::default();
        let tools = Tools(Cell::new(0));
        let token = Token::parse(&"b".repeat(64)).unwrap();
        let mut req = request(&format!("Bearer {}", token.expose()), "");
        req.headers
            .insert("content-type".into(), "application/json".into());
        req.body = json!({"jsonrpc":"2.0", "id":"list", "method":"tools/list"})
            .to_string()
            .into_bytes();
        assert_eq!(dispatch_mcp_secure(&store, &req, &tools).status, 401);
        provision(&store, &token).unwrap();
        req.target = "/other".into();
        assert_eq!(dispatch_mcp_secure(&store, &req, &tools).status, 404);
        req.target = "/mcp".into();
        req.headers
            .insert("origin".into(), "https://example.com".into());
        assert_eq!(dispatch_mcp_secure(&store, &req, &tools).status, 403);
        req.headers.remove("origin");
        store.fail.set(true);
        assert_eq!(dispatch_mcp_secure(&store, &req, &tools).status, 503);
        assert_eq!(tools.0.get(), 0);
        store.fail.set(false);
        let response = dispatch_mcp_secure(&store, &req, &tools);
        assert_eq!(response.status, 200);
        let body: Value = serde_json::from_slice(&response.body).unwrap();
        assert_eq!(body["id"], "list");
        assert_eq!(body["result"]["tools"], json!([]));
        assert_eq!(tools.0.get(), 1);
        revoke(&store).unwrap();
        assert_eq!(dispatch_mcp_secure(&store, &req, &tools).status, 401);
        assert_eq!(tools.0.get(), 1);
    }
}
