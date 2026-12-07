use super::*;
use horizon_uwp_mcp::execution_grant::Grant;
use serde_json::json;
use std::sync::{
    Arc, Mutex,
    atomic::{AtomicBool, AtomicU8, Ordering},
};
use std::thread;

struct Owner;
impl Authorization for Owner {
    fn client_id(&self) -> &str {
        "renderer-client"
    }
    fn is_authorized(&self) -> bool {
        true
    }
}
struct Owned {
    context: *mut c_void,
    start: Start,
    finish: Callback,
    release: Callback,
}
unsafe impl Send for Owned {}
impl Drop for Owned {
    fn drop(&mut self) {
        unsafe { (self.release)(self.context) }
    }
}
struct Queue {
    submitted: AtomicBool,
    state: AtomicU8,
    owned: Mutex<Option<Owned>>,
    result: Mutex<Vec<u8>>,
    payload: Mutex<Option<(u32, Vec<u8>)>>,
    reject: bool,
    finish: bool,
}
impl Queue {
    fn new() -> Arc<Self> {
        Arc::new(Self {
            submitted: AtomicBool::new(false),
            state: AtomicU8::new(0),
            owned: Mutex::new(None),
            result: Mutex::new(Vec::new()),
            payload: Mutex::new(None),
            reject: false,
            finish: true,
        })
    }
    fn await_submission(&self) {
        let until = Instant::now() + Duration::from_secs(2);
        while !self.submitted.load(Ordering::Acquire) {
            assert!(Instant::now() < until);
            thread::yield_now();
        }
    }
    fn execute_on_ui(&self, action: impl FnOnce() -> Value) {
        if self
            .state
            .compare_exchange(0, 2, Ordering::AcqRel, Ordering::Acquire)
            .is_err()
        {
            return;
        }
        let context = self.owned.lock().unwrap().take().unwrap();
        if unsafe { (context.start)(context.context) } == 1 {
            let result = action();
            if self.finish {
                unsafe {
                    (context.finish)(context.context);
                }
            }
            *self.result.lock().unwrap() = serde_json::to_vec(&result).unwrap();
            self.state.store(1, Ordering::Release);
        } else {
            self.state.store(3, Ordering::Release);
        }
        *self.owned.lock().unwrap() = Some(context);
    }
    fn release_capture(&self) {
        self.owned.lock().unwrap().take();
    }
}
unsafe impl NativeQueue for Queue {
    fn submit(
        &self,
        command: u32,
        argument: &[u8],
        context: *mut c_void,
        start: Start,
        finish: Callback,
        release: Callback,
        _timeout_ms: u32,
    ) -> u64 {
        let owned = Owned {
            context,
            start,
            finish,
            release,
        };
        *self.payload.lock().unwrap() = Some((command, argument.to_vec()));
        if self.reject {
            drop(owned);
            self.submitted.store(true, Ordering::Release);
            return 0;
        }
        *self.owned.lock().unwrap() = Some(owned);
        self.submitted.store(true, Ordering::Release);
        1
    }
    fn poll(&self, _id: u64, out: &mut [u8], written: &mut usize) -> i32 {
        match self.state.load(Ordering::Acquire) {
            0 => 0,
            2 => 2,
            3 => -3,
            _ => {
                let result = self.result.lock().unwrap();
                *written = result.len();
                if out.len() < result.len() {
                    return -2;
                }
                out[..result.len()].copy_from_slice(&result);
                1
            }
        }
    }
    fn cancel(&self, _id: u64) {
        let _ = self
            .state
            .compare_exchange(0, 3, Ordering::AcqRel, Ordering::Acquire);
    }
}
fn fixture() -> (Grant<Arc<Owner>>, Fence, Arc<ResponseLifetime>) {
    let ui = thread::current().id();
    let fence = Fence::new(ui);
    let actor = fence.clone();
    thread::spawn(move || {
        actor
            .prepare_reopen_on_worker()
            .unwrap()
            .open_on_worker()
            .unwrap()
    })
    .join()
    .unwrap();
    (
        Grant::new(
            Arc::new(Owner),
            Instant::now() + Duration::from_secs(30),
            ui,
            4,
        )
        .unwrap(),
        fence,
        ResponseLifetime::new(),
    )
}
fn renderer_action(value: &str) -> ParsedAction {
    ParsedAction {
        command: 3,
        argument: value.into(),
    }
}
fn spawn_call(
    queue: Arc<Queue>,
    grant: Grant<Arc<Owner>>,
    fence: Fence,
    response: Arc<ResponseLifetime>,
    payload: ParsedAction,
) -> thread::JoinHandle<Result<Value, Fault>> {
    thread::spawn(move || {
        super::action(
            &*queue,
            payload,
            grant.try_admit().unwrap(),
            &fence,
            &response,
            || true,
            &|| false,
        )
    })
}
#[test]
fn renderer_action_promotes_on_ui_and_retains_client_until_tls_completion() {
    let (grant, fence, response) = fixture();
    let queue = Queue::new();
    let worker = spawn_call(
        queue.clone(),
        grant.clone(),
        fence,
        response.clone(),
        renderer_action("3"),
    );
    queue.await_submission();
    assert_eq!(*queue.payload.lock().unwrap(), Some((3, b"3".to_vec())));
    queue.execute_on_ui(
        || json!({"status":"completed","detail":"Renderer selected.","renderer":3,"page":"home"}),
    );
    assert_eq!(
        worker
            .join()
            .unwrap()
            .unwrap_or_else(|_| panic!("scoped action failed"))["isError"],
        false
    );
    queue.release_capture();
    assert_eq!(grant.counts().running, 1);
    response.seal_and_release();
    assert_eq!(grant.counts().running, 0);
}
#[test]
fn noncandidate_action_is_rejected_before_native_submit() {
    let (grant, fence, response) = fixture();
    let queue = Queue::new();
    let bad = ParsedAction {
        command: 2,
        argument: "home".into(),
    };
    let error = spawn_call(queue.clone(), grant.clone(), fence, response, bad)
        .join()
        .unwrap()
        .unwrap_err();
    assert_eq!(error.status, 503);
    assert!(!queue.submitted.load(Ordering::Acquire));
    assert_eq!(grant.counts().queued, 0);
}

