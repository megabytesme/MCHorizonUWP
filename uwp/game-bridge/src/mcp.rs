//! Native MCP connection entry point. Runs only on the listener's worker threads.
//!
//! This early diagnostic does not assert that a game command has executed.
//! Gameplay integration and live graphics instrumentation are separate work.
#[cfg(target_vendor = "uwp")]
use horizon_uwp_mcp::CredentialLocker;
#[cfg(target_vendor = "uwp")]
use horizon_uwp_mcp::execution_grant::session_fence::{Fence, Reopen};
use horizon_uwp_mcp::{
    SecretStore,
    http::{Request, Response},
    oauth::{ExecutionBatch, ExecutionRegistry, OAuth, Principal, Scopes},
    protocol::{Fault, Tools, text_result},
    router::{Backend, Router},
    transport::response_lifetime::ResponseLifetime,
};
#[cfg(target_vendor = "uwp")]
use horizon_uwp_oauth_transactions::native::NativeRecordStore;
use horizon_uwp_oauth_transactions::{
    Journal, Kind, Mutation, RecordStore, Snapshot, TransactionalPersistence,
};
use serde_json::{Value, json};
#[cfg(all(target_vendor = "uwp", feature = "mcp"))]
#[path = "mcp_launcher.rs"]
mod launcher;
#[cfg(any(target_vendor = "uwp", test))]
#[path = "mcp_no_ai.rs"]
mod no_ai_policy;
#[cfg(target_vendor = "uwp")]
#[path = "mcp_preparation.rs"]
pub(crate) mod preparation;
#[cfg(any(target_vendor = "uwp", test))]
#[path = "mcp_preparation_gate.rs"]
pub(crate) mod preparation_gate;
#[cfg(target_vendor = "uwp")]
#[path = "mcp_scoped_launcher.rs"]
mod scoped_launcher;
#[cfg(target_vendor = "uwp")]
#[path = "mcp_scoped_play.rs"]
mod scoped_play;
#[cfg(target_vendor = "uwp")]
#[path = "mcp_scoped_play_native.rs"]
mod scoped_play_native;
#[cfg(target_vendor = "uwp")]
#[path = "mcp_scoped_play_route.rs"]
mod scoped_play_route;
#[cfg(any(target_vendor = "uwp", test))]
#[path = "mcp_scoped_snapshot.rs"]
mod scoped_snapshot;
#[path = "mcp_static_labels.rs"]
mod static_labels;
use std::{
    io::{BufRead, BufReader, Read, Seek, SeekFrom},
    path::PathBuf,
    sync::{
        OnceLock,
        atomic::{AtomicBool, AtomicU8, AtomicU32, AtomicUsize, Ordering},
    },
};

// Independent of the render/event thread so a blocked renderer cannot block status.
static PHASE: AtomicU8 = AtomicU8::new(0);
static TRACE: OnceLock<PathBuf> = OnceLock::new();
static TRACE_ID: OnceLock<String> = OnceLock::new();
static HEARTBEAT: AtomicU32 = AtomicU32::new(0);
static GAME_READY: AtomicBool = AtomicBool::new(false);
static REVOKED: AtomicBool = AtomicBool::new(false);
static ENABLED: AtomicBool = AtomicBool::new(false);
static GAME_NO_AI: AtomicBool = AtomicBool::new(false);
#[cfg(target_vendor = "uwp")]
static GAME_NO_AI_SAMPLE: no_ai_policy::GameSample = no_ai_policy::GameSample::new();
#[cfg(target_vendor = "uwp")]
thread_local! {
    static GAME_NO_AI_TOKEN: std::cell::Cell<Option<no_ai_policy::GameToken>> = const { std::cell::Cell::new(None) };
}
static GENERATION: AtomicU32 = AtomicU32::new(0);
static GAME_CALLS: AtomicUsize = AtomicUsize::new(0);
fn control_enabled() -> bool {
    let enabled = ENABLED.load(Ordering::Acquire);
    #[cfg(target_vendor = "uwp")]
    if SCOPED_LAUNCHER_ENABLED {
        return enabled
            && preparation::horizon_uwp_mcp_preparation_closed() == 0
            && SCOPED_UI_FENCE
                .get()
                .is_some_and(|fence| !fence.is_closed());
    }
    enabled
}
// Keep production opt-in disabled until the NoAI startup/lifecycle and native
// permit/response path has independent end-to-end qualification.
const SCOPED_LAUNCHER_ENABLED: bool = false;
// Independent default-off grant for the single synchronous renderer action.
// Enabling the snapshot pilot alone must not expose launcher management.
const SCOPED_LAUNCHER_MANAGE_ENABLED: bool = false;
// Keep the compound Play route off until actual target execution is qualified.
const SCOPED_LAUNCHER_PLAY_ENABLED: bool = false;
// An inactive game sample is not a reservation against future local Play or
// account/choice continuations. Keep destructive opt-in blocked until those
// actual consumers participate in the exclusive lease protocol.
const SCOPED_DESTRUCTIVE_READY: bool = false;
#[cfg(target_vendor = "uwp")]
static SCOPED_UI_FENCE: OnceLock<Fence> = OnceLock::new();
#[cfg(target_vendor = "uwp")]
static SCOPED_UI_REGISTRATION_FAILED: AtomicBool = AtomicBool::new(false);
#[cfg(target_vendor = "uwp")]
static SCOPED_SETTINGS_POLICY: no_ai_policy::Policy = no_ai_policy::Policy::new();
#[cfg(target_vendor = "uwp")]
static SCOPED_SETTINGS_KNOWN: AtomicBool = AtomicBool::new(false);
#[cfg(target_vendor = "uwp")]
static SCOPED_ACTIVATION_PENDING: AtomicBool = AtomicBool::new(false);

/// Atomic-only fence for UI/game lifecycle calls. No router, registry, queue,
/// storage, or native listener lock is touched. Production opt-in remains off.
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_close_fast() {
    if !SCOPED_LAUNCHER_ENABLED {
        return;
    }
    ENABLED.store(false, Ordering::Release);
    REVOKED.store(true, Ordering::Release);
    GAME_READY.store(false, Ordering::Release);
    if let Some(fence) = SCOPED_UI_FENCE.get() {
        fence.close();
    }
}
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_scoped_mode() -> i32 {
    i32::from(SCOPED_LAUNCHER_ENABLED)
}
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_scoped_active() -> i32 {
    i32::from(scoped_snapshot_allowed())
}

#[cfg(target_vendor = "uwp")]
struct Activation {
    reopen: Option<Reopen>,
}
#[cfg(target_vendor = "uwp")]
impl Drop for Activation {
    fn drop(&mut self) {
        SCOPED_ACTIVATION_PENDING.store(false, Ordering::Release);
    }
}
/// Worker-only, after the previous listener has stopped. Captures a reopen
/// version BEFORE reading settings/protected startup policy. On 1, out owns a
/// ticket which must be consumed by activate_checked or discard_activation.
/// With dormant opt-in, out is null and existing legacy activation is preserved.
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_prepare_activation(
    root: *const u16,
    len: usize,
    out: *mut *mut std::ffi::c_void,
) -> i32 {
    if out.is_null() {
        return -1;
    }
    unsafe {
        *out = std::ptr::null_mut();
    }
    if !SCOPED_LAUNCHER_ENABLED {
        return 1;
    }
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let Some(fence) = SCOPED_UI_FENCE.get() else {
            return -1;
        };
        if fence.ui_thread() == std::thread::current().id() {
            return -3;
        }
        horizon_uwp_mcp_close_fast();
        if oauth_host()
            .shutdown_checked(std::time::Instant::now() + std::time::Duration::from_secs(2))
            .is_err()
        {
            return -1;
        }
        if SCOPED_ACTIVATION_PENDING
            .compare_exchange(false, true, Ordering::AcqRel, Ordering::Acquire)
            .is_err()
        {
            return -1;
        }
        let mut activation = Activation { reopen: None };
        activation.reopen = match fence.prepare_reopen_on_worker() {
            Ok(ticket) => Some(ticket),
            Err(_) => return -1,
        };
        let settings = unsafe { horizon_uwp_mcp_prepare_settings(root, len) };
        if settings != 1 {
            return settings;
        }
        unsafe {
            *out = Box::into_raw(Box::new(activation)).cast();
        }
        1
    }));
    result.unwrap_or_else(|_| {
        horizon_uwp_mcp_close_fast();
        oauth_host().failed.store(true, Ordering::Release);
        -2
    })
}
/// # Safety
/// Nonnull ticket is a live, unique accepted prepare_activation result, consumed
/// exactly once here or by discard_activation, only on a worker.
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_discard_activation(ticket: *mut std::ffi::c_void) {
    if !ticket.is_null() {
        drop(unsafe { Box::from_raw(ticket.cast::<Activation>()) });
    }
}
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_activate_checked(ticket: *mut std::ffi::c_void) -> i32 {
    if !SCOPED_LAUNCHER_ENABLED {
        horizon_uwp_mcp_activate();
        return 1;
    }
    if ticket.is_null() {
        horizon_uwp_mcp_close_fast();
        return -1;
    }
    let mut activation = unsafe { Box::from_raw(ticket.cast::<Activation>()) };
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        if GAME_NO_AI.load(Ordering::Acquire)
            || preparation::horizon_uwp_mcp_preparation_closed() != 0
            || !SCOPED_SETTINGS_KNOWN.load(Ordering::Acquire)
            || SCOPED_UI_REGISTRATION_FAILED.load(Ordering::Acquire)
            || oauth_host().failed.load(Ordering::Acquire)
        {
            return -1;
        }
        let Some(ticket) = activation.reopen.take() else {
            return -1;
        };
        if ticket.open_on_worker().is_err() {
            return -1;
        }
        // A later UI close may race this store, so every admission also checks
        // the same fence. Native will reconcile its desired state after return.
        ENABLED.store(true, Ordering::Release);
        1
    }));
    let status = result.unwrap_or_else(|_| {
        oauth_host().failed.store(true, Ordering::Release);
        -2
    });
    if status != 1 {
        horizon_uwp_mcp_close_fast();
    }
    status
}

#[cfg(target_vendor = "uwp")]
fn scoped_snapshot_allowed() -> bool {
    SCOPED_LAUNCHER_ENABLED
        && control_enabled()
        && !GAME_NO_AI.load(Ordering::Acquire)
        && SCOPED_SETTINGS_KNOWN.load(Ordering::Acquire)
        && !SCOPED_UI_REGISTRATION_FAILED.load(Ordering::Acquire)
        && SCOPED_UI_FENCE
            .get()
            .is_some_and(|fence| !fence.is_closed())
}

#[cfg(target_vendor = "uwp")]
fn scoped_launcher_action_allowed() -> bool {
    SCOPED_LAUNCHER_ENABLED
        && SCOPED_LAUNCHER_MANAGE_ENABLED
        && control_enabled()
        && !GAME_NO_AI.load(Ordering::Acquire)
        && SCOPED_SETTINGS_KNOWN.load(Ordering::Acquire)
        && !SCOPED_UI_REGISTRATION_FAILED.load(Ordering::Acquire)
        && SCOPED_UI_FENCE
            .get()
            .is_some_and(|fence| !fence.is_closed())
}

#[cfg(target_vendor = "uwp")]
fn scoped_launcher_play_allowed() -> bool {
    SCOPED_LAUNCHER_PLAY_ENABLED && scoped_launcher_action_allowed()
}

#[cfg(target_vendor = "uwp")]
fn prepare_scoped_settings(root: &std::path::Path) -> i32 {
    if !SCOPED_LAUNCHER_ENABLED {
        return 1;
    }
    let Some(fence) = SCOPED_UI_FENCE.get() else {
        return -1;
    };
    if fence.ui_thread() == std::thread::current().id() {
        fence.close();
        SCOPED_SETTINGS_KNOWN.store(false, Ordering::Release);
        return -3;
    }
    match SCOPED_SETTINGS_POLICY.prepare(root, horizon_core::no_ai::parse) {
        Ok(no_ai) => {
            let no_ai = no_ai || GAME_NO_AI_SAMPLE.denies_ai();
            // Publish policy before close version: a worker's fresh reopen
            // ticket must observe this policy or a newer authorized change.
            let previous = GAME_NO_AI.swap(no_ai, Ordering::AcqRel);
            if no_ai
                && (!previous
                    || !fence.is_closed()
                    || SCOPED_ACTIVATION_PENDING.load(Ordering::Acquire))
            {
                fence.close();
            }
            SCOPED_SETTINGS_KNOWN.store(true, Ordering::Release);
            if no_ai { 0 } else { 1 }
        }
        Err(_) => {
            GAME_NO_AI.store(true, Ordering::Release);
            let known = SCOPED_SETTINGS_KNOWN.swap(false, Ordering::AcqRel);
            if known || !fence.is_closed() || SCOPED_ACTIVATION_PENDING.load(Ordering::Acquire) {
                fence.close();
            }
            -1
        }
    }
}
/// Worker-side explicit settings directory, shared with game prepare. Returns
/// 1 allowed, 0 NoAI, negative inaccessible/malformed/mismatched/incorrect thread.
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_prepare_settings(root: *const u16, len: usize) -> i32 {
    if !SCOPED_LAUNCHER_ENABLED {
        return 1;
    }
    let result = std::panic::catch_unwind(|| {
        use std::os::windows::ffi::OsStringExt;
        if root.is_null() || len == 0 || len > 32768 {
            return -1;
        }
        let root = unsafe { std::slice::from_raw_parts(root, len) };
        prepare_scoped_settings(&std::path::PathBuf::from(std::ffi::OsString::from_wide(
            root,
        )))
    });
    let status = result.unwrap_or_else(|_| {
        GAME_NO_AI.store(true, Ordering::Release);
        SCOPED_SETTINGS_KNOWN.store(false, Ordering::Release);
        if let Some(fence) = SCOPED_UI_FENCE.get() {
            if !fence.is_closed() {
                fence.close();
            }
        }
        -2
    });
    if status < 0 {
        GAME_NO_AI.store(true, Ordering::Release);
        SCOPED_SETTINGS_KNOWN.store(false, Ordering::Release);
        if let Some(fence) = SCOPED_UI_FENCE.get() {
            if !fence.is_closed() || SCOPED_ACTIVATION_PENDING.load(Ordering::Acquire) {
                fence.close();
            }
        }
    }
    status
}
#[cfg(target_vendor = "uwp")]
pub(crate) fn report_game_settings_dir(root: &std::path::Path) {
    // The current UWP Options pipeline has no --player-dir override; settings
    // are under game_dir, while HORIZON_HOME changes logs only. Rebinding the
    // native startup path here permanently fails closed for this process.
    let _ = prepare_scoped_settings(root);
}

/// Native XAML calls this only after dispatcher HasThreadAccess succeeds. No
/// router, registry, or storage lock is touched on UI. A conflicting thread
/// fails permanently closed for this process. This does not enable scoped tools.
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_register_ui_thread() -> i32 {
    let result = std::panic::catch_unwind(|| {
        let current = std::thread::current().id();
        let fence = SCOPED_UI_FENCE.get_or_init(|| Fence::new(current));
        if SCOPED_UI_REGISTRATION_FAILED.load(Ordering::Acquire) || fence.ui_thread() != current {
            fence.close();
            SCOPED_UI_REGISTRATION_FAILED.store(true, Ordering::Release);
            ENABLED.store(false, Ordering::Release);
            -1
        } else {
            1
        }
    });
    result.unwrap_or_else(|_| {
        if let Some(fence) = SCOPED_UI_FENCE.get() {
            fence.close();
        }
        SCOPED_UI_REGISTRATION_FAILED.store(true, Ordering::Release);
        ENABLED.store(false, Ordering::Release);
        -2
    })
}

#[cfg(any(target_vendor = "uwp", test))]
struct GameCallSlot;
#[cfg(any(target_vendor = "uwp", test))]
impl GameCallSlot {
    fn acquire() -> Option<Self> {
        GAME_CALLS
            .fetch_update(Ordering::AcqRel, Ordering::Acquire, |n| {
                (n < 3).then_some(n + 1)
            })
            .ok()
            .map(|_| Self)
    }
}
#[cfg(any(target_vendor = "uwp", test))]
fn scoped_snapshot_slot() -> Result<GameCallSlot, Fault> {
    GameCallSlot::acquire()
        .ok_or_else(|| Fault::new(503, -32000, "Scoped snapshot admission is busy"))
}
#[cfg(any(target_vendor = "uwp", test))]
impl Drop for GameCallSlot {
    fn drop(&mut self) {
        GAME_CALLS.fetch_sub(1, Ordering::AcqRel);
    }
}
static CLOCK: OnceLock<std::time::Instant> = OnceLock::new();

#[cfg(any(target_vendor = "uwp", test))]
#[allow(dead_code)]
#[path = "../../../crates/horizon-ctl/src/commands.rs"]
mod commands;

#[cfg(any(target_vendor = "uwp", test))]
struct Work {
    line: String,
    reply: std::sync::mpsc::Sender<String>,
    deadline: std::time::Instant,
    generation: u32,
    principal: Option<Principal>,
    controls: bool,
    cancelled: std::sync::Arc<AtomicBool>,
}
#[cfg(any(target_vendor = "uwp", test))]
fn queue() -> &'static std::sync::Mutex<std::collections::VecDeque<Work>> {
    static QUEUE: OnceLock<std::sync::Mutex<std::collections::VecDeque<Work>>> = OnceLock::new();
    QUEUE.get_or_init(|| std::sync::Mutex::new(std::collections::VecDeque::new()))
}

#[cfg(any(target_vendor = "uwp", test))]
const GAME_TOOLS: &[&str] = &[
    "wait_ready",
    "hello",
    "state",
    "status",
    "screen",
    "inventory",
    "looking_at",
    "entities",
    "block",
    "light",
    "blocks",
    "find_block",
    "ui",
    "messages",
    "narration",
    "screenshot",
    "move",
    "jump",
    "look",
    "turn",
    "look_at",
    "look_at_block",
    "look_at_entity",
    "goto",
    "break",
    "place",
    "interact",
    "attack",
    "select",
    "click_slot",
    "close",
    "open_inventory",
    "pause",
    "resume",
    "open",
    "click",
    "set",
    "type",
    "options",
    "options_get",
    "options_set",
    "mouse_move",
    "click_button",
    // Experimental until physical/simulated input ownership is qualified.
    #[cfg(feature = "mcp-input-test")]
    "key",
    #[cfg(feature = "mcp-input-test")]
    "mouse",
    "save",
    "quit",
    "stop",
    "release",
];

#[cfg(any(target_vendor = "uwp", test))]
fn call_game(name: &str, args: &Value) -> Value {
    call_game_authorized(name, args, None, &|| false)
}

#[cfg(any(target_vendor = "uwp", test))]
fn call_game_authorized(
    name: &str,
    args: &Value,
    principal: Option<Principal>,
    disconnected: &dyn Fn() -> bool,
) -> Value {
    if name == "wait_ready" {
        return wait_game_ready(args, principal, disconnected);
    }
    call_game_request(
        name,
        args,
        principal,
        disconnected,
        std::time::Instant::now() + std::time::Duration::from_secs(10),
        None,
    )
}

