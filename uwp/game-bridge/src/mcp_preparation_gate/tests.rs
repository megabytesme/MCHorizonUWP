use super::*;
#[test]
fn destructive_close_and_local_play_have_one_atomic_winner() {
    let gate = Gate::new();
    let writer = gate.close_for_write().unwrap();
    let play = gate.clone();
    assert!(
        thread::spawn(move || play.try_read().is_err())
            .join()
            .unwrap()
    );
    assert_eq!(
        writer.wait_on_worker(Instant::now(), thread::current().id()),
        Err(Error::UiThread)
    );
    drop(writer);
    assert!(
        gate.try_read().is_err(),
        "dropped pending intent cannot restore startup"
    );
    let writer = gate.close_for_write().unwrap();
    writer.reopen().unwrap();
    let game = gate.try_read().unwrap();
    let writer = gate.close_for_write().unwrap();
    assert!(!game.is_current());
    let ui = thread::current().id();
    let writer = thread::spawn(move || {
        assert_eq!(
            writer.wait_on_worker(Instant::now(), ui),
            Err(Error::Pending { owners: 1 })
        );
        writer
    })
    .join()
    .unwrap();
    drop(game);
    thread::spawn(move || {
        writer.wait_on_worker(Instant::now(), ui).unwrap();
        writer.reopen().unwrap();
    })
    .join()
    .unwrap();
    assert!(gate.try_read().unwrap().is_current());
}
#[test]
fn cancelled_preparation_retains_background_store_and_posted_ui_owners_until_actual_retirement() {
    let gate = Gate::new();
    let preparation = gate.try_read().unwrap();
    let account_worker = preparation.clone();
    let posted_ui = preparation.clone();
    let writer = gate.close_for_write().unwrap();
    drop(preparation);
    let ui = thread::current().id();
    let writer = thread::spawn(move || {
        assert_eq!(
            writer.wait_on_worker(Instant::now(), ui),
            Err(Error::Pending { owners: 1 })
        );
        writer
    })
    .join()
    .unwrap();
    assert!(!account_worker.is_current());
    drop(account_worker);
    let writer = thread::spawn(move || {
        assert_eq!(
            writer.wait_on_worker(Instant::now(), ui),
            Err(Error::Pending { owners: 1 })
        );
        writer
    })
    .join()
    .unwrap();
    drop(posted_ui);
    thread::spawn(move || writer.wait_on_worker(Instant::now(), ui).unwrap())
        .join()
        .unwrap();
    assert!(gate.is_closed());
}
#[test]
fn timeout_retry_cannot_acknowledge_or_reopen_until_old_flow_drops() {
    let gate = Gate::new();
    let flow = gate.try_read().unwrap();
    let ui = thread::current().id();
    let writer = gate.close_for_write().unwrap();
    thread::spawn(move || {
        assert!(writer.wait_on_worker(Instant::now(), ui).is_err());
    })
    .join()
    .unwrap();
    let retry = gate.close_for_write().unwrap();
    assert!(gate.try_read().is_err());
    drop(flow);
    thread::spawn(move || retry.wait_on_worker(Instant::now(), ui).unwrap())
        .join()
        .unwrap();
    assert!(gate.is_closed());
}
#[test]
fn failed_mutation_and_epoch_exhaustion_never_reopen() {
    let gate = Gate::new();
    let writer = gate.close_for_write().unwrap();
    writer.fail_closed();
    assert_eq!(writer.reopen(), Err(Error::Closed));
    assert!(gate.try_read().is_err());
    assert!(gate.close_for_write().is_err());
    let exhausted = Gate::new();
    exhausted.state.store(EPOCH_MASK, Ordering::Release);
    assert!(matches!(exhausted.close_for_write(), Err(Error::Exhausted)));
    assert!(exhausted.try_read().is_err());
}
#[test]
fn concurrent_read_and_close_never_admit_a_flow_outside_writer_drain() {
    for _ in 0..64 {
        let gate = Gate::new();
        let barrier = Arc::new(std::sync::Barrier::new(2));
        let actor = gate.clone();
        let ready = barrier.clone();
        let reader = thread::spawn(move || {
            ready.wait();
            actor.try_read()
        });
        barrier.wait();
        let writer = gate.close_for_write().unwrap();
        let flow = reader.join().unwrap().ok();
        assert!(gate.try_read().is_err());
        let ui = thread::current().id();
        let writer = thread::spawn(move || {
            let result = writer.wait_on_worker(Instant::now(), ui);
            (writer, result)
        })
        .join()
        .unwrap();
        assert_eq!(writer.1.is_ok(), flow.is_none());
        drop(flow);
        thread::spawn(move || writer.0.wait_on_worker(Instant::now(), ui).unwrap())
            .join()
            .unwrap();
    }
}
