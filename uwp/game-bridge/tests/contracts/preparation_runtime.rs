//! Standalone source-derived runtime contract, staged by the ops test harness.
//! Native storage is memory-only and callback ownership is simulated; this is
//! not a packaged UWP or XAML qualification. No user credential store is used.
#![allow(dead_code, unexpected_cfgs)]
extern crate self as horizon_account_core;
use std::{
    cell::Cell,
    ffi::c_void,
    sync::{
        Arc, Mutex, OnceLock,
        atomic::{AtomicBool, Ordering},
    },
    time::Instant,
};
const SCOPED_LAUNCHER_ENABLED: bool = true;
const SCOPED_LAUNCHER_PLAY_ENABLED: bool = true;
const SCOPED_DESTRUCTIVE_READY: bool = true;
static SCOPED_UI_FENCE: OnceLock<horizon_uwp_mcp::execution_grant::session_fence::Fence> =
    OnceLock::new();
static CLOSED: AtomicBool = AtomicBool::new(false);
fn horizon_uwp_mcp_close_fast() {
    CLOSED.store(true, Ordering::Release);
}
#[path = "mcp_preparation.rs"]
mod preparation;
#[path = "mcp_preparation_gate.rs"]
mod preparation_gate;
static PREPARED: Mutex<Option<Arc<preparation_gate::ReadLease>>> = Mutex::new(None);
fn discard_prepared_for_mcp(_: Instant) -> bool {
    PREPARED.lock().unwrap().take();
    true
}
thread_local! {static NATIVE:Cell<*const c_void>=const {Cell::new(std::ptr::null())};}
#[unsafe(no_mangle)]
extern "C" fn horizon_uwp_preparation_context_borrow() -> *const c_void {
    NATIVE.with(Cell::get)
}
struct FixtureChoice {
    flow: usize,
    generation: u64,
    choice: i32,
    owner: Option<usize>,
    consumed: bool,
}
impl Drop for FixtureChoice {
    fn drop(&mut self) {
        if let Some(owner) = self.owner.take() {
            unsafe {
                preparation::horizon_uwp_mcp_continuation_release(owner as *const c_void);
            }
        }
    }
}
thread_local! { static PLAY_CHOICE:std::cell::RefCell<Option<FixtureChoice>>=const { std::cell::RefCell::new(None) }; }
#[unsafe(no_mangle)]
extern "C" fn horizon_uwp_dialog_choice_generation(preparation: *const c_void) -> u64 {
    PLAY_CHOICE.with(|slot| {
        slot.borrow()
            .as_ref()
            .filter(|choice| choice.flow == preparation as usize && !choice.consumed)
            .map_or(0, |choice| choice.generation)
    })
}
#[unsafe(no_mangle)]
unsafe extern "C" fn horizon_uwp_dialog_choice_take(
    preparation: *const c_void,
    generation: u64,
    selected: *mut i32,
    owned: *mut *const c_void,
) -> i32 {
    unsafe {
        *selected = 0;
        *owned = std::ptr::null();
    }
    PLAY_CHOICE.with(|slot| {
        let mut slot = slot.borrow_mut();
        let Some(choice) = slot.as_mut() else {
            return -1;
        };
        if choice.consumed || choice.generation != generation || choice.flow != preparation as usize
        {
            return -1;
        }
        if choice.choice == 0 {
            return 0;
        }
        choice.consumed = true;
        unsafe {
            *selected = choice.choice;
        }
        if let Some(owner) = choice.owner.take() {
            unsafe {
                *owned = owner as *const c_void;
            }
            2
        } else {
            1
        }
    })
}
thread_local! {
    static COMPOUND:Cell<*const c_void>=const {Cell::new(std::ptr::null())};
    static REJECT_COMPOUND_PUSH:Cell<bool>=const {Cell::new(false)};
}
#[unsafe(no_mangle)]
extern "C" fn horizon_uwp_continuation_context_borrow() -> *const c_void {
    COMPOUND.with(Cell::get)
}
#[unsafe(no_mangle)]
unsafe extern "C" fn horizon_uwp_continuation_context_push(
    owned: *const c_void,
    previous: *mut *mut c_void,
) -> i32 {
    if !previous.is_null() {
        unsafe {
            *previous = std::ptr::null_mut();
        }
    }
    if owned.is_null()
        || previous.is_null()
        || REJECT_COMPOUND_PUSH.with(|reject| reject.replace(false))
    {
        unsafe {
            preparation::horizon_uwp_mcp_continuation_release(owned);
        }
        return -1;
    }
    unsafe {
        *previous = COMPOUND.with(|slot| slot.replace(owned)).cast_mut();
    }
    1
}
#[unsafe(no_mangle)]
unsafe extern "C" fn horizon_uwp_continuation_context_pop(previous: *mut c_void) {
    let owned = COMPOUND.with(|slot| slot.replace(previous.cast_const()));
    unsafe {
        preparation::horizon_uwp_mcp_continuation_release(owned);
    }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn horizon_uwp_preparation_context_push(
    owned: *const c_void,
    previous: *mut *mut c_void,
) -> i32 {
    unsafe {
        *previous = NATIVE.with(|slot| slot.replace(owned)).cast_mut();
    }
    1
}
#[unsafe(no_mangle)]
unsafe extern "C" fn horizon_uwp_preparation_context_pop(previous: *mut c_void) {
    let owned = NATIVE.with(|slot| slot.replace(previous.cast_const()));
    unsafe {
        preparation::horizon_uwp_mcp_preparation_release(owned);
    }
}
pub mod vault {
    use super::*;
    #[derive(Debug)]
    pub struct StoreError;
    pub trait SecretStore: Send + Sync {
        fn get(&self, key: &str) -> Result<Option<String>, StoreError>;
        fn set(&self, key: &str, value: &str) -> Result<(), StoreError>;
        fn remove(&self, key: &str) -> Result<bool, StoreError>;
    }
    pub struct CredentialLocker;
    static VALUE: Mutex<Option<String>> = Mutex::new(None);
    impl SecretStore for CredentialLocker {
        fn get(&self, _: &str) -> Result<Option<String>, StoreError> {
            Ok(VALUE.lock().unwrap().clone())
        }
        fn set(&self, _: &str, value: &str) -> Result<(), StoreError> {
            *VALUE.lock().unwrap() = Some(value.into());
            Ok(())
        }
        fn remove(&self, _: &str) -> Result<bool, StoreError> {
            Ok(VALUE.lock().unwrap().take().is_some())
        }
    }
}
#[test]
fn actual_flow_scope_store_and_writer_abi_retain_owners_and_reject_late_startup() {
    use preparation::*;
    SCOPED_UI_FENCE
        .set(horizon_uwp_mcp::execution_grant::session_fence::Fence::new(
            std::thread::current().id(),
        ))
        .ok()
        .unwrap();
    let scope = Scope::enter().unwrap();
    assert!(scope.is_current());
    assert!(!cancelled());
    *PREPARED.lock().unwrap() = Scope::capture();
    let store = account_store();
    store.set("fixture", "memory-only").unwrap();
    let child_flow = Scope::capture();
    let (begun, started) = std::sync::mpsc::channel();
    let (retire, done) = std::sync::mpsc::channel();
    let account = std::thread::spawn(move || {
        let _scope = Scope::enter_captured(child_flow).unwrap();
        assert!(!cancelled());
        begun.send(()).unwrap();
        done.recv().unwrap();
        assert!(cancelled());
        assert!(store.set("fixture", "must not write").is_err());
    });
    started.recv().unwrap();
    let publisher_flow = Scope::capture();
    let (sampled, publisher_sampled) = std::sync::mpsc::channel();
    let (publish, resume_publish) = std::sync::mpsc::channel();
    let publisher = std::thread::spawn(move || {
        let scope = Scope::enter_captured(publisher_flow).unwrap();
        assert!(scope.is_current());
        sampled.send(()).unwrap();
        resume_publish.recv().unwrap();
        let mut slot = PREPARED.lock().unwrap();
        let value = Scope::capture().unwrap();
        assert!(
            scope.publish(&mut *slot, value).is_err(),
            "publisher must recheck inside the shared slot lock"
        );
    });
    publisher_sampled.recv().unwrap();
    // A native posted closure's owned pointer survives worker cancellation.
    let ui_owner = horizon_uwp_mcp_preparation_acquire() as usize;
    assert_ne!(ui_owner, 0);
    drop(scope);
    let (advance, steps) = std::sync::mpsc::channel();
    let (progress, observed) = std::sync::mpsc::channel();
    let writer = std::thread::spawn(move || {
        let mut intent = std::ptr::null_mut();
        assert_eq!(unsafe { horizon_uwp_mcp_destructive_begin(&mut intent) }, 1);
        assert!(PREPARED.lock().unwrap().is_none());
        assert!(CLOSED.load(Ordering::Acquire));
        assert_eq!(unsafe { horizon_uwp_mcp_destructive_ready(intent) }, 0);
        progress.send(()).unwrap();
        steps.recv().unwrap();
        assert_eq!(
            unsafe { horizon_uwp_mcp_destructive_ready(intent) },
            0,
            "cancelled account worker still owns its actual flow"
        );
        progress.send(()).unwrap();
        steps.recv().unwrap();
        assert_eq!(unsafe { horizon_uwp_mcp_destructive_ready(intent) }, 1);
        assert_eq!(
            vault::CredentialLocker.get("fixture").unwrap().as_deref(),
            Some("memory-only")
        );
        unsafe {
            horizon_uwp_mcp_destructive_end(intent, 1);
        }
        progress.send(()).unwrap();
    });
    observed.recv().unwrap();
    // An earlier sampled-valid preparation resumes only after the writer has
    // closed and discarded the slot. It must not publish a stale retained owner.
    publish.send(()).unwrap();
    publisher.join().unwrap();
    assert!(PREPARED.lock().unwrap().is_none());
    // A second already-open reset confirmation can only request a writer; it
    // cannot perform any side effect before begin+ready succeed.
    std::thread::spawn(|| {
        let mut duplicate = std::ptr::null_mut();
        assert_ne!(
            unsafe { horizon_uwp_mcp_destructive_begin(&mut duplicate) },
            1
        );
        assert!(duplicate.is_null());
        assert_eq!(
            vault::CredentialLocker.get("fixture").unwrap().as_deref(),
            Some("memory-only")
        );
    })
    .join()
    .unwrap();
    assert!(Scope::enter().is_err());
    assert_eq!(
        unsafe { horizon_uwp_mcp_preparation_current(ui_owner as *const c_void) },
        0
    );
    unsafe {
        horizon_uwp_mcp_preparation_release(ui_owner as *const c_void);
    }
    advance.send(()).unwrap();
    observed.recv().unwrap();
    retire.send(()).unwrap();
    account.join().unwrap();
    advance.send(()).unwrap();
    observed.recv().unwrap();
    writer.join().unwrap();
    assert!(
        Scope::enter().is_err(),
        "successful destruction stays closed through restart"
    );
}
use vault::SecretStore;

struct ContinuationAuthorization;
// Empty fixture owner: no destructor or reachable locking/storage state.
unsafe impl preparation::NativeRetirementSafe for ContinuationAuthorization {}
impl horizon_uwp_mcp::execution_grant::Authorization for ContinuationAuthorization {
    fn client_id(&self) -> &str {
        "same-client-distinct-access-instance"
    }
    fn is_authorized(&self) -> bool {
        true
    }
}
fn continuation_fixture() -> (
    horizon_uwp_mcp::execution_grant::Grant<ContinuationAuthorization>,
    horizon_uwp_mcp::execution_grant::session_fence::Fence,
    Arc<preparation_gate::Gate>,
) {
    use horizon_uwp_mcp::execution_grant::{Grant, session_fence::Fence};
    let ui = std::thread::current().id();
    let fence = Fence::new(ui);
    let opening = fence.clone();
    std::thread::spawn(move || {
        opening
            .prepare_reopen_on_worker()
            .unwrap()
            .open_on_worker()
            .unwrap()
    })
    .join()
    .unwrap();
    (
        Grant::new(
            ContinuationAuthorization,
            Instant::now() + std::time::Duration::from_secs(60),
            ui,
            8,
        )
        .unwrap(),
        fence,
        preparation_gate::Gate::new(),
    )
}

#[test]
fn compound_continuation_outlives_response_and_drains_only_after_actual_worker_retirement() {
    use horizon_uwp_mcp::{
        execution_grant::{DrainError, session_fence},
        transport::response_lifetime::ResponseLifetime,
    };
    use preparation::{Continuation, ContinuationError};
    let (grant, session, gate) = continuation_fixture();
    let (other_grant, _, _) = continuation_fixture();
    let root = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap();
    let unrelated = Continuation::start_on_ui(
        other_grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap();
    assert_eq!(root.client_id(), other_grant.client_id());
    let child = root.try_retain().unwrap();
    std::thread::spawn(move || {
        let response = ResponseLifetime::new();
        response.retain(root).unwrap();
        response.seal_and_release();
    })
    .join()
    .unwrap();
    assert_eq!(
        grant.counts().running,
        1,
        "TLS completion is not async completion"
    );
    let revoked = grant.mark_revoked();
    assert_eq!(child.try_retain().err(), Some(ContinuationError::Cancelled));
    assert!(
        unrelated.is_current(),
        "revocation must preserve the other exact access instance"
    );
    drop(unrelated);
    let session_drain = session.close();
    let writer = gate.close_for_write().unwrap();
    let (retire, actual_completion) = std::sync::mpsc::channel();
    let worker = std::thread::spawn(move || {
        actual_completion.recv().unwrap();
        assert!(!child.is_current());
        drop(child);
    });
    let (revoked, session_drain) = std::thread::spawn(move || {
        assert_eq!(
            revoked.wait_drained(Instant::now()),
            Err(DrainError::TimedOut { running: 1 })
        );
        assert_eq!(
            session_drain.wait_on_worker(Instant::now()),
            Err(session_fence::DrainError::TimedOut { running: 1 })
        );
        (revoked, session_drain)
    })
    .join()
    .unwrap();
    assert!(!writer.ready());
    retire.send(()).unwrap();
    worker.join().unwrap();
    std::thread::spawn(move || {
        assert_eq!(revoked.wait_drained(Instant::now()).unwrap().running, 0);
        session_drain.wait_on_worker(Instant::now()).unwrap();
    })
    .join()
    .unwrap();
    assert!(
        writer.ready(),
        "all three owners retire with the final actual continuation"
    );
}

#[test]
fn compound_continuation_has_bounded_fanout_and_reclaims_only_dropped_handles() {
    use preparation::{Continuation, ContinuationError};
    let (grant, session, gate) = continuation_fixture();
    let root = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap();
    let mut children = Vec::new();
    for _ in 1..16 {
        children.push(root.try_retain().unwrap());
    }
    assert_eq!(root.try_retain().err(), Some(ContinuationError::Capacity));
    children.pop();
    children.push(root.try_retain().unwrap());
    assert_eq!(
        grant.counts().running,
        1,
        "fan-out shares one admitted operation"
    );
    drop(root);
    drop(children);
    assert_eq!(grant.counts().running, 0);
    assert!(gate.close_for_write().unwrap().ready());
}

#[test]
fn compound_continuation_rejects_wrong_thread_and_stale_preparation_without_leaking_counts() {
    use preparation::{Continuation, ContinuationError};
    let (grant, session, gate) = continuation_fixture();
    let admission = grant.try_admit().unwrap();
    let ticket = session.ticket().unwrap();
    let preparation = gate.try_read().unwrap();
    assert_eq!(
        std::thread::spawn(move || Continuation::start_on_ui(admission, ticket, preparation).err())
            .join()
            .unwrap(),
        Some(ContinuationError::Admission)
    );
    assert_eq!(grant.counts().running, 0);
    assert_eq!(grant.counts().queued, 0);
    let stale = gate.try_read().unwrap();
    let writer = gate.close_for_write().unwrap();
    assert_eq!(
        Continuation::start_on_ui(grant.try_admit().unwrap(), session.ticket().unwrap(), stale)
            .err(),
        Some(ContinuationError::Cancelled)
    );
    assert_eq!(grant.counts().queued, 0);
    assert!(writer.ready());
    let closed = session.close();
    std::thread::spawn(move || closed.wait_on_worker(Instant::now()).unwrap())
        .join()
        .unwrap();

    let (grant, session, gate) = continuation_fixture();
    let queued = grant.try_admit().unwrap();
    grant.mark_revoked();
    assert_eq!(
        Continuation::start_on_ui(queued, session.ticket().unwrap(), gate.try_read().unwrap())
            .err(),
        Some(ContinuationError::Admission)
    );
    assert_eq!(grant.counts().cancelled_queued, 0);
    assert!(gate.close_for_write().unwrap().ready());
    let closed = session.close();
    std::thread::spawn(move || closed.wait_on_worker(Instant::now()).unwrap())
        .join()
        .unwrap();
}

#[test]
fn compound_continuation_checks_session_and_preparation_independently_of_access() {
    use preparation::{Continuation, ContinuationError};
    let (grant, session, gate) = continuation_fixture();
    let owner = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap();
    let drain = session.close();
    assert!(!grant.is_revoked());
    assert_eq!(owner.try_retain().err(), Some(ContinuationError::Cancelled));
    assert_eq!(grant.counts().running, 1);
    drop(owner);
    std::thread::spawn(move || drain.wait_on_worker(Instant::now()).unwrap())
        .join()
        .unwrap();
    let (grant, session, gate) = continuation_fixture();
    let owner = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap();
    let writer = gate.close_for_write().unwrap();
    assert!(!grant.is_revoked());
    assert!(!session.is_closed());
    assert_eq!(owner.try_retain().err(), Some(ContinuationError::Cancelled));
    assert!(!writer.ready());
    drop(owner);
    assert!(writer.ready());
}

#[test]
fn compound_continuation_concurrent_fanout_and_drop_never_exceed_or_leak_capacity() {
    use preparation::{Continuation, ContinuationError};
    let (grant, session, gate) = continuation_fixture();
    let root = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap();
    for _ in 0..16 {
        let mut held = (1..16)
            .map(|_| root.try_retain().unwrap())
            .collect::<Vec<_>>();
        let retiring = held.pop().unwrap();
        let start = std::sync::Barrier::new(3);
        let finished = std::sync::Barrier::new(3);
        // Begin full. One drop races two retains; each successful child remains
        // alive until BOTH contenders and the dropper have finished. Therefore
        // at most one contender may claim the one retiring slot.
        let results = std::thread::scope(|threads| {
            let first = threads.spawn(|| {
                start.wait();
                let result = root.try_retain();
                finished.wait();
                result
            });
            let second = threads.spawn(|| {
                start.wait();
                let result = root.try_retain();
                finished.wait();
                result
            });
            let dropper = threads.spawn(|| {
                start.wait();
                drop(retiring);
                finished.wait();
            });
            dropper.join().unwrap();
            [first.join().unwrap(), second.join().unwrap()]
        });
        let mut successful = 0;
        for result in results {
            match result {
                Ok(child) => {
                    successful += 1;
                    held.push(child);
                }
                Err(ContinuationError::Capacity | ContinuationError::Contended) => {}
                Err(error) => panic!("unexpected retain failure: {error:?}"),
            }
        }
        assert!(
            successful <= 1,
            "two retains cannot claim one retiring slot"
        );
        if successful == 0 {
            held.push(root.try_retain().unwrap());
        }
        assert_eq!(root.try_retain().err(), Some(ContinuationError::Capacity));
        assert_eq!(grant.counts().running, 1);
        drop(held);
        // The next iteration fills all 15 available slots again. Any lost
        // increment/decrement fails that exact count without timing assertions.
    }
    drop(root);
    assert_eq!(grant.counts().running, 0);
    assert!(gate.close_for_write().unwrap().ready());
    let drain = session.close();
    std::thread::spawn(move || drain.wait_on_worker(Instant::now()).unwrap())
        .join()
        .unwrap();
}

#[test]
fn compound_continuation_rechecks_revocation_marked_during_retain_validation() {
    use horizon_uwp_mcp::execution_grant::{Authorization, Grant};
    use preparation::{Continuation, ContinuationError};
    struct RevokeDuringSample {
        grant: Arc<OnceLock<std::sync::Weak<Grant<RevokeDuringSample>>>>,
        armed: Arc<AtomicBool>,
        marked: Arc<AtomicBool>,
    }
    // Fixture destruction is Arc/Weak/atomic deallocation only; its bounded
    // validation callback marks one exact grant using atomic operations.
    unsafe impl preparation::NativeRetirementSafe for RevokeDuringSample {}
    impl Authorization for RevokeDuringSample {
        fn client_id(&self) -> &str {
            "revoked-during-retain"
        }
        fn is_authorized(&self) -> bool {
            // A bounded nonblocking mark deliberately occupies the sampled
            // validation/CAS interval. No sleeps, scheduler luck, test hook in
            // production code, or cyclic strong ownership are involved.
            if self.armed.swap(false, Ordering::AcqRel) {
                self.grant.get().unwrap().upgrade().unwrap().mark_revoked();
                self.marked.store(true, Ordering::Release);
            }
            true
        }
    }
    let (_, session, gate) = continuation_fixture();
    let weak = Arc::new(OnceLock::new());
    let armed = Arc::new(AtomicBool::new(false));
    let marked = Arc::new(AtomicBool::new(false));
    let grant = Arc::new(
        Grant::new(
            RevokeDuringSample {
                grant: weak.clone(),
                armed: armed.clone(),
                marked: marked.clone(),
            },
            Instant::now() + std::time::Duration::from_secs(60),
            std::thread::current().id(),
            8,
        )
        .unwrap(),
    );
    assert!(weak.set(Arc::downgrade(&grant)).is_ok());
    let root = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap();
    armed.store(true, Ordering::Release);
    assert_eq!(root.try_retain().err(), Some(ContinuationError::Cancelled));
    assert!(marked.load(Ordering::Acquire));
    assert!(grant.is_revoked());
    assert_eq!(
        grant.counts().running,
        1,
        "a cancelled child cannot retire the still-running root"
    );
    let writer = gate.close_for_write().unwrap();
    assert!(!writer.ready());
    drop(root);
    assert_eq!(grant.counts().running, 0);
    assert!(
        writer.ready(),
        "the rejected child's ownership must have been released"
    );
    let drain = session.close();
    std::thread::spawn(move || drain.wait_on_worker(Instant::now()).unwrap())
        .join()
        .unwrap();
    drop(grant);
    assert!(weak.get().unwrap().upgrade().is_none());
}

#[test]
fn native_compound_capture_has_no_preparation_only_fallback_and_checks_ui_thread() {
    use preparation::*;
    let (_, _, gate) = continuation_fixture();
    let preparation_scope = Scope::enter_captured(Some(gate.try_read().unwrap())).unwrap();
    assert!(horizon_uwp_mcp_continuation_capture().is_null());
    assert_eq!(
        unsafe { horizon_uwp_mcp_continuation_current(std::ptr::null()) },
        0
    );
    assert_eq!(
        unsafe { horizon_uwp_mcp_continuation_current_on_ui(std::ptr::null()) },
        0
    );
    assert!(unsafe { horizon_uwp_mcp_continuation_retain(std::ptr::null()) }.is_null());
    unsafe {
        horizon_uwp_mcp_continuation_release(std::ptr::null());
    }
    drop(preparation_scope);

    let (grant, session, gate) = continuation_fixture();
    let root = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap();
    root.with_native_context(|| {
        let captured = horizon_uwp_mcp_continuation_capture();
        assert!(!captured.is_null());
        assert_eq!(
            unsafe { horizon_uwp_mcp_continuation_current_on_ui(captured) },
            1
        );
        let captured = captured as usize;
        std::thread::spawn(move || {
            let owned = captured as *const c_void;
            assert_eq!(unsafe { horizon_uwp_mcp_continuation_current(owned) }, 1);
            assert_eq!(
                unsafe { horizon_uwp_mcp_continuation_current_on_ui(owned) },
                0
            );
            assert!(
                horizon_uwp_mcp_continuation_capture().is_null(),
                "contexts are thread local"
            );
            unsafe {
                horizon_uwp_mcp_continuation_release(owned);
            }
        })
        .join()
        .unwrap();
        assert_eq!(grant.counts().running, 1);
    })
    .unwrap();
    assert_eq!(grant.counts().running, 0);
}

#[test]
fn native_compound_nested_context_restoration_capacity_and_rejected_push_release_exact_owners() {
    use preparation::*;
    let (grant, session, gate) = continuation_fixture();
    let root = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap();
    root.with_native_context(|| {
        let captured = (1..16)
            .map(|_| {
                let child = horizon_uwp_mcp_continuation_capture();
                assert!(!child.is_null());
                child
            })
            .collect::<Vec<_>>();
        assert!(horizon_uwp_mcp_continuation_capture().is_null());
        for child in captured {
            unsafe {
                horizon_uwp_mcp_continuation_release(child);
            }
        }
        let (other, _, _) = continuation_fixture();
        let rejected = Continuation::start_on_ui(
            other.try_admit().unwrap(),
            session.ticket().unwrap(),
            gate.try_read().unwrap(),
        )
        .unwrap();
        REJECT_COMPOUND_PUSH.with(|reject| reject.set(true));
        assert_eq!(
            rejected
                .with_native_context(|| panic!("rejected entry must not invoke its closure"))
                .err(),
            Some(ContinuationError::Admission)
        );
        assert_eq!(other.counts().running, 0);
        assert_eq!(grant.counts().running, 1);
        Continuation::start_on_ui(
            other.try_admit().unwrap(),
            session.ticket().unwrap(),
            gate.try_read().unwrap(),
        )
        .unwrap()
        .with_native_context(|| {
            grant.mark_revoked();
            let inner = horizon_uwp_mcp_continuation_capture();
            assert!(
                !inner.is_null(),
                "the exact inner access remains authorized"
            );
            unsafe {
                horizon_uwp_mcp_continuation_release(inner);
            }
        })
        .unwrap();
        assert_eq!(other.counts().running, 0);
        assert!(
            horizon_uwp_mcp_continuation_capture().is_null(),
            "pop restores the revoked outer context"
        );
    })
    .unwrap();
    assert!(horizon_uwp_mcp_continuation_capture().is_null());
    assert_eq!(grant.counts().running, 0);
    assert!(gate.close_for_write().unwrap().ready());
}

#[test]
fn native_compound_uncertain_registration_retains_until_actual_terminal_callback() {
    use horizon_uwp_mcp::execution_grant::DrainError;
    use preparation::*;
    let (grant, session, gate) = continuation_fixture();
    let registration = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap()
    .with_native_context(|| horizon_uwp_mcp_continuation_capture() as usize)
    .unwrap();
    assert_ne!(registration, 0);
    let (started, ready) = std::sync::mpsc::channel();
    let (cancel, cancellation) = std::sync::mpsc::channel();
    let (observed_cancel, cancelled) = std::sync::mpsc::channel();
    let (complete, terminal) = std::sync::mpsc::channel();
    let worker = std::thread::spawn(move || {
        let mut previous = std::ptr::null_mut();
        assert_eq!(
            unsafe {
                horizon_uwp_continuation_context_push(registration as *const c_void, &mut previous)
            },
            1
        );
        let terminal_owner = horizon_uwp_mcp_continuation_capture();
        assert!(!terminal_owner.is_null());
        unsafe {
            horizon_uwp_continuation_context_pop(previous);
        }
        started.send(()).unwrap();
        cancellation.recv().unwrap();
        assert_eq!(
            unsafe { horizon_uwp_mcp_continuation_current(terminal_owner) },
            0
        );
        assert!(unsafe { horizon_uwp_mcp_continuation_retain(terminal_owner) }.is_null());
        observed_cancel.send(()).unwrap();
        terminal.recv().unwrap();
        unsafe {
            horizon_uwp_mcp_continuation_release(terminal_owner);
        }
    });
    ready.recv().unwrap();
    // Simulate the native setup-failure response: admission is closed but an
    // issued operation's existing registration still owns its real lifetime.
    gate.fail_closed();
    let access_drain = grant.mark_revoked();
    let session_drain = session.close();
    cancel.send(()).unwrap();
    cancelled.recv().unwrap();
    let (access_drain, session_drain) = std::thread::spawn(move || {
        assert_eq!(
            access_drain.wait_drained(Instant::now()),
            Err(DrainError::TimedOut { running: 1 })
        );
        assert!(session_drain.wait_on_worker(Instant::now()).is_err());
        (access_drain, session_drain)
    })
    .join()
    .unwrap();
    assert!(
        gate.close_for_write().is_err(),
        "uncertain setup is permanently fail closed"
    );
    complete.send(()).unwrap();
    worker.join().unwrap();
    std::thread::spawn(move || {
        assert_eq!(
            access_drain.wait_drained(Instant::now()).unwrap().running,
            0
        );
        session_drain.wait_on_worker(Instant::now()).unwrap();
    })
    .join()
    .unwrap();
    assert!(gate.try_read().is_err());
}

#[test]
fn native_compound_closure_contexts_restore_exact_owners_during_nested_and_outer_unwind() {
    use preparation::*;
    use std::panic::{AssertUnwindSafe, catch_unwind};
    let (outer, session, gate) = continuation_fixture();
    let (inner, _, _) = continuation_fixture();
    let root = Continuation::start_on_ui(
        outer.try_admit().unwrap(),
        session.ticket().unwrap(),
        gate.try_read().unwrap(),
    )
    .unwrap();
    let result = catch_unwind(AssertUnwindSafe(|| {
        root.with_native_context(|| {
            let before = horizon_uwp_continuation_context_borrow();
            assert!(!before.is_null());
            let nested = Continuation::start_on_ui(
                inner.try_admit().unwrap(),
                session.ticket().unwrap(),
                gate.try_read().unwrap(),
            )
            .unwrap();
            let panic = catch_unwind(AssertUnwindSafe(|| {
                nested.with_native_context(|| {
                    assert_ne!(horizon_uwp_continuation_context_borrow(), before);
                    panic!("deterministic inner unwind");
                })
            }));
            assert!(panic.is_err());
            assert_eq!(horizon_uwp_continuation_context_borrow(), before);
            assert_eq!(inner.counts().running, 0);
            assert_eq!(outer.counts().running, 1);
            let retained = horizon_uwp_mcp_continuation_capture();
            assert!(!retained.is_null());
            unsafe {
                horizon_uwp_mcp_continuation_release(retained);
            }
            panic!("deterministic outer unwind");
        })
    }));
    assert!(result.is_err());
    assert!(horizon_uwp_continuation_context_borrow().is_null());
    assert!(horizon_uwp_mcp_continuation_capture().is_null());
    assert_eq!(outer.counts().running, 0);
    assert_eq!(inner.counts().running, 0);
    assert!(gate.close_for_write().unwrap().ready());
    let drain = session.close();
    std::thread::spawn(move || drain.wait_on_worker(Instant::now()).unwrap())
        .join()
        .unwrap();
}

// Negative compilation contract. Run the staged exact-source fixture with:
// cargo rustc --lib --features uwp-account --offline --locked --jobs 1 --
//     --cfg continuation_scope_compile_fail
// Expected: E0599 for BOTH enter_native calls. The old entirely safe exploit
// cannot obtain independently owned scope guards to drop out of order.
#[cfg(continuation_scope_compile_fail)]
fn rejected_safe_non_lifo_scopes(
    outer: preparation::Continuation<ContinuationAuthorization>,
    inner: preparation::Continuation<ContinuationAuthorization>,
) {
    let outer_scope = outer.enter_native().unwrap();
    let inner_scope = inner.enter_native().unwrap();
    drop(outer_scope);
    drop(inner_scope);
}

// Expected: E0593. The replacement closure receives no guard to return, forget
// or drop while a nested context remains installed.
#[cfg(continuation_scope_compile_fail)]
fn rejected_scope_guard_escape(owner: preparation::Continuation<ContinuationAuthorization>) {
    let _guard = owner.with_native_context(|guard| guard);
}

// This body is typechecked without constructing credentials. It prevents the
// real OAuth admission alias from silently changing to an unqualified owner.
fn production_admission_has_qualified_native_retirement(
    admission: horizon_uwp_mcp::oauth::ExecutionAdmission,
    ticket: horizon_uwp_mcp::execution_grant::session_fence::Ticket,
    flow: Arc<preparation_gate::ReadLease>,
) {
    let _ = preparation::Continuation::start_on_ui(admission, ticket, flow)
        .unwrap()
        .into_native_context();
}

#[cfg(native_retirement_compile_fail)]
struct UnqualifiedRetirementOwner(Arc<Mutex<()>>);
#[cfg(native_retirement_compile_fail)]
impl horizon_uwp_mcp::execution_grant::Authorization for UnqualifiedRetirementOwner {
    fn client_id(&self) -> &str {
        "unqualified-blocking-drop"
    }
    fn is_authorized(&self) -> bool {
        true
    }
}
#[cfg(native_retirement_compile_fail)]
impl Drop for UnqualifiedRetirementOwner {
    fn drop(&mut self) {
        drop(self.0.lock().unwrap());
    }
}
// Negative compilation must reject both native conversion surfaces, while
// ordinary Rust-only Continuation<Authorization> remains available.
#[cfg(native_retirement_compile_fail)]
fn unqualified_owner_cannot_cross_native(
    first: preparation::Continuation<UnqualifiedRetirementOwner>,
    second: preparation::Continuation<UnqualifiedRetirementOwner>,
) {
    let _ = first.into_native_context();
    let _ = second.with_native_context(|| ());
}

#[test]
fn scoped_play_choice_and_prepared_transfer_are_one_shot_exact_and_revocable() {
    use preparation::*;
    let (grant, session, gate) = continuation_fixture();
    let flow = gate.try_read().unwrap();
    let scope = Scope::enter_captured(Some(flow.clone())).unwrap();
    let native = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        flow.clone(),
    )
    .unwrap()
    .into_native_context()
    .unwrap();
    assert_eq!(
        unsafe {
            horizon_uwp_mcp_continuation_preparation_matches(native, Arc::as_ptr(&flow).cast())
        },
        1
    );
    PLAY_CHOICE.with(|slot| {
        slot.replace(Some(FixtureChoice {
            flow: Arc::as_ptr(&flow) as usize,
            generation: 17,
            choice: 1,
            owner: Some(native as usize),
            consumed: false,
        }))
    });
    assert_eq!(menu_generation(), Ok(17));
    assert!(take_menu_choice(16).is_err());
    let (choice, owner) = take_menu_choice(17).unwrap().unwrap();
    assert_eq!(choice, 1);
    assert!(
        take_menu_choice(17).is_err(),
        "consumed choices cannot downgrade to local Play"
    );
    let owner = owner.unwrap();
    let store = owner.with_native_context(account_store).unwrap();
    let mut prepared = PreparedPlay::new(owner);
    assert!(!unsafe { prepared.can_discard(Arc::as_ptr(&flow).cast(), native) });
    assert!(
        !unsafe {
            prepared_context_current(
                &Some(flow.clone()),
                Some(&prepared),
                Arc::as_ptr(&flow).cast(),
                native,
            )
        },
        "native transfer is required before launch"
    );
    assert!(
        !prepared.authorize_run(),
        "a prepared owner alone does not authorize native startup"
    );
    let different = gate.try_read().unwrap();
    assert!(
        prepared
            .retain_once(Arc::as_ptr(&different).cast())
            .is_err()
    );
    let native = prepared.retain_once(Arc::as_ptr(&flow).cast()).unwrap();
    assert!(
        !unsafe {
            prepared_context_current(
                &Some(flow.clone()),
                Some(&prepared),
                Arc::as_ptr(&flow).cast(),
                native,
            )
        },
        "a captured handle without its installed native context cannot launch"
    );
    assert!(prepared.retain_once(Arc::as_ptr(&flow).cast()).is_err());
    let mut previous = std::ptr::null_mut();
    assert_eq!(
        unsafe { horizon_uwp_continuation_context_push(native, &mut previous) },
        1
    );
    assert!(prepared.authorize_run());
    assert!(unsafe { prepared.can_discard(Arc::as_ptr(&flow).cast(), native) });
    assert!(unsafe {
        prepared_context_current(
            &Some(flow.clone()),
            Some(&prepared),
            Arc::as_ptr(&flow).cast(),
            native,
        )
    });
    assert!(!unsafe {
        prepared_context_current(
            &Some(flow.clone()),
            Some(&prepared),
            Arc::as_ptr(&different).cast(),
            native,
        )
    });
    assert!(!unsafe {
        prepared_context_current(
            &Some(flow.clone()),
            Some(&prepared),
            Arc::as_ptr(&flow).cast(),
            std::ptr::null(),
        )
    });
    assert!(
        !unsafe {
            prepared_context_current(&Some(flow.clone()), None, Arc::as_ptr(&flow).cast(), native)
        },
        "foreign compound authority cannot turn a local selection into scoped Play"
    );
    assert!(
        !unsafe {
            prepared_context_current(
                &Some(flow.clone()),
                None,
                Arc::as_ptr(&flow).cast(),
                std::ptr::null(),
            )
        },
        "a local downgrade cannot conceal an installed compound context"
    );
    let (other, _, _) = continuation_fixture();
    Continuation::start_on_ui(
        other.try_admit().unwrap(),
        session.ticket().unwrap(),
        flow.clone(),
    )
    .unwrap()
    .with_native_context(|| {
        assert!(
            !prepared.authorize_run(),
            "another exact grant instance cannot consume this prepared owner"
        );
        assert!(
            !unsafe {
                prepared_context_current(
                    &Some(flow.clone()),
                    Some(&prepared),
                    Arc::as_ptr(&flow).cast(),
                    native,
                )
            },
            "foreign installed context denies even when passed the original handle"
        );
    })
    .unwrap();
    assert!(prepared.authorize_run());
    store.set("play-fixture", "before-revoke").unwrap();
    grant.mark_revoked();
    assert!(cancelled());
    assert!(!prepared.authorize_run());
    assert!(
        unsafe { prepared.can_discard(Arc::as_ptr(&flow).cast(), native) },
        "revocation permits only exact already-owned cleanup"
    );
    assert!(!unsafe {
        prepared_context_current(
            &Some(flow.clone()),
            Some(&prepared),
            Arc::as_ptr(&flow).cast(),
            native,
        )
    });
    assert!(store.set("play-fixture", "must-not-write").is_err());
    unsafe {
        horizon_uwp_continuation_context_pop(previous);
    }
    assert!(
        unsafe {
            prepared_context_current(
                &Some(flow.clone()),
                None,
                Arc::as_ptr(&flow).cast(),
                std::ptr::null(),
            )
        },
        "confirmed local Play remains available with no compound context"
    );
    assert_eq!(grant.counts().running, 1);
    drop(prepared);
    assert_eq!(
        grant.counts().running,
        1,
        "detached store owns its actual account lifetime"
    );
    drop(store);
    assert_eq!(grant.counts().running, 0);
    PLAY_CHOICE.with(|slot| slot.take());
    drop(different);
    drop(scope);
    drop(flow);
    assert!(gate.close_for_write().unwrap().ready());
}

#[test]
fn scoped_play_mismatched_preparation_is_consumed_and_never_falls_back_to_local() {
    use preparation::*;
    let (grant, session, gate) = continuation_fixture();
    let flow = gate.try_read().unwrap();
    let other = gate.try_read().unwrap();
    let scope = Scope::enter_captured(Some(flow.clone())).unwrap();
    let native = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        other.clone(),
    )
    .unwrap()
    .into_native_context()
    .unwrap();
    assert_eq!(
        unsafe {
            horizon_uwp_mcp_continuation_preparation_matches(native, Arc::as_ptr(&flow).cast())
        },
        0
    );
    PLAY_CHOICE.with(|slot| {
        slot.replace(Some(FixtureChoice {
            flow: Arc::as_ptr(&flow) as usize,
            generation: 19,
            choice: 1,
            owner: Some(native as usize),
            consumed: false,
        }))
    });
    assert!(take_menu_choice(19).is_err());
    assert_eq!(
        grant.counts().running,
        0,
        "rejected transferred allocation is consumed once"
    );
    assert!(take_menu_choice(19).is_err());
    PLAY_CHOICE.with(|slot| {
        slot.replace(Some(FixtureChoice {
            flow: Arc::as_ptr(&flow) as usize,
            generation: 20,
            choice: 2,
            owner: None,
            consumed: false,
        }))
    });
    assert!(matches!(take_menu_choice(20), Ok(Some((2, None)))));
    assert!(take_menu_choice(20).is_err());
    PLAY_CHOICE.with(|slot| slot.take());
    drop(scope);
}