#[cfg(any(target_vendor = "uwp", test))]
fn call_game_request(
    name: &str,
    args: &Value,
    principal: Option<Principal>,
    disconnected: &dyn Fn() -> bool,
    deadline: std::time::Instant,
    held_slot: Option<&GameCallSlot>,
) -> Value {
    if principal.as_ref().is_some_and(|p| !p.is_active())
        || disconnected()
        || GAME_NO_AI.load(Ordering::Acquire)
    {
        return text_result("Control authorization is inactive or cancelled.", true);
    }
    let generation = GENERATION.load(Ordering::Acquire);
    let controls = !game_observation(name);
    let required = if controls {
        Scopes::GAME_CONTROL
    } else {
        Scopes::GAME_OBSERVE
    };
    if principal
        .as_ref()
        .is_some_and(|p| !p.scopes.contains(required))
    {
        return text_result("This game operation requires a different scope.", true);
    }
    let Some(cmd) = commands::COMMANDS
        .iter()
        .find(|c| c.mcp && !c.local && commands::tool_name(c) == name)
    else {
        return text_result("This game tool is unavailable.", true);
    };
    let Some(object) = args.as_object() else {
        return text_result("Arguments must be an object.", true);
    };
    if object
        .keys()
        .any(|name| !cmd.params.iter().any(|p| p.name == name))
    {
        return text_result("Unknown game argument.", true);
    }
    for param in cmd.params {
        let Some(value) = object.get(param.name) else {
            if param.required {
                return text_result("A required game argument is missing.", true);
            }
            continue;
        };
        let valid = match param.ty {
            commands::Ty::Int => value.as_i64().is_some(),
            commands::Ty::Num => value.as_f64().is_some_and(f64::is_finite),
            commands::Ty::Str | commands::Ty::Rest => value.as_str().is_some(),
            commands::Ty::Bool => value.as_bool().is_some(),
            commands::Ty::Enum(choices) => value.as_str().is_some_and(|s| choices.contains(&s)),
        };
        if !valid {
            return text_result("Invalid game argument type or value.", true);
        }
    }
    // Preserve text as JSON data rather than reparsing it as title options.
    let structured_type_line = if name == "type" {
        match horizon_client::control::structured_type::Args::from_value(args).and_then(|args| args.line()) {
            Ok(line) => Some(line),
            Err(error) => return text_result(&error, true),
        }
    } else { None };
    let words = match commands::line_for(cmd, args) {
        Ok(words) => words,
        Err(error) => return text_result(&error, true),
    };
    let rest = cmd
        .params
        .iter()
        .find(|p| p.ty == commands::Ty::Rest && !p.flag)
        .and_then(|p| object.get(p.name))
        .and_then(Value::as_str);
    if words.iter().enumerate().any(|(index, word)| {
        word.len() > 240
            || word.chars().any(char::is_control)
            || (word.chars().any(char::is_whitespace)
                && !(index + 1 == words.len() && rest == Some(word.as_str())))
    }) {
        return text_result("Use one value per game argument.", true);
    }
    let last = HEARTBEAT.load(Ordering::Acquire);
    if last == 0 || now_seconds().saturating_sub(last) > 5 || !GAME_READY.load(Ordering::Acquire) {
        if matches!(name, "stop" | "release")
            && control_enabled()
            && cancel_game_work(Some(generation))
        {
            return text_result(
                "Cancellation was requested; the game thread has not confirmed execution.",
                true,
            );
        }
        return text_result("The game is not ready for control.", true);
    }
    // Leave one of the listener's four workers available for diagnostics.
    let _slot = if held_slot.is_some() {
        None
    } else if let Some(slot) = GameCallSlot::acquire() {
        Some(slot)
    } else {
        if matches!(name, "stop" | "release") {
            let requested = cancel_game_work(Some(generation));
            return text_result(
                if requested {
                    "Cancellation was requested; the game thread has not confirmed execution."
                } else {
                    "The game session changed before cancellation could be requested."
                },
                true,
            );
        }
        return text_result("Game control is busy.", true);
    };
    let (reply, received) = std::sync::mpsc::channel();
    let cancelled = std::sync::Arc::new(AtomicBool::new(false));
    let mut pending = queue().lock().unwrap_or_else(|e| e.into_inner());
    if !control_enabled()
        || REVOKED.load(Ordering::Acquire)
        || !GAME_READY.load(Ordering::Acquire)
        || generation != GENERATION.load(Ordering::Acquire)
        || pending.len() >= 4
        || principal.as_ref().is_some_and(|p| !p.is_active())
        || disconnected()
        || std::time::Instant::now() >= deadline
    {
        return text_result("Game control is unavailable or busy.", true);
    }
    pending.push_back(Work {
        line: if name == "screenshot" {
            "screenshot-mcp".into()
        } else if let Some(line) = structured_type_line {
            line
        } else {
            words.join(" ")
        },
        reply,
        deadline,
        generation,
        principal: principal.clone(),
        controls,
        cancelled: cancelled.clone(),
    });
    drop(pending);
    loop {
        if !control_enabled()
            || GAME_NO_AI.load(Ordering::Acquire)
            || principal.as_ref().is_some_and(|p| !p.is_active())
            || disconnected()
            || generation != GENERATION.load(Ordering::Acquire)
        {
            cancel_request(&cancelled, controls, generation);
            return text_result(
                "The control request was cancelled or its authorization expired; an admitted action may already have executed.",
                true,
            );
        }
        let remaining = deadline.saturating_duration_since(std::time::Instant::now());
        if remaining.is_zero() {
            break;
        }
        match received.recv_timeout(remaining.min(std::time::Duration::from_millis(50))) {
            Ok(result) => {
                if principal.as_ref().is_some_and(|p| !p.is_active())
                    || disconnected()
                    || generation != GENERATION.load(Ordering::Acquire)
                    || !control_enabled()
                    || GAME_NO_AI.load(Ordering::Acquire)
                {
                    cancel_request(&cancelled, controls, generation);
                    return text_result(
                        "Authorization changed before completion was confirmed; an admitted action may already have executed.",
                        true,
                    );
                }
                return match serde_json::from_str::<Value>(&result) {
                    Ok(mut value) if name == "screenshot" && value.get("error").is_none() => {
                        let image = value
                            .as_object_mut()
                            .and_then(|map| map.remove("png_base64"));
                        match image
                            .filter(|v| v.as_str().is_some_and(|s| s.len() <= 7 * 1024 * 1024))
                        {
                            Some(image) => {
                                json!({"content":[{"type":"image","data":image,"mimeType":"image/png"},{"type":"text","text":value.to_string()}],"isError":false})
                            }
                            None => text_result(
                                "The frame was unavailable or exceeded the response limit.",
                                true,
                            ),
                        }
                    }
                    // wait_ready owns its separate status/readiness contract;
                    // it does not advertise the hello/status output schema.
                    Ok(value) if held_slot.is_some() => {
                        text_result(&value.to_string(), value.get("error").is_some())
                    }
                    Ok(value) => game_reply_result(cmd, value),
                    Err(_) => text_result("The game returned an invalid response.", true),
                };
            }
            Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {}
            Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => break,
        }
    }
    let cancelled = cancel_request(&cancelled, controls, generation);
    text_result(
        if cancelled {
            "The game did not complete the request in time; cancellation was requested and it may already have executed."
        } else {
            "The request timed out after the game session changed."
        },
        true,
    )
}

/// World readiness comes only from an executed status reply. GAME_READY means
/// the frame poll can accept work (currently: no save pending), not world load.
#[cfg(any(target_vendor = "uwp", test))]
fn world_status_ready(status: &Value) -> bool {
    status.get("error").is_none()
        && status.get("player").is_some_and(Value::is_object)
        && status.get("pending_chunks").and_then(Value::as_u64) == Some(0)
        && match status.get("server") {
            Some(Value::Null) => true,
            Some(Value::Object(server)) => {
                server.get("loaded").and_then(Value::as_bool) == Some(true)
            }
            _ => false,
        }
}

#[cfg(any(target_vendor = "uwp", test))]
fn wait_ready_tool() -> Value {
    // Keep canonical argument types while documenting the embedded deadline,
    // including its separate single-observation response window at zero.
    json!({"name":"game_wait_ready","description":"In the running game (start it with play): Wait until the player has spawned and no chunks are pending. Usage: horizon-ctl wait-ready [SECONDS]. On UWP, SECONDS defaults to 10 and is clamped to 0..10. Polls status with 250 ms pauses until ready or the deadline; returns the status or an error. Zero or negative SECONDS makes one status check with up to 10 seconds to receive its reply.","inputSchema":{"properties":{"seconds":{"description":"how long UWP waits (default 10, clamped to 0..10); zero or negative makes one status check with a 10-second response window","type":"number"}},"required":[],"type":"object"}})
}

#[cfg(any(target_vendor = "uwp", test))]
fn wait_game_ready(
    args: &Value,
    principal: Option<Principal>,
    disconnected: &dyn Fn() -> bool,
) -> Value {
    wait_game_ready_with_pause(args, principal, disconnected, &std::thread::sleep)
}

#[cfg(any(target_vendor = "uwp", test))]
fn wait_game_ready_with_pause(
    args: &Value,
    principal: Option<Principal>,
    disconnected: &dyn Fn() -> bool,
    pause: &dyn Fn(std::time::Duration),
) -> Value {
    let Some(object) = args.as_object() else {
        return text_result("Arguments must be an object.", true);
    };
    if object.keys().any(|key| key != "seconds") {
        return text_result("Unknown game argument.", true);
    }
    let seconds = match object.get("seconds") {
        None => 10.0,
        Some(value) => match value.as_f64().filter(|value| value.is_finite()) {
            Some(value) => value.clamp(0.0, 10.0),
            None => return text_result("Invalid game argument type or value.", true),
        },
    };
    let generation = GENERATION.load(Ordering::Acquire);
    let authorized = || {
        control_enabled()
            && !GAME_NO_AI.load(Ordering::Acquire)
            && !REVOKED.load(Ordering::Acquire)
            && generation == GENERATION.load(Ordering::Acquire)
            && principal.as_ref().is_none_or(|principal| {
                principal.is_active() && principal.scopes.contains(Scopes::GAME_OBSERVE)
            })
            && !disconnected()
    };
    if !authorized() {
        return text_result("Control authorization is inactive or cancelled.", true);
    }
    // Keep one listener worker available during both status replies and sleeps.
    let Some(slot) = GameCallSlot::acquire() else {
        return text_result("Game control is busy.", true);
    };
    let started = std::time::Instant::now();
    let deadline = started + std::time::Duration::from_secs_f64(seconds);
    // Canonical zero/negative seconds still asks for status once. Allow that
    // attempt a bounded response window, with the same cancellation checks;
    // a loading reply ends immediately instead of starting another poll.
    let request_deadline = if seconds == 0.0 {
        started + std::time::Duration::from_secs(10)
    } else {
        deadline
    };
    let mut attempted = false;
    loop {
        if !authorized() {
            return text_result("Control authorization is inactive or cancelled.", true);
        }
        if attempted && std::time::Instant::now() >= deadline {
            return text_result(
                "The world is still loading. Call game_wait_ready again.",
                true,
            );
        }
        let result = call_game_request(
            "status",
            &json!({}),
            principal.clone(),
            disconnected,
            request_deadline,
            Some(&slot),
        );
        attempted = true;
        if !authorized() {
            return text_result("Control authorization is inactive or cancelled.", true);
        }
        if std::time::Instant::now() >= request_deadline {
            return text_result(
                "The world is still loading. Call game_wait_ready again.",
                true,
            );
        }
        if result["isError"] == true {
            return result;
        }
        let status = result["content"][0]["text"]
            .as_str()
            .and_then(|text| serde_json::from_str::<Value>(text).ok());
        let Some(status) = status.filter(Value::is_object) else {
            return text_result("The game returned an invalid status response.", true);
        };
        if world_status_ready(&status) {
            return result;
        }
        // This is a listener worker. The game thread only executes status once
        // per queued request and never waits or sleeps for world readiness.
        let next_poll =
            (std::time::Instant::now() + std::time::Duration::from_millis(250)).min(deadline);
        while std::time::Instant::now() < next_poll {
            if !authorized() {
                return text_result("Control authorization is inactive or cancelled.", true);
            }
            pause(
                next_poll
                    .saturating_duration_since(std::time::Instant::now())
                    .min(std::time::Duration::from_millis(50)),
            );
        }
    }
}

#[cfg(any(target_vendor = "uwp", test))]
fn game_output_schema(command: &commands::Cmd) -> Option<Value> {
    // Qualify each producer before adding another declared output contract.
    let mut schema = matches!(command.name, "hello" | "status")
        .then(|| commands::reply_schema(command))
        .flatten()?;
    if command.name == "hello" {
        // UWP MCP serverInfo has its own crate version, not the game's release.
        schema["properties"]["release"]["description"] = "the game's version".into();
    }
    Some(schema)
}

#[cfg(any(target_vendor = "uwp", test))]
fn game_output_matches(schema: &Value, value: &Value) -> bool {
    let Some(schema) = schema.as_object() else {
        return false;
    };
    // This deliberately supports only the canonical reply schema's keywords.
    // A future constraint must be implemented before accepting such a reply.
    if schema.keys().any(|key| {
        !matches!(
            key.as_str(),
            "type" | "properties" | "required" | "description"
        )
    }) {
        return false;
    }
    let matches_type = |kind: &str| match kind {
        "object" => value.is_object(),
        "array" => value.is_array(),
        "string" => value.is_string(),
        "boolean" => value.is_boolean(),
        "null" => value.is_null(),
        "number" => value.is_number(),
        "integer" => {
            value.is_i64()
                || value.is_u64()
                || value.as_f64().is_some_and(|number| number.fract() == 0.0)
        }
        _ => false,
    };
    let typed = match schema.get("type") {
        Some(Value::String(kind)) => matches_type(kind),
        Some(Value::Array(kinds)) if !kinds.is_empty() => {
            kinds.iter().all(Value::is_string)
                && kinds.iter().filter_map(Value::as_str).any(matches_type)
        }
        _ => false,
    };
    if !typed {
        return false;
    }
    if let Some(required) = schema.get("required") {
        let Some(required) = required.as_array() else {
            return false;
        };
        if required
            .iter()
            .any(|key| !key.as_str().is_some_and(|key| value.get(key).is_some()))
        {
            return false;
        }
    }
    if let Some(properties) = schema.get("properties") {
        let Some(properties) = properties.as_object() else {
            return false;
        };
        if properties.iter().any(|(key, schema)| {
            value
                .get(key)
                .is_some_and(|value| !game_output_matches(schema, value))
        }) {
            return false;
        }
    }
    true
}

#[cfg(any(target_vendor = "uwp", test))]
fn game_reply_result(command: &commands::Cmd, value: Value) -> Value {
    let error = value.get("error").is_some();
    let mut result = text_result(&value.to_string(), error);
    if !error && let Some(schema) = game_output_schema(command) {
        if game_output_matches(&schema, &value) {
            result["structuredContent"] = value;
        } else {
            // Retain the original JSON text for diagnostics and legacy readers.
            // Never claim a successful result that violates its outputSchema.
            result["isError"] = true.into();
        }
    }
    result
}

#[cfg(any(target_vendor = "uwp", test))]
fn game_description(command: &commands::Cmd) -> String {
    if command.name == "type" {
        return "Type literal text into the active game field. Optional field selects name or seed on visible title create/edit screens; replace clears the visible editable title field first. Options and split-profile pages accept plain text; unsupported or non-text prompts are refused. Text is delivered literally, including --field, --replace and backslash sequences; \\b does not delete. Maximum 240 UTF-8 bytes; control characters are refused. Screen character hooks and field length limits still apply.".into();
    }

    // Match the pinned horizon-ctl/mcp.rs formatter and launcher's prefix.
    // The already-required command table is compiled into the bridge; there
    // is no runtime metadata file or separate packaging dependency.
    if matches!(
        commands::tool_name(command).as_str(),
        "click"
            | "click_button"
            | "mouse_move"
            | "open"
            | "options"
            | "release"
            | "set"
            | "stop"
            | "key"
            | "mouse"
    ) {
        return command.summary.into();
    }
    if command.name == "screenshot" {
        return "In the running game (start it with play): Capture the game window and return it as a PNG image.".into();
    }
    let mut chars = command.summary.chars();
    let summary: String = chars
        .next()
        .map(|first| first.to_uppercase().chain(chars).collect())
        .unwrap_or_default();
    let mut description = format!(
        "In the running game (start it with play): {summary}. Usage: horizon-ctl {}",
        command.usage
    );
    let details = if command.name == "hello" {
        "Replies protocol (MAJOR.MINOR.PATCH of the control protocol, docs/api/stability.md), release (the game's version) and features (the command groups the game answers, so a script can test for one before calling it)."
    } else {
        command.details
    };
    if !details.is_empty() {
        description.push_str(". ");
        description.push_str(details);
    }
    if command.name == "goto" {
        description.push_str(" UWP requests have a 10-second response deadline; timeout requests cancellation and does not confirm the final game state.");
    }
    description
}

#[cfg(any(target_vendor = "uwp", test))]
fn game_tool(command: &commands::Cmd) -> Value {
    let mut input = commands::schema(command);
    if command.name == "screenshot"
        && input
            .get("required")
            .and_then(Value::as_array)
            .is_some_and(Vec::is_empty)
    {
        // Omitting an empty required list is schema-equivalent; retain every
        // property/constraint if the shared command table changes later.
        input.as_object_mut().unwrap().remove("required");
    }
    let mut tool = json!({"name": format!("game_{}", commands::tool_name(command)), "description": game_description(command), "inputSchema": input});
    if let Some(schema) = game_output_schema(command) {
        tool["outputSchema"] = schema;
    }
    tool
}

fn now_seconds() -> u32 {
    CLOCK
        .get_or_init(std::time::Instant::now)
        .elapsed()
        .as_secs()
        .min(u32::MAX as u64 - 1) as u32
        + 1
}

#[cfg(target_vendor = "uwp")]
pub(crate) fn install_game_hook() {
    horizon_client::control::install_hosted_mcp(poll_game, || false);
}

fn game_observation(name: &str) -> bool {
    matches!(
        name,
        "hello"
            | "wait_ready"
            | "state"
            | "status"
            | "screen"
            | "inventory"
            | "looking_at"
            | "entities"
            | "block"
            | "light"
            | "blocks"
            | "find_block"
            | "ui"
            | "messages"
            | "narration"
            | "options_get"
            | "screenshot"
    )
}

#[cfg(any(target_vendor = "uwp", test))]
fn cancel_request(cancelled: &std::sync::Arc<AtomicBool>, controls: bool, generation: u32) -> bool {
    cancelled.store(true, Ordering::Release);
    if controls {
        return cancel_game_work(Some(generation));
    }
    // Observation permission never authorizes stopping another actor's input.
    // A dequeued observation may finish later; its dropped reply has no effects.
    let mut pending = queue().lock().unwrap_or_else(|e| e.into_inner());
    pending.retain(|work| !std::sync::Arc::ptr_eq(&work.cancelled, cancelled));
    true
}

fn active_principals() -> &'static std::sync::Mutex<Vec<Principal>> {
    static ACTIVE: OnceLock<std::sync::Mutex<Vec<Principal>>> = OnceLock::new();
    ACTIVE.get_or_init(|| std::sync::Mutex::new(Vec::new()))
}

