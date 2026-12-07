//! Dormant native implementation of the scoped Play queue contract.
//! No route or feature flag is installed here. Keep this backend inside the
//! private MCP module, paired with the reviewed current native host artifacts.
use super::scoped_play::{NativeQueue, Publish, Release, Visit};
use std::ffi::c_void;

unsafe extern "C" {
    fn horizon_uwp_mcp_play_submit(
        context: *mut c_void,
        visit: Visit,
        release: Release,
        timeout_ms: u32,
    ) -> u64;
    fn horizon_uwp_mcp_play_poll(id: u64) -> i32;
    fn horizon_uwp_mcp_play_cancel(id: u64) -> i32;
    fn horizon_uwp_mcp_play_choice_publish(
        generation: u64,
        preparation: *const c_void,
        owned: *const c_void,
    ) -> i32;
}

pub(super) struct UwpNativeQueue;

// SAFETY: The dedicated native queue consumes a valid adapter-owned context
// on EVERY submission result, bounds all actual retained Job/callback owners,
// visits at most once on UI under an exact retained prompt Flow/generation,
// and releases only after its final actual callback copy dies. Native prompt
// and map retirement runs after unlocking. The adapter admits only explicitly
// NativeRetirementSafe owners. Native publication consumes its opaque owner
// on every result; cancellation never retires an admitted asynchronous effect.
// Qualification: scoped-play-native-submit-20261205/receipt.json and its
// independent review. This implementation must not be paired with old host
// import libraries or used as evidence of packaged WinRT runtime qualification.
unsafe impl NativeQueue for UwpNativeQueue {
    fn publisher(&self) -> Publish {
        horizon_uwp_mcp_play_choice_publish
    }

    fn submit(&self, context: *mut c_void, visit: Visit, release: Release, timeout_ms: u32) -> u64 {
        // In particular, zero is NOT a rejected ownership transfer. Native
        // already consumed the context, including possibly escaped captures.
        // Never call release here or derive a second owner from the pointer.
        unsafe { horizon_uwp_mcp_play_submit(context, visit, release, timeout_ms) }
    }

    fn poll(&self, id: u64) -> i32 {
        unsafe { horizon_uwp_mcp_play_poll(id) }
    }

    fn cancel(&self, id: u64) {
        // Diagnostic status is deliberately not an acknowledgment of drain.
        let _ = unsafe { horizon_uwp_mcp_play_cancel(id) };
    }
}
