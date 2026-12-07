#pragma once
#include <stddef.h>
#include <stdint.h>

// Every read exposes TLS-authenticated plaintext only. Callbacks return positive
// byte count or -1 on timeout/disconnect; a read may return fewer bytes requested.
typedef int (__cdecl *horizon_mcp_read_fn)(void *, unsigned char *, size_t);
typedef int (__cdecl *horizon_mcp_write_fn)(void *, const unsigned char *, size_t);
typedef void (__cdecl *horizon_mcp_completion_fn)(void *);
typedef void (__cdecl *horizon_mcp_handler_fn)(void *application,
    void *connection, horizon_mcp_read_fn, horizon_mcp_write_fn);

extern "C" {
// Bind only one explicit RFC1918 IPv4 address. Port zero/wildcard/public addresses
// are rejected. DER must be one leaf certificate and PKCS#8 or SEC1/RSA private
// key. Buffers are copied before return; the caller should wipe the private key.
// Handler and application context must remain valid until stop returns. Handler
// runs on one of four independent workers, never on the application UI thread.
// It must enforce authorization and return promptly; queueing != execution.
// Returns 0 on success, negative on invalid config, RNG/TLS/socket startup error.
int __cdecl horizon_mcp_listener_start(const char *address, uint16_t port,
    const unsigned char *certificate_der, size_t certificate_len,
    const unsigned char *private_key_der, size_t private_key_len,
    horizon_mcp_handler_fn handler, void *application);
void __cdecl horizon_mcp_listener_stop();
// Called once, on the connection handler's worker, with its live connection.
// 0 transfers owned_context to the listener; negative leaves it with the caller.
// release runs exactly once after final TLS flush/error and socket close, even
// if the handler unwinds. It must not throw, call listener_stop, or wait for a
// UI/authority/listener-lifecycle lock. Native connection access is worker-only.
int __cdecl horizon_mcp_connection_attach_completion(void *connection,
    void *owned_context, horizon_mcp_completion_fn release);
}
