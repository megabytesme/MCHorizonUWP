//! Desktop-only transport fixture; the real protocol and auth implementation
//! runs against an in-memory dummy store and a deliberately trivial test tool.
use horizon_uwp_mcp::{protocol::{Fault, Tools}, transport, SecretStore};
use serde_json::{json, Value};
use std::{ffi::c_void, sync::atomic::{AtomicBool, AtomicUsize, Ordering}};

const DUMMY_TOKEN: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static CALLS: AtomicUsize = AtomicUsize::new(0);
static AUTHORIZED: AtomicBool = AtomicBool::new(true);
struct Store;
impl SecretStore for Store {
    type Error = ();
    fn get(&self, key: &str) -> Result<Option<String>, ()> {
        Ok((key == "mcp.pc.bearer.v1" && AUTHORIZED.load(Ordering::SeqCst)).then(|| DUMMY_TOKEN.to_owned()))
    }
    fn set(&self, _: &str, _: &str) -> Result<(), ()> { Err(()) }
    fn remove(&self, _: &str) -> Result<(), ()> { Err(()) }
}
struct FixtureTools;
impl Tools for FixtureTools {
    fn list(&self) -> Vec<Value> {
        vec![json!({"name":"fixture_count","description":"Count a fixture action","inputSchema":{"type":"object","properties":{},"additionalProperties":false}})]
    }
    fn call(&self, name: &str, args: &Value) -> Result<Value, Fault> {
        if name != "fixture_count" || args.as_object().is_none_or(|a| !a.is_empty()) {
            return Err(Fault::new(400, -32602, "Invalid fixture request"));
        }
        CALLS.fetch_add(1, Ordering::SeqCst);
        Ok(json!({"content":[{"type":"text","text":"fixture action completed"}]}))
    }
}
#[no_mangle]
pub unsafe extern "C" fn fixture_handler(_: *mut c_void, connection: *mut c_void,
    read: transport::ReadCallback, write: transport::WriteCallback) {
    let _ = transport::serve_secure_io(connection, read, write, &Store, &FixtureTools);
}
#[no_mangle]
pub extern "C" fn fixture_calls() -> usize { CALLS.load(Ordering::SeqCst) }
#[no_mangle]
pub extern "C" fn fixture_revoke() { AUTHORIZED.store(false, Ordering::SeqCst); }