#[cfg(any(target_vendor = "uwp", test))]
fn cancel_game_work(expected: Option<u32>) -> bool {
    let mut pending = queue().lock().unwrap_or_else(|e| e.into_inner());
    if expected.is_some_and(|value| value != GENERATION.load(Ordering::Acquire)) {
        return false;
    }
    GENERATION.fetch_add(1, Ordering::AcqRel);
    active_principals()
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .clear();
    REVOKED.store(true, Ordering::Release);
    GAME_READY.store(false, Ordering::Release);
    HEARTBEAT.store(0, Ordering::Release);
    for work in pending.drain(..) {
        let _ = work.reply.send(r#"{"error":"control cancelled"}"#.into());
    }
    true
}

#[cfg(target_vendor = "uwp")]
pub(crate) struct GameLifetime {
    token: Option<no_ai_policy::GameToken>,
    _same_thread: std::marker::PhantomData<std::rc::Rc<()>>,
}
#[cfg(target_vendor = "uwp")]
impl GameLifetime {
    pub(crate) fn outer_legacy() -> Option<Self> {
        (!SCOPED_LAUNCHER_ENABLED).then(Self::begin)
    }
    pub(crate) fn actual_engine() -> Option<Self> {
        SCOPED_LAUNCHER_ENABLED.then(Self::begin)
    }
    pub(crate) fn begin() -> Self {
        cancel_game_work(None);
        let token = SCOPED_LAUNCHER_ENABLED
            .then(|| GAME_NO_AI_SAMPLE.begin())
            .flatten();
        if SCOPED_LAUNCHER_ENABLED {
            GAME_NO_AI_TOKEN.with(|current| current.set(token));
            GAME_NO_AI.store(true, Ordering::Release);
            horizon_uwp_mcp_close_fast();
            notify_policy_changed();
        }
        Self {
            token,
            _same_thread: std::marker::PhantomData,
        }
    }
}
#[cfg(target_vendor = "uwp")]
impl Drop for GameLifetime {
    fn drop(&mut self) {
        if !SCOPED_LAUNCHER_ENABLED {
            cancel_game_work(None);
            return;
        }
        if let Some(token) = self.token {
            GAME_NO_AI_TOKEN.with(|current| {
                if current.get() == Some(token) {
                    current.set(None);
                }
            });
            if GAME_NO_AI_SAMPLE.end(token) {
                cancel_game_work(None);
                horizon_uwp_mcp_close_fast();
                notify_policy_changed();
            }
        }
    }
}

/// Conservative proof for destructive native import/reset: an active game must
/// fully return from its run span and future startup must be fenced. Until the
/// early continuation lease is integrated, scoped mode always returns 0.
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_game_quiescent() -> i32 {
    i32::from(
        !SCOPED_LAUNCHER_ENABLED || (SCOPED_DESTRUCTIVE_READY && GAME_NO_AI_SAMPLE.is_inactive()),
    )
}

#[cfg(target_vendor = "uwp")]
fn notify_policy_changed() {
    unsafe extern "C" {
        fn horizon_uwp_mcp_policy_changed();
    }
    unsafe {
        horizon_uwp_mcp_policy_changed();
    }
}

#[cfg(any(target_vendor = "uwp", test))]
fn poll_game(no_ai: bool, ready: bool) -> (Option<horizon_client::control::Request>, bool) {
    #[cfg(target_vendor = "uwp")]
    if SCOPED_LAUNCHER_ENABLED {
        if let Some(changed) = GAME_NO_AI_TOKEN.with(|token| {
            token
                .get()
                .and_then(|token| GAME_NO_AI_SAMPLE.record(token, no_ai))
        }) {
            if no_ai {
                GAME_NO_AI.store(true, Ordering::Release);
                if changed {
                    horizon_uwp_mcp_close_fast();
                }
            }
            if changed {
                notify_policy_changed();
            }
        }
    } else {
        GAME_NO_AI.store(no_ai, Ordering::Release);
    }
    #[cfg(not(target_vendor = "uwp"))]
    GAME_NO_AI.store(no_ai, Ordering::Release);
    // An off sample cannot override malformed/inaccessible startup settings;
    // only the worker's validated settings reconcile may clear GAME_NO_AI.
    let no_ai = GAME_NO_AI.load(Ordering::Acquire);
    let authority_revoked = active_principals()
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .iter()
        .any(|p| !p.is_active());
    if authority_revoked {
        cancel_game_work(None);
    }
    HEARTBEAT.store(now_seconds(), Ordering::Release);
    GAME_READY.store(ready && !no_ai && control_enabled(), Ordering::Release);
    let revoked = REVOKED.swap(false, Ordering::AcqRel);
    if revoked || no_ai {
        let mut pending = queue().lock().unwrap_or_else(|e| e.into_inner());
        for work in pending.drain(..) {
            let _ = work.reply.send(r#"{"error":"control revoked"}"#.into());
        }
        return (None, revoked || no_ai);
    }
    if !ready {
        return (None, false);
    }
    let mut pending = queue().lock().unwrap_or_else(|e| e.into_inner());
    while let Some(work) = pending.pop_front() {
        if work.cancelled.load(Ordering::Acquire)
            || work.deadline <= std::time::Instant::now()
            || work.generation != GENERATION.load(Ordering::Acquire)
            || work.principal.as_ref().is_some_and(|p| !p.is_active())
        {
            let _ = work
                .reply
                .send(r#"{"error":"request expired before execution"}"#.into());
            continue;
        }
        if work.controls {
            if let Some(principal) = work.principal.as_ref() {
                let mut active = active_principals()
                    .lock()
                    .unwrap_or_else(|e| e.into_inner());
                active.retain(|p| p.client_id != principal.client_id);
                active.push(principal.clone());
            }
        }
        return (
            Some(horizon_client::control::Request {
                line: work.line,
                reply: work.reply,
                cancelled: work.cancelled,
            }),
            false,
        );
    }
    (None, false)
}

#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_revoke() {
    let mut pending = queue().lock().unwrap_or_else(|e| e.into_inner());
    GENERATION.fetch_add(1, Ordering::AcqRel);
    ENABLED.store(false, Ordering::Release);
    REVOKED.store(true, Ordering::Release);
    GAME_READY.store(false, Ordering::Release);
    for work in pending.drain(..) {
        let _ = work.reply.send(r#"{"error":"control revoked"}"#.into());
    }
    drop(pending);
    oauth_host().shutdown();
}

/// Worker-only, after native listener stop. 1 confirms captured OAuth/UI registry
/// and storage-operation quiescence. Native must additionally confirm legacy UI
/// effects and game_quiescent before destructive import/reset. Negative means
/// retain all authorization data. The
/// existing void API remains for legacy callers; scoped lifecycle uses this.
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_revoke_checked() -> i32 {
    if SCOPED_UI_FENCE
        .get()
        .is_some_and(|fence| fence.ui_thread() == std::thread::current().id())
    {
        horizon_uwp_mcp_close_fast();
        return -3;
    }
    if !SCOPED_LAUNCHER_ENABLED {
        horizon_uwp_mcp_revoke();
        return 1;
    }
    horizon_uwp_mcp_close_fast();
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        oauth_host().shutdown_checked(std::time::Instant::now() + std::time::Duration::from_secs(2))
    })) {
        Ok(Ok(())) => 1,
        Ok(Err(_)) => -1,
        Err(_) => {
            oauth_host().failed.store(true, Ordering::Release);
            -2
        }
    }
}

/// Called after the previous listener has stopped and the new listener is live.
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_activate() {
    let _pending = queue().lock().unwrap_or_else(|e| e.into_inner());
    ENABLED.store(true, Ordering::Release);
}

pub(crate) fn set_trace_path(path: PathBuf) {
    let _ = TRACE.set(path);
    TRACE_ID.get_or_init(|| {
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos()
            .to_string()
    });
}

// Only expose explicitly opted-in startup events, never file names, event
// unapproved arguments, thread names, or arbitrary file content. Each page is
// read independently of the render thread even during a slow driver call.
fn trace_page(cursor: u64) -> Option<(Vec<Value>, u64)> {
    let file = std::fs::File::open(TRACE.get()?).ok()?;
    let len = file.metadata().ok()?.len();
    read_trace_page(file, len, cursor)
}

fn read_trace_page(mut file: impl Read + Seek, len: u64, cursor: u64) -> Option<(Vec<Value>, u64)> {
    if cursor > len {
        return None;
    }
    file.seek(SeekFrom::Start(cursor)).ok()?;
    let mut reader = BufReader::new(file);
    let mut next = cursor;
    let mut events = Vec::new();
    let mut scanned = 0usize;
    while events.len() < 128 && scanned < 65536 {
        let mut line = Vec::new();
        let n = (&mut reader).take(4096).read_until(b'\n', &mut line).ok()?;
        if n == 0 {
            break;
        }
        if !line.ends_with(b"\n") {
            // An incomplete final record may still be written; retry it later.
            // Skip an overlong record in bounded chunks instead of stalling.
            if n == 4096 {
                next += n as u64;
            }
            break;
        }
        next += n as u64;
        scanned += n;
        if let Ok(text) = std::str::from_utf8(&line) {
            events.extend(sanitize_trace(text, false));
        }
    }
    Some((events, next))
}

fn sanitize_trace(text: &str, truncated: bool) -> Vec<Value> {
    let mut events = Vec::new();
    for line in text.lines().skip(usize::from(truncated)) {
        let Ok(event) = serde_json::from_str::<Value>(line) else {
            continue;
        };
        let Some(name) = event["name"].as_str() else {
            continue;
        };
        if !(name.starts_with("renderer.") || name.starts_with("gpu.") || name.starts_with("fl91."))
            || name.len() > 128
            || !name
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_' | b'-'))
        {
            continue;
        }
        let Some(ts) = event["ts"].as_u64() else {
            continue;
        };
        let phase = event["ph"].as_str().unwrap_or("");
        if !matches!(phase, "X" | "i" | "C") {
            continue;
        }
        let mut safe = json!({"name": name, "phase": phase, "timestamp_us": ts});
        if let Some(dur) = event["dur"].as_u64() {
            safe["duration_us"] = json!(dur);
        }
        if let Some(cpu) = event["args"]["cpu_us"].as_u64() {
            safe["cpu_us"] = json!(cpu);
        }
        for key in ["tile", "bytes", "width", "height", "count"] {
            if let Some(value) = event["args"][key].as_u64() {
                safe[key] = json!(value);
            }
        }
        if let Some(label) = event["args"]["label"]
            .as_str()
            .filter(|s| static_labels::LABELS.binary_search(s).is_ok())
        {
            safe["label"] = json!(label);
        }
        events.push(safe);
    }
    if events.len() > 128 {
        events.drain(..events.len() - 128);
    }
    events
}

pub(crate) fn phase(value: &str) {
    let value = match value {
        "launcher_preparing" => 1,
        "launcher_ready" => 2,
        "launcher_unavailable" => 3,
        "game_starting" => 4,
        _ => 0,
    };
    PHASE.store(value, Ordering::Release);
}

const OAUTH_POLICY: &str = "mcp.oauth.policy.v1";
const OAUTH_GUARD: &str = "mcp.oauth.session_guard.v1";
const OAUTH_RECORD: &str = "mcp.oauth.trust.v1";
type HostRouter<B> = Router<TransactionalPersistence<B>, ScopedTools>;
struct ExecutionDrain {
    batch: ExecutionBatch,
    global: bool,
}

/// One authority owner per application process. The native backend holds an
/// exclusive process lease; operation serializes entire trust transactions.
struct OAuthHost<S, B = S> {
    store: S,
    record: B,
    operation: std::sync::Mutex<()>,
    journal: std::sync::Mutex<Option<Journal<B>>>,
    router: std::sync::Mutex<Option<std::sync::Arc<HostRouter<B>>>>,
    failed: AtomicBool,
    pairing_until: AtomicU32,
    mutation_budget: std::sync::Mutex<(std::time::Instant, u8)>,
    // Deliberately absent in production until actual UI-thread registration and
    // native completion ownership are reviewed. No scoped launcher is enabled.
    execution: Option<ExecutionRegistry>,
    drain_timeout: std::time::Duration,
}
fn unavailable() -> Fault {
    Fault::new(
        503,
        -32000,
        "Protected authorization is unavailable; OAuth remains disabled",
    )
}
fn invalid_admin() -> Fault {
    Fault::new(
        400,
        -32602,
        "Invalid authorization administration arguments",
    )
}
impl<S: SecretStore + RecordStore + Clone> OAuthHost<S, S> {
    fn new(store: S) -> Self {
        Self::with_record(store.clone(), store)
    }
}
impl<S: SecretStore + Clone, B: RecordStore + Clone> OAuthHost<S, B> {
    fn with_record(store: S, record: B) -> Self {
        Self {
            store,
            record,
            operation: std::sync::Mutex::new(()),
            journal: std::sync::Mutex::new(None),
            router: std::sync::Mutex::new(None),
            failed: AtomicBool::new(false),
            pairing_until: AtomicU32::new(0),
            mutation_budget: std::sync::Mutex::new((std::time::Instant::now(), 0)),
            execution: None,
            drain_timeout: std::time::Duration::from_secs(2),
        }
    }
    #[cfg(target_vendor = "uwp")]
    fn configure_scoped_execution(
        &mut self,
        enabled: bool,
        ui_thread: Option<std::thread::ThreadId>,
        registration_failed: bool,
    ) {
        self.execution = if enabled {
            registered_execution_registry(ui_thread, registration_failed)
        } else {
            None
        };
        if enabled && self.execution.is_none() {
            self.failed.store(true, Ordering::Release);
        }
    }
    fn disable_runtime(&self) {
        // Phase one: fence new publication and mark before owner invalidation.
        // close() does not drain and releases its registry mutex before Router.
        if let Some(registry) = &self.execution {
            if registry.close().is_err() {
                self.failed.store(true, Ordering::Release);
            }
        }
        if let Some(router) = self.router.lock().unwrap_or_else(|e| e.into_inner()).take() {
            router.local(|oauth, _| oauth.set_disabled(true));
        }
        #[cfg(any(target_vendor = "uwp", test))]
        cancel_game_work(None);
    }
    fn failure(&self) -> Fault {
        self.failed.store(true, Ordering::Release);
        self.disable_runtime();
        unavailable()
    }
    fn panic_failure(&self) {
        self.failed.store(true, Ordering::Release);
        let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| self.disable_runtime()));
    }
    // Phase two runs only after operation/router/journal locks have unwound.
    // Timeout never restores trust or converts a failed mutation into success.
    fn global_execution_drain(&self) -> Result<Option<ExecutionDrain>, Fault> {
        self.execution
            .as_ref()
            .map(|registry| {
                registry
                    .revoked()
                    .map(|batch| ExecutionDrain {
                        batch,
                        global: true,
                    })
                    .map_err(|_| self.failure())
            })
            .transpose()
    }
    fn drain_execution(&self, plan: Option<ExecutionDrain>) -> Result<(), Fault> {
        let Some(plan) = plan else {
            return Ok(());
        };
        let deadline = std::time::Instant::now() + self.drain_timeout;
        plan.batch.wait_drained(deadline).map_err(|_| {
            if plan.global { self.failure() } else {
                Fault::new(503, -32000, "Authorization change is committed; prior admitted work is still draining. Retry revocation to confirm quiescence.")
            }
        })
    }
    fn get(&self, key: &str) -> Result<Option<String>, Fault> {
        self.store.get(key).map_err(|_| self.failure())
    }
    fn issuer(&self) -> Result<String, Fault> {
        let address = self.get("mcp.listen.address.v1")?.ok_or_else(unavailable)?;
        let port = self.get("mcp.listen.port.v1")?.ok_or_else(unavailable)?;
        let address: std::net::Ipv4Addr = address.parse().map_err(|_| unavailable())?;
        let port: u16 = port.parse().map_err(|_| unavailable())?;
        if !(address.is_private() || address.is_loopback()) || port == 0 {
            return Err(unavailable());
        }
        Ok(if port == 443 {
            format!("https://{address}")
        } else {
            format!("https://{address}:{port}")
        })
    }
    // Caller holds operation. Never import/fall back to pre-transaction trust.
    fn journal_locked(&self, initialize: bool) -> Result<Option<Journal<B>>, Fault> {
        if self.failed.load(Ordering::Acquire) {
            return Err(unavailable());
        }
        if let Some(journal) = self
            .journal
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .as_ref()
        {
            journal.check_ready().map_err(|_| self.failure())?;
            return Ok(Some(journal.clone()));
        }
        let issuer = self.issuer()?;
        let journal = match Journal::open(self.record.clone(), &issuer) {
            Ok(journal) => journal,
            Err(horizon_uwp_oauth_transactions::Error::Missing) => {
                for key in [OAUTH_POLICY, OAUTH_GUARD, OAUTH_RECORD] {
                    if self.get(key)?.is_some() {
                        return Err(self.failure());
                    }
                }
                if !initialize {
                    return Ok(None);
                }
                Journal::initialize(
                    self.record.clone(),
                    Snapshot {
                        enabled: false,
                        issuer,
                        database: None,
                    },
                )
                .map_err(|_| self.failure())?
            }
            Err(_) => return Err(self.failure()),
        };
        *self.journal.lock().unwrap_or_else(|e| e.into_inner()) = Some(journal.clone());
        Ok(Some(journal))
    }
    fn policy(&self) -> Result<Option<Snapshot>, Fault> {
        self.journal_locked(false)?
            .map(|journal| journal.snapshot().map_err(|_| self.failure()))
            .transpose()
    }
    fn router_locked(&self) -> Result<Option<std::sync::Arc<HostRouter<B>>>, Fault> {
        let Some(journal) = self.journal_locked(false)? else {
            return Ok(None);
        };
        let snapshot = journal.snapshot().map_err(|_| self.failure())?;
        if !snapshot.enabled {
            return Ok(None);
        }
        if self.issuer()? != snapshot.issuer {
            return Err(self.failure());
        }
        if let Some(router) = self
            .router
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .as_ref()
        {
            return Ok(Some(router.clone()));
        }
        let resource = format!("{}/mcp", snapshot.issuer);
        let oauth = match &self.execution {
            Some(registry) => {
                let session = registry.open_generation().map_err(|_| self.failure())?;
                OAuth::open_with_execution(journal.persistence(), resource, session)
            }
            None => OAuth::open(journal.persistence(), resource),
        }
        .map_err(|_| self.failure())?;
        let router = std::sync::Arc::new(
            Router::new(snapshot.issuer.clone(), oauth, ScopedTools).map_err(|_| self.failure())?,
        );
        *self.router.lock().unwrap_or_else(|e| e.into_inner()) = Some(router.clone());
        Ok(Some(router))
    }
    fn router(&self) -> Result<Option<std::sync::Arc<HostRouter<B>>>, Fault> {
        let _operation = self.operation.lock().unwrap_or_else(|e| e.into_inner());
        self.router_locked()
    }
    fn ready(&self) -> i32 {
        match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| self.router())) {
            Ok(Ok(Some(_))) => 1,
            Ok(Ok(None)) => 0,
            Ok(Err(_)) => -1,
            Err(_) => {
                self.panic_failure();
                -2
            }
        }
    }
    fn finish_transaction(&self, transaction: Mutation<B>) -> Result<(), Fault> {
        match transaction.is_committed() {
            Ok(true) => transaction.finish().map_err(|_| self.failure()),
            Ok(false) => transaction
                .finish_without_change()
                .map_err(|_| self.failure()),
            Err(_) => Err(self.failure()),
        }
    }
    fn budget(&self) -> bool {
        let mut budget = self
            .mutation_budget
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        if budget.0.elapsed() >= std::time::Duration::from_secs(10) {
            *budget = (std::time::Instant::now(), 0);
        }
        if budget.1 >= 4 {
            return false;
        }
        budget.1 += 1;
        true
    }
    fn cancelled(&self, disconnected: &dyn Fn() -> bool) -> bool {
        if disconnected() || self.failed.load(Ordering::Acquire) {
            return true;
        }
        let journal = self
            .journal
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .as_ref()
            .cloned();
        if journal.is_some_and(|journal| {
            matches!(
                journal.check_ready(),
                Err(horizon_uwp_oauth_transactions::Error::Failed)
            )
        }) {
            self.failure();
            return true;
        }
        false
    }
    fn handle(&self, request: Request, disconnected: &dyn Fn() -> bool) -> Response {
        self.handle_retained(request, disconnected, None)
    }
    fn handle_retained(
        &self,
        request: Request,
        disconnected: &dyn Fn() -> bool,
        response_owner: Option<&ResponseLifetime>,
    ) -> Response {
        let pending_drain = std::cell::RefCell::new(None);
        let response = match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            self.handle_inner(request, disconnected, &pending_drain, response_owner)
        })) {
            Ok(response) => response,
            Err(_) => {
                let _operation = self.operation.lock().unwrap_or_else(|e| e.into_inner());
                self.panic_failure();
                *pending_drain.borrow_mut() = self.global_execution_drain().ok().flatten();
                Response::empty(503)
            }
        };
        if self.drain_execution(pending_drain.into_inner()).is_err() {
            return Response::json(
                503,
                json!({"error":"temporarily_unavailable",
                "error_description":"Authorization change is committed or blocked; prior admitted work has not confirmed quiescence.","revocation_pending":true}),
            );
        }
        response
    }
    fn handle_inner(
        &self,
        request: Request,
        disconnected: &dyn Fn() -> bool,
        pending_drain: &std::cell::RefCell<Option<ExecutionDrain>>,
        response_owner: Option<&ResponseLifetime>,
    ) -> Response {
        if !control_enabled() || GAME_NO_AI.load(Ordering::Acquire) || disconnected() {
            return Response::empty(503);
        }
        if request.body.len() > 32768 {
            return Response::empty(413);
        }
        let legacy = request
            .header("authorization")
            .and_then(|h| h.strip_prefix("Bearer "))
            .is_some_and(|token| {
                token.len() == 64
                    && token
                        .bytes()
                        .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
            });
        if legacy {
            let issuer = match self.issuer() {
                Ok(issuer) => issuer,
                Err(_) => return Response::empty(503),
            };
            if !request.header("host").is_some_and(|h| {
                h.eq_ignore_ascii_case(issuer.strip_prefix("https://").unwrap_or(""))
            }) {
                return Response::empty(400);
            }
            return horizon_uwp_mcp::dispatch_mcp_secure(
                &self.store,
                &request,
                &LegacyTools { host: self },
            );
        }
        let router = match self.router() {
            Ok(Some(router)) => router,
            Ok(None) => return Response::empty(403),
            Err(_) => return Response::empty(503),
        };
        let (path, query) = request
            .target
            .split_once('?')
            .unwrap_or((&request.target, ""));
        let kind = if request.method == "POST" && query.is_empty() {
            match path {
                "/oauth/register" => Some(Kind::Register),
                "/oauth/token" => Some(Kind::Token),
                "/oauth/revoke" => Some(Kind::Revoke),
                _ => None,
            }
        } else {
            None
        };
        if let Some(kind) = kind {
            // Check cheap authority/origin/media constraints before writing intent.
            if !request.header("host").is_some_and(|h| {
                h.eq_ignore_ascii_case(router.issuer().strip_prefix("https://").unwrap_or(""))
            }) {
                return Response::empty(400);
            }
            if request
                .header("origin")
                .is_some_and(|origin| origin != router.issuer())
            {
                return Response::empty(403);
            }
            if kind == Kind::Register {
                if request.media_type() != Some("application/json") {
                    return Response::empty(415);
                }
                if self.pairing_until.load(Ordering::Acquire) <= now_seconds() {
                    return Response::empty(403);
                }
            } else if request.media_type() != Some("application/x-www-form-urlencoded") {
                return Response::empty(400);
            }
            if !self.budget() {
                return Response::empty(429);
            }
            let _operation = self.operation.lock().unwrap_or_else(|e| e.into_inner());
            if !control_enabled() || self.failed.load(Ordering::Acquire) {
                return Response::empty(503);
            }
            let journal = match self.journal_locked(false) {
                Ok(Some(journal)) => journal,
                _ => return Response::empty(503),
            };
            if !matches!(journal.snapshot(), Ok(Snapshot { enabled: true, .. })) {
                return Response::empty(503);
            }
            let transaction = match journal.begin(kind) {
                Ok(transaction) => transaction,
                Err(_) => {
                    self.failure();
                    return Response::empty(503);
                }
            };
            let (response, affected) =
                router.handle_with_execution(request, &|| self.cancelled(disconnected));
            if response.status >= 500
                || self.failed.load(Ordering::Acquire)
                || self.finish_transaction(transaction).is_err()
            {
                self.failure();
                *pending_drain.borrow_mut() = self.global_execution_drain().ok().flatten();
                return Response::empty(503);
            }
            *pending_drain.borrow_mut() = affected.map(|batch| ExecutionDrain {
                batch,
                global: false,
            });
            response
        } else {
            if let Some(owner) = response_owner {
                router
                    .handle_with_response(request, &|| self.cancelled(disconnected), owner)
                    .0
            } else {
                router.handle(request, &|| self.cancelled(disconnected))
            }
        }
    }
    fn shutdown(&self) {
        let pending_drain = {
            let _operation = self.operation.lock().unwrap_or_else(|e| e.into_inner());
            self.disable_runtime();
            self.journal
                .lock()
                .unwrap_or_else(|e| e.into_inner())
                .take();
            self.pairing_until.store(0, Ordering::Release);
            self.global_execution_drain().ok().flatten()
        };
        // The existing void native revoke ABI cannot report drain failure.
        // Remain failed/closed on timeout; production lifecycle stays disabled.
        let _ = self.drain_execution(pending_drain);
        // No storage write or guard clearing: committed state survives unclean
        // exits, and interrupted intents remain available for safe recovery.
    }
    /// Worker-only checked shutdown. The native caller first closes the session
    /// fence and stops the listener so response-completion owners can retire.
    /// Mark every registry gate before invalidating owners; acquire operation
    /// with a deadline and release all authority/storage locks before draining.
    fn shutdown_checked(&self, deadline: std::time::Instant) -> Result<(), Fault> {
        let pending = match self
            .execution
            .as_ref()
            .map(|registry| registry.close())
            .transpose()
        {
            Ok(batch) => batch,
            Err(_) => {
                self.failed.store(true, Ordering::Release);
                return Err(unavailable());
            }
        };
        let operation = loop {
            match self.operation.try_lock() {
                Ok(guard) => break guard,
                Err(std::sync::TryLockError::Poisoned(_)) => {
                    self.failed.store(true, Ordering::Release);
                    return Err(unavailable());
                }
                Err(std::sync::TryLockError::WouldBlock) => {
                    let remaining = deadline.saturating_duration_since(std::time::Instant::now());
                    if remaining.is_zero() {
                        self.failed.store(true, Ordering::Release);
                        return Err(unavailable());
                    }
                    std::thread::sleep(remaining.min(std::time::Duration::from_millis(2)));
                }
            }
        };
        self.disable_runtime();
        self.journal
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .take();
        self.pairing_until.store(0, Ordering::Release);
        drop(operation);
        if pending.is_some_and(|batch| batch.wait_drained(deadline).is_err()) {
            self.failed.store(true, Ordering::Release);
            return Err(unavailable());
        }
        if self.failed.load(Ordering::Acquire) {
            return Err(unavailable());
        }
        Ok(())
    }
    fn admin(&self, name: &str, args: &Value) -> Result<Value, Fault> {
        let admitted_mutation = std::cell::Cell::new(false);
        let pending_drain = std::cell::RefCell::new(None);
        let result = {
            let _operation = self.operation.lock().unwrap_or_else(|e| e.into_inner());
            let result = self.admin_locked(name, args, &admitted_mutation, &pending_drain);
            if admitted_mutation.get() && self.failed.load(Ordering::Acquire) {
                *pending_drain.borrow_mut() = self.global_execution_drain()?;
            }
            result
        };
        self.drain_execution(pending_drain.into_inner())?;
        result
    }
    fn admin_locked(
        &self,
        name: &str,
        args: &Value,
        admitted_mutation: &std::cell::Cell<bool>,
        pending_drain: &std::cell::RefCell<Option<ExecutionDrain>>,
    ) -> Result<Value, Fault> {
        let object = args.as_object().ok_or_else(invalid_admin)?;
        if !control_enabled() || GAME_NO_AI.load(Ordering::Acquire) {
            return Err(unavailable());
        }
        match name {
            "uwp_oauth_enable" => {
                if object.len() != 1 {
                    return Err(invalid_admin());
                }
                let enabled = args["enabled"].as_bool().ok_or_else(invalid_admin)?;
                let journal = self.journal_locked(true)?.ok_or_else(unavailable)?;
                let transaction = journal.begin(Kind::Policy).map_err(|_| self.failure())?;
                admitted_mutation.set(true);
                let mut snapshot = transaction.current().map_err(|_| self.failure())?;
                snapshot.enabled = enabled;
                transaction
                    .commit_snapshot(snapshot)
                    .map_err(|_| self.failure())?;
                self.finish_transaction(transaction)?;
                if enabled {
                    self.router_locked()?.ok_or_else(unavailable)?;
                } else {
                    self.disable_runtime();
                    *pending_drain.borrow_mut() = self.global_execution_drain()?;
                    self.pairing_until.store(0, Ordering::Release);
                }
                Ok(text_result(
                    if enabled {
                        "OAuth enabled; pairing remains closed until explicitly opened."
                    } else {
                        "OAuth disabled."
                    },
                    false,
                ))
            }
            "uwp_oauth_reset" => {
                if object.len() != 1 || args["confirm"] != true {
                    return Err(invalid_admin());
                }
                let issuer = self.issuer()?;
                admitted_mutation.set(true);
                // operation quiesces all prior authority writes. Persist the
                // complete reset before replacing/invalidation of that owner.
                let journal = Journal::reset_authorized(self.record.clone(), &issuer)
                    .map_err(|_| self.failure())?;
                self.disable_runtime();
                *pending_drain.borrow_mut() = self.global_execution_drain()?;
                self.journal
                    .lock()
                    .unwrap_or_else(|e| e.into_inner())
                    .take();
                // Only after authoritative disabled/empty state is committed may
                // legacy trust keys be removed. They are never a fallback.
                for key in [OAUTH_POLICY, OAUTH_GUARD, OAUTH_RECORD] {
                    self.store.remove(key).map_err(|_| self.failure())?;
                }
                *self.journal.lock().unwrap_or_else(|e| e.into_inner()) = Some(journal);
                self.failed.store(false, Ordering::Release);
                self.pairing_until.store(0, Ordering::Release);
                Ok(text_result(
                    "OAuth trust reset; OAuth is disabled. The legacy desktop credential remains provisioned.",
                    false,
                ))
            }
            "uwp_oauth_status" => {
                if !object.is_empty() {
                    return Err(invalid_admin());
                }
                let policy = self.policy()?;
                Ok(text_result(&json!({"enabled":policy.as_ref().is_some_and(|p|p.enabled),"issuer":policy.map(|p|p.issuer.clone()),
                    "blocked":self.failed.load(Ordering::Acquire),"transactional":true,"device_durability_verified":false}).to_string(),false))
            }
            "uwp_oauth_pairing" | "uwp_oauth_consents" | "uwp_oauth_clients"
            | "uwp_oauth_decide" | "uwp_oauth_revoke" => {
                let router = self.router_locked()?.ok_or_else(unavailable)?;
                match name {
                    "uwp_oauth_pairing" => {
                        if !object.is_empty() {
                            return Err(invalid_admin());
                        }
                        router.local(|oauth, now| oauth.open_pairing(now));
                        self.pairing_until
                            .store(now_seconds().saturating_add(180), Ordering::Release);
                        Ok(text_result(
                            "OAuth pairing is open for three minutes; named clients still require explicit consent.",
                            false,
                        ))
                    }
                    "uwp_oauth_consents" => {
                        if !object.is_empty() {
                            return Err(invalid_admin());
                        }
                        let pending=router.local(|oauth,now|oauth.pending(now).map(|c|json!({"id":c.id,"client_name":c.client_name,"redirect_uri":c.redirect_uri,"scopes":c.scopes.as_text()})).collect::<Vec<_>>());
                        Ok(text_result(&json!({"pending":pending}).to_string(), false))
                    }
                    "uwp_oauth_clients" => {
                        if !object.is_empty() {
                            return Err(invalid_admin());
                        }
                        let clients=router.local(|oauth,_|oauth.trusted().map(|c|json!({"client_id":c.client_id,"name":c.name,"scopes":c.scopes.as_text(),"last_activity":c.last_activity})).collect::<Vec<_>>());
                        Ok(text_result(&json!({"clients":clients}).to_string(), false))
                    }
                    "uwp_oauth_decide" => {
                        if object.len() != 3 {
                            return Err(invalid_admin());
                        }
                        let id = args["id"]
                            .as_str()
                            .filter(|s| s.len() == 43)
                            .ok_or_else(invalid_admin)?;
                        let name = args["client_name"]
                            .as_str()
                            .filter(|s| s.len() <= 96)
                            .ok_or_else(invalid_admin)?;
                        let approved = args["approved"].as_bool().ok_or_else(invalid_admin)?;
                        router.local(|oauth, now| {
                            if !oauth
                                .pending(now)
                                .any(|c| c.id == id && c.client_name == name)
                            {
                                return Err(invalid_admin());
                            }
                            oauth.decide(now, id, approved).map_err(|_| invalid_admin())
                        })?;
                        Ok(text_result(
                            "Consent decision recorded; the client must finish PKCE token exchange.",
                            false,
                        ))
                    }
                    _ => {
                        if object.len() != 1 {
                            return Err(invalid_admin());
                        }
                        let id = args["client_id"]
                            .as_str()
                            .filter(|s| s.len() == 32)
                            .ok_or_else(invalid_admin)?;
                        let journal = self.journal_locked(false)?.ok_or_else(unavailable)?;
                        let transaction =
                            journal.begin(Kind::Revoke).map_err(|_| self.failure())?;
                        admitted_mutation.set(true);
                        let affected = router
                            .local(|oauth, _| {
                                oauth.revoke_client(id)?;
                                oauth.execution_revocations_for_client(id)
                            })
                            .map_err(|_| self.failure())?;
                        self.finish_transaction(transaction)?;
                        *pending_drain.borrow_mut() = affected.map(|batch| ExecutionDrain {
                            batch,
                            global: false,
                        });
                        #[cfg(any(target_vendor = "uwp", test))]
                        if self.execution.is_none() {
                            cancel_game_work(None);
                        }
                        Ok(text_result("Named client authorization revoked.", false))
                    }
                }
            }
            _ => Err(Fault::new(404, -32601, "Unknown administration tool")),
        }
    }
}

