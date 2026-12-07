#pragma once

// A failed setter may have taken effect before it threw. Do not promise
// rollback or success when any step fails.
enum class McpScopedRendererUpdate { Completed, Uncertain };

template<class Persist, class SetState, class SetView>
McpScopedRendererUpdate mcp_scoped_renderer_update(Persist persist, SetState set_state, SetView set_view) noexcept {
    try {
        persist();
        set_state();
        set_view();
        return McpScopedRendererUpdate::Completed;
    } catch (...) {
        return McpScopedRendererUpdate::Uncertain;
    }
}
