# Transactional authorization storage

This crate and native backend are integrated into the MCP-enabled source build.
They replace the process-lifetime dirty-guard concept with an explicit
authorization transaction. Packaged runtime behavior, migration and device
durability remain unverified; existing Credential Locker trust is not silently
imported into the new authority.

The record contains the policy, exact OAuth database, committed epoch and at most one pending intent/next snapshot. It is the sole authority once migrated; recovery must never fall back to old Credential Locker records or an older backup when the current record is missing, corrupt or unresolved.

1. `Journal::initialize(store, snapshot)` is an explicitly authorized creation operation and refuses to overwrite any existing record. `Journal::open(store, issuer)` validates existing state and reconciles a complete staged snapshot.
2. Create `OAuth::open(journal.persistence(), resource)` only when the committed snapshot is enabled. The host checks `journal.check_ready()` before granting application access. A `Failed` result must invalidate its live OAuth principals and cancel applicable control work; `Busy` is a short authority transaction.
3. Before invoking an OAuth mutator, successfully obtain `journal.begin(Kind::...)`. It writes and reads back durable intent before the mutator may invalidate principals. A begin error denies admission; never invoke the mutator or claim revocation in that case.
4. `Persistence::save` stages the complete next database, then commits it with the next epoch. It returns success only after both writes read back exactly. Policy changes use `Mutation::commit_snapshot` so policy and database belong to the same record/epoch.
5. After a save, call `Mutation::finish`. For a known validation failure that made no persistent change, explicitly call `finish_without_change`; failed/ambiguous saves poison the journal and cannot be declared unchanged. Check `is_committed()` when an OAuth call returns an error: refresh replay returns InvalidGrant **after** persisting family revocation.

Idle committed state reopens after forced process exit without a clean-shutdown hook or re-enrollment. An intent with a complete next snapshot rolls forward before any authorization is exposed. An intent without one, corrupt/partial bytes, inconsistent epochs, foreign resource or failed recovery write stays blocked. Dropped mutations and unwinding I/O poison the running journal. The existing OAuth implementation invalidates principal clones immediately when revocation executes, even if persistence subsequently fails.

The backend contract requires successful record replacement to survive process termination. Errors may leave old, new or malformed bytes; the coordinator reconciles or blocks each case. A failure before durable begin never admitted the mutator and never acknowledges a revocation. A failure after admission cannot resume an older snapshot. This protocol does not establish protection against OS/filesystem rollback after an acknowledged write, device power-loss behavior, or malicious local account administration.

## Native API evidence

`host/ProtectedTransaction.cpp` stores only a fixed package-local encrypted file (`LocalState/mcp-security/authority.v2`). `DataProtectionProvider("LOCAL=user")` protects the record; `StorageFile.OpenTransactedWriteAsync` and `StorageStreamTransaction.CommitAsync` save the ciphertext. Plaintext is never written to disk. Synchronous waits are restricted to a background MTA. Reads, ciphertext and plaintext allocations are bounded; helper-owned plaintext arrays and returned native buffers are wiped. This does not guarantee zeroization of every temporary WinRT/Rust allocation.

The Microsoft documentation places [DataProtectionProvider](https://learn.microsoft.com/en-us/uwp/api/windows.security.cryptography.dataprotection.dataprotectionprovider) and [StorageStreamTransaction](https://learn.microsoft.com/en-us/uwp/api/windows.storage.storagestreamtransaction) in UniversalApiContract v1, Windows 10 build 10240. The [commit method](https://learn.microsoft.com/en-us/uwp/api/windows.storage.storagestreamtransaction.commitasync) saves the stream to the underlying file. `tools/check-sdk-15063.ps1` verifies the exact SDK15063 interfaces and hashes their headers. Lightweight x64 and ARM32 compilation against SDK15063 passed; this is API/compiler evidence, not runtime durability proof.

The journal requires a single authority owner. The native backend acquires a process-exclusive file lease in addition to its in-process mutex; it has no cross-process compare-and-swap. The lease and ARM32 API compatibility passed host-level checks, but packaged-app process termination and reacquisition still require runtime validation.

## Verification and remaining gates

The portable fault tests use the actual OAuth authority: idle restart retains access/refresh; acknowledged revocation survives restart; replay-family revocation remains committed despite InvalidGrant; 12 before-write/after-write/partial/crash cutpoints and four recovery cutpoints only roll forward or block after admission. Invalid UTF-8, unguarded save, pending intent, foreign resource and corrupt/partial records fail closed.

Before integration: independently review the transaction and native memory/lifecycle behavior; link and run the encrypted backend inside signed x64/x86 apps, the Mobile15063 emulator and physical ARM32 app; force termination at each native transaction boundary; confirm the last acknowledged revocation cannot disappear; and verify compatible package updates retain the committed record. Native store atomicity/readback/durability assumptions must be established through those checks, not inferred from portable tests.

Migration must be explicitly authorized. Do not import the existing OAuth database when its old session guard is dirty, since its intended revocation is unknown. Do not fall back to the old trust keys after a new record has become authoritative. Recovery/reset of corrupt state needs a separately reviewed, legacy-admin-only destructive reset path. HTTP integration must retain origin/authority checks, scoped authorization, bounded request parsing, pairing limits and a bounded admission/rate budget for unauthenticated OAuth requests; do not turn arbitrary invalid requests into unlimited protected-file writes.

```powershell
cargo +1.99.1-x86_64-pc-windows-msvc test --manifest-path uwp/mcp/transactional/Cargo.toml --offline --locked --jobs 1
.\uwp\mcp\transactional\tools\check-sdk-15063.ps1
.\uwp\mcp\transactional\tools\compile-sdk-15063.ps1 -Architecture x64 -OutputDirectory C:\TEMP\oauth-transaction-x64
.\uwp\mcp\transactional\tools\compile-sdk-15063.ps1 -Architecture arm -OutputDirectory C:\TEMP\oauth-transaction-arm
```
