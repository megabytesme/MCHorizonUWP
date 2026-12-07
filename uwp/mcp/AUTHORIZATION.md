# Persistent client authorization

**Integration update:** The game bridge now uses the separately reviewed
transactional authority in `transactional/` instead of the interim
process-lifetime guard described below. Its idle-restart and fault-recovery
semantics have host tests; native package durability is not yet verified.
Existing Credential Locker trust is not silently imported into the new
authority. The lower-level router and legacy bearer details below remain
relevant, but references to the old guard describe the earlier design.

`oauth.rs` and `router.rs` adapt the Wii U implementation at commit `2d420f904776b1b7cfc732a15dab47fd6f9abb29`. They retain its four scope names (`launcher.read`, `launcher.manage`, `game.observe`, `game.control`), public-client registration, loopback callback validation, PKCE S256, local consent window, resource binding, access-token lifetime, refresh-family rotation/replay rejection, persisted access verifiers and independent client revocation. The refresh HMAC domain string deliberately remains byte-identical to the reference.

The UWP changes replace ring with pinned pure Rust SHA-256/HMAC and supported Windows `BCryptGenRandom`. No native TLS dependency is added. Windows builds link `bcrypt.lib`; unsupported non-Windows random generation returns an error. The router additionally checks live authorization/disconnection immediately before backend calls and filters discovery by each tool's declared scope.

`auth_store::ProtectedPersistence` stores the complete versioned JSON record through the existing `SecretStore` interface under `mcp.oauth.trust.v1`. It does not read, overwrite or revoke `mcp.pc.bearer.v1`. Use `ProtectedPersistence::new(CredentialLocker)` on UWP. Missing records, storage errors, corrupt records and records belonging to another resource remain distinct; there is no plaintext fallback. Records are bounded to 64 KiB. PasswordVault acceptance and update behavior for actual record sizes still require packaged/mobile runtime tests.

## Host integration

1. Construct `OAuth::open(ProtectedPersistence::new(CredentialLocker), "https://DEVICE:PORT/mcp".into())`, then `Router::new("https://DEVICE:PORT".into(), oauth, backend)`. The exact origin must match the enrolled TLS certificate identity and the HTTP Host header. Preserve this origin and package identity across compatible updates.
2. Feed bounded parsed requests into `Router::handle(request, &disconnected)` only after authenticated TLS. The router opens no socket. Wire its metadata, `/oauth/*` and `/mcp` routes into the existing TLS request handler. This module addition does not change the currently installed single-bearer transport path.
3. Implement `router::Backend::{list, required, call}`. Return a scope requirement for every implemented tool and no requirement for unknown tools. The backend validates tool arguments and maps approved catalog operations to native actions. It receives a cloneable `Principal` with `client_id`, `scopes` and `is_active()`. Queued actions must recheck `principal.is_active()` and client disconnection at dequeue and while waiting; cancelling or losing authorization must release ongoing simulated input through the hosted game hooks. Do not treat queue admission as completion.
4. Pairing and decisions exist only through the in-process `Router::local` closure: `open_pairing(now)`, `pending(now)`, `decide(now, consent_id, approved)`, `trusted()` and `revoke_client(client_id)`. The browser cannot approve its own request. Ben-Desktop's existing explicit authorization can be provisioned through an authenticated Device Portal enrollment flow that performs these same local registration/consent/exchange steps and conveys its client ID, access token and refresh token confidentially. This library does not treat an unauthenticated client name as enrollment authority.
5. Persist host policy separately. Disabling/no-AI calls `set_disabled(true)` before further dispatch. `revoke_access_tokens()` removes persisted access verifiers; `revoke_client(id)` also removes that client's refresh family. Propagate errors to the local owner. `revoke_client` invalidates existing `Principal` clones and disables the running authority on a save failure, but failed persistence cannot prove revocation across a restart. The host must retain a disabled policy until storage recovers and revocation succeeds.

During migration, legacy and OAuth credentials remain disjoint. An explicitly provisioned 64-character legacy bearer may continue through the existing `dispatch_mcp_secure` gate; it must not become an anonymous fallback when OAuth authentication or storage fails. An OAuth token authenticates only through this router. Migrating Ben-Desktop to a named scoped client and retiring the legacy credential are separate, verifiable operations.

## Verification boundary

The host tests exercise reference PKCE and refresh/replay behavior, two clients across authority restarts, scope enforcement, discovery filtering, immediate principal invalidation, protected-store failure, malformed records, origin/authority checks, disconnected calls and preservation of the legacy desktop credential. They do not establish actual UWP PasswordVault persistence, OAuth browser compatibility, protected enrollment, direct device connectivity or physical-phone behavior. The host still needs to wire the router and run those application tests.

The RNG API's UWP support is documented by [Microsoft](https://learn.microsoft.com/en-us/windows/win32/api/bcrypt/nf-bcrypt-bcryptgenrandom).

On Ben-Desktop, the isolated staged crate passed 18 tests (13 unit and 5 integration) using `cargo +1.99.1-x86_64-pc-windows-msvc test --offline --locked --jobs 1`. The stage was `%TEMP%\mchorizon-uwp-oauth-20261205\uwp\mcp`; this was a small host build while the separate game build continued. No UWP host, listener or game bridge source was changed by this work.
