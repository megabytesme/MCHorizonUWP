use super::*;
use horizon_uwp_mcp::execution_grant::Grant;
use std::sync::Arc;
use std::sync::{
    Mutex,
    atomic::{AtomicBool, AtomicU8, Ordering},
};
struct Owner;
impl Authorization for Owner {
    fn client_id(&self) -> &str {
        "reader"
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
// The model transfers the one native context between worker and UI, and invokes
// callbacks exclusively; the actual native header fixture checks that contract.
unsafe impl Send for Owned {}
impl Drop for Owned {
    fn drop(&mut self) {
        unsafe {
            (self.release)(self.context);
        }
    }
}
struct Queue {
    submitted: AtomicBool,
    state: AtomicU8,
    owned: Mutex<Option<Owned>>,
    result: Mutex<Vec<u8>>,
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
            reject: false,
            finish: true,
        })
    }
    fn await_submission(&self) {
        let until = Instant::now() + Duration::from_secs(2);
        while !self.submitted.load(Ordering::Acquire) {
            assert!(Instant::now() < until);
            std::thread::yield_now();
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
        context: *mut c_void,
        start: Start,
        finish: Callback,
        release: Callback,
        _timeout: u32,
    ) -> u64 {
        let owned = Owned {
            context,
            start,
            finish,
            release,
        };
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
    let ui = std::thread::current().id();
    let fence = Fence::new(ui);
    let actor = fence.clone();
    std::thread::spawn(move || {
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
fn spawn(
    queue: Arc<Queue>,
    grant: Grant<Arc<Owner>>,
    fence: Fence,
    response: Arc<ResponseLifetime>,
    disconnected: Arc<AtomicBool>,
) -> std::thread::JoinHandle<Result<Value, Fault>> {
    std::thread::spawn(move || {
        read(
            queue.as_ref(),
            grant.try_admit().unwrap(),
            &fence,
            &response,
            || true,
            &|| disconnected.load(Ordering::Acquire),
        )
    })
}
#[test]
fn snapshot_read_moves_running_ownership_through_ui_result_into_connection_completion() {
    let (grant, fence, response) = fixture();
    let queue = Queue::new();
    let worker = spawn(
        queue.clone(),
        grant.clone(),
        fence.clone(),
        response.clone(),
        Arc::new(AtomicBool::new(false)),
    );
    queue.await_submission();
    queue.execute_on_ui(|| serde_json::json!({"status":"completed","page":"home"}));
    assert_eq!(
        worker
            .join()
            .unwrap()
            .unwrap_or_else(|fault| panic!("{}", fault.message))["isError"],
        false
    );
    queue.release_capture();
    assert_eq!(grant.counts().running, 1);
    let revoked = grant.mark_revoked();
    let closed = fence.close();
    assert!(
        std::thread::spawn(move || (
            revoked.wait_drained(Instant::now()),
            closed.wait_on_worker(Instant::now())
        ))
        .join()
        .unwrap()
        .0
        .is_err()
    );
    response.seal_and_release();
    assert_eq!(grant.counts().running, 0);
}
#[test]
fn revoke_before_ui_start_never_reads_state_and_revoke_during_read_never_publishes_it() {
    let (grant, fence, response) = fixture();
    let queue = Queue::new();
    let worker = spawn(
        queue.clone(),
        grant.clone(),
        fence,
        response,
        Arc::new(AtomicBool::new(false)),
    );
    queue.await_submission();
    grant.mark_revoked();
    queue.execute_on_ui(|| panic!("revoked queued permit read UI state"));
    assert_eq!(worker.join().unwrap().unwrap_err().status, 503);
    queue.release_capture();
    assert_eq!(grant.counts().cancelled_queued, 0);
    let (grant, fence, response) = fixture();
    let queue = Queue::new();
    let worker = spawn(
        queue.clone(),
        grant.clone(),
        fence.clone(),
        response,
        Arc::new(AtomicBool::new(false)),
    );
    queue.await_submission();
    queue.execute_on_ui(|| {
        grant.mark_revoked();
        fence.close();
        serde_json::json!({"status":"completed"})
    });
    assert_eq!(worker.join().unwrap().unwrap_err().status, 503);
    queue.release_capture();
    assert_eq!(grant.counts().running, 0);
}
#[test]
fn disconnected_worker_retains_running_ui_but_completed_read_drains_without_future_native_access() {
    let (grant, fence, response) = fixture();
    let queue = Queue::new();
    let disconnected = Arc::new(AtomicBool::new(false));
    let worker = spawn(
        queue.clone(),
        grant.clone(),
        fence.clone(),
        response,
        disconnected.clone(),
    );
    queue.await_submission();
    queue.execute_on_ui(|| {
        disconnected.store(true, Ordering::Release);
        assert_eq!(worker.join().unwrap().unwrap_err().status, 503);
        assert_eq!(grant.counts().running, 1);
        grant.mark_revoked();
        fence.close();
        serde_json::json!({"status":"completed"})
    });
    assert_eq!(grant.counts().running, 0);
    let retired = grant.mark_revoked();
    let closed = fence.close();
    std::thread::spawn(move || {
        retired.wait_drained(Instant::now()).unwrap();
        closed.wait_on_worker(Instant::now()).unwrap();
        fence
            .prepare_reopen_on_worker()
            .unwrap()
            .open_on_worker()
            .unwrap();
    })
    .join()
    .unwrap();
    // Keep the Context in its simulated native map through drain/reopen.
    std::hint::black_box(&queue);
    queue.release_capture();
    assert_eq!(grant.counts().running, 0);
}
#[test]
fn rejected_submission_missing_finish_and_unredacted_results_fail_closed() {
    let (grant, fence, response) = fixture();
    let mut queue = Queue::new();
    Arc::get_mut(&mut queue).unwrap().reject = true;
    assert!(
        spawn(
            queue.clone(),
            grant.clone(),
            fence,
            response,
            Arc::new(AtomicBool::new(false))
        )
        .join()
        .unwrap()
        .is_err()
    );
    assert_eq!(grant.counts().queued, 0);
    for missing_finish in [true, false] {
        let (grant, fence, response) = fixture();
        let mut queue = Queue::new();
        Arc::get_mut(&mut queue).unwrap().finish = !missing_finish;
        let worker = spawn(
            queue.clone(),
            grant.clone(),
            fence,
            response.clone(),
            Arc::new(AtomicBool::new(false)),
        );
        queue.await_submission();
        queue.execute_on_ui(|| {
            if missing_finish {
                serde_json::json!({"status":"completed"})
            } else {
                serde_json::json!({"status":"completed","profile":"must not escape"})
            }
        });
        assert_eq!(worker.join().unwrap().unwrap_err().status, 503);
        queue.release_capture();
        assert_eq!(grant.counts().running, 0);
        response.seal_and_release();
    }
}
