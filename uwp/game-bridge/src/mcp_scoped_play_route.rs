//! Dormant exact-principal Play admission. Production callers must retain all
//! three default-false scope/management/Play gates before entering this route.
use super::{launcher::ParsedAction, scoped_play, scoped_snapshot_slot};
use horizon_uwp_mcp::{
    execution_grant::session_fence::Fence,
    oauth::{Principal, Scopes},
    protocol::Fault,
    transport::response_lifetime::ResponseLifetime,
};
use serde_json::Value;

pub(super) fn call<Q: scoped_play::NativeQueue>(
    queue: &Q,
    principal: &Principal,
    action: ParsedAction,
    fence: &Fence,
    response: &ResponseLifetime,
    enabled: bool,
    allowed: fn() -> bool,
    disconnected: &dyn Fn() -> bool,
) -> Result<Value, Fault> {
    let unavailable = || Fault::new(503, -32000, "Scoped Play is unavailable or unconfirmed");
    if !enabled
        || !action.is_scoped_play_candidate()
        || !allowed()
        || disconnected()
        || response.is_sealed()
    {
        return Err(unavailable());
    }
    // Admission checks the immutable origin's scope and current exact access
    // grant; public clone fields can never upgrade launcher.read to manage.
    let _slot = scoped_snapshot_slot()?;
    let admission = principal
        .try_admit_execution(Scopes::LAUNCHER_MANAGE)
        .map_err(|_| unavailable())?;
    scoped_play::action(
        queue,
        action,
        admission,
        fence,
        response,
        allowed,
        disconnected,
    )
}
