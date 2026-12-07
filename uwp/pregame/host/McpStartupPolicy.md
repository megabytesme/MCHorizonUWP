# MCP listener authorization at startup

The listener requires protected address, port and TLS identity. A valid legacy
credential permits startup as before. If that credential is absent, startup is
allowed only when the game bridge validates an explicitly enabled OAuth policy,
the matching issuer and protected trust, and arms its session guard. A vault
read error or malformed legacy credential fails closed; neither is treated as
an absent credential. No host-side policy parsing replaces the bridge check.

If bind fails after OAuth preparation, the host revokes the prepared session so
a healthy guard can be cleared. A dirty guard, failed protected operation or
invalid policy leaves OAuth unavailable. With the legacy credential revoked,
recovery from a dirty guard requires re-enrolling a legacy administrator via the
protected device enrollment path and explicitly resetting OAuth trust. OAuth
discovery endpoints do not grant game privileges: the router requires a valid,
scoped principal for protected tools.

`McpStartupPolicyTest.cpp` compiles independent boundary assertions for missing,
valid, malformed and inaccessible legacy credentials and for bridge readiness
return values. It does not verify Credential Locker, OAuth, socket or device
runtime behavior; those require integrated tests on the target application.
