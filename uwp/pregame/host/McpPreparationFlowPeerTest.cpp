#define HORIZON_UWP_MCP
#include "McpPreparationFlow.h"
const void* preparation_peer_current() {
    // Direct TLS access prevents COMDAT folding of a helper from concealing
    // accidentally separate per-TU contexts in this regression.
    return horizon_mcp_preparation::current ? horizon_mcp_preparation::current->get() : nullptr;
}
const void* continuation_peer_current() {
    return horizon_mcp_preparation::compound::current ? horizon_mcp_preparation::compound::current->get() : nullptr;
}
