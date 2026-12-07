//! Append to preparation_runtime.rs plus the actual PreparedSelection/static
//! and prepared_play_owner/current/discard source blocks. Only those blocks'
//! outer UWP cfgs are removed in the host harness; their bodies are unchanged.

fn prepared_abi_fixture(
    flow: Option<Arc<preparation_gate::ReadLease>>,
    generation: u64,
) -> (
    horizon_uwp_mcp::execution_grant::Grant<ContinuationAuthorization>,
    horizon_uwp_mcp::execution_grant::session_fence::Fence,
    Arc<preparation_gate::ReadLease>,
    *const c_void,
) {
    use preparation::*;
    assert!(PREPARED_SESSION.lock().unwrap().is_none());
    let (grant, session, gate) = continuation_fixture();
    let flow = flow.unwrap_or_else(|| gate.try_read().unwrap());
    let _scope = Scope::enter_captured(Some(flow.clone())).unwrap();
    let native = Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        flow.clone(),
    )
    .unwrap()
    .into_native_context()
    .unwrap();
    PLAY_CHOICE.with(|slot| {
        slot.replace(Some(FixtureChoice {
            flow: Arc::as_ptr(&flow) as usize,
            generation,
            choice: 1,
            owner: Some(native as usize),
            consumed: false,
        }))
    });
    let (_, owner) = take_menu_choice(generation).unwrap().unwrap();
    PLAY_CHOICE.with(|slot| slot.take());
    *PREPARED_SESSION.lock().unwrap() = Some(PreparedSelection {
        selection: xaml_pregame::Selection,
        flow: Some(flow.clone()),
        play: Some(PreparedPlay::new(owner.unwrap())),
    });
    (grant, session, flow, native)
}

#[test]
fn prepared_abi_guard_denies_missing_busy_and_foreign_but_preserves_confirmed_local() {
    use preparation::*;
    let (grant, session, gate) = continuation_fixture();
    let flow = gate.try_read().unwrap();
    let pointer = Arc::as_ptr(&flow).cast();
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_current(pointer, std::ptr::null()) },
        0
    );
    *PREPARED_SESSION.lock().unwrap() = Some(PreparedSelection {
        selection: xaml_pregame::Selection,
        flow: Some(flow.clone()),
        play: None,
    });
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_current(pointer, std::ptr::null()) },
        1
    );
    let held = PREPARED_SESSION.lock().unwrap();
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_current(pointer, std::ptr::null()) },
        0
    );
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_discard(pointer, std::ptr::null()) },
        -1
    );
    drop(held);
    Continuation::start_on_ui(
        grant.try_admit().unwrap(),
        session.ticket().unwrap(),
        flow.clone(),
    )
    .unwrap()
    .with_native_context(|| {
        let borrowed = horizon_uwp_continuation_context_borrow();
        assert_eq!(
            unsafe { horizon_uwp_mcp_prepared_play_current(pointer, borrowed) },
            0
        );
        assert_eq!(
            unsafe { horizon_uwp_mcp_prepared_play_discard(pointer, borrowed) },
            -1
        );
    })
    .unwrap();
    PREPARED_SESSION.lock().unwrap().take();
}

