use crate::{
    FixtureChoice, PLAY_CHOICE,
    launcher::ParsedAction,
    preparation::{self, Scope},
    preparation_gate::ReadLease,
    scoped_play::*,
};
use horizon_uwp_mcp::{
    execution_grant::{Admission, Authorization, Grant, session_fence::Fence},
    protocol::Fault,
    transport::response_lifetime::ResponseLifetime,
};
use serde_json::Value;
use std::{
    cell::{Cell, RefCell},
    ffi::c_void,
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, AtomicU8, Ordering},
    },
    thread,
    time::{Duration, Instant},
};

static POLICY: AtomicBool = AtomicBool::new(true);
fn allowed() -> bool {
    POLICY.load(Ordering::Acquire)
}
struct Owner(&'static str);
// Fixture owner holds only a static string, with no destructor or callback.
unsafe impl preparation::NativeRetirementSafe for Owner {}
impl Authorization for Owner {
    fn client_id(&self) -> &str {
        self.0
    }
    fn is_authorized(&self) -> bool {
        true
    }
}
thread_local! {
    static REJECT_PUBLISH: Cell<bool> = const { Cell::new(false) };
    static BEFORE_PUBLISH: RefCell<Option<Box<dyn FnOnce()>>> = const { RefCell::new(None) };
    static AFTER_PUBLISH: RefCell<Option<Box<dyn FnOnce()>>> = const { RefCell::new(None) };
}
unsafe extern "C" fn publish(generation: u64, flow: *const c_void, owned: *const c_void) -> i32 {
    if let Some(hook) = BEFORE_PUBLISH.with(|hook| hook.borrow_mut().take()) {
        hook();
    }
    let current = unsafe { preparation::horizon_uwp_mcp_continuation_current_on_ui(owned) } == 1
        && unsafe { preparation::horizon_uwp_mcp_continuation_preparation_matches(owned, flow) }
            == 1;
    let accepted = !REJECT_PUBLISH.with(Cell::get)
        && current
        && PLAY_CHOICE.with(|slot| {
            let mut slot = slot.borrow_mut();
            let Some(slot) = slot.as_mut() else {
                return false;
            };
            if slot.generation != generation
                || slot.flow != flow as usize
                || slot.choice != 0
                || slot.consumed
                || slot.owner.is_some()
            {
                return false;
            }
            slot.choice = 1;
            slot.owner = Some(owned as usize);
            true
        });
    if !accepted {
        unsafe {
            preparation::horizon_uwp_mcp_continuation_release(owned);
        }
    }
    if let Some(hook) = AFTER_PUBLISH.with(|hook| hook.borrow_mut().take()) {
        hook();
    }
    i32::from(accepted)
}
struct Owned {
    raw: *mut c_void,
    visit: Visit,
    release: Release,
}
unsafe impl Send for Owned {}
impl Drop for Owned {
    fn drop(&mut self) {
        unsafe {
            (self.release)(self.raw);
        }
    }
}
struct Queue {
    submitted: AtomicBool,
    state: AtomicU8,
    context: Mutex<Option<Owned>>,
    reject: bool,
    missing_visit: bool,
    force_done: bool,
}
impl Queue {
    fn new() -> Arc<Self> {
        Arc::new(Self {
            submitted: AtomicBool::new(false),
            state: AtomicU8::new(0),
            context: Mutex::new(None),
            reject: false,
            missing_visit: false,
            force_done: false,
        })
    }
    fn await_submission(&self) {
        let deadline = Instant::now() + Duration::from_secs(2);
        while !self.submitted.load(Ordering::Acquire) {
            assert!(Instant::now() < deadline);
            thread::yield_now();
        }
    }
    fn execute(&self, flow: &Arc<ReadLease>, generation: u64) {
        if self
            .state
            .compare_exchange(0, 2, Ordering::AcqRel, Ordering::Acquire)
            .is_err()
        {
            return;
        }
        let context = self.context.lock().unwrap().take().unwrap();
        let accepted = self.missing_visit
            || unsafe { (context.visit)(context.raw, Arc::as_ptr(flow).cast(), generation) } == 1;
        *self.context.lock().unwrap() = Some(context);
        self.state.store(
            if accepted || self.force_done { 1 } else { 3 },
            Ordering::Release,
        );
    }
    fn release_capture(&self) {
        self.context.lock().unwrap().take();
    }
}
unsafe impl NativeQueue for Queue {
    fn publisher(&self) -> Publish {
        publish
    }
    fn submit(&self, raw: *mut c_void, visit: Visit, release: Release, _: u32) -> u64 {
        let owned = Owned {
            raw,
            visit,
            release,
        };
        let id = if self.reject {
            drop(owned);
            0
        } else {
            *self.context.lock().unwrap() = Some(owned);
            1
        };
        self.submitted.store(true, Ordering::Release);
        id
    }
    fn poll(&self, _: u64) -> i32 {
        match self.state.load(Ordering::Acquire) {
            0 => 0,
            2 => 2,
            1 => 1,
            _ => -1,
        }
    }
    fn cancel(&self, _: u64) {
        let _ = self
            .state
            .compare_exchange(0, 3, Ordering::AcqRel, Ordering::Acquire);
    }
}
fn fixture() -> (
    Grant<Owner>,
    Fence,
    Arc<ReadLease>,
    Arc<ResponseLifetime>,
    Arc<AtomicBool>,
) {
    POLICY.store(true, Ordering::Release);
    REJECT_PUBLISH.with(|mode| mode.set(false));
    let ui = thread::current().id();
    let fence = Fence::new(ui);
    let opening = fence.clone();
    thread::spawn(move || {
        opening
            .prepare_reopen_on_worker()
            .unwrap()
            .open_on_worker()
            .unwrap()
    })
    .join()
    .unwrap();
    let flow = crate::preparation_gate::Gate::new().try_read().unwrap();
    PLAY_CHOICE.with(|slot| {
        slot.replace(Some(FixtureChoice {
            flow: Arc::as_ptr(&flow) as usize,
            generation: 41,
            choice: 0,
            owner: None,
            consumed: false,
        }))
    });
    (
        Grant::new(
            Owner("scoped-play-client"),
            Instant::now() + Duration::from_secs(60),
            ui,
            8,
        )
        .unwrap(),
        fence,
        flow,
        ResponseLifetime::new(),
        Arc::new(AtomicBool::new(false)),
    )
}
fn payload(command: u32, argument: &str) -> ParsedAction {
    ParsedAction {
        command,
        argument: argument.into(),
    }
}
fn spawn(
    queue: Arc<Queue>,
    admission: Admission<Owner>,
    fence: Fence,
    response: Arc<ResponseLifetime>,
    disconnected: Arc<AtomicBool>,
    action_payload: ParsedAction,
) -> thread::JoinHandle<Result<Value, Fault>> {
    thread::spawn(move || {
        crate::scoped_play::action(
            &*queue,
            action_payload,
            admission,
            &fence,
            &response,
            allowed,
            &|| disconnected.load(Ordering::Acquire),
        )
    })
}
fn clear() {
    PLAY_CHOICE.with(|slot| slot.take());
    POLICY.store(true, Ordering::Release);
}

#[test]
fn publication_retains_exact_owner_through_response_and_real_choice_consumer() {
    let (grant, fence, flow, response, disconnected) = fixture();
    let queue = Queue::new();
    let worker = spawn(
        queue.clone(),
        grant.try_admit().unwrap(),
        fence,
        response.clone(),
        disconnected,
        payload(4, ""),
    );
    queue.await_submission();
    queue.execute(&flow, 41);
    let result = worker
        .join()
        .unwrap()
        .unwrap_or_else(|_| panic!("published Play"));
    assert_eq!(result["isError"], false);
    let text = result["content"][0]["text"].as_str().unwrap();
    assert_eq!(
        serde_json::from_str::<Value>(text).unwrap()["status"],
        "submitted"
    );
    queue.release_capture();
    response.seal_and_release();
    assert_eq!(
        grant.counts().running,
        1,
        "response close cannot retire published Play"
    );
    let _scope = Scope::enter_captured(Some(flow.clone())).unwrap();
    let (_, owner) = preparation::take_menu_choice(41).unwrap().unwrap();
    assert!(owner.as_ref().unwrap().is_current());
    grant.mark_revoked();
    assert!(!owner.as_ref().unwrap().is_current());
    drop(owner);
    assert_eq!(grant.counts().running, 0);
    clear();
}

#[test]
fn tls_response_independently_pins_an_already_retired_choice() {
    let (grant, fence, flow, response, disconnected) = fixture();
    let queue = Queue::new();
    let worker = spawn(
        queue.clone(),
        grant.try_admit().unwrap(),
        fence,
        response.clone(),
        disconnected,
        payload(4, ""),
    );
    queue.await_submission();
    queue.execute(&flow, 41);
    worker
        .join()
        .unwrap()
        .unwrap_or_else(|_| panic!("published Play"));
    queue.release_capture();
    clear();
    assert_eq!(grant.counts().running, 1);
    response.seal_and_release();
    assert_eq!(grant.counts().running, 0);
}

#[test]
fn queued_revocation_and_generation_close_prevent_publication() {
    for mode in 0..3 {
        let (grant, fence, flow, response, disconnected) = fixture();
        let queue = Queue::new();
        let worker = spawn(
            queue.clone(),
            grant.try_admit().unwrap(),
            fence.clone(),
            response,
            disconnected,
            payload(4, ""),
        );
        queue.await_submission();
        match mode {
            0 => {
                grant.mark_revoked();
            }
            1 => {
                fence.close();
            }
            _ => POLICY.store(false, Ordering::Release),
        }
        queue.execute(&flow, 41);
        assert!(worker.join().unwrap().is_err());
        queue.release_capture();
        assert_eq!(grant.counts().running, 0);
        PLAY_CHOICE.with(|slot| assert_eq!(slot.borrow().as_ref().unwrap().choice, 0));
        clear();
    }
}

#[test]
fn stale_generation_and_failed_publication_consume_native_ownership() {
    for reject in [false, true] {
        let (grant, fence, flow, response, disconnected) = fixture();
        let queue = Queue::new();
        REJECT_PUBLISH.with(|mode| mode.set(reject));
        let worker = spawn(
            queue.clone(),
            grant.try_admit().unwrap(),
            fence,
            response,
            disconnected,
            payload(4, ""),
        );
        queue.await_submission();
        queue.execute(&flow, if reject { 41 } else { 42 });
        assert!(worker.join().unwrap().is_err());
        queue.release_capture();
        assert_eq!(grant.counts().running, 0);
        PLAY_CHOICE.with(|slot| assert!(slot.borrow().as_ref().unwrap().owner.is_none()));
        clear();
    }
}

#[test]
fn revoke_during_publication_does_not_affect_another_exact_grant() {
    let (grant, fence, flow, response, disconnected) = fixture();
    let queue = Queue::new();
    let other = Grant::new(
        Owner("other-client"),
        Instant::now() + Duration::from_secs(60),
        thread::current().id(),
        8,
    )
    .unwrap();
    let revoker = grant.clone();
    BEFORE_PUBLISH.with(|hook| {
        hook.replace(Some(Box::new(move || {
            revoker.mark_revoked();
        })))
    });
    let worker = spawn(
        queue.clone(),
        grant.try_admit().unwrap(),
        fence,
        response,
        disconnected,
        payload(4, ""),
    );
    queue.await_submission();
    queue.execute(&flow, 41);
    assert!(worker.join().unwrap().is_err());
    queue.release_capture();
    assert_eq!(grant.counts().running, 0);
    assert!(!other.is_revoked());
    assert!(other.try_admit().is_ok());
    clear();
}

#[test]
fn disconnect_before_visit_cancels_queued_only_and_after_publish_remains_owned() {
    for after in [false, true] {
        let (grant, fence, flow, response, disconnected) = fixture();
        let queue = Queue::new();
        let worker = spawn(
            queue.clone(),
            grant.try_admit().unwrap(),
            fence,
            response,
            disconnected.clone(),
            payload(4, ""),
        );
        queue.await_submission();
        if after {
            AFTER_PUBLISH.with(|hook| {
                hook.replace(Some(Box::new(move || {
                    disconnected.store(true, Ordering::Release)
                })))
            });
            queue.execute(&flow, 41);
        } else {
            disconnected.store(true, Ordering::Release);
        }
        assert!(worker.join().unwrap().is_err());
        queue.execute(&flow, 41);
        queue.release_capture();
        assert_eq!(
            grant.counts().running,
            usize::from(after),
            "published work is unconfirmed, not falsely acknowledged cancelled"
        );
        clear();
        assert_eq!(grant.counts().running, 0);
    }
}

#[test]
fn rejection_missing_visit_invalid_metadata_and_wrong_thread_fail_closed() {
    for mode in 0..5 {
        let (grant, fence, flow, response, disconnected) = fixture();
        let queue = Arc::new(Queue {
            reject: mode == 0,
            missing_visit: mode == 1,
            force_done: mode == 4,
            ..Arc::try_unwrap(Queue::new()).ok().unwrap()
        });
        REJECT_PUBLISH.with(|reject| reject.set(mode == 4));
        let worker = spawn(
            queue.clone(),
            grant.try_admit().unwrap(),
            fence,
            response,
            disconnected,
            payload(4, ""),
        );
        queue.await_submission();
        match mode {
            0 => {}
            3 => {
                let q = queue.clone();
                let f = flow.clone();
                thread::spawn(move || q.execute(&f, 41)).join().unwrap();
            }
            _ => queue.execute(&flow, if mode == 2 { 0 } else { 41 }),
        }
        assert!(worker.join().unwrap().is_err());
        queue.release_capture();
        assert_eq!(grant.counts().queued, 0);
        assert_eq!(grant.counts().running, 0);
        clear();
    }
}

#[test]
fn preflight_never_submits_other_actions_or_sealed_responses() {
    for (command, argument, sealed) in [
        (3, "1", false),
        (4, "x", false),
        (5, "", false),
        (4, "", true),
    ] {
        let (grant, fence, _, response, disconnected) = fixture();
        let queue = Queue::new();
        if sealed {
            response.seal_and_release();
        }
        let worker = spawn(
            queue.clone(),
            grant.try_admit().unwrap(),
            fence,
            response,
            disconnected,
            payload(command, argument),
        );
        assert!(worker.join().unwrap().is_err());
        assert!(!queue.submitted.load(Ordering::Acquire));
        assert_eq!(grant.counts().queued, 0);
        clear();
    }
}

#[test]
fn response_sealed_while_queued_prevents_later_visit() {
    let (grant, fence, flow, response, disconnected) = fixture();
    let queue = Queue::new();
    let worker = spawn(
        queue.clone(),
        grant.try_admit().unwrap(),
        fence,
        response.clone(),
        disconnected,
        payload(4, ""),
    );
    queue.await_submission();
    response.seal_and_release();
    assert!(worker.join().unwrap().is_err());
    queue.execute(&flow, 41);
    queue.release_capture();
    assert_eq!(grant.counts().running, 0);
    PLAY_CHOICE.with(|slot| assert_eq!(slot.borrow().as_ref().unwrap().choice, 0));
    clear();
}
