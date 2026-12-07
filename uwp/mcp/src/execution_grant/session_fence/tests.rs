use super::*;
use std::sync::Barrier;
fn open_worker(fence: &Fence) -> Result<(), Error> {
    fence.prepare_reopen_on_worker()?.open_on_worker()
}
fn opened() -> Fence {
    let fence = Fence::new(thread::current().id());
    let worker = fence.clone();
    thread::spawn(move || open_worker(&worker))
        .join()
        .unwrap()
        .unwrap();
    fence
}
#[test]
fn queued_tickets_never_hold_drain_or_revive_after_reopen() {
    let fence = opened();
    let ticket = fence.ticket().unwrap();
    let drain = fence.close();
    assert_eq!(
        thread::spawn(move || drain.wait_on_worker(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
    let worker = fence.clone();
    thread::spawn(move || open_worker(&worker))
        .join()
        .unwrap()
        .unwrap();
    assert!(matches!(ticket.try_start_on_ui(), Err(Error::Closed)));
    assert!(fence.ticket().unwrap().try_start_on_ui().is_ok());
}
#[test]
fn started_execution_blocks_reopen_and_worker_drain_until_actual_release() {
    let fence = opened();
    let execution = fence.ticket().unwrap().try_start_on_ui().unwrap();
    let drain = fence.close();
    assert!(execution.is_cancelled());
    let retry = drain.clone();
    assert_eq!(
        thread::spawn(move || drain.wait_on_worker(Instant::now()))
            .join()
            .unwrap(),
        Err(DrainError::TimedOut { running: 1 })
    );
    let worker = fence.clone();
    assert_eq!(
        thread::spawn(move || open_worker(&worker)).join().unwrap(),
        Err(Error::Busy)
    );
    drop(execution);
    assert_eq!(
        thread::spawn(move || retry.wait_on_worker(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
}
#[test]
fn real_ui_identity_is_required_and_ui_wait_or_worker_io_is_rejected() {
    let fence = opened();
    let ticket = fence.ticket().unwrap();
    assert!(matches!(
        thread::spawn(move || ticket.try_start_on_ui())
            .join()
            .unwrap(),
        Err(Error::WrongThread)
    ));
    assert_eq!(open_worker(&fence), Err(Error::WrongThread));
    assert!(matches!(
        fence.begin_operation_on_worker(),
        Err(Error::WrongThread)
    ));
    assert_eq!(
        fence.close().wait_on_worker(Instant::now()),
        Err(DrainError::UiThread)
    );
}
#[test]
fn admitted_worker_write_cannot_overlap_a_new_generation() {
    let fence = opened();
    let worker = fence.clone();
    let operation = thread::spawn(move || worker.begin_operation_on_worker())
        .join()
        .unwrap()
        .unwrap();
    let drain = fence.close();
    let actor = fence.clone();
    assert_eq!(
        thread::spawn(move || open_worker(&actor)).join().unwrap(),
        Err(Error::Busy)
    );
    drop(operation);
    let actor = fence.clone();
    thread::spawn(move || open_worker(&actor))
        .join()
        .unwrap()
        .unwrap();
    let current = fence.ticket().unwrap().try_start_on_ui().unwrap();
    // Old drain does not wait for a new generation's unrelated execution.
    assert_eq!(
        thread::spawn(move || drain.wait_on_worker(Instant::now()))
            .join()
            .unwrap(),
        Ok(())
    );
    drop(current);
}
#[test]
fn concurrent_close_and_worker_start_always_drains_an_admitted_operation() {
    for _ in 0..32 {
        let fence = opened();
        let barrier = Arc::new(Barrier::new(2));
        let actor = fence.clone();
        let release = barrier.clone();
        let worker = thread::spawn(move || {
            release.wait();
            actor.begin_operation_on_worker()
        });
        barrier.wait();
        let drain = fence.close();
        match worker.join().unwrap() {
            Ok(operation) => {
                assert!(operation.is_cancelled());
                drop(operation);
            }
            Err(error) => assert_eq!(error, Error::Closed),
        }
        assert_eq!(
            thread::spawn(move || drain.wait_on_worker(Instant::now()))
                .join()
                .unwrap(),
            Ok(())
        );
    }
}

#[test]
fn newer_no_ai_close_invalidates_policy_checked_reopen_even_when_already_closed() {
    let fence = Fence::new(thread::current().id());
    let no_ai = Arc::new(std::sync::atomic::AtomicBool::new(false));
    let checked = Arc::new(Barrier::new(2));
    let resume = Arc::new(Barrier::new(2));
    let actor = fence.clone();
    let setting = no_ai.clone();
    let reached = checked.clone();
    let released = resume.clone();
    let worker = thread::spawn(move || {
        let reopen = actor.prepare_reopen_on_worker().unwrap();
        assert!(!setting.load(Ordering::Acquire)); // authoritative policy check
        reached.wait();
        released.wait();
        reopen.open_on_worker()
    });
    checked.wait();
    no_ai.store(true, Ordering::Release);
    fence.close(); // closed already, but this new close MUST change version
    resume.wait();
    assert_eq!(worker.join().unwrap(), Err(Error::Stale));
    assert!(fence.is_closed());
    assert!(matches!(fence.ticket(), Err(Error::Closed)));
}

#[test]
fn repeated_close_does_not_report_old_running_execution_as_drained() {
    let fence = opened();
    let execution = fence.ticket().unwrap().try_start_on_ui().unwrap();
    let first = fence.close();
    fence.close();
    assert_eq!(
        thread::spawn(move || first.wait_on_worker(Instant::now()))
            .join()
            .unwrap(),
        Err(DrainError::TimedOut { running: 1 })
    );
    drop(execution);
}

#[test]
fn close_version_exhaustion_fails_permanently_closed_without_wrap() {
    let fence = Fence::new(thread::current().id());
    fence.0.state.store(CLOSED | CLOSE_MASK, Ordering::Release);
    fence.close();
    fence.close();
    assert!(fence.is_closed());
    let actor = fence.clone();
    assert!(matches!(
        thread::spawn(move || actor.prepare_reopen_on_worker())
            .join()
            .unwrap(),
        Err(Error::Exhausted)
    ));
}
