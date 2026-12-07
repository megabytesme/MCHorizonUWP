//! Dormant worker-to-UI Play admission adapter. No production NativeQueue or
//! route is installed: the bounded native submit/visit boundary still requires
//! implementation and review. A successful result confirms choice publication
//! only; engine startup and actual terminal ownership belong to the handoff.
use super::{
    launcher::ParsedAction,
    preparation::{Continuation, NativeRetirementSafe},
    preparation_gate::ReadLease,
};
use horizon_uwp_mcp::{
    execution_grant::{
        Admission,
        session_fence::{Fence, Ticket},
    },
    protocol::{Fault, text_result},
    transport::response_lifetime::ResponseLifetime,
};
use serde_json::{Value, json};
use std::{
    ffi::c_void,
    sync::{
        Arc, OnceLock,
        atomic::{AtomicBool, Ordering},
    },
    time::{Duration, Instant},
};

pub type Visit = unsafe extern "C" fn(*mut c_void, *const c_void, u64) -> i32;
pub type Release = unsafe extern "C" fn(*mut c_void);
pub type Publish = unsafe extern "C" fn(u64, *const c_void, *const c_void) -> i32;

/// # Safety
/// submit consumes context on EVERY outcome. A bounded native job retains it
/// through every queued/running callback copy, releases once after the last
/// copy dies, and never invokes a callback after release. At most one exclusive
/// visit runs on the registered UI thread. It receives the active MENU's exact
/// preparation Arc and nonzero generation, both pinned through that call.
///
/// publisher is a process-lifetime function which consumes the opaque owner on
/// EVERY result; 1 means generation/preparation-bound one-shot publication
/// succeeded, all other results deny. poll=1 is published success AFTER visit
/// returned 1; 0/2 mean pending/running, negative means denied. Queues cap and
/// reclaim retained jobs independently. cancel prevents pending visits only;
/// running/published work remains owned until its actual terminal retirement.
pub unsafe trait NativeQueue {
    fn publisher(&self) -> Publish;
    fn submit(&self, context: *mut c_void, visit: Visit, release: Release, timeout_ms: u32) -> u64;
    fn poll(&self, id: u64) -> i32;
    fn cancel(&self, id: u64);
}
struct Shared<T> {
    // Exactly one UI producer. The worker only borrows after poll publication;
    // shared safe ownership avoids raw cross-thread value extraction.
    response_owner: OnceLock<Continuation<T>>,
    abandoned: AtomicBool,
    published: AtomicBool,
}
struct Context<T> {
    admission: Option<Admission<T>>,
    ticket: Option<Ticket>,
    shared: Arc<Shared<T>>,
    allowed: fn() -> bool,
    publish: Publish,
}
unsafe extern "C" fn visit<T: NativeRetirementSafe + 'static>(
    raw: *mut c_void,
    preparation: *const c_void,
    generation: u64,
) -> i32 {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let context = unsafe { &mut *raw.cast::<Context<T>>() };
        if preparation.is_null()
            || generation == 0
            || !(context.allowed)()
            || context.shared.abandoned.load(Ordering::Acquire)
        {
            return 0;
        }
        let Some(admission) = context.admission.take() else {
            return 0;
        };
        let Some(ticket) = context.ticket.take() else {
            return 0;
        };
        // The unsafe queue contract pins THIS exact native prompt Arc while
        // the callback retains it. Never acquire a different read group.
        unsafe {
            Arc::increment_strong_count(preparation.cast::<ReadLease>());
        }
        let preparation_owner = unsafe { Arc::from_raw(preparation.cast::<ReadLease>()) };
        let Ok(root) = Continuation::start_on_ui(admission, ticket, preparation_owner) else {
            return 0;
        };
        let Ok(response_owner) = root.try_retain() else {
            return 0;
        };
        // This exclusive callback is the only setter; no competing initializer
        // can make the UI producer wait. A duplicate callback has no admission.
        if context.shared.response_owner.set(response_owner).is_err() {
            return 0;
        }
        if !(context.allowed)() || context.shared.abandoned.load(Ordering::Acquire) {
            return 0;
        }
        let Ok(owned) = root.into_native_context() else {
            return 0;
        };
        if unsafe { (context.publish)(generation, preparation, owned) } != 1 {
            return 0;
        }
        context.shared.published.store(true, Ordering::Release);
        1
    }))
    .unwrap_or(0)
}
unsafe extern "C" fn release<T>(raw: *mut c_void) {
    let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        drop(unsafe { Box::from_raw(raw.cast::<Context<T>>()) });
    }));
}
struct Pending<'a, Q: NativeQueue, T> {
    queue: &'a Q,
    id: u64,
    shared: Arc<Shared<T>>,
}
impl<Q: NativeQueue, T> Drop for Pending<'_, Q, T> {
    fn drop(&mut self) {
        self.shared.abandoned.store(true, Ordering::Release);
        if self.id != 0 {
            self.queue.cancel(self.id);
        }
    }
}
fn unavailable() -> Fault {
    Fault::new(
        503,
        -32000,
        "Scoped Play publication is unavailable or unconfirmed",
    )
}

/// Worker-only future route consumer. Timeout/disconnect denies its response;
/// an already-published authorized Play may continue under its retained owner.
/// This function never acknowledges that running work has stopped.
pub fn action<T: NativeRetirementSafe + 'static, Q: NativeQueue>(
    queue: &Q,
    action: ParsedAction,
    admission: Admission<T>,
    fence: &Fence,
    response: &ResponseLifetime,
    allowed: fn() -> bool,
    disconnected: &dyn Fn() -> bool,
) -> Result<Value, Fault> {
    if !action.is_scoped_play_candidate()
        || fence.ui_thread() == std::thread::current().id()
        || !allowed()
        || disconnected()
        || response.is_sealed()
    {
        return Err(unavailable());
    }
    let ticket = fence.ticket().map_err(|_| unavailable())?;
    let shared = Arc::new(Shared {
        response_owner: OnceLock::new(),
        abandoned: AtomicBool::new(false),
        published: AtomicBool::new(false),
    });
    let context = Box::into_raw(Box::new(Context {
        admission: Some(admission),
        ticket: Some(ticket),
        shared: shared.clone(),
        allowed,
        publish: queue.publisher(),
    }))
    .cast();
    let id = queue.submit(context, visit::<T>, release::<T>, 8000);
    if id == 0 {
        return Err(unavailable());
    }
    let mut pending = Pending {
        queue,
        id,
        shared: shared.clone(),
    };
    let deadline = Instant::now() + Duration::from_secs(8);
    loop {
        if !allowed() || disconnected() || response.is_sealed() || Instant::now() >= deadline {
            return Err(unavailable());
        }
        match queue.poll(id) {
            1 => {
                pending.id = 0;
                if !shared.published.load(Ordering::Acquire) {
                    return Err(unavailable());
                }
                let owner = shared.response_owner.get().ok_or_else(unavailable)?;
                if !owner.is_current() || !allowed() || disconnected() {
                    return Err(unavailable());
                }
                response.retain(shared.clone()).map_err(|_| unavailable())?;
                return Ok(text_result(&json!({"status":"submitted","detail":"Play choice submitted; engine startup remains unconfirmed."}).to_string(), false));
            }
            0 | 2 => std::thread::sleep(Duration::from_millis(5)),
            _ => return Err(unavailable()),
        }
    }
}

// Source-derived adapter tests live beside this module and are staged with the
// preparation runtime fixture. They require its memory-only native boundary.
