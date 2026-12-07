//! Actual Rust backend/adapter + frozen production C++ queue, controlled prompt
//! publisher and callback captures. No WinRT or user credential store.
use crate::{
    FixtureChoice, PLAY_CHOICE,
    launcher::ParsedAction,
    preparation::{self, Scope},
    preparation_gate::{Gate, ReadLease},
    scoped_play::{self, NativeQueue, Visit},
    scoped_play_native::UwpNativeQueue,
};
use horizon_uwp_mcp::{
    execution_grant::{Authorization, Grant, session_fence::Fence},
    transport::response_lifetime::ResponseLifetime,
};
use std::{
    ffi::c_void,
    sync::{
        Arc,
        atomic::{AtomicBool, AtomicUsize, Ordering},
    },
    thread,
    time::{Duration, Instant},
};

unsafe extern "C" {
    fn fixture_reset(mode: i32);
    fn fixture_submitted() -> i32;
    fn fixture_poisoned() -> i32;
    fn fixture_cancel_result() -> i32;
    fn fixture_last_timeout() -> u32;
    fn fixture_last_poll() -> u64;
    fn fixture_last_cancel() -> u64;
    fn fixture_outstanding() -> usize;
    fn fixture_drop_captures();
    fn fixture_execute(preparation: *const c_void, generation: u64) -> i32;
    fn fixture_complete(success: i32);
    fn fixture_ticks(now: u64);
}
static POLICY: AtomicBool = AtomicBool::new(true);
static REJECT_PUBLISH: AtomicBool = AtomicBool::new(false);
fn allowed() -> bool {
    POLICY.load(Ordering::Acquire) && unsafe { fixture_poisoned() == 0 }
}
struct Owner(&'static str);
// Static text only; no custom destructor, I/O, lock, or callback.
unsafe impl preparation::NativeRetirementSafe for Owner {}
impl Authorization for Owner {
    fn client_id(&self) -> &str {
        self.0
    }
    fn is_authorized(&self) -> bool {
        true
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn horizon_uwp_mcp_play_choice_publish(
    generation: u64,
    flow: *const c_void,
    owned: *const c_void,
) -> i32 {
    let current = unsafe { preparation::horizon_uwp_mcp_continuation_current_on_ui(owned) } == 1
        && unsafe { preparation::horizon_uwp_mcp_continuation_preparation_matches(owned, flow) }
            == 1;
    let accepted = allowed()
        && !REJECT_PUBLISH.load(Ordering::Acquire)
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
        unsafe { preparation::horizon_uwp_mcp_continuation_release(owned) };
    }
    i32::from(accepted)
}
fn wait(predicate: impl Fn() -> bool) {
    let until = Instant::now() + Duration::from_secs(3);
    while !predicate() {
        assert!(Instant::now() < until);
        thread::yield_now();
    }
}
fn reset(mode: i32) {
    unsafe { fixture_reset(mode) };
    POLICY.store(true, Ordering::Release);
    REJECT_PUBLISH.store(false, Ordering::Release);
}
fn setup(
    mode: i32,
) -> (
    Grant<Owner>,
    Fence,
    Arc<ReadLease>,
    Arc<ResponseLifetime>,
    Arc<AtomicBool>,
) {
    reset(mode);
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
    let flow = Gate::new().try_read().unwrap();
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
            Owner("backend-client"),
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
fn run(
    grant: &Grant<Owner>,
    fence: Fence,
    response: Arc<ResponseLifetime>,
    disconnected: Arc<AtomicBool>,
) -> thread::JoinHandle<bool> {
    let admission = grant.try_admit().unwrap();
    thread::spawn(move || {
        scoped_play::action(
            &UwpNativeQueue,
            ParsedAction {
                command: 4,
                argument: String::new(),
            },
            admission,
            &fence,
            &response,
            allowed,
            &|| disconnected.load(Ordering::Acquire),
        )
        .is_ok()
    })
}
fn drop_captures() {
    unsafe { fixture_drop_captures() };
    assert_eq!(unsafe { fixture_outstanding() }, 0);
}
fn clear() {
    PLAY_CHOICE.with(|slot| slot.take());
}
fn seal(response: Arc<ResponseLifetime>) {
    thread::spawn(move || response.seal_and_release())
        .join()
        .unwrap();
}

struct Probe {
    drops: Arc<AtomicUsize>,
    visits: Arc<AtomicUsize>,
}
unsafe extern "C" fn probe_visit(
    raw: *mut c_void,
    preparation: *const c_void,
    generation: u64,
) -> i32 {
    assert!(!preparation.is_null() && generation != 0);
    let probe = unsafe { &*raw.cast::<Probe>() };
    probe.visits.fetch_add(1, Ordering::AcqRel);
    1
}
unsafe extern "C" fn probe_release(raw: *mut c_void) {
    let probe = unsafe { Box::from_raw(raw.cast::<Probe>()) };
    probe.drops.fetch_add(1, Ordering::AcqRel);
}
fn probe_submit(drops: Arc<AtomicUsize>, visits: Arc<AtomicUsize>, timeout: u32) -> u64 {
    probe_submit_with(drops, visits, timeout, probe_visit)
}
fn probe_submit_with(
    drops: Arc<AtomicUsize>,
    visits: Arc<AtomicUsize>,
    timeout: u32,
    visitor: Visit,
) -> u64 {
    thread::spawn(move || {
        let raw = Box::into_raw(Box::new(Probe { drops, visits })).cast();
        UwpNativeQueue.submit(raw, visitor, probe_release, timeout)
    })
    .join()
    .unwrap()
}
fn poll(id: u64) -> i32 {
    thread::spawn(move || UwpNativeQueue.poll(id))
        .join()
        .unwrap()
}
fn cancel(id: u64) {
    thread::spawn(move || UwpNativeQueue.cancel(id))
        .join()
        .unwrap();
}

#[test]
fn backend_forwards_exact_abi_and_never_releases_native_zero_twice() {
    for mode in 1..=4 {
        reset(mode);
        let drops = Arc::new(AtomicUsize::new(0));
        let visits = Arc::new(AtomicUsize::new(0));
        assert_eq!(probe_submit(drops.clone(), visits.clone(), 8123), 0);
        assert_eq!(unsafe { fixture_last_timeout() }, 8123);
        assert_eq!(drops.load(Ordering::Acquire), usize::from(mode <= 2));
        assert_eq!(visits.load(Ordering::Acquire), 0);
        drop_captures();
        assert_eq!(drops.load(Ordering::Acquire), 1);
    }
}
#[test]
fn backend_passes_pending_unknown_expired_and_cancel_statuses() {
    reset(0);
    let drops = Arc::new(AtomicUsize::new(0));
    let visits = Arc::new(AtomicUsize::new(0));
    assert_eq!(probe_submit(drops.clone(), visits.clone(), 99), 0);
    assert_eq!(drops.load(Ordering::Acquire), 1);
    let id = probe_submit(drops.clone(), visits.clone(), 100);
    assert_ne!(id, 0);
    assert_eq!(poll(id), 0);
    cancel(id);
    assert_eq!(unsafe { fixture_cancel_result() }, 0);
    assert_eq!(poll(id), -1);
    assert_eq!(drops.load(Ordering::Acquire), 1);
    drop_captures();
    assert_eq!(drops.load(Ordering::Acquire), 2);
    let id = probe_submit(drops.clone(), visits.clone(), 100);
    unsafe { fixture_ticks(101) };
    assert_eq!(poll(id), -4);
    drop_captures();
    assert_eq!(drops.load(Ordering::Acquire), 3);
}
#[test]
fn backend_preserves_u64_ids_and_u32_timeout_width_at_the_real_cpp_boundary() {
    reset(0);
    let drops = Arc::new(AtomicUsize::new(0));
    let visits = Arc::new(AtomicUsize::new(0));
    assert_eq!(probe_submit(drops.clone(), visits, u32::MAX), 0);
    assert_eq!(unsafe { fixture_last_timeout() }, u32::MAX);
    assert_eq!(poll(u64::MAX - 7), -1);
    assert_eq!(unsafe { fixture_last_poll() }, u64::MAX - 7);
    cancel(u64::MAX - 9);
    assert_eq!(unsafe { fixture_last_cancel() }, u64::MAX - 9);
    assert_eq!(unsafe { fixture_cancel_result() }, -1);
    assert_eq!(drops.load(Ordering::Acquire), 1);
    drop_captures();
}
#[test]
fn backend_preserves_denied_native_status_without_inventing_publication() {
    unsafe extern "C" fn deny(
        raw: *mut c_void,
        preparation: *const c_void,
        generation: u64,
    ) -> i32 {
        let _ = unsafe { probe_visit(raw, preparation, generation) };
        0
    }
    reset(0);
    let drops = Arc::new(AtomicUsize::new(0));
    let visits = Arc::new(AtomicUsize::new(0));
    let flow = Gate::new().try_read().unwrap();
    let id = probe_submit_with(drops.clone(), visits.clone(), 8000, deny);
    assert_ne!(id, 0);
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 0);
    assert_eq!(poll(id), -3);
    assert_eq!(drops.load(Ordering::Acquire), 0);
    drop_captures();
    assert_eq!(drops.load(Ordering::Acquire), 1);
    assert_eq!(visits.load(Ordering::Acquire), 1);
}
#[test]
fn backend_visiting_cancel_never_releases_the_rust_context_borrowed_by_actual_callback() {
    static ENTERED: AtomicBool = AtomicBool::new(false);
    static RESUME: AtomicBool = AtomicBool::new(false);
    unsafe extern "C" fn paused(
        raw: *mut c_void,
        preparation: *const c_void,
        generation: u64,
    ) -> i32 {
        let result = unsafe { probe_visit(raw, preparation, generation) };
        ENTERED.store(true, Ordering::Release);
        wait(|| RESUME.load(Ordering::Acquire));
        result
    }
    reset(0);
    ENTERED.store(false, Ordering::Release);
    RESUME.store(false, Ordering::Release);
    let drops = Arc::new(AtomicUsize::new(0));
    let visits = Arc::new(AtomicUsize::new(0));
    let flow = Gate::new().try_read().unwrap();
    let id = probe_submit_with(drops.clone(), visits.clone(), 8000, paused);
    let retained = drops.clone();
    let worker = thread::spawn(move || {
        wait(|| ENTERED.load(Ordering::Acquire));
        assert_eq!(UwpNativeQueue.poll(id), 2);
        UwpNativeQueue.cancel(id);
        assert_eq!(unsafe { fixture_cancel_result() }, 2);
        assert_eq!(retained.load(Ordering::Acquire), 0);
        RESUME.store(true, Ordering::Release);
    });
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 1);
    worker.join().unwrap();
    assert_eq!(poll(id), -1);
    assert_eq!(drops.load(Ordering::Acquire), 0);
    drop_captures();
    assert_eq!(drops.load(Ordering::Acquire), 1);
}
#[test]
fn backend_cancelled_actual_captures_hold_all_sixteen_native_slots() {
    reset(0);
    let drops = Arc::new(AtomicUsize::new(0));
    let visits = Arc::new(AtomicUsize::new(0));
    for _ in 0..16 {
        let id = probe_submit(drops.clone(), visits.clone(), 8000);
        assert_ne!(id, 0);
        cancel(id);
    }
    assert_eq!(unsafe { fixture_outstanding() }, 16);
    assert_eq!(probe_submit(drops.clone(), visits.clone(), 8000), 0);
    assert_eq!(drops.load(Ordering::Acquire), 1);
    drop_captures();
    assert_eq!(drops.load(Ordering::Acquire), 17);
}
#[test]
fn actual_adapter_response_close_cannot_retire_actual_cpp_published_play() {
    let (grant, fence, flow, response, disconnected) = setup(0);
    let worker = run(&grant, fence, response.clone(), disconnected);
    wait(|| unsafe { fixture_submitted() != 0 });
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 1);
    assert!(worker.join().unwrap());
    unsafe { fixture_complete(1) };
    drop_captures();
    seal(response);
    assert_eq!(grant.counts().running, 1);
    let _flow = Scope::enter_captured(Some(flow)).unwrap();
    let (_, owner) = preparation::take_menu_choice(41).unwrap().unwrap();
    let owner = owner.unwrap();
    assert!(owner.is_current());
    grant.mark_revoked();
    assert!(!owner.is_current());
    drop(owner);
    assert_eq!(grant.counts().running, 0);
    clear();
}
#[test]
fn actual_cpp_context_and_tls_response_independently_pin_retired_choice() {
    let (grant, fence, flow, response, disconnected) = setup(0);
    let worker = run(&grant, fence, response.clone(), disconnected);
    wait(|| unsafe { fixture_submitted() != 0 });
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 1);
    assert!(worker.join().unwrap());
    clear();
    assert_eq!(grant.counts().running, 1);
    seal(response);
    assert_eq!(
        grant.counts().running,
        1,
        "actual native callback copies still own Shared"
    );
    drop_captures();
    assert_eq!(grant.counts().running, 0);
}
#[test]
fn queued_disconnect_cancels_native_visit_without_retiring_its_captured_context_early() {
    let (grant, fence, flow, response, disconnected) = setup(0);
    let worker = run(&grant, fence, response, disconnected.clone());
    wait(|| unsafe { fixture_submitted() != 0 });
    disconnected.store(true, Ordering::Release);
    assert!(!worker.join().unwrap());
    assert_eq!(unsafe { fixture_cancel_result() }, 0);
    assert_eq!(grant.counts().queued, 1);
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 0);
    drop_captures();
    assert_eq!(grant.counts().queued, 0);
    clear();
}
#[test]
fn cpp_escaped_dispatch_and_observer_failure_keep_rust_admission_until_actual_capture_drop() {
    for mode in [3, 4] {
        let (grant, fence, flow, response, disconnected) = setup(mode);
        let worker = run(&grant, fence, response, disconnected);
        assert!(!worker.join().unwrap());
        assert_ne!(unsafe { fixture_poisoned() }, 0);
        assert_eq!(grant.counts().queued, 1);
        assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 0);
        drop_captures();
        assert_eq!(grant.counts().queued, 0);
        clear();
    }
}
#[test]
fn cpp_observer_failure_after_publication_is_unconfirmed_and_retains_published_root() {
    let (grant, fence, flow, response, disconnected) = setup(5);
    let worker = run(&grant, fence, response, disconnected);
    wait(|| unsafe { fixture_submitted() != 0 });
    assert_eq!(unsafe { fixture_execute(Arc::as_ptr(&flow).cast(), 41) }, 1);
    assert!(!worker.join().unwrap());
    assert_eq!(unsafe { fixture_cancel_result() }, 1);
    drop_captures();
    assert_eq!(grant.counts().running, 1);
    grant.mark_revoked();
    clear();
    assert_eq!(grant.counts().running, 0);
}
#[test]
fn native_queue_preserves_exact_grant_session_and_generation_denials() {
    for denial in 0..4 {
        let (grant, fence, flow, response, disconnected) = setup(0);
        let worker = run(&grant, fence.clone(), response, disconnected);
        wait(|| unsafe { fixture_submitted() != 0 });
        match denial {
            0 => {
                grant.mark_revoked();
            }
            1 => {
                fence.close();
            }
            2 => REJECT_PUBLISH.store(true, Ordering::Release),
            _ => {}
        }
        assert_eq!(
            unsafe {
                fixture_execute(Arc::as_ptr(&flow).cast(), if denial == 3 { 42 } else { 41 })
            },
            0
        );
        assert!(!worker.join().unwrap());
        drop_captures();
        assert_eq!(grant.counts().queued, 0);
        assert_eq!(grant.counts().running, 0);
        PLAY_CHOICE.with(|slot| assert_eq!(slot.borrow().as_ref().unwrap().choice, 0));
        clear();
    }
}
