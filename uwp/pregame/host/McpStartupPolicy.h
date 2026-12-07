#pragma once

// An unavailable or malformed legacy credential is not equivalent to a
// deliberately absent credential. OAuth must be explicitly validated by the
// Rust authorization host before selecting the OAuth-only path.
enum class McpCredentialState { Absent, Valid, Invalid, StoreError };
enum class McpStartupDecision { Reject, Legacy, CheckOAuth };
constexpr McpStartupDecision mcp_startup_decision(McpCredentialState state) {
    return state == McpCredentialState::Valid ? McpStartupDecision::Legacy :
        state == McpCredentialState::Absent ? McpStartupDecision::CheckOAuth : McpStartupDecision::Reject;
}
constexpr bool mcp_oauth_authorized(int result) { return result == 1; }
