//! Default-disabled OAuth renderer action. Only a synchronous, redacted XAML
//! setting update is admitted; Play/account/navigation/destination actions are
//! deliberately outside this path until their downstream owners are qualified.
use super::launcher::ParsedAction;
use horizon_uwp_mcp::{
    execution_grant::{
        Admission, Authorization,
        session_fence::Fence,
        ui_handoff::{self, Handoff},
    },
    protocol::{Fault, text_result},
    transport::response_lifetime::ResponseLifetime,
};
use serde_json::Value;
use std::{
    ffi::c_void,
    time::{Duration, Instant},
};

pub type Start = unsafe extern "C" fn(*mut c_void) -> i32;
pub type Callback = unsafe extern "C" fn(*mut c_void);

/// # Safety
/// submit consumes a live context on every outcome and calls release exactly
/// once after all queued/running callbacks end. start/finish execute only once
/// on the registered UI thread; finish precedes Done publication. poll/cancel
/// are worker-only and IDs are private to this native scoped queue.
pub unsafe trait NativeQueue {
    fn submit(
        &self,
        command: u32,
        argument: &[u8],
        context: *mut c_void,
        start: Start,
        finish: Callback,
        release: Callback,
        timeout_ms: u32,
    ) -> u64;
    fn poll(&self, id: u64, out: &mut [u8], written: &mut usize) -> i32;
    fn cancel(&self, id: u64);
}

struct Context<T> {
    handoff: Handoff<T>,
    allowed: fn() -> bool,
}
unsafe extern "C" fn start<T: Authorization>(raw: *mut c_void) -> i32 {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let context = unsafe { &mut *raw.cast::<Context<T>>() };
        if !(context.allowed)() {
            return 0;
        }
        i32::from(context.handoff.start_on_ui().is_ok())
    }))
    .unwrap_or(0)
}
unsafe extern "C" fn finish<T: Authorization>(raw: *mut c_void) {
    let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let context = unsafe { &mut *raw.cast::<Context<T>>() };
        let _ = context.handoff.finish_on_ui();
    }));
}
unsafe extern "C" fn release<T: Authorization>(raw: *mut c_void) {
    let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        drop(unsafe { Box::from_raw(raw.cast::<Context<T>>()) });
    }));
}
fn unavailable() -> Fault {
    Fault::new(
        503,
        -32000,
        "Scoped launcher action is unavailable or its execution was not confirmed",
    )
}
struct Pending<'a, Q: NativeQueue> {
    queue: &'a Q,
    id: u64,
}
impl<Q: NativeQueue> Drop for Pending<'_, Q> {
    fn drop(&mut self) {
        if self.id != 0 {
            self.queue.cancel(self.id);
        }
    }
}

pub fn action<T: Authorization + 'static, Q: NativeQueue>(
    queue: &Q,
    action: ParsedAction,
    admission: Admission<T>,
    fence: &Fence,
    response: &ResponseLifetime,
    allowed: fn() -> bool,
    disconnected: &dyn Fn() -> bool,
) -> Result<Value, Fault> {
    if !action.is_scoped_sync_candidate()
        || fence.ui_thread() == std::thread::current().id()
        || !allowed()
        || disconnected()
        || response.is_sealed()
    {
        return Err(unavailable());
    }
    let ticket = fence.ticket().map_err(|_| unavailable())?;
    let (handoff, mut received) = ui_handoff::new(admission, ticket);
    let context = Box::into_raw(Box::new(Context { handoff, allowed })).cast();
    let id = queue.submit(
        action.command,
        action.argument.as_bytes(),
        context,
        start::<T>,
        finish::<T>,
        release::<T>,
        8000,
    );
    if id == 0 {
        return Err(unavailable());
    }
    let mut pending = Pending { queue, id };
    let deadline = Instant::now() + Duration::from_secs(8);
    let mut buffer = vec![0; 4096];
    loop {
        if !allowed() || disconnected() || Instant::now() >= deadline {
            return Err(unavailable());
        }
        let mut written = 0;
        match queue.poll(id, &mut buffer, &mut written) {
            1 if written <= buffer.len() => {
                pending.id = 0;
                let completed = received.try_take().ok_or_else(unavailable)?;
                if completed.is_cancelled() || !allowed() || disconnected() {
                    return Err(unavailable());
                }
                let value: Value =
                    serde_json::from_slice(&buffer[..written]).map_err(|_| unavailable())?;
                let fields = value.as_object().ok_or_else(unavailable)?;
                const FIELDS: &[&str] = &[
                    "status",
                    "detail",
                    "prompt",
                    "prompt_generation",
                    "choice",
                    "renderer_known",
                    "renderer_available",
                    "renderer",
                    "renderer_options",
                    "game_view_active",
                    "game_frame_visible",
                    "page",
                ];
                if fields.keys().any(|key| !FIELDS.contains(&key.as_str())) {
                    return Err(unavailable());
                }
                let error = value["status"].as_str() != Some("completed");
                if completed.is_cancelled() || !allowed() || disconnected() {
                    return Err(unavailable());
                }
                response.retain(completed).map_err(|_| unavailable())?;
                return Ok(text_result(&value.to_string(), error));
            }
            -2 if written > buffer.len() && written <= 64 * 1024 => buffer.resize(written, 0),
            0 | 2 => std::thread::sleep(Duration::from_millis(5)),
            _ => return Err(unavailable()),
        }
    }
}

pub struct Native;
unsafe extern "C" {
    fn horizon_uwp_mcp_launcher_scoped_action(
        command: u32,
        argument: *const u8,
        length: usize,
        context: *mut c_void,
        start: Start,
        finish: Callback,
        release: Callback,
        timeout_ms: u32,
    ) -> u64;
    fn horizon_uwp_mcp_launcher_scoped_poll(
        id: u64,
        out: *mut u8,
        capacity: usize,
        written: *mut usize,
    ) -> i32;
    fn horizon_uwp_mcp_launcher_scoped_cancel(id: u64) -> i32;
}
unsafe impl NativeQueue for Native {
    fn submit(
        &self,
        command: u32,
        argument: &[u8],
        context: *mut c_void,
        start: Start,
        finish: Callback,
        release: Callback,
        timeout_ms: u32,
    ) -> u64 {
        unsafe {
            horizon_uwp_mcp_launcher_scoped_action(
                command,
                argument.as_ptr(),
                argument.len(),
                context,
                start,
                finish,
                release,
                timeout_ms,
            )
        }
    }
    fn poll(&self, id: u64, out: &mut [u8], written: &mut usize) -> i32 {
        unsafe { horizon_uwp_mcp_launcher_scoped_poll(id, out.as_mut_ptr(), out.len(), written) }
    }
    fn cancel(&self, id: u64) {
        let _ = unsafe { horizon_uwp_mcp_launcher_scoped_cancel(id) };
    }
}

#[cfg(test)]
#[path = "mcp_scoped_launcher/tests.rs"]
mod tests;