#[test]
fn native_to_rust_preparation_keeps_exact_group_and_store_capacity_failure_denies() {
    use preparation::*;
    let (grant, session, gate) = continuation_fixture();
    let flow = gate.try_read().unwrap();
    let native_flow = Arc::into_raw(flow.clone()).cast();
    let mut previous = std::ptr::null_mut();
    assert_eq!(
        unsafe { horizon_uwp_preparation_context_push(native_flow, &mut previous) },
        1
    );
    let scope = Scope::enter().unwrap();
    assert!(Arc::ptr_eq(&Scope::capture().unwrap(), &flow));
    Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        flow.clone(),
    )
    .unwrap()
    .with_native_context(|| {
        let children = (1..16)
            .map(|_| {
                let owned = horizon_uwp_mcp_continuation_capture();
                assert!(!owned.is_null());
                owned
            })
            .collect::<Vec<_>>();
        let denied = account_store();
        assert!(
            denied.get("fixture").is_err(),
            "failed exact capture cannot become a local store"
        );
        for child in children {
            unsafe {
                horizon_uwp_mcp_continuation_release(child);
            }
        }
    })
    .unwrap();
    drop(scope);
    unsafe {
        horizon_uwp_preparation_context_pop(previous);
    }
    assert!(horizon_uwp_preparation_context_borrow().is_null());
    drop(flow);
    assert!(gate.close_for_write().unwrap().ready());
}