fn required_scope(name: &str) -> Option<Scopes> {
    if SCOPED_LAUNCHER_ENABLED && name == "uwp_launcher_snapshot" {
        return Some(Scopes::LAUNCHER_READ);
    }
    if SCOPED_LAUNCHER_ENABLED && SCOPED_LAUNCHER_MANAGE_ENABLED && name == "uwp_launcher_action" {
        return Some(Scopes::LAUNCHER_MANAGE);
    }
    match name {
        "uwp_host_status" => Some(Scopes::LAUNCHER_READ),
        "uwp_startup_trace" => Some(Scopes::GAME_OBSERVE),
        _ => {
            #[cfg(any(target_vendor = "uwp", test))]
            if let Some(game) = name
                .strip_prefix("game_")
                .filter(|name| GAME_TOOLS.contains(name))
            {
                return Some(if game_observation(game) {
                    Scopes::GAME_OBSERVE
                } else {
                    Scopes::GAME_CONTROL
                });
            }
            None
        }
    }
}
struct ScopedTools;
impl Backend for ScopedTools {
    fn list(&self, principal: &Principal) -> Vec<Value> {
        if !control_enabled() || GAME_NO_AI.load(Ordering::Acquire) || !principal.is_active() {
            return Vec::new();
        }
        let mut tools = HostTools.list();
        #[cfg(target_vendor = "uwp")]
        if SCOPED_LAUNCHER_ENABLED {
            tools.push(json!({"name":"uwp_launcher_snapshot","description":"Read a redacted synchronous launcher snapshot.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}}));
        }
        #[cfg(target_vendor = "uwp")]
        if SCOPED_LAUNCHER_ENABLED && SCOPED_LAUNCHER_MANAGE_ENABLED {
            tools.push(launcher::scoped_action_tool(SCOPED_LAUNCHER_PLAY_ENABLED));
        }
        tools
            .into_iter()
            .filter(|tool| {
                tool["name"]
                    .as_str()
                    .and_then(required_scope)
                    .is_some_and(|scope| principal.scopes.contains(scope))
            })
            .collect()
    }
    fn required(&self, name: &str) -> Option<Scopes> {
        required_scope(name)
    }
    fn call(
        &self,
        principal: &Principal,
        name: &str,
        args: &Value,
        disconnected: &dyn Fn() -> bool,
    ) -> Result<Value, Fault> {
        let scope = required_scope(name).ok_or_else(|| Fault::new(404, -32601, "Unknown tool"))?;
        if !control_enabled()
            || GAME_NO_AI.load(Ordering::Acquire)
            || !principal.is_active()
            || !principal.scopes.contains(scope)
            || disconnected()
        {
            return Err(Fault::new(403, -32000, "Control authorization is inactive"));
        }
        #[cfg(any(target_vendor = "uwp", test))]
        if let Some(game) = name.strip_prefix("game_") {
            return Ok(call_game_authorized(
                game,
                args,
                Some(principal.clone()),
                disconnected,
            ));
        }
        HostTools.call(name, args)
    }
    fn call_with_response(
        &self,
        principal: &Principal,
        name: &str,
        args: &Value,
        disconnected: &dyn Fn() -> bool,
        response: &ResponseLifetime,
    ) -> Result<Value, Fault> {
        #[cfg(target_vendor = "uwp")]
        if SCOPED_LAUNCHER_ENABLED && name == "uwp_launcher_snapshot" {
            if !args.as_object().is_some_and(|args| args.is_empty()) {
                return Err(Fault::new(400, -32602, "Expected empty arguments"));
            }
            if !scoped_snapshot_allowed() || disconnected() {
                return Err(unavailable());
            }
            // Reserve the fourth listener worker for status/revocation while
            // admitted game/legacy/scoped UI requests wait on the dispatcher.
            let _slot = scoped_snapshot_slot()?;
            let admission = principal
                .try_admit_execution(Scopes::LAUNCHER_READ)
                .map_err(|_| unavailable())?;
            let fence = SCOPED_UI_FENCE.get().ok_or_else(unavailable)?;
            return scoped_snapshot::read(
                &scoped_snapshot::Native,
                admission,
                fence,
                response,
                scoped_snapshot_allowed,
                disconnected,
            );
        }
        #[cfg(target_vendor = "uwp")]
        if SCOPED_LAUNCHER_ENABLED
            && SCOPED_LAUNCHER_MANAGE_ENABLED
            && name == "uwp_launcher_action"
        {
            let action = launcher::parse_action(args)?;
            if action.is_scoped_play_candidate() && SCOPED_LAUNCHER_PLAY_ENABLED {
                let fence = SCOPED_UI_FENCE.get().ok_or_else(unavailable)?;
                return scoped_play_route::call(
                    &scoped_play_native::UwpNativeQueue,
                    principal,
                    action,
                    fence,
                    response,
                    SCOPED_LAUNCHER_ENABLED
                        && SCOPED_LAUNCHER_MANAGE_ENABLED
                        && SCOPED_LAUNCHER_PLAY_ENABLED,
                    scoped_launcher_play_allowed,
                    disconnected,
                );
            }
            if !action.is_scoped_sync_candidate() {
                return Err(Fault::new(
                    403,
                    -32000,
                    if SCOPED_LAUNCHER_PLAY_ENABLED {
                        "Only renderer selection and Play are available to scoped launcher management"
                    } else {
                        "Only synchronous renderer selection is available to scoped launcher management"
                    },
                ));
            }
            if !scoped_launcher_action_allowed() || disconnected() {
                return Err(unavailable());
            }
            let _slot = scoped_snapshot_slot()?;
            let admission = principal
                .try_admit_execution(Scopes::LAUNCHER_MANAGE)
                .map_err(|_| unavailable())?;
            let fence = SCOPED_UI_FENCE.get().ok_or_else(unavailable)?;
            return scoped_launcher::action(
                &scoped_launcher::Native,
                action,
                admission,
                fence,
                response,
                scoped_launcher_action_allowed,
                disconnected,
            );
        }
        let _ = response;
        self.call(principal, name, args, disconnected)
    }
}

const ADMIN_NAMES: &[&str] = &[
    "uwp_oauth_status",
    "uwp_oauth_enable",
    "uwp_oauth_pairing",
    "uwp_oauth_consents",
    "uwp_oauth_decide",
    "uwp_oauth_clients",
    "uwp_oauth_revoke",
    "uwp_oauth_reset",
];
struct LegacyTools<'a, S, B> {
    host: &'a OAuthHost<S, B>,
}
impl<S: SecretStore + Clone, B: RecordStore + Clone> Tools for LegacyTools<'_, S, B> {
    fn list(&self) -> Vec<Value> {
        if !control_enabled() || GAME_NO_AI.load(Ordering::Acquire) {
            return Vec::new();
        }
        let mut tools = HostTools.list();
        #[cfg(all(target_vendor = "uwp", feature = "mcp"))]
        tools.extend(launcher::list());
        for name in ADMIN_NAMES {
            let (properties, required) = match *name {
                "uwp_oauth_enable" => (json!({"enabled":{"type":"boolean"}}), vec!["enabled"]),
                "uwp_oauth_decide" => (
                    json!({"id":{"type":"string","maxLength":43},"client_name":{"type":"string","maxLength":96},"approved":{"type":"boolean"}}),
                    vec!["id", "client_name", "approved"],
                ),
                "uwp_oauth_revoke" => (
                    json!({"client_id":{"type":"string","maxLength":32}}),
                    vec!["client_id"],
                ),
                "uwp_oauth_reset" => (json!({"confirm":{"type":"boolean"}}), vec!["confirm"]),
                _ => (json!({}), vec![]),
            };
            tools.push(json!({"name":name,"description":"Legacy desktop administrator: manage named OAuth authorization. Token credentials are issued only by normal PKCE token exchange.","inputSchema":{"type":"object","properties":properties,"required":required,"additionalProperties":false}}));
        }
        tools
    }
    fn call(&self, name: &str, args: &Value) -> Result<Value, Fault> {
        if !control_enabled() || GAME_NO_AI.load(Ordering::Acquire) {
            return Err(unavailable());
        }
        if ADMIN_NAMES.contains(&name) {
            self.host.admin(name, args)
        } else {
            #[cfg(all(target_vendor = "uwp", feature = "mcp"))]
            if launcher::is_tool(name) {
                return launcher::call(name, args);
            }
            HostTools.call(name, args)
        }
    }
}

#[cfg(target_vendor = "uwp")]
#[derive(Clone, Copy)]
struct Vault;
#[cfg(target_vendor = "uwp")]
impl SecretStore for Vault {
    type Error = <CredentialLocker as SecretStore>::Error;
    fn get(&self, key: &str) -> Result<Option<String>, Self::Error> {
        CredentialLocker.get(key)
    }
    fn set(&self, key: &str, value: &str) -> Result<(), Self::Error> {
        CredentialLocker.set(key, value)
    }
    fn remove(&self, key: &str) -> Result<(), Self::Error> {
        CredentialLocker.remove(key)
    }
}
#[cfg(target_vendor = "uwp")]
fn oauth_host() -> &'static OAuthHost<Vault, NativeRecordStore> {
    static HOST: OnceLock<OAuthHost<Vault, NativeRecordStore>> = OnceLock::new();
    HOST.get_or_init(|| {
        let mut host = OAuthHost::with_record(Vault, NativeRecordStore);
        // Native XAML registers the UI thread before scheduling this worker.
        // If ordering is violated, execution remains absent and dispatch fails
        // closed rather than capturing an arbitrary worker thread.
        host.configure_scoped_execution(
            SCOPED_LAUNCHER_ENABLED,
            SCOPED_UI_FENCE.get().map(Fence::ui_thread),
            SCOPED_UI_REGISTRATION_FAILED.load(Ordering::Acquire),
        );
        host
    })
}

#[cfg(target_vendor = "uwp")]
fn registered_execution_registry(
    ui_thread: Option<std::thread::ThreadId>,
    failed: bool,
) -> Option<ExecutionRegistry> {
    if failed {
        return None;
    }
    // Called on the listener lifecycle worker after native XAML registered the
    // verified UI thread. Never capture the caller's thread as the UI owner.
    ui_thread.and_then(|ui| ExecutionRegistry::new(ui, 128, 4).ok())
}

/// Prepare OAuth-only listener startup using the authoritative protected policy.
/// Called on the host's background lifecycle thread before binding. This opens
/// no socket and does not enable dispatch. If bind fails after returning 1,
/// the host must call `horizon_uwp_mcp_revoke` to release a healthy guard.
/// 0 means disabled/missing policy; negative means guarded/storage failure.
#[cfg(target_vendor = "uwp")]
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_oauth_ready() -> i32 {
    oauth_host().ready()
}

struct HostTools;

