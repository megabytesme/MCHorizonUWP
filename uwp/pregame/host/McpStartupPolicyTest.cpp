#include "McpStartupPolicy.h"
static_assert(mcp_startup_decision(McpCredentialState::Absent) == McpStartupDecision::CheckOAuth);
static_assert(mcp_startup_decision(McpCredentialState::Valid) == McpStartupDecision::Legacy);
static_assert(mcp_startup_decision(McpCredentialState::Invalid) == McpStartupDecision::Reject);
static_assert(mcp_startup_decision(McpCredentialState::StoreError) == McpStartupDecision::Reject);
static_assert(mcp_oauth_authorized(1));
static_assert(!mcp_oauth_authorized(0));
static_assert(!mcp_oauth_authorized(-1));
static_assert(!mcp_oauth_authorized(2));
