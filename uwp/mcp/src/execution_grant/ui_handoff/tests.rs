use super::*;
use crate::execution_grant::{session_fence::Fence, Grant};
use std::time::{Duration, Instant};
struct Owner;
impl Authorization for Owner {
    fn client_id(&self) -> &str {
        "reader"
    }
    fn is_authorized(&self) -> bool {
        true
    }
}
fn fixture() -> (
    Grant<Arc<Owner>>,
    Fence,
    Handoff<Arc<Owner>>,
    Receiver<Arc<Owner>>,
) {
    let ui = thread::current().id();
    let fence = Fence::new(ui);
    let open = fence.clone();
    thread::spawn(move || {
        open.prepare_reopen_on_worker()
            .unwrap()
            .open_on_worker()
            .unwrap()
    })
    .join()
    .unwrap();
    let grant = Grant::new(
        Arc::new(Owner),
        Instant::now() + Duration::from_secs(30),
        ui,
        4,
    )
    .unwrap();
    let (send, recv) = new(grant.try_admit().unwrap(), fence.ticket().unwrap());
    (grant, fence, send, recv)
}
#[test]
fn compound_running_owner_survives_ui_finish_and_native_producer_drop_until_response_release() {
    let (grant, fence, mut send, mut recv) = fixture();
    send.start_on_ui().unwrap();
    let revoked = grant.mark_revoked();
    let closed = fence.close();
    let waits = thread::spawn(move || {
        (
            revoked.wait_drained(Instant::now()),
            closed.wait_on_worker(Instant::now()),
        )
    })
    .join()
    .unwrap();
    assert!(waits.0.is_err() && waits.1.is_err());
    send.finish_on_ui().unwrap();
    assert_eq!(grant.counts().running, 1);
    let response = recv.try_take().unwrap();
    assert!(response.is_cancelled());
    assert!(recv.try_take().is_none());
    drop(send);
    drop(recv);
    assert_eq!(grant.counts().running, 1);
    drop(response);
    assert_eq!(grant.counts().running, 0);
    thread::spawn(move || {
        fence.close().wait_on_worker(Instant::now()).unwrap();
        grant.mark_revoked().wait_drained(Instant::now()).unwrap();
    })
    .join()
    .unwrap();
}
#[test]
fn abandoned_or_revoked_queued_callbacks_never_start_and_never_hold_drain() {
    let (grant, fence, mut send, recv) = fixture();
    drop(recv);
    assert_eq!(send.start_on_ui(), Err(Error::Cancelled));
    grant.mark_revoked();
    fence.close();
    let check = grant.clone();
    let drain = fence.close();
    thread::spawn(move || {
        check.mark_revoked().wait_drained(Instant::now()).unwrap();
        drain.wait_on_worker(Instant::now()).unwrap();
    })
    .join()
    .unwrap();
    drop(send);
    assert_eq!(grant.counts().cancelled_queued, 0);
    let (grant, _fence, mut send, _recv) = fixture();
    grant.mark_revoked();
    assert_eq!(send.start_on_ui(), Err(Error::Admission));
    assert_eq!(grant.counts().running, 0);
    let (grant, fence, mut send, _recv) = fixture();
    fence.close();
    assert_eq!(send.start_on_ui(), Err(Error::Admission));
    assert_eq!(grant.counts().running, 0);
}
#[test]
fn wrong_thread_and_duplicate_callbacks_cannot_start_or_publish_twice() {
    let (grant, _fence, send, recv) = fixture();
    let mut send = thread::spawn(move || {
        let mut send = send;
        assert_eq!(send.start_on_ui(), Err(Error::Admission));
        send
    })
    .join()
    .unwrap();
    assert_eq!(send.start_on_ui(), Err(Error::AlreadyStarted));
    drop(recv);
    drop(send);
    assert_eq!(grant.counts().running, 0);
    let (grant, _fence, mut send, mut recv) = fixture();
    send.start_on_ui().unwrap();
    assert_eq!(send.start_on_ui(), Err(Error::AlreadyStarted));
    let mut send = thread::spawn(move || {
        assert_eq!(send.finish_on_ui(), Err(Error::WrongThread));
        send
    })
    .join()
    .unwrap();
    send.finish_on_ui().unwrap();
    assert_eq!(send.finish_on_ui(), Err(Error::NotRunning));
    drop(recv.try_take().unwrap());
    assert_eq!(grant.counts().running, 0);
}
#[test]
fn abandonment_racing_ui_publication_releases_without_destroying_retained_producer() {
    for _ in 0..64 {
        let (grant, _fence, mut send, recv) = fixture();
        send.start_on_ui().unwrap();
        let barrier = Arc::new(std::sync::Barrier::new(2));
        let worker = barrier.clone();
        let cancel = thread::spawn(move || {
            worker.wait();
            drop(recv);
        });
        barrier.wait();
        send.finish_on_ui().unwrap();
        cancel.join().unwrap();
        assert_eq!(grant.counts().running, 0);
        drop(send);
        assert_eq!(grant.counts().running, 0);
    }
}
#[test]
fn every_abandonment_phase_quiesces_without_any_future_native_queue_or_capture_access() {
    for phase in 0..3 {
        let (grant, fence, mut send, recv) = fixture();
        send.start_on_ui().unwrap();
        let retired = grant.mark_revoked();
        let closed = fence.close();
        match phase {
            0 => {
                drop(recv);
                assert_eq!(grant.counts().running, 1);
                send.finish_on_ui().unwrap();
            }
            1 => send
                .finish_recording(|| {
                    thread::spawn(move || drop(recv)).join().unwrap();
                })
                .unwrap(),
            _ => {
                send.finish_on_ui().unwrap();
                assert_eq!(grant.counts().running, 1);
                drop(recv);
            }
        }
        assert_eq!(grant.counts().running, 0);
        thread::spawn(move || {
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
        // Represents a map-held native Context with no future poll/prune/GC.
        std::hint::black_box(&send);
    }
}