#[test]
fn prepared_abi_exact_cancelled_discard_retires_slot_but_not_actual_callback_owner() {
    use preparation::*;
    let (grant, session, flow, _) = prepared_abi_fixture(None, 101);
    let pointer = Arc::as_ptr(&flow).cast();
    let mut native = std::ptr::null();
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_owner(pointer, &mut native) },
        1
    );
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_current(pointer, native) },
        0,
        "missing installed context denies before UI effects"
    );
    let mut previous = std::ptr::null_mut();
    assert_eq!(
        unsafe { horizon_uwp_continuation_context_push(native, &mut previous) },
        1
    );
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_current(pointer, native) },
        1
    );
    let (foreign, _, _) = continuation_fixture();
    Continuation::start_on_ui(
        foreign.try_admit().unwrap(),
        session.ticket().unwrap(),
        flow.clone(),
    )
    .unwrap()
    .with_native_context(|| {
        let borrowed = horizon_uwp_continuation_context_borrow();
        assert_eq!(
            unsafe { horizon_uwp_mcp_prepared_play_current(pointer, borrowed) },
            0
        );
        assert_eq!(
            unsafe { horizon_uwp_mcp_prepared_play_discard(pointer, borrowed) },
            -1
        );
        assert!(PREPARED_SESSION.lock().unwrap().is_some());
    })
    .unwrap();
    session.close();
    grant.mark_revoked();
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_current(pointer, native) },
        0
    );
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_discard(pointer, native) },
        1
    );
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_discard(pointer, native) },
        0
    );
    assert_eq!(
        grant.counts().running,
        1,
        "actual cancelled callback still owns terminal lifetime"
    );
    unsafe {
        horizon_uwp_continuation_context_pop(previous);
    }
    assert_eq!(grant.counts().running, 0);
}

#[test]
fn prepared_abi_rejects_untransferred_reused_generation_and_stale_root() {
    use preparation::*;
    let (old, _, flow, original) = prepared_abi_fixture(None, 201);
    let pointer = Arc::as_ptr(&flow).cast();
    let native = unsafe { horizon_uwp_mcp_continuation_retain(original) };
    let mut previous = std::ptr::null_mut();
    assert_eq!(
        unsafe { horizon_uwp_continuation_context_push(native, &mut previous) },
        1
    );
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_current(pointer, native) },
        0
    );
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_discard(pointer, native) },
        -1
    );
    let reused = unsafe { horizon_uwp_mcp_continuation_retain(native) };
    let scope = Scope::enter_captured(Some(flow.clone())).unwrap();
    PLAY_CHOICE.with(|slot| {
        slot.replace(Some(FixtureChoice {
            flow: pointer as usize,
            generation: 202,
            choice: 1,
            owner: Some(reused as usize),
            consumed: false,
        }))
    });
    assert!(
        take_menu_choice(202).is_err(),
        "one admitted compound root cannot bind a later Play generation"
    );
    PLAY_CHOICE.with(|slot| slot.take());
    drop(scope);
    PREPARED_SESSION.lock().unwrap().take();
    let (fresh, _, _, _) = prepared_abi_fixture(Some(flow.clone()), 203);
    let mut fresh_owner = std::ptr::null();
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_owner(pointer, &mut fresh_owner) },
        1
    );
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_discard(pointer, native) },
        -1,
        "same preparation group does not let an old root clear a newer generation"
    );
    assert!(PREPARED_SESSION.lock().unwrap().is_some());
    PREPARED_SESSION.lock().unwrap().take();
    unsafe {
        horizon_uwp_mcp_continuation_release(fresh_owner);
        horizon_uwp_continuation_context_pop(previous);
    }
    assert_eq!(old.counts().running, 0);
    assert_eq!(fresh.counts().running, 0);
}

#[test]
fn prepared_abi_discard_after_engine_takes_slot_does_not_retire_running_engine() {
    use preparation::*;
    let (grant, _, flow, _) = prepared_abi_fixture(None, 301);
    let pointer = Arc::as_ptr(&flow).cast();
    let mut native = std::ptr::null();
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_owner(pointer, &mut native) },
        1
    );
    let mut previous = std::ptr::null_mut();
    assert_eq!(
        unsafe { horizon_uwp_continuation_context_push(native, &mut previous) },
        1
    );
    let engine = PREPARED_SESSION.lock().unwrap().take().unwrap();
    grant.mark_revoked();
    assert_eq!(
        unsafe { horizon_uwp_mcp_prepared_play_discard(pointer, native) },
        0
    );
    unsafe {
        horizon_uwp_continuation_context_pop(previous);
    }
    assert_eq!(
        grant.counts().running,
        1,
        "the consumed engine selection independently pins its original owner"
    );
    drop(engine);
    assert_eq!(grant.counts().running, 0);
}