impl Tools for HostTools {
    fn list(&self) -> Vec<Value> {
        let mut tools = vec![
            json!({
                "name": "uwp_host_status",
                "description": "Read the last recorded UWP host and game startup phase.",
                "inputSchema": {"type": "object", "properties": {}, "additionalProperties": false}
            }),
            json!({
                "name": "uwp_startup_trace",
                "description": "Read bounded, sanitized renderer startup events when diagnostic tracing is enabled.",
                "inputSchema": {"type": "object", "properties": {"cursor": {"type":"integer", "minimum":0}, "trace_id": {"type":"string"}}, "additionalProperties": false}
            }),
        ];
        #[cfg(target_vendor = "uwp")]
        tools.push(wait_ready_tool());
        #[cfg(target_vendor = "uwp")]
        for command in commands::COMMANDS
            .iter()
            .filter(|c| c.mcp && !c.local && GAME_TOOLS.contains(&commands::tool_name(c).as_str()))
        {
            tools.push(game_tool(command));
        }
        tools
    }

    fn call(&self, name: &str, args: &Value) -> Result<Value, Fault> {
        #[cfg(target_vendor = "uwp")]
        if let Some(game_name) = name.strip_prefix("game_") {
            if GAME_TOOLS.contains(&game_name) {
                return Ok(call_game(game_name, args));
            }
        }
        if name != "uwp_host_status" && name != "uwp_startup_trace" {
            return Err(Fault::new(404, -32601, "Unknown tool"));
        }
        if name == "uwp_startup_trace" {
            let Some(object) = args.as_object() else {
                return Err(Fault::new(400, -32602, "Expected object"));
            };
            if object.keys().any(|k| k != "cursor" && k != "trace_id") {
                return Err(Fault::new(400, -32602, "Unknown argument"));
            }
            if let Some(id) = object.get("trace_id") {
                if id.as_str() != TRACE_ID.get().map(String::as_str) {
                    return Err(Fault::new(
                        400,
                        -32602,
                        "Trace changed; restart from cursor zero",
                    ));
                }
            }
            let cursor = match object.get("cursor") {
                None => 0,
                Some(value) => value
                    .as_u64()
                    .ok_or_else(|| Fault::new(400, -32602, "Invalid cursor"))?,
            };
            if cursor != 0 && !object.contains_key("trace_id") {
                return Err(Fault::new(
                    400,
                    -32602,
                    "Trace ID required for nonzero cursor",
                ));
            }
            return Ok(match trace_page(cursor) {
                Some((events, next)) => text_result(
                    &json!({"events": events, "next_cursor": next, "trace_id": TRACE_ID.get()})
                        .to_string(),
                    false,
                ),
                None => text_result("Startup trace is unavailable or not enabled.", true),
            });
        }
        if !args.as_object().is_some_and(|v| v.is_empty()) {
            return Err(Fault::new(400, -32602, "Expected empty arguments"));
        }
        let phase = match PHASE.load(Ordering::Acquire) {
            1 => "launcher_preparing",
            2 => "launcher_ready",
            3 => "launcher_unavailable",
            4 => "game_starting",
            _ => "host_starting",
        };
        let last = HEARTBEAT.load(Ordering::Acquire);
        let age = (last != 0).then(|| now_seconds().saturating_sub(last));
        let responsive = age.is_some_and(|seconds| seconds <= 5);
        let state = json!({"phase": phase, "game_thread_heartbeat_age_seconds": age,
            "game_thread_responsive": responsive,
            "game_ready": responsive && GAME_READY.load(Ordering::Acquire),
            "note": "Phase is the last recorded phase; readiness is based on a recent game-thread poll."});
        Ok(text_result(&state.to_string(), false))
    }
}

/// Called only for a TLS connection accepted by the in-process native listener.
/// Authorization is checked by the protected policy/router or the explicitly
/// provisioned legacy gate before dispatch. Native ABI currently has no peer
/// disconnect probe; application cancellation and scoped revocation still apply.
#[unsafe(no_mangle)]
#[cfg(target_vendor = "uwp")]
pub unsafe extern "C" fn horizon_uwp_mcp_connection(
    _application: *mut std::ffi::c_void,
    connection: *mut std::ffi::c_void,
    read: horizon_uwp_mcp::transport::ReadCallback,
    write: horizon_uwp_mcp::transport::WriteCallback,
) {
    unsafe extern "C" {
        fn horizon_mcp_connection_attach_completion(
            connection: *mut std::ffi::c_void,
            owned: *mut std::ffi::c_void,
            release: unsafe extern "C" fn(*mut std::ffi::c_void),
        ) -> i32;
    }
    let response_owner = SCOPED_LAUNCHER_ENABLED.then(ResponseLifetime::new);
    if let Some(owner) = &response_owner {
        let context = owner.clone().into_native_context();
        if unsafe {
            horizon_mcp_connection_attach_completion(
                connection,
                context,
                horizon_uwp_mcp::transport::response_lifetime::release_native_context,
            )
        } != 0
        {
            unsafe {
                horizon_uwp_mcp::transport::response_lifetime::release_native_context(context);
            }
            return;
        }
    }
    let _ = unsafe {
        horizon_uwp_mcp::transport::serve_secure_handler_io(connection, read, write, |request| {
            oauth_host().handle_retained(request, &|| !control_enabled(), response_owner.as_deref())
        })
    };
}

#[cfg(test)]
mod tests {
    use super::*;
    static SERIAL: std::sync::Mutex<()> = std::sync::Mutex::new(());

    #[test]
    fn wait_ready_metadata_describes_uwp_deadline_and_single_observation() {
        let tool = wait_ready_tool();
        let description = tool["description"].as_str().unwrap();
        assert!(description.contains("SECONDS defaults to 10 and is clamped to 0..10"));
        assert!(description.contains("Zero or negative SECONDS makes one status check"));
        assert!(description.contains("up to 10 seconds to receive its reply"));
        assert!(!description.contains("120"));
        // Bounds describe runtime clamping, not new input rejection rules.
        assert_eq!(
            tool["inputSchema"],
            json!({
                "type":"object", "required":[], "properties":{"seconds":{
                    "type":"number",
                    "description":"how long UWP waits (default 10, clamped to 0..10); zero or negative makes one status check with a 10-second response window"
                }}
            })
        );
    }

    #[test]
    fn game_metadata_restores_usage_without_platform_claims_or_lost_extensions() {
        let tool = |name| game_tool(commands::COMMANDS.iter().find(|c| c.name == name).unwrap());
        assert_eq!(
            tool("block")["description"],
            "In the running game (start it with play): The block state at a position. Usage: horizon-ctl block X Y Z"
        );
        assert_eq!(
            tool("screenshot")["description"],
            "In the running game (start it with play): Capture the game window and return it as a PNG image."
        );
        for name in ["place", "interact"] {
            let value = tool(name);
            assert!(value["description"].as_str().unwrap().contains("[--sneak]"));
            assert_eq!(
                value["inputSchema"]["properties"]["sneak"]["type"],
                "boolean"
            );
            assert!(
                !value["inputSchema"]["required"]
                    .as_array()
                    .unwrap()
                    .contains(&json!("sneak"))
            );
        }
        assert!(
            tool("goto")["description"]
                .as_str()
                .unwrap()
                .contains("10-second response deadline")
        );
        let hello = tool("hello");
        assert!(
            !hello["description"]
                .as_str()
                .unwrap()
                .contains("serverInfo")
        );
        assert_eq!(
            hello["outputSchema"]["properties"]["release"]["description"],
            "the game's version"
        );
        for name in ["options-get", "options-set"] {
            assert!(
                !tool(name)["description"]
                    .as_str()
                    .unwrap()
                    .contains("Wii U")
            );
        }
        for command in commands::COMMANDS.iter().filter(|c| {
            matches!(
                commands::tool_name(c).as_str(),
                "click"
                    | "click_button"
                    | "mouse_move"
                    | "open"
                    | "options"
                    | "release"
                    | "set"
                    | "stop"
                    | "key"
                    | "mouse"
            )
        }) {
            assert_eq!(game_tool(command)["description"], command.summary);
        }
    }

    #[test]
    fn game_metadata_preserves_all_command_input_constraints_except_empty_screenshot_required() {
        for command in commands::COMMANDS
            .iter()
            .filter(|c| c.mcp && !c.local && GAME_TOOLS.contains(&commands::tool_name(c).as_str()))
        {
            let mut expected = commands::schema(command);
            if command.name == "screenshot" {
                assert_eq!(expected["required"], json!([]));
                expected.as_object_mut().unwrap().remove("required");
                assert_eq!(expected, json!({"type":"object","properties":{}}));
            }
            assert_eq!(game_tool(command)["inputSchema"], expected);
        }
    }

    fn output_status_fixture() -> Value {
        // Independent producer-shaped fixture: all 27 documented fields and
        // additional/nested values which the canonical schema leaves open.
        json!({
            "screen":"playing", "debug":{"overlay":false},
            "dimension":"minecraft:overworld", "creative":false,
            "player":{"position":[0,64,0]}, "yaw":0.5, "pitch":0,
            "target":null, "selected":1, "held":null, "offhand":null,
            "keys":[], "fps":60.25, "frames":1, "ticks":2, "day_time":3,
            "uptime_seconds":0.25, "render_distance":8, "chunks":9,
            "mobs":0, "block_entities":0, "pending_chunks":0,
            "streaming":{"meshing":0}, "lod":{"distance":0},
            "renderer":{"backend":"dx11","driver":""},
            "display":null, "server":null,
            "future_extension":{"nested":[null,true,1,"retained"]}
        })
    }

    #[test]
    fn hello_status_output_schemas_validate_required_fields_and_preserve_values() {
        let hello = json!({"protocol":"0.1.0","release":"fixture","features":["game"],"extra":42});
        for (name, value, required) in
            [("hello", hello, 3), ("status", output_status_fixture(), 27)]
        {
            let command = commands::COMMANDS.iter().find(|c| c.name == name).unwrap();
            let schema = game_tool(command)["outputSchema"].clone();
            assert_eq!(schema["required"].as_array().unwrap().len(), required);
            let result = game_reply_result(command, value.clone());
            assert_eq!(result["isError"], false);
            assert_eq!(result["structuredContent"], value);
            assert_eq!(result["content"][0]["text"], value.to_string());
            for key in schema["required"].as_array().unwrap() {
                let key = key.as_str().unwrap();
                let mut partial = value.clone();
                partial.as_object_mut().unwrap().remove(key);
                let result = game_reply_result(command, partial.clone());
                assert_eq!(result["isError"], true, "missing {name}.{key}");
                assert!(result.get("structuredContent").is_none());
                assert_eq!(result["content"][0]["text"], partial.to_string());
                let mut wrong = value.clone();
                wrong[key] = if value[key].is_array() {
                    json!({})
                } else {
                    json!([])
                };
                assert_eq!(
                    game_reply_result(command, wrong)["isError"],
                    true,
                    "type {name}.{key}"
                );
            }
        }
        let command = commands::COMMANDS
            .iter()
            .find(|c| c.name == "status")
            .unwrap();
        let mut nullable = output_status_fixture();
        for key in [
            "player", "target", "held", "offhand", "renderer", "display", "server",
        ] {
            nullable[key] = Value::Null;
        }
        assert_eq!(
            game_reply_result(command, nullable.clone())["structuredContent"],
            nullable
        );
        let other = commands::COMMANDS
            .iter()
            .find(|c| c.name == "options-get")
            .unwrap();
        assert!(game_tool(other).get("outputSchema").is_none());
    }

    #[test]
    fn hello_status_output_validation_rejects_nonobjects_and_unknown_constraints() {
        let command = commands::COMMANDS
            .iter()
            .find(|c| c.name == "hello")
            .unwrap();
        for value in [
            Value::Null,
            json!([]),
            json!(true),
            json!(1),
            json!("reply"),
        ] {
            let result = game_reply_result(command, value.clone());
            assert_eq!(result["isError"], true);
            assert!(result.get("structuredContent").is_none());
            assert_eq!(result["content"][0]["text"], value.to_string());
        }
        for value in [
            json!({"error":"unavailable","more":1}),
            json!({"error":null}),
        ] {
            assert_eq!(
                game_reply_result(command, value.clone()),
                text_result(&value.to_string(), true)
            );
        }
        assert!(!game_output_matches(
            &json!({"type":"number","minimum":1}),
            &json!(2)
        ));
        assert!(!game_output_matches(
            &json!({"type":"object","required":["nested"],"properties":{"nested":{"type":"array","items":{"type":"string"}}}}),
            &json!({"nested":["x"]})
        ));
        assert!(game_output_matches(&json!({"type":"integer"}), &json!(1.0)));
        assert!(!game_output_matches(
            &json!({"type":"integer"}),
            &json!(1.5)
        ));
    }