#[test]
fn rejected_submit_and_missing_ui_finish_do_not_release_permit_early() {
    let (grant, fence, response) = fixture();
    let mut queue = Queue::new();
    Arc::get_mut(&mut queue).unwrap().reject = true;
    assert!(
        spawn_call(
            queue.clone(),
            grant.clone(),
            fence,
            response,
            renderer_action("0"),
        )
        .join()
        .unwrap()
        .is_err()
    );
    assert_eq!(
        grant.counts().queued,
        0,
        "native rejection releases queued admission"
    );
    assert!(queue.owned.lock().unwrap().is_none());

    let (grant, fence, response) = fixture();
    let mut queue = Queue::new();
    Arc::get_mut(&mut queue).unwrap().finish = false;
    let worker = spawn_call(
        queue.clone(),
        grant.clone(),
        fence,
        response,
        renderer_action("1"),
    );
    queue.await_submission();
    queue.execute_on_ui(|| json!({"status":"completed","renderer":1}));
    assert_eq!(worker.join().unwrap().unwrap_err().status, 503);
    assert_eq!(
        grant.counts().running,
        1,
        "missing finish retains active UI owner"
    );
    queue.release_capture();
    assert_eq!(
        grant.counts().running,
        0,
        "native release retires abandoned owner"
    );
}

#[test]
fn queued_revocation_prevents_renderer_effect_and_unredacted_result_is_rejected() {
    let (grant, fence, response) = fixture();
    let queue = Queue::new();
    let worker = spawn_call(
        queue.clone(),
        grant.clone(),
        fence,
        response,
        renderer_action("1"),
    );
    queue.await_submission();
    grant.mark_revoked();
    queue.execute_on_ui(|| panic!("revoked action reached XAML"));
    assert_eq!(worker.join().unwrap().unwrap_err().status, 503);
    queue.release_capture();
    assert_eq!(grant.counts().running, 0);

    let (grant, fence, response) = fixture();
    let queue = Queue::new();
    let worker = spawn_call(
        queue.clone(),
        grant.clone(),
        fence,
        response.clone(),
        renderer_action("2"),
    );
    queue.await_submission();
    queue.execute_on_ui(|| json!({"status":"completed","profile":"must not escape"}));
    assert_eq!(worker.join().unwrap().unwrap_err().status, 503);
    queue.release_capture();
    assert_eq!(grant.counts().running, 0);
    response.seal_and_release();
}