    #[test]
    fn hello_status_actual_queue_returns_structured_results_and_errors() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        for (name, reply, structured, error) in [
            (
                "hello",
                json!({"protocol":"0.1.0","release":"fixture","features":[]}).to_string(),
                true,
                false,
            ),
            ("status", output_status_fixture().to_string(), true, false),
            (
                "hello",
                json!({"protocol":"0.1.0"}).to_string(),
                false,
                true,
            ),
            (
                "status",
                json!({"player":{},"pending_chunks":0,"server":null}).to_string(),
                false,
                true,
            ),
            (
                "status",
                json!({"error":"not ready","context":"unchanged"}).to_string(),
                false,
                true,
            ),
            ("hello", "[1,2]".into(), false, true),
            ("hello", "malformed-json".into(), false, true),
        ] {
            wait_test_ready();
            let worker = std::thread::spawn(move || call_game(name, &json!({})));
            let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
            let work = loop {
                if let Some(work) = poll_game(false, true).0 {
                    break work;
                }
                assert!(
                    std::time::Instant::now() < deadline,
                    "reply request not queued"
                );
                std::thread::yield_now();
            };
            assert_eq!(work.line, name);
            work.reply.send(reply.clone()).unwrap();
            let result = worker.join().unwrap();
            assert_eq!(result["isError"], error);
            assert_eq!(result.get("structuredContent").is_some(), structured);
            match serde_json::from_str::<Value>(&reply) {
                Ok(value) => {
                    assert_eq!(result["content"][0]["text"], value.to_string());
                    if structured {
                        assert_eq!(result["structuredContent"], value);
                    }
                }
                Err(_) => assert_eq!(
                    result,
                    text_result("The game returned an invalid response.", true)
                ),
            }
        }
    }

    #[test]
    fn wait_ready_requires_real_complete_status_fields() {
        let complete = json!({"player":{"position":[0,64,0]},"pending_chunks":0,"server":null});
        assert!(world_status_ready(&complete));
        for incomplete in [
            json!({}),
            json!({"ok":true}),
            json!({"player":null,"pending_chunks":0,"server":null}),
            json!({"player":{},"pending_chunks":1,"server":null}),
            json!({"player":{},"pending_chunks":0,"server":{"loaded":false}}),
            json!({"player":{},"pending_chunks":0,"server":{}}),
            json!({"player":{},"pending_chunks":0}),
            json!({"player":{},"pending_chunks":"0","server":null}),
            json!({"error":"loading","player":{},"pending_chunks":0,"server":null}),
        ] {
            assert!(!world_status_ready(&incomplete), "accepted {incomplete}");
        }
        assert!(world_status_ready(
            &json!({"player":{},"pending_chunks":0,"server":{"loaded":true}})
        ));
    }

    fn wait_test_ready() {
        queue().lock().unwrap().clear();
        ENABLED.store(true, Ordering::Release);
        GAME_NO_AI.store(false, Ordering::Release);
        REVOKED.store(false, Ordering::Release);
        GAME_READY.store(true, Ordering::Release);
        HEARTBEAT.store(now_seconds(), Ordering::Release);
    }

    fn take_wait_status() -> Work {
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        loop {
            if let Some(work) = queue().lock().unwrap().pop_front() {
                assert_eq!(work.line, "status");
                assert!(!work.controls);
                return work;
            }
            assert!(std::time::Instant::now() < deadline, "status not queued");
            std::thread::yield_now();
        }
    }

    #[test]
    fn wait_ready_observer_waits_for_executed_world_status_and_reserves_worker() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (_, _, observer) = enroll_scope(&host, "game.observe");
        wait_test_ready();
        let other_slots = [
            GameCallSlot::acquire().unwrap(),
            GameCallSlot::acquire().unwrap(),
        ];
        let worker = std::thread::spawn(move || {
            ScopedTools
                .call(&observer, "game_wait_ready", &json!({"seconds":2}), &|| {
                    false
                })
                .unwrap_or_else(|_| panic!("observer wait-ready call failed"))
        });
        let first = take_wait_status();
        assert!(
            !worker.is_finished(),
            "queued is not observed world readiness"
        );
        first
            .reply
            .send(r#"{"player":null,"pending_chunks":0,"server":null}"#.into())
            .unwrap();
        let second = take_wait_status();
        assert!(!worker.is_finished(), "no player is not ready");
        assert!(
            GameCallSlot::acquire().is_none(),
            "wait must retain its listener slot"
        );
        assert!(HostTools.call("uwp_host_status", &json!({})).is_ok());
        second
            .reply
            .send(r#"{"player":{},"pending_chunks":0,"server":{"loaded":true}}"#.into())
            .unwrap();
        let result = worker.join().unwrap();
        assert_eq!(result["isError"], false);
        drop(other_slots);
        assert_eq!(GAME_CALLS.load(Ordering::Acquire), 0);
    }

    #[test]
    fn wait_ready_checks_scope_arguments_and_total_deadline() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (_, _, reader) = enroll_scope(&host, "launcher.read");
        wait_test_ready();
        assert_eq!(
            required_scope("game_wait_ready"),
            Some(Scopes::GAME_OBSERVE)
        );
        assert!(
            ScopedTools
                .call(&reader, "game_wait_ready", &json!({}), &|| false)
                .is_err()
        );
        for invalid in [json!({"seconds":"1"}), json!({"extra":true}), json!([])] {
            assert_eq!(call_game("wait_ready", &invalid)["isError"], true);
        }
        assert!(queue().lock().unwrap().is_empty());
        let before = std::time::Instant::now();
        let response = call_game("wait_ready", &json!({"seconds":0.04}));
        assert_eq!(response["isError"], true);
        assert!(
            before.elapsed() < std::time::Duration::from_secs(1),
            "status wait exceeded requested deadline"
        );
        assert!(
            queue().lock().unwrap().is_empty(),
            "timed out observation remained queued"
        );
        let worker = std::thread::spawn(|| call_game("wait_ready", &json!({"seconds":120})));
        let work = take_wait_status();
        assert!(
            work.deadline
                .saturating_duration_since(std::time::Instant::now())
                <= std::time::Duration::from_secs(10)
        );
        work.reply.send(r#"{"error":"not ready"}"#.into()).unwrap();
        assert_eq!(worker.join().unwrap()["isError"], true);
    }

    #[test]
    fn wait_ready_zero_and_negative_seconds_still_observe_status_once() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        for seconds in [0.0, -1.0] {
            for ready in [false, true] {
                wait_test_ready();
                let worker = std::thread::spawn(move || {
                    call_game("wait_ready", &json!({"seconds":seconds}))
                });
                let request = take_wait_status();
                assert!(!worker.is_finished(), "first status attempt was skipped");
                let remaining = request
                    .deadline
                    .saturating_duration_since(std::time::Instant::now());
                assert!(remaining <= std::time::Duration::from_secs(10));
                assert!(remaining > std::time::Duration::ZERO);
                let reply = if ready {
                    r#"{"player":{},"pending_chunks":0,"server":null}"#
                } else {
                    r#"{"player":null,"pending_chunks":1,"server":null}"#
                };
                request.reply.send(reply.into()).unwrap();
                assert_eq!(worker.join().unwrap()["isError"], !ready);
                assert!(
                    queue().lock().unwrap().is_empty(),
                    "zero timeout polled twice"
                );
                assert_eq!(GAME_CALLS.load(Ordering::Acquire), 0);
            }
        }
    }

    #[test]
    fn wait_ready_zero_first_attempt_cancels_on_disconnect() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        wait_test_ready();
        let generation = GENERATION.load(Ordering::Acquire);
        let disconnected = std::sync::Arc::new(AtomicBool::new(false));
        let signal = disconnected.clone();
        let worker = std::thread::spawn(move || {
            wait_game_ready(&json!({"seconds":0}), None, &|| {
                signal.load(Ordering::Acquire)
            })
        });
        let request = take_wait_status();
        disconnected.store(true, Ordering::Release);
        assert_eq!(worker.join().unwrap()["isError"], true);
        assert!(request.cancelled.load(Ordering::Acquire));
        assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        assert_eq!(GAME_CALLS.load(Ordering::Acquire), 0);
        assert!(queue().lock().unwrap().is_empty());
    }

    #[test]
    fn wait_ready_generation_change_and_no_ai_during_pause_prevent_next_poll() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (_, _, observer) = enroll_scope(&host, "game.observe");
        for no_ai in [false, true] {
            wait_test_ready();
            let principal = observer.clone();
            let (paused, entered_pause) = std::sync::mpsc::channel();
            let (resume, resumed) = std::sync::mpsc::channel();
            let worker = std::thread::spawn(move || {
                wait_game_ready_with_pause(
                    &json!({"seconds":2}),
                    Some(principal),
                    &|| false,
                    &|duration| {
                        assert!(duration <= std::time::Duration::from_millis(50));
                        paused.send(()).unwrap();
                        resumed
                            .recv_timeout(std::time::Duration::from_secs(2))
                            .unwrap();
                    },
                )
            });
            take_wait_status()
                .reply
                .send(r#"{"player":null,"pending_chunks":1,"server":null}"#.into())
                .unwrap();
            entered_pause
                .recv_timeout(std::time::Duration::from_secs(2))
                .unwrap();
            assert!(queue().lock().unwrap().is_empty());
            let generation = GENERATION.load(Ordering::Acquire);
            if no_ai {
                GAME_NO_AI.store(true, Ordering::Release);
            } else {
                GENERATION.fetch_add(1, Ordering::AcqRel);
            }
            let changed_generation = GENERATION.load(Ordering::Acquire);
            resume.send(()).unwrap();
            assert_eq!(worker.join().unwrap()["isError"], true);
            assert!(
                queue().lock().unwrap().is_empty(),
                "another status was queued after cancellation"
            );
            assert_eq!(
                GENERATION.load(Ordering::Acquire),
                changed_generation,
                "observation cancelled another actor's work"
            );
            if no_ai {
                assert_eq!(changed_generation, generation);
            }
            assert!(observer.is_active());
            assert!(!REVOKED.load(Ordering::Acquire));
            assert_eq!(GAME_CALLS.load(Ordering::Acquire), 0);
        }
        GAME_NO_AI.store(false, Ordering::Release);
    }

    #[test]
    fn wait_ready_disconnect_and_revocation_cancel_without_control_side_effects() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (id, _, observer) = enroll_scope(&host, "game.observe");
        wait_test_ready();
        let generation = GENERATION.load(Ordering::Acquire);
        let disconnected = std::sync::Arc::new(AtomicBool::new(false));
        let signal = disconnected.clone();
        let principal = observer.clone();
        let worker = std::thread::spawn(move || {
            ScopedTools
                .call(&principal, "game_wait_ready", &json!({}), &|| {
                    signal.load(Ordering::Acquire)
                })
                .unwrap_or_else(|_| panic!("disconnect wait-ready call failed"))
        });
        let request = take_wait_status();
        disconnected.store(true, Ordering::Release);
        assert_eq!(worker.join().unwrap()["isError"], true);
        assert!(request.cancelled.load(Ordering::Acquire));
        assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        assert!(GAME_READY.load(Ordering::Acquire));
        assert!(observer.is_active());
        let principal = observer.clone();
        let worker = std::thread::spawn(move || {
            ScopedTools
                .call(&principal, "game_wait_ready", &json!({}), &|| false)
                .unwrap_or_else(|_| panic!("revocation wait-ready call failed"))
        });
        let request = take_wait_status();
        host.admin("uwp_oauth_revoke", &json!({"client_id":id}))
            .unwrap_or_else(|_| panic!("observer revocation failed"));
        assert_eq!(worker.join().unwrap()["isError"], true);
        assert!(!observer.is_active());
        assert!(request.cancelled.load(Ordering::Acquire));
        assert_eq!(GAME_CALLS.load(Ordering::Acquire), 0);
    }

    #[test]
    fn scoped_snapshot_saturation_reserves_status_and_revocation_worker() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (id, _, principal) = enroll(&host);
        let slots = [
            scoped_snapshot_slot().unwrap_or_else(|_| panic!("first slot")),
            scoped_snapshot_slot().unwrap_or_else(|_| panic!("second slot")),
            scoped_snapshot_slot().unwrap_or_else(|_| panic!("third slot")),
        ];
        assert_eq!(scoped_snapshot_slot().err().unwrap().status, 503);
        assert!(
            GameCallSlot::acquire().is_none(),
            "legacy and scoped waits must share the same limit"
        );
        assert!(HostTools.call("uwp_host_status", &json!({})).is_ok());
        let before = std::time::Instant::now();
        assert!(
            host.admin("uwp_oauth_revoke", &json!({"client_id":id}))
                .is_ok()
        );
        assert!(before.elapsed() < std::time::Duration::from_secs(1));
        assert!(!principal.is_active());
        assert_eq!(
            GAME_CALLS.load(Ordering::Acquire),
            3,
            "revocation must not steal another worker's slot"
        );
        drop(slots);
        assert!(scoped_snapshot_slot().is_ok());
    }

    #[test]
    fn free_text_arguments_allow_spaces_but_reject_control_characters() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        ENABLED.store(true, Ordering::Release);
        GAME_NO_AI.store(false, Ordering::Release);
        REVOKED.store(false, Ordering::Release);
        GAME_READY.store(true, Ordering::Release);
        HEARTBEAT.store(now_seconds(), Ordering::Release);
        let invalid = call_game("options_get", &json!({"keys":"fov\nquit"}));
        assert_eq!(invalid["isError"], true);
        assert!(queue().lock().unwrap().is_empty());
        let worker =
            std::thread::spawn(|| call_game("options_get", &json!({"keys":"fov renderDistance"})));
        let until = std::time::Instant::now() + std::time::Duration::from_secs(2);
        let work = loop {
            if let Some(work) = queue().lock().unwrap().pop_front() {
                break work;
            }
            assert!(std::time::Instant::now() < until, "request was not queued");
            std::thread::yield_now();
        };
        assert_eq!(work.line, "options-get fov renderDistance");
        work.reply.send(r#"{"ok":true}"#.into()).unwrap();
        assert_ne!(worker.join().unwrap()["isError"], true);
    }

    #[test]
    fn options_get_accepts_observer_scope_without_granting_settings_writes() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (_, _, observer) = enroll_scope(&host, "game.observe");
        let (_, _, launcher_reader) = enroll_scope(&host, "launcher.read");
        wait_test_ready();
        assert_eq!(
            required_scope("game_options_get"),
            Some(Scopes::GAME_OBSERVE)
        );
        assert_eq!(
            required_scope("game_options_set"),
            Some(Scopes::GAME_CONTROL)
        );
        assert!(
            ScopedTools
                .call(
                    &observer,
                    "game_options_set",
                    &json!({"key":"fov","value":"90"}),
                    &|| false
                )
                .is_err()
        );
        assert!(
            ScopedTools
                .call(&launcher_reader, "game_options_get", &json!({}), &|| false)
                .is_err()
        );
        assert!(queue().lock().unwrap().is_empty());
        let client = observer.client_id.clone();
        let worker = std::thread::spawn(move || {
            ScopedTools
                .call(
                    &observer,
                    "game_options_get",
                    &json!({"keys":"fov renderDistance"}),
                    &|| false,
                )
                .unwrap_or_else(|_| panic!("observer options read denied"))
        });
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        let work = loop {
            if let Some(work) = poll_game(false, true).0 {
                break work;
            }
            assert!(
                std::time::Instant::now() < deadline,
                "options observation not queued"
            );
            std::thread::yield_now();
        };
        assert_eq!(work.line, "options-get fov renderDistance");
        assert!(
            !active_principals()
                .lock()
                .unwrap()
                .iter()
                .any(|principal| principal.client_id == client)
        );
        work.reply
            .send(r#"{"options":{"fov":{"type":"integer","value":70}}}"#.into())
            .unwrap();
        assert_eq!(worker.join().unwrap()["isError"], false);
        host.shutdown();
    }

    #[test]
    fn options_get_observer_revoke_and_deadline_preserve_another_control_actor() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (_, _, controller) = enroll(&host);
        let (observer_id, _, observer) = enroll_scope(&host, "game.observe");
        wait_test_ready();
        let actor = controller.clone();
        let control = std::thread::spawn(move || {
            call_game_authorized("jump", &json!({}), Some(actor), &|| false)
        });
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        let executing = loop {
            if let Some(work) = poll_game(false, true).0 {
                break work;
            }
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        };
        let generation = GENERATION.load(Ordering::Acquire);
        let read = std::thread::spawn(move || {
            call_game_authorized(
                "options_get",
                &json!({"keys":"fov"}),
                Some(observer),
                &|| false,
            )
        });
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        loop {
            if let Some(work) = queue().lock().unwrap().front() {
                assert!(
                    !work.controls,
                    "option reads cannot acquire input ownership"
                );
                break;
            }
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        revoke_local(&host, &observer_id);
        assert_eq!(read.join().unwrap()["isError"], true);
        assert!(queue().lock().unwrap().is_empty());
        assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        assert!(!REVOKED.load(Ordering::Acquire));
        assert!(controller.is_active());
        assert!(!control.is_finished());
        let (_, _, observer) = enroll_scope(&host, "game.observe");
        let timed = call_game_request(
            "options_get",
            &json!({"keys":"fov"}),
            Some(observer),
            &|| false,
            std::time::Instant::now() + std::time::Duration::from_millis(100),
            None,
        );
        assert_eq!(timed["isError"], true);
        assert!(
            timed["content"][0]["text"]
                .as_str()
                .unwrap()
                .contains("in time")
        );
        assert!(queue().lock().unwrap().is_empty());
        assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        assert!(!REVOKED.load(Ordering::Acquire));
        assert!(controller.is_active());
        assert!(
            !control.is_finished(),
            "observer timeout must not complete another controller"
        );
        executing.reply.send(r#"{"ok":true}"#.into()).unwrap();
        assert_eq!(control.join().unwrap()["isError"], false);
        host.shutdown();
    }

    #[test]
    fn screenshot_waits_for_game_reply_and_returns_mcp_image() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        ENABLED.store(true, Ordering::Release);
        GAME_NO_AI.store(false, Ordering::Release);
        REVOKED.store(false, Ordering::Release);
        GAME_READY.store(true, Ordering::Release);
        HEARTBEAT.store(now_seconds(), Ordering::Release);
        let worker = std::thread::spawn(|| call_game("screenshot", &json!({})));
        let until = std::time::Instant::now() + std::time::Duration::from_secs(2);
        let work = loop {
            if let Some(work) = queue().lock().unwrap().pop_front() {
                break work;
            }
            assert!(
                std::time::Instant::now() < until,
                "screenshot was not queued"
            );
            std::thread::yield_now();
        };
        assert_eq!(work.line, "screenshot-mcp");
        assert!(!worker.is_finished());
        work.reply
            .send(r#"{"ok":true,"width":1,"height":1,"png_base64":"aGVsbG8="}"#.into())
            .unwrap();
        let response = worker.join().unwrap();
        assert_eq!(response["content"][0]["type"], "image");
        assert_eq!(response["content"][0]["mimeType"], "image/png");
        assert_eq!(response["content"][0]["data"], "aGVsbG8=");
    }

    #[test]
    fn game_admission_rejects_invalid_values_and_preserves_execution_result() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let invalid = call_game("move", &json!({"direction":"forward","seconds":"NaN"}));
        assert_eq!(invalid["isError"], true);
        assert!(queue().lock().unwrap().is_empty());
        let slots = [
            GameCallSlot::acquire().unwrap(),
            GameCallSlot::acquire().unwrap(),
            GameCallSlot::acquire().unwrap(),
        ];
        assert!(GameCallSlot::acquire().is_none());
        drop(slots);
        ENABLED.store(true, Ordering::Release);
        REVOKED.store(false, Ordering::Release);
        GAME_READY.store(true, Ordering::Release);
        HEARTBEAT.store(now_seconds(), Ordering::Release);
        let old = GENERATION.load(Ordering::Acquire);
        let worker = std::thread::spawn(|| call_game("status", &json!({})));
        let end = std::time::Instant::now() + std::time::Duration::from_secs(2);
        let work = loop {
            if let Some(work) = queue().lock().unwrap().pop_front() {
                break work;
            }
            assert!(std::time::Instant::now() < end, "request was not admitted");
            std::thread::yield_now();
        };
        assert_eq!(work.line, "status");
        assert_eq!(work.generation, old);
        assert!(!worker.is_finished(), "queued is not completed");
        work.reply.send(output_status_fixture().to_string()).unwrap();
        let result = worker.join().unwrap();
        assert_ne!(result["isError"], true);
        assert!(cancel_game_work(Some(old)));
        GAME_READY.store(true, Ordering::Release);
        assert!(
            !cancel_game_work(Some(old)),
            "old timeout must not cancel new runtime"
        );
        assert!(GAME_READY.load(Ordering::Acquire));
        REVOKED.store(false, Ordering::Release);
        HEARTBEAT.store(0, Ordering::Release);
        let response = call_game("stop", &json!({}));
        assert_eq!(response["isError"], true);
        assert!(
            REVOKED.load(Ordering::Acquire),
            "stalled game must receive a pending cancellation"
        );
    }

    #[test]
    fn trace_filter_exposes_only_bounded_renderer_fields() {
        let line = r#"{"ph":"X","name":"renderer.boot","ts":5,"dur":7,"args":{"token":"secret"}}"#;
        let data = format!(
            "bad partial\n{}\n{{\"ph\":\"i\",\"name\":\"user.private\",\"ts\":1}}\n{}",
            line,
            (0..140).map(|_| line).collect::<Vec<_>>().join("\n")
        );
        let events = sanitize_trace(&data, true);
        assert_eq!(events.len(), 128);
        assert_eq!(
            events[0],
            json!({"name":"renderer.boot","phase":"X","timestamp_us":5,"duration_us":7})
        );
        assert!(!serde_json::to_string(&events).unwrap().contains("secret"));
        let gpu = sanitize_trace(
            r#"{"ph":"X","name":"gpu.pipeline.create","ts":3,"dur":8,"args":{"label":"Horizon terrain","cpu_us":5,"token":"secret"}}"#,
            false,
        );
        assert_eq!(
            gpu[0],
            json!({"name":"gpu.pipeline.create","phase":"X","timestamp_us":3,"duration_us":8,"cpu_us":5,"label":"Horizon terrain"})
        );
        assert!(!serde_json::to_string(&gpu).unwrap().contains("secret"));
    }

    #[test]
    fn trace_pages_do_not_lose_events_or_consume_partial_lines() {
        let line = "{\"ph\":\"X\",\"name\":\"gpu.pipeline.create\",\"ts\":3}\n";
        let data = format!("{}{{\"ph\":", line.repeat(150));
        let bytes = data.as_bytes();
        let (first, cursor) =
            read_trace_page(std::io::Cursor::new(bytes), bytes.len() as u64, 0).unwrap();
        assert_eq!(first.len(), 128);
        let (second, end) =
            read_trace_page(std::io::Cursor::new(bytes), bytes.len() as u64, cursor).unwrap();
        assert_eq!(second.len(), 22);
        assert_eq!(end as usize, line.len() * 150);
        assert!(
            read_trace_page(
                std::io::Cursor::new(bytes),
                bytes.len() as u64,
                bytes.len() as u64 + 1
            )
            .is_none()
        );
    }

    #[derive(Clone, Default)]
    struct Store {
        values: std::sync::Arc<std::sync::Mutex<std::collections::BTreeMap<String, String>>>,
        fail: std::sync::Arc<std::sync::Mutex<Option<String>>>,
        panic: std::sync::Arc<std::sync::Mutex<Option<String>>>,
        record: std::sync::Arc<std::sync::Mutex<Option<Vec<u8>>>>,
        writes: std::sync::Arc<AtomicUsize>,
        fail_write: std::sync::Arc<AtomicUsize>,
        panic_write: std::sync::Arc<AtomicUsize>,
    }
    impl SecretStore for Store {
        type Error = ();
        fn get(&self, key: &str) -> Result<Option<String>, ()> {
            if self.panic.lock().unwrap().as_deref() == Some(key) {
                panic!("injected protected read panic");
            }
            if self.fail.lock().unwrap().as_deref() == Some(key) {
                return Err(());
            }
            Ok(self.values.lock().unwrap().get(key).cloned())
        }
        fn set(&self, key: &str, value: &str) -> Result<(), ()> {
            if self.panic.lock().unwrap().as_deref() == Some(key) {
                panic!("injected protected write panic");
            }
            if self.fail.lock().unwrap().as_deref() == Some(key) {
                return Err(());
            }
            self.values.lock().unwrap().insert(key.into(), value.into());
            Ok(())
        }
        fn remove(&self, key: &str) -> Result<(), ()> {
            if self.fail.lock().unwrap().as_deref() == Some(key) {
                return Err(());
            }
            self.values.lock().unwrap().remove(key);
            Ok(())
        }
    }
    impl RecordStore for Store {
        fn read(&self) -> std::io::Result<Option<horizon_uwp_oauth_transactions::ProtectedBytes>> {
            if self.panic.lock().unwrap().as_deref() == Some("transaction-read") {
                panic!("injected transaction read panic");
            }
            if self.fail.lock().unwrap().as_deref() == Some("transaction-read") {
                return Err(std::io::ErrorKind::Other.into());
            }
            Ok(self
                .record
                .lock()
                .unwrap()
                .clone()
                .map(horizon_uwp_oauth_transactions::ProtectedBytes::new))
        }
        fn replace(&mut self, bytes: &[u8]) -> std::io::Result<()> {
            let write = self.writes.fetch_add(1, Ordering::AcqRel) + 1;
            if self.panic_write.load(Ordering::Acquire) == write {
                panic!("injected transaction write panic");
            }
            if self.fail_write.load(Ordering::Acquire) == write {
                return Err(std::io::ErrorKind::Other.into());
            }
            *self.record.lock().unwrap() = Some(bytes.to_vec());
            Ok(())
        }
    }
    fn revoke_local(host: &OAuthHost<Store>, id: &str) {
        let _operation = host.operation.lock().unwrap_or_else(|e| e.into_inner());
        let journal = host
            .journal_locked(false)
            .unwrap_or_else(|_| panic!("journal missing"))
            .unwrap();
        let router = host
            .router_locked()
            .unwrap_or_else(|_| panic!("router missing"))
            .unwrap();
        let mutation = journal.begin(Kind::Revoke).unwrap();
        router.local(|oauth, _| oauth.revoke_client(id)).unwrap();
        host.finish_transaction(mutation)
            .unwrap_or_else(|_| panic!("commit failed"));
    }
    const ISSUER: &str = "https://192.168.1.25:8443";
    const REDIRECT: &str = "http://127.0.0.1:55171/oauth/callback";
    fn host() -> OAuthHost<Store> {
        ENABLED.store(true, Ordering::Release);
        GAME_NO_AI.store(false, Ordering::Release);
        cancel_game_work(None);
        REVOKED.store(false, Ordering::Release);
        let store = Store::default();
        store.set("mcp.listen.address.v1", "192.168.1.25").unwrap();
        store.set("mcp.listen.port.v1", "8443").unwrap();
        store.set("mcp.pc.bearer.v1", &"a".repeat(64)).unwrap();
        OAuthHost::new(store)
    }
    #[cfg(target_vendor = "uwp")]
    #[test]
    fn registered_execution_registry_requires_verified_ui_identity() {
        use std::thread;

        assert!(registered_execution_registry(None, false).is_none());
        assert!(registered_execution_registry(Some(thread::current().id()), true).is_none());
        let ui = thread::current().id();
        let batch = thread::spawn(move || {
            let registry = registered_execution_registry(Some(ui), false)
                .expect("registered UI identity creates bounded execution registry");
            // Registry starts closed; its first session opens one generation.
            registry
                .open_generation()
                .expect("initial generation opens");
            registry.close().expect("close initial generation")
        })
        .join()
        .expect("worker constructs registry");
        assert_eq!(
            batch.wait_drained(std::time::Instant::now() + std::time::Duration::from_secs(1)),
            Err(horizon_uwp_mcp::execution_grant::DrainError::UiThread),
            "registry retains supplied UI identity when created on a worker"
        );
    }
    #[cfg(target_vendor = "uwp")]
    #[test]
    fn scoped_host_fails_closed_when_registration_is_absent() {
        let store = Store::default();
        let mut host = OAuthHost::new(store);
        host.configure_scoped_execution(true, None, false);
        assert!(host.execution.is_none());
        assert!(host.failed.load(Ordering::Acquire));
        assert_eq!(
            host.ready(),
            -1,
            "OAuth readiness rejects missing UI registration"
        );
    }
    #[cfg(target_vendor = "uwp")]
    #[test]
    fn launcher_manage_prototype_is_hidden_by_default() {
        assert!(!SCOPED_LAUNCHER_ENABLED);
        assert!(!SCOPED_LAUNCHER_MANAGE_ENABLED);
        assert_eq!(required_scope("uwp_launcher_action"), None);
    }
    #[cfg(target_vendor = "uwp")]
    #[test]
    fn provisioned_legacy_bearer_can_reset_failed_oauth_host_over_http() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let mut host = host();
        // Inject host failure with scoped mode still disabled. This exercises
        // legacy recovery, not native enabled-mode bootstrap or its fence.
        host.configure_scoped_execution(true, None, false);
        assert_eq!(host.ready(), -1);

        let reset = host.handle(
            request(
                "/mcp",
                Some(&"a".repeat(64)),
                json!({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"uwp_oauth_reset","arguments":{"confirm":true}}}),
            ),
            &|| false,
        );
        assert_eq!(reset.status, 200, "legacy administrator reset stays usable");
        assert_eq!(host.ready(), 0, "reset leaves OAuth disabled but ready");

        let status = host.handle(
            request(
                "/mcp",
                Some(&"a".repeat(64)),
                json!({"jsonrpc":"2.0","id":12,"method":"tools/call","params":{"name":"uwp_oauth_status","arguments":{}}}),
            ),
            &|| false,
        );
        assert_eq!(status.status, 200);
        let body: Value = serde_json::from_slice(&status.body).unwrap();
        let detail = body["result"]["content"][0]["text"]
            .as_str()
            .expect("status text");
        let state: Value = serde_json::from_str(detail).unwrap();
        assert_eq!(state["blocked"], false);
        assert_eq!(state["enabled"], false);
    }
    fn enroll(host: &OAuthHost<Store>) -> (String, horizon_uwp_mcp::oauth::Tokens, Principal) {
        enroll_scope(host, "launcher.read game.observe game.control")
    }
    fn enroll_scope(
        host: &OAuthHost<Store>,
        scope: &str,
    ) -> (String, horizon_uwp_mcp::oauth::Tokens, Principal) {
        host.admin("uwp_oauth_enable", &json!({"enabled":true}))
            .unwrap_or_else(|_| panic!("admin failed"));
        host.admin("uwp_oauth_pairing", &json!({}))
            .unwrap_or_else(|_| panic!("admin failed"));
        let router = host
            .router()
            .unwrap_or_else(|_| panic!("router unavailable"))
            .unwrap();
        let journal = host.journal.lock().unwrap().as_ref().unwrap().clone();
        router.local(|oauth, now| {
            let resource = format!("{ISSUER}/mcp");
            let mutation = journal.begin(Kind::Register).unwrap();
            let id = oauth
                .register(now, "Ben-Desktop", &[REDIRECT.into()], true)
                .unwrap();
            mutation.finish().unwrap();
            let authorization = oauth
                .authorization(
                    now,
                    horizon_uwp_mcp::oauth::AuthorizeRequest {
                        client_id: &id,
                        redirect_uri: REDIRECT,
                        scope: Some(scope),
                        challenge: "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM",
                        state: "state",
                        resource: Some(&resource),
                    },
                )
                .unwrap();
            let pending = oauth.begin_consent(now, authorization).unwrap();
            // Test direct local approval; network callers cannot invoke decide.
            oauth.decide(now, &pending, true).unwrap();
            let callback = oauth.finish(now, &pending, ISSUER).unwrap().unwrap();
            let code = callback
                .query_pairs()
                .find(|(key, _)| key == "code")
                .unwrap()
                .1
                .into_owned();
            let mutation = journal.begin(Kind::Token).unwrap();
            let tokens = oauth
                .exchange(
                    now,
                    &id,
                    REDIRECT,
                    &code,
                    "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk",
                    Some(&resource),
                )
                .unwrap();
            mutation.finish().unwrap();
            let principal = oauth.authenticate(now, &tokens.access_token).unwrap();
            (id, tokens, principal)
        })
    }
    fn request(path: &str, token: Option<&str>, body: Value) -> Request {
        let mut headers = std::collections::BTreeMap::from([
            ("host".into(), "192.168.1.25:8443".into()),
            ("content-type".into(), "application/json".into()),
        ]);
        if let Some(token) = token {
            headers.insert("authorization".into(), format!("Bearer {token}"));
        }
        Request {
            method: "POST".into(),
            target: path.into(),
            headers,
            body: body.to_string().into_bytes(),
        }
    }
    fn list_request(token: Option<&str>) -> Request {
        request(
            "/mcp",
            token,
            json!({"jsonrpc":"2.0","id":1,"method":"tools/list"}),
        )
    }

    #[test]
    fn oauth_policy_defaults_off_and_scoped_clients_cannot_administer_authority() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        assert!(
            host.router()
                .unwrap_or_else(|_| panic!("router unavailable"))
                .is_none()
        );
        assert_eq!(host.handle(list_request(None), &|| false).status, 403);
        assert!(host.store.get(OAUTH_GUARD).unwrap().is_none());
        let (_, tokens, principal) = enroll(&host);
        for name in ADMIN_NAMES {
            assert!(ScopedTools.required(name).is_none());
            assert!(
                ScopedTools
                    .call(&principal, name, &json!({}), &|| false)
                    .is_err()
            );
            assert!(
                ScopedTools
                    .list(&principal)
                    .iter()
                    .all(|tool| tool["name"] != *name)
            );
        }
        let admin = request(
            "/mcp",
            Some(&tokens.access_token),
            json!({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"uwp_oauth_enable","arguments":{"enabled":false}}}),
        );
        let response = host.handle(admin, &|| false);
        let response: Value = serde_json::from_slice(&response.body).unwrap();
        assert!(response.get("error").is_some());
        assert!(
            host.policy()
                .unwrap_or_else(|_| panic!("policy unavailable"))
                .unwrap()
                .enabled
        );
        assert!(
            LegacyTools { host: &host }
                .list()
                .iter()
                .any(|tool| tool["name"] == "uwp_oauth_enable")
        );
        assert_eq!(required_scope("game_state"), Some(Scopes::GAME_OBSERVE));
        assert_eq!(required_scope("game_move"), Some(Scopes::GAME_CONTROL));
        let mut browser = list_request(Some(&"a".repeat(64)));
        browser.headers.insert("origin".into(), ISSUER.into());
        assert_eq!(host.handle(browser, &|| false).status, 403);
        host.shutdown();
    }

    #[test]
    fn idle_unclean_restart_preserves_trust_without_a_session_guard() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let first = host();
        let (_, tokens, _) = enroll(&first);
        let store = first.store.clone();
        assert!(store.get(OAUTH_GUARD).unwrap().is_none());
        drop(first); // No shutdown/guard-clearing callback.
        let restarted = OAuthHost::new(store.clone());
        assert_eq!(
            restarted
                .handle(list_request(Some(&tokens.access_token)), &|| false)
                .status,
            200
        );
        restarted.shutdown();
        let restarted = OAuthHost::new(store);
        assert_eq!(restarted.ready(), 1);
        assert_eq!(
            restarted
                .handle(list_request(Some(&tokens.access_token)), &|| false)
                .status,
            200
        );
        restarted.shutdown();
    }

    #[test]
    fn failed_transaction_revocation_invalidates_principals_and_blocks_ambiguous_restart() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let first = host();
        let (id, tokens, principal) = enroll(&first);
        let store = first.store.clone();
        store
            .fail_write
            .store(store.writes.load(Ordering::Acquire) + 2, Ordering::Release);
        let mut revoke = request("/oauth/revoke?", None, json!({}));
        revoke.headers.insert(
            "content-type".into(),
            "application/x-www-form-urlencoded".into(),
        );
        revoke.body = format!("client_id={id}&token={}", tokens.access_token).into_bytes();
        assert_eq!(first.handle(revoke, &|| false).status, 503);
        assert!(!principal.is_active());
        assert!(first.failed.load(Ordering::Acquire));
        drop(first);
        store.fail_write.store(0, Ordering::Release);
        let restarted = OAuthHost::new(store.clone());
        assert_eq!(restarted.ready(), -1);
        assert_eq!(
            restarted
                .handle(list_request(Some(&tokens.access_token)), &|| false)
                .status,
            503
        );
        restarted
            .admin("uwp_oauth_reset", &json!({"confirm":true}))
            .unwrap_or_else(|_| panic!("reset failed"));
        assert!(
            !restarted
                .policy()
                .unwrap_or_else(|_| panic!("policy missing"))
                .unwrap()
                .enabled
        );
        assert_eq!(
            store.get("mcp.pc.bearer.v1").unwrap().unwrap(),
            "a".repeat(64)
        );
    }

    #[test]
    fn queued_scoped_work_revalidates_authorization_and_active_input_is_revoked() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (id, _, principal) = enroll(&host);
        REVOKED.store(false, Ordering::Release);
        GAME_READY.store(true, Ordering::Release);
        HEARTBEAT.store(now_seconds(), Ordering::Release);
        let actor = principal.clone();
        let worker = std::thread::spawn(move || {
            call_game_authorized("status", &json!({}), Some(actor), &|| false)
        });
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        while queue().lock().unwrap().is_empty() {
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        assert!(!worker.is_finished());
        revoke_local(&host, &id);
        let (work, _) = poll_game(false, true);
        assert!(work.is_none());
        assert_eq!(worker.join().unwrap()["isError"], true);
        let (_, _, principal) = enroll(&host);
        REVOKED.store(false, Ordering::Release);
        GAME_READY.store(true, Ordering::Release);
        HEARTBEAT.store(now_seconds(), Ordering::Release);
        let actor = principal.clone();
        let worker = std::thread::spawn(move || {
            call_game_authorized("jump", &json!({}), Some(actor), &|| false)
        });
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        let work = loop {
            if let Some(work) = poll_game(false, true).0 {
                break work;
            }
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        };
        work.reply.send(r#"{"ok":true}"#.into()).unwrap();
        assert_ne!(worker.join().unwrap()["isError"], true);
        assert!(
            active_principals()
                .lock()
                .unwrap()
                .iter()
                .any(|p| p.client_id == principal.client_id)
        );
        revoke_local(&host, &principal.client_id);
        assert!(
            poll_game(false, true).1,
            "active input must cancel before agent advancement"
        );
        host.shutdown();
    }
    #[test]
    fn observer_revocation_and_timeout_do_not_cancel_another_control_actor() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (_, _, controller) = enroll(&host);
        let (observer_id, _, observer) = enroll_scope(&host, "game.observe");
        REVOKED.store(false, Ordering::Release);
        GAME_READY.store(true, Ordering::Release);
        HEARTBEAT.store(now_seconds(), Ordering::Release);
        let actor = controller.clone();
        let control = std::thread::spawn(move || {
            call_game_authorized("jump", &json!({}), Some(actor), &|| false)
        });
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        let executing = loop {
            if let Some(work) = poll_game(false, true).0 {
                break work;
            }
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        };
        let generation = GENERATION.load(Ordering::Acquire);
        assert_eq!(
            call_game_authorized("stop", &json!({}), Some(observer.clone()), &|| false)["isError"],
            true
        );
        assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        let read = std::thread::spawn(move || {
            call_game_authorized("status", &json!({}), Some(observer), &|| false)
        });
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        while queue().lock().unwrap().is_empty() {
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        revoke_local(&host, &observer_id);
        assert_eq!(read.join().unwrap()["isError"], true);
        assert!(queue().lock().unwrap().is_empty());
        assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        assert!(!REVOKED.load(Ordering::Acquire));
        assert!(controller.is_active());
        assert!(
            !control.is_finished(),
            "observer cancellation must not complete/cancel another controller"
        );
        let (_, _, observer) = enroll_scope(&host, "game.observe");
        let read = std::thread::spawn(move || {
            call_game_authorized("status", &json!({}), Some(observer), &|| false)
        });
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        let cancelled = loop {
            if let Some(work) = queue().lock().unwrap().front() {
                break work.cancelled.clone();
            }
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        };
        // Exercise the same per-request cancellation used by timeout/disconnect.
        assert!(cancel_request(&cancelled, false, generation));
        assert_eq!(read.join().unwrap()["isError"], true);
        assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        assert!(!REVOKED.load(Ordering::Acquire));
        executing.reply.send(r#"{"ok":true}"#.into()).unwrap();
        assert_ne!(control.join().unwrap()["isError"], true);
        host.shutdown();
    }

    #[test]
    fn oauth_only_preparation_works_before_activation_and_after_failed_bind() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let first = host();
        assert_eq!(first.ready(), 0);
        let (_, tokens, _) = enroll(&first);
        let store = first.store.clone();
        first.shutdown();
        ENABLED.store(false, Ordering::Release);
        let preparing = OAuthHost::new(store.clone());
        assert_eq!(preparing.ready(), 1);
        assert!(!control_enabled());
        preparing.shutdown();
        let retry = OAuthHost::new(store);
        assert_eq!(retry.ready(), 1);
        ENABLED.store(true, Ordering::Release);
        assert_eq!(
            retry
                .handle(list_request(Some(&tokens.access_token)), &|| false)
                .status,
            200
        );
        retry.shutdown();
    }

    #[test]
    fn caught_readiness_and_transaction_panics_latch_runtime_failure() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let first = host();
        let (id, tokens, principal) = enroll(&first);
        let store = first.store.clone();
        first.shutdown();
        *store.panic.lock().unwrap() = Some("transaction-read".into());
        let preparing = OAuthHost::new(store.clone());
        assert_eq!(preparing.ready(), -2);
        *store.panic.lock().unwrap_or_else(|e| e.into_inner()) = None;
        assert_eq!(preparing.ready(), -1);
        drop(preparing);
        let live = OAuthHost::new(store.clone());
        assert_eq!(live.ready(), 1);
        store
            .panic_write
            .store(store.writes.load(Ordering::Acquire) + 2, Ordering::Release);
        let mut revoke = request("/oauth/revoke?", None, json!({}));
        revoke.headers.insert(
            "content-type".into(),
            "application/x-www-form-urlencoded".into(),
        );
        revoke.body = format!("client_id={id}&token={}", tokens.access_token).into_bytes();
        assert_eq!(live.handle(revoke, &|| false).status, 503);
        assert!(live.failed.load(Ordering::Acquire));
        assert!(!principal.is_active());
        drop(live);
        store.panic_write.store(0, Ordering::Release);
        assert_eq!(OAuthHost::new(store).ready(), -1);
    }
    #[test]
    fn old_dirty_or_malformed_state_is_never_imported_or_used_as_fallback() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let first = host();
        let store = first.store.clone();
        store.set(OAUTH_GUARD, "active.v1").unwrap();
        store
            .set(OAUTH_RECORD, "legacy trust must not be imported")
            .unwrap();
        assert_eq!(first.ready(), -1);
        assert!(
            first
                .admin("uwp_oauth_enable", &json!({"enabled":true}))
                .is_err()
        );
        assert!(store.record.lock().unwrap().is_none());
        first
            .admin("uwp_oauth_reset", &json!({"confirm":true}))
            .unwrap_or_else(|_| panic!("reset failed"));
        assert!(
            !first
                .policy()
                .unwrap_or_else(|_| panic!("policy missing"))
                .unwrap()
                .enabled
        );
        assert!(store.get(OAUTH_GUARD).unwrap().is_none());
        assert!(store.get(OAUTH_RECORD).unwrap().is_none());
        let (_, tokens, _) = enroll(&first);
        drop(first);
        *store.record.lock().unwrap() = Some(b"corrupt".to_vec());
        // Even apparently clean old values cannot replace corrupt v2 authority.
        store
            .set(
                OAUTH_POLICY,
                r#"{"version":1,"enabled":true,"issuer":"https://192.168.1.25:8443"}"#,
            )
            .unwrap();
        let reopened = OAuthHost::new(store.clone());
        assert_eq!(reopened.ready(), -1);
        assert_eq!(
            reopened
                .handle(list_request(Some(&tokens.access_token)), &|| false)
                .status,
            503
        );
        assert!(
            reopened
                .admin("uwp_oauth_enable", &json!({"enabled":true}))
                .is_err()
        );
        reopened
            .admin("uwp_oauth_reset", &json!({"confirm":true}))
            .unwrap_or_else(|_| panic!("reset failed"));
        let snapshot = reopened
            .policy()
            .unwrap_or_else(|_| panic!("policy missing"))
            .unwrap();
        assert!(!snapshot.enabled);
        assert!(snapshot.database.is_none());
    }
    #[test]
    fn unauthenticated_mutation_budget_and_failed_journal_admission_are_bounded() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (_, tokens, principal) = enroll(&host);
        let store = host.store.clone();
        let writes = store.writes.load(Ordering::Acquire);
        host.pairing_until.store(0, Ordering::Release);
        for _ in 0..8 {
            assert_eq!(
                host.handle(request("/oauth/register", None, json!({})), &|| false)
                    .status,
                403
            );
        }
        assert_eq!(
            store.writes.load(Ordering::Acquire),
            writes,
            "closed pairing must not stage arbitrary writes"
        );
        for _ in 0..4 {
            let mut req = request("/oauth/token?", None, json!({}));
            req.headers.insert(
                "content-type".into(),
                "application/x-www-form-urlencoded".into(),
            );
            req.body = b"grant_type=refresh_token&client_id=missing&refresh_token=invalid".to_vec();
            assert_eq!(host.handle(req, &|| false).status, 400);
        }
        let after = store.writes.load(Ordering::Acquire);
        let mut req = request("/oauth/token", None, json!({}));
        req.headers.insert(
            "content-type".into(),
            "application/x-www-form-urlencoded".into(),
        );
        assert_eq!(host.handle(req, &|| false).status, 429);
        assert_eq!(store.writes.load(Ordering::Acquire), after);
        let journal = host.journal.lock().unwrap().as_ref().unwrap().clone();
        assert!(
            horizon_uwp_mcp::oauth::Persistence::save(&mut journal.persistence(), b"{}").is_err()
        );
        assert!(host.cancelled(&|| false));
        assert!(!principal.is_active());
        assert!(host.failed.load(Ordering::Acquire));
        assert_eq!(
            host.handle(list_request(Some(&tokens.access_token)), &|| false)
                .status,
            503
        );
        // Explicitly provisioned legacy diagnostics remain a separate recovery route.
        assert_eq!(
            host.handle(list_request(Some(&"a".repeat(64))), &|| false)
                .status,
            200
        );
    }
    #[test]
    fn disposable_world_open_uses_control_scope_and_validated_single_token_name() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        assert!(GAME_TOOLS.contains(&"open"));
        assert_eq!(required_scope("game_open"), Some(Scopes::GAME_CONTROL));
        assert_eq!(
            call_game("open", &json!({"world":"unsafe world"}))["isError"],
            true
        );
        ENABLED.store(true, Ordering::Release);
        GAME_NO_AI.store(false, Ordering::Release);
        REVOKED.store(false, Ordering::Release);
        GAME_READY.store(true, Ordering::Release);
        HEARTBEAT.store(now_seconds(), Ordering::Release);
        let worker = std::thread::spawn(|| call_game("open", &json!({"world":"MCP_Disposable"})));
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        let work = loop {
            if let Some(work) = queue().lock().unwrap().pop_front() {
                break work;
            }
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        };
        assert_eq!(work.line, "open MCP_Disposable");
        assert!(work.controls);
        assert!(!worker.is_finished());
        work.reply.send(r#"{"ok":true}"#.into()).unwrap();
        assert_ne!(worker.join().unwrap()["isError"], true);
    }
    #[test]
    fn completed_http_refresh_replay_revocation_survives_unclean_bridge_restart() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = host();
        let (id, tokens, principal) = enroll(&host);
        let store = host.store.clone();
        let refresh = |token: &str| {
            let mut req = request("/oauth/token?", None, json!({}));
            req.headers.insert(
                "content-type".into(),
                "application/x-www-form-urlencoded".into(),
            );
            req.body = format!("grant_type=refresh_token&client_id={id}&refresh_token={token}")
                .into_bytes();
            req
        };
        let response = host.handle(refresh(tokens.refresh_token.as_deref().unwrap()), &|| false);
        assert_eq!(response.status, 200);
        let fresh: Value = serde_json::from_slice(&response.body).unwrap();
        let fresh = fresh["access_token"].as_str().unwrap().to_owned();
        assert_eq!(
            host.handle(refresh(tokens.refresh_token.as_deref().unwrap()), &|| false)
                .status,
            400
        );
        assert!(!principal.is_active());
        assert!(!host.failed.load(Ordering::Acquire));
        drop(host);
        let reopened = OAuthHost::new(store);
        assert_eq!(reopened.ready(), 1);
        assert_eq!(
            reopened
                .handle(list_request(Some(&tokens.access_token)), &|| false)
                .status,
            401
        );
        assert_eq!(
            reopened
                .handle(list_request(Some(&fresh)), &|| false)
                .status,
            401
        );
        reopened.shutdown();
    }

    fn execution_host(timeout: std::time::Duration) -> std::sync::Arc<OAuthHost<Store>> {
        let mut host = host();
        host.execution = Some(ExecutionRegistry::new(std::thread::current().id(), 128, 4).unwrap());
        host.drain_timeout = timeout;
        std::sync::Arc::new(host)
    }
    fn wait_for_execution_drain(host: &OAuthHost<Store>, principal: &Principal) {
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        loop {
            if !principal.is_active() && host.operation.try_lock().is_ok() {
                break;
            }
            assert!(
                std::time::Instant::now() < deadline,
                "revoker did not release operation before drain"
            );
            std::thread::yield_now();
        }
    }

    #[test]
    fn lifecycle_admin_revoke_drains_after_unlock_and_status_remains_available() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::from_secs(5));
        let (id, _, principal) = enroll(&host);
        let execution = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let actor = host.clone();
        let revoker =
            std::thread::spawn(move || actor.admin("uwp_oauth_revoke", &json!({"client_id":id})));
        wait_for_execution_drain(&host, &principal);
        assert!(!revoker.is_finished());
        let journal = host.journal.lock().unwrap().as_ref().unwrap().clone();
        assert!(
            journal.snapshot().is_ok(),
            "journal lock must not span drain"
        );
        let router = host.router.lock().unwrap().as_ref().unwrap().clone();
        assert_eq!(
            router.local(|oauth, _| oauth.resource().to_owned()),
            format!("{ISSUER}/mcp")
        );
        let (send, receive) = std::sync::mpsc::channel();
        let observer = host.clone();
        let status = std::thread::spawn(move || {
            send.send(observer.admin("uwp_oauth_status", &json!({})))
                .unwrap()
        });
        assert!(
            receive
                .recv_timeout(std::time::Duration::from_millis(250))
                .unwrap()
                .is_ok()
        );
        status.join().unwrap();
        assert!(!revoker.is_finished());
        drop(execution);
        assert!(revoker.join().unwrap().is_ok());
        assert!(!host.failed.load(Ordering::Acquire));
    }

    #[test]
    fn lifecycle_http_exact_token_revoke_waits_only_for_its_own_execution() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::from_secs(5));
        let (id, tokens, principal) = enroll(&host);
        let (_, _, other) = enroll(&host);
        let first = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let second = other
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let actor = host.clone();
        let revoker = std::thread::spawn(move || {
            let mut req = request("/oauth/revoke?", None, json!({}));
            req.headers.insert(
                "content-type".into(),
                "application/x-www-form-urlencoded".into(),
            );
            req.body = format!("client_id={id}&token={}", tokens.access_token).into_bytes();
            actor.handle(req, &|| false)
        });
        wait_for_execution_drain(&host, &principal);
        assert!(!revoker.is_finished());
        assert!(other.is_active());
        drop(first);
        assert_eq!(revoker.join().unwrap().status, 200);
        assert!(
            other.is_active(),
            "unrelated client's running permit must not delay or be revoked"
        );
        assert!(!host.failed.load(Ordering::Acquire));
        drop(second);
    }

    #[test]
    fn lifecycle_timeout_never_acknowledges_or_rolls_back_committed_revocation() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::ZERO);
        let (id, tokens, principal) = enroll(&host);
        let execution = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let actor = host.clone();
        assert!(
            std::thread::spawn(move || actor.admin("uwp_oauth_revoke", &json!({"client_id":id})))
                .join()
                .unwrap()
                .is_err()
        );
        assert!(
            !host.failed.load(Ordering::Acquire),
            "committed client timeout must remain isolated"
        );
        assert!(!principal.is_active());
        assert_eq!(host.execution.as_ref().unwrap().revoked().unwrap().len(), 1);
        let snapshot = host
            .journal
            .lock()
            .unwrap()
            .as_ref()
            .unwrap()
            .snapshot()
            .unwrap();
        let database: Value = serde_json::from_str(snapshot.database.as_deref().unwrap()).unwrap();
        assert!(database["clients"].as_object().unwrap().is_empty());
        drop(execution);
        // Explicit legacy reset can recover only after old effects have stopped;
        // it commits disabled/empty trust, never restores the revoked client.
        let actor = host.clone();
        assert!(
            std::thread::spawn(move || actor.admin("uwp_oauth_reset", &json!({"confirm":true})))
                .join()
                .unwrap()
                .is_ok()
        );
        assert!(!host.failed.load(Ordering::Acquire));
        host.admin("uwp_oauth_enable", &json!({"enabled":true}))
            .unwrap_or_else(|_| panic!("enable after reset failed"));
        assert_eq!(
            host.handle(list_request(Some(&tokens.access_token)), &|| false)
                .status,
            401
        );
    }

    #[test]
    fn lifecycle_policy_disable_fences_new_generation_while_draining_without_locks() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::from_secs(5));
        let (_, _, principal) = enroll(&host);
        let execution = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let actor = host.clone();
        let disable =
            std::thread::spawn(move || actor.admin("uwp_oauth_enable", &json!({"enabled":false})));
        wait_for_execution_drain(&host, &principal);
        assert!(!disable.is_finished());
        assert!(host.execution.as_ref().unwrap().open_generation().is_err());
        assert!(host.admin("uwp_oauth_status", &json!({})).is_ok());
        assert!(
            !host
                .policy()
                .unwrap_or_else(|_| panic!("policy unavailable"))
                .unwrap()
                .enabled
        );
        drop(execution);
        assert!(disable.join().unwrap().is_ok());
        assert_eq!(host.ready(), 0);
    }

    #[test]
    fn lifecycle_failed_trust_write_marks_before_invalidation_and_never_recovers_old_record() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::ZERO);
        let (id, _, principal) = enroll(&host);
        let ticket = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap();
        host.store.fail_write.store(
            host.store.writes.load(Ordering::Acquire) + 2,
            Ordering::Release,
        );
        let actor = host.clone();
        assert!(
            std::thread::spawn(move || actor.admin("uwp_oauth_revoke", &json!({"client_id":id})))
                .join()
                .unwrap()
                .is_err()
        );
        assert!(host.failed.load(Ordering::Acquire));
        assert!(!principal.is_active());
        assert_eq!(
            ticket.execute_on_ui(|_| panic!("failed trust mutation ran queued effect")),
            Err(horizon_uwp_mcp::execution_grant::Denied::Revoked)
        );
        let store = host.store.clone();
        drop(host);
        assert_eq!(
            OAuthHost::new(store).ready(),
            -1,
            "incomplete intent must not fall back to pre-revoke trust"
        );
    }

    #[test]
    fn lifecycle_unauthenticated_rejection_never_enters_a_drain_wait() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::from_secs(5));
        let (_, _, principal) = enroll(&host);
        let execution = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        principal.execution_grant().unwrap().mark_revoked();
        let mut invalid = request("/oauth/revoke?", None, json!({}));
        invalid
            .headers
            .insert("origin".into(), "https://untrusted.invalid".into());
        assert_eq!(host.handle(invalid, &|| false).status, 403);
        assert!(
            !host.failed.load(Ordering::Acquire),
            "rejected request must not drain on the configured UI thread"
        );
        assert!(host.admin("uwp_oauth_status", &json!({})).is_ok());
        assert!(host.admin("uwp_oauth_revoke", &json!({})).is_err());
        assert!(
            !host.failed.load(Ordering::Acquire),
            "invalid admin arguments must not enter a UI-thread drain"
        );
        drop(execution);
    }

    #[test]
    fn lifecycle_shutdown_releases_operation_before_worker_drain_and_times_out_closed() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::from_secs(5));
        let (_, _, principal) = enroll(&host);
        let execution = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let actor = host.clone();
        let shutdown = std::thread::spawn(move || actor.shutdown());
        wait_for_execution_drain(&host, &principal);
        assert!(!shutdown.is_finished());
        drop(execution);
        shutdown.join().unwrap();
        assert!(!host.failed.load(Ordering::Acquire));
        assert!(host.router.lock().unwrap().is_none());

        let blocked = execution_host(std::time::Duration::ZERO);
        let (_, _, principal) = enroll(&blocked);
        let execution = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let actor = blocked.clone();
        std::thread::spawn(move || actor.shutdown()).join().unwrap();
        assert!(blocked.failed.load(Ordering::Acquire));
        assert!(!principal.is_active());
        assert_eq!(
            blocked.execution.as_ref().unwrap().revoked().unwrap().len(),
            1
        );
        drop(execution);
    }

    #[test]
    fn checked_shutdown_marks_before_waiting_for_storage_and_reports_timeout_without_deleting_state()
     {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::from_secs(2));
        let (_, _, principal) = enroll(&host);
        let before = host.store.record.lock().unwrap().clone();
        let operation = host.operation.lock().unwrap();
        let actor = host.clone();
        let stopped = std::thread::spawn(move || {
            actor.shutdown_checked(std::time::Instant::now() + std::time::Duration::from_millis(30))
        });
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        while principal.is_active() {
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        assert!(stopped.join().unwrap().is_err());
        assert!(host.failed.load(Ordering::Acquire));
        assert_eq!(
            *host.store.record.lock().unwrap(),
            before,
            "failed quiescence must not delete or rewrite protected trust"
        );
        drop(operation);
        let actor = host.clone();
        assert!(
            std::thread::spawn(move || actor
                .shutdown_checked(std::time::Instant::now() + std::time::Duration::from_secs(1)))
            .join()
            .unwrap()
            .is_err(),
            "global timeout requires restart; it cannot be reported clean on retry"
        );
    }
    #[test]
    fn checked_shutdown_confirms_only_actual_quiescence_after_releasing_all_host_locks() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::from_secs(2));
        let (_, _, principal) = enroll(&host);
        let execution = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let actor = host.clone();
        let stopped = std::thread::spawn(move || {
            actor.shutdown_checked(std::time::Instant::now() + std::time::Duration::from_secs(2))
        });
        wait_for_execution_drain(&host, &principal);
        assert!(!stopped.is_finished());
        assert!(host.journal.try_lock().is_ok());
        assert!(host.router.try_lock().is_ok());
        drop(execution);
        assert!(stopped.join().unwrap().is_ok());
        assert!(!host.failed.load(Ordering::Acquire));
        assert!(host.router.lock().unwrap().is_none());
    }

    #[test]
    fn lifecycle_reset_commits_disabled_empty_trust_then_drains_before_acknowledgement() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::from_secs(5));
        let (_, tokens, principal) = enroll(&host);
        let execution = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let actor = host.clone();
        let reset =
            std::thread::spawn(move || actor.admin("uwp_oauth_reset", &json!({"confirm":true})));
        wait_for_execution_drain(&host, &principal);
        assert!(!reset.is_finished());
        let snapshot = host
            .policy()
            .unwrap_or_else(|_| panic!("reset snapshot unavailable"))
            .unwrap();
        assert!(!snapshot.enabled);
        assert!(snapshot.database.is_none());
        assert!(host.admin("uwp_oauth_status", &json!({})).is_ok());
        assert!(host.execution.as_ref().unwrap().open_generation().is_err());
        assert!(host.store.get("mcp.pc.bearer.v1").unwrap().is_some());
        drop(execution);
        assert!(reset.join().unwrap().is_ok());
        host.admin("uwp_oauth_enable", &json!({"enabled":true}))
            .unwrap_or_else(|_| panic!("enable after reset failed"));
        assert_eq!(
            host.handle(list_request(Some(&tokens.access_token)), &|| false)
                .status,
            401
        );
    }

    #[test]
    fn lifecycle_client_timeout_and_retry_preserve_another_clients_control() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::ZERO);
        let (id, tokens, observer) = enroll_scope(&host, "launcher.read game.observe");
        let (_, _, controller) = enroll(&host);
        let observed = observer
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let controlled = controller
            .try_admit_execution(Scopes::GAME_CONTROL)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        active_principals().lock().unwrap().push(controller.clone());
        GAME_READY.store(true, Ordering::Release);
        let generation = GENERATION.load(Ordering::Acquire);
        let actor = host.clone();
        let client = id.clone();
        let response = std::thread::spawn(move || {
            let mut req = request("/oauth/revoke?", None, json!({}));
            req.headers.insert(
                "content-type".into(),
                "application/x-www-form-urlencoded".into(),
            );
            req.body = format!("client_id={client}&token={}", tokens.access_token).into_bytes();
            actor.handle(req, &|| false)
        })
        .join()
        .unwrap();
        assert_eq!(response.status, 503);
        assert_eq!(
            serde_json::from_slice::<Value>(&response.body).unwrap()["revocation_pending"],
            true
        );
        let actor = host.clone();
        let client = id.clone();
        assert!(
            std::thread::spawn(
                move || actor.admin("uwp_oauth_revoke", &json!({"client_id":client}))
            )
            .join()
            .unwrap()
            .is_err()
        );
        assert!(!host.failed.load(Ordering::Acquire));
        assert!(!observer.is_active());
        assert!(controller.is_active());
        assert!(!controlled.is_cancelled());
        assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        assert!(GAME_READY.load(Ordering::Acquire));
        assert!(!REVOKED.load(Ordering::Acquire));
        assert!(
            active_principals()
                .lock()
                .unwrap()
                .iter()
                .any(|principal| principal.client_id == controller.client_id)
        );
        drop(observed);
        let actor = host.clone();
        assert!(
            std::thread::spawn(move || actor.admin("uwp_oauth_revoke", &json!({"client_id":id})))
                .join()
                .unwrap()
                .is_ok()
        );
        assert!(controller.is_active());
        assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        drop(controlled);
    }

    #[test]
    fn lifecycle_concurrent_revoke_captures_only_its_affected_batch_before_unlock() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::from_secs(5));
        let (first_id, first_tokens, first) = enroll(&host);
        let (other_id, _, other) = enroll(&host);
        let blocked = other
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let actor = host.clone();
        let other_revoker = std::thread::spawn(move || {
            actor.admin("uwp_oauth_revoke", &json!({"client_id":other_id}))
        });
        wait_for_execution_drain(&host, &other);
        assert!(!other_revoker.is_finished());
        assert!(first.is_active());
        let (send, receive) = std::sync::mpsc::channel();
        let actor = host.clone();
        let first_revoker = std::thread::spawn(move || {
            let mut req = request("/oauth/revoke", None, json!({}));
            req.headers.insert(
                "content-type".into(),
                "application/x-www-form-urlencoded".into(),
            );
            req.body =
                format!("client_id={first_id}&token={}", first_tokens.access_token).into_bytes();
            send.send(actor.handle(req, &|| false)).unwrap();
        });
        assert_eq!(
            receive
                .recv_timeout(std::time::Duration::from_millis(250))
                .unwrap()
                .status,
            200
        );
        first_revoker.join().unwrap();
        assert!(
            !other_revoker.is_finished(),
            "first revoke must not drain the other client's retained batch"
        );
        assert!(!host.failed.load(Ordering::Acquire));
        drop(blocked);
        assert!(other_revoker.join().unwrap().is_ok());
    }

    #[test]
    fn lifecycle_same_refresh_revoke_retry_stays_pending_until_retained_execution_stops() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let host = execution_host(std::time::Duration::ZERO);
        let (id, tokens, principal) = enroll_scope(&host, "launcher.read game.observe");
        let (_, _, other) = enroll(&host);
        let retained = principal
            .try_admit_execution(Scopes::LAUNCHER_READ)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let unrelated = other
            .try_admit_execution(Scopes::GAME_CONTROL)
            .ok()
            .unwrap()
            .try_start_on_ui()
            .ok()
            .unwrap();
        let generation = GENERATION.load(Ordering::Acquire);
        let refresh = tokens.refresh_token.unwrap();
        let revoke = || {
            let actor = host.clone();
            let client = id.clone();
            let token = refresh.clone();
            std::thread::spawn(move || {
                let mut req = request("/oauth/revoke?", None, json!({}));
                req.headers.insert(
                    "content-type".into(),
                    "application/x-www-form-urlencoded".into(),
                );
                req.body = format!("client_id={client}&token={token}").into_bytes();
                actor.handle(req, &|| false)
            })
            .join()
            .unwrap()
        };
        for _ in 0..2 {
            let response = revoke();
            assert_eq!(
                response.status, 503,
                "same refresh token must not acknowledge while old execution still runs"
            );
            assert_eq!(
                serde_json::from_slice::<Value>(&response.body).unwrap()["revocation_pending"],
                true
            );
            assert!(!host.failed.load(Ordering::Acquire));
            assert!(!principal.is_active());
            assert!(other.is_active());
            assert!(!unrelated.is_cancelled());
            assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        }
        drop(retained);
        assert_eq!(revoke().status, 200);
        assert!(other.is_active());
        assert_eq!(GENERATION.load(Ordering::Acquire), generation);
        drop(unrelated);
    }
    // Structured type uses the real registered MCP caller and queue, with controlled
    // reply/authority fixtures. The game/UI consumer is separately tested unchanged.
    fn structured_type_take_queued() -> horizon_client::control::Request {
        let end=std::time::Instant::now()+std::time::Duration::from_secs(2);
        loop {
            { let queued=queue().lock().unwrap(); if let Some(work)=queued.front() { assert!(work.controls); } }
            if let Some(work)=poll_game(false,true).0 { return work; }
            assert!(std::time::Instant::now()<end,"structured payload not queued");
            std::thread::yield_now();
        }
    }
    fn structured_type_wait_queued() {
        let end=std::time::Instant::now()+std::time::Duration::from_secs(2);
        while queue().lock().unwrap().is_empty() {
            assert!(std::time::Instant::now()<end,"structured request not admitted");
            std::thread::yield_now();
        }
    }
    #[test]
    fn structured_type_catalog_and_scope_are_explicit() {
        let _serial=SERIAL.lock().unwrap_or_else(|e|e.into_inner());
        wait_test_ready();
        assert!(GAME_TOOLS.contains(&"type"));
        assert!(!GAME_TOOLS.contains(&"connect"));
        assert_eq!(required_scope("game_type"),Some(Scopes::GAME_CONTROL));
        let command=commands::COMMANDS.iter().find(|c|c.name=="type").unwrap();
        assert_eq!(game_tool(command)["inputSchema"],commands::schema(command));
        let host=host();let(_,_,observer)=enroll_scope(&host,"game.observe");
        assert!(ScopedTools.call(&observer,"game_type",&json!({"text":"x"}),&||false).is_err());
        assert!(!ScopedTools.list(&observer).iter().any(|t|t["name"]=="game_type"));
        assert!(queue().lock().unwrap().is_empty());host.shutdown();
    }
    #[test]
    fn structured_type_http_route_preserves_literal_payload_and_waits_for_reply() {
        let _serial=SERIAL.lock().unwrap_or_else(|e|e.into_inner());
        wait_test_ready();let host=std::sync::Arc::new(host());let(_,tokens,_)=enroll(&host);wait_test_ready();
        let args=json!({"field":"seed","replace":true,"text":"  --field name --replaceXYZ \\b \"snow☃\"  "});
        let expected=args.clone();let h=host.clone();
        let worker=std::thread::spawn(move ||h.handle(request("/mcp",Some(&tokens.access_token),json!({"jsonrpc":"2.0","id":91,"method":"tools/call","params":{"name":"game_type","arguments":args}})),&||false));
        let work=structured_type_take_queued();assert!(!worker.is_finished());
        let payload=work.line.strip_prefix(horizon_client::control::structured_type::PREFIX).unwrap();
        assert_eq!(serde_json::from_str::<Value>(payload).unwrap(),expected);
        horizon_client::control::structured_type::Args::parse_payload(payload).unwrap();
        work.reply.send(r#"{"ok":true}"#.into()).unwrap();
        let response=worker.join().unwrap();assert_eq!(response.status,200);
        let body:Value=serde_json::from_slice(&response.body).unwrap();assert_eq!(body["result"]["isError"],false);
        host.shutdown();
    }
    #[test]
    fn structured_type_rejects_invalid_arguments_noai_and_saturation_before_queue() {
        let _serial=SERIAL.lock().unwrap_or_else(|e|e.into_inner());wait_test_ready();
        for args in [json!({"text":"x","unknown":1}),json!({"text":"x","field":"other"}),json!({"text":"x","replace":1}),json!({"text":"x\ny"}),json!({"text":"x".repeat(241)})] {
            assert_eq!(call_game("type",&args)["isError"],true);assert!(queue().lock().unwrap().is_empty());
        }
        GAME_NO_AI.store(true,Ordering::Release);assert_eq!(call_game("type",&json!({"text":"x"}))["isError"],true);GAME_NO_AI.store(false,Ordering::Release);
        let slots:Vec<_>=(0..3).map(|_|GameCallSlot::acquire().expect("test reserves three game slots")).collect();
        assert_eq!(call_game("type",&json!({"text":"x"}))["isError"],true);assert!(queue().lock().unwrap().is_empty());drop(slots);
    }
    #[test]
    fn structured_type_queued_revoke_and_generation_change_drop_work() {
        let _serial=SERIAL.lock().unwrap_or_else(|e|e.into_inner());
        for revoke in [true,false] {
            wait_test_ready();let host=host();let(id,_,principal)=enroll(&host);wait_test_ready();let actor=principal.clone();
            let worker=std::thread::spawn(move ||ScopedTools.call(&actor,"game_type",&json!({"text":"--replaceXYZ"}),&||false));
            structured_type_wait_queued();
            if revoke {revoke_local(&host,&id);} else {GENERATION.fetch_add(1,Ordering::AcqRel);}
            assert!(poll_game(false,true).0.is_none());
            let result=worker.join().unwrap().unwrap_or_else(|_|panic!("backend request unexpectedly rejected"));assert_eq!(result["isError"],true);host.shutdown();
        }
    }
    #[test]
    fn structured_type_disconnect_and_deadline_cancel_without_dispatch() {
        let _serial=SERIAL.lock().unwrap_or_else(|e|e.into_inner());
        for disconnect in [true,false] {
            wait_test_ready();let flag=std::sync::Arc::new(AtomicBool::new(false));let seen=flag.clone();
            let worker=std::thread::spawn(move ||call_game_request("type",&json!({"text":"literal"}),None,&||seen.load(Ordering::Acquire),std::time::Instant::now()+std::time::Duration::from_millis(150),None));
            structured_type_wait_queued();if disconnect {flag.store(true,Ordering::Release);}
            assert_eq!(worker.join().unwrap()["isError"],true);assert!(poll_game(false,true).0.is_none());
        }
    }



}
