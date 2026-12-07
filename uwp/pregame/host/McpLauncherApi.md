# Native launcher job API

These C ABI exports exist only when the host is built with `HORIZON_UWP_MCP`.
They carry no authorization of their own: the bridge must restrict them to an
already-authorized legacy administrator. OAuth principals are not yet supported
because this interface does not carry per-client authority.

```c
uint64_t horizon_uwp_mcp_launcher_submit(uint32_t command, const uint8_t *arg,
                                         size_t len, uint32_t timeout_ms);
int32_t horizon_uwp_mcp_launcher_poll(uint64_t id, uint8_t *out,
                                      size_t capacity, size_t *written);
int32_t horizon_uwp_mcp_launcher_cancel(uint64_t id);
void horizon_uwp_mcp_launcher_invalidate(void);
```

`submit` returns zero if unavailable, unauthorized at the host lifecycle level,
invalid, or at capacity; otherwise it returns a job ID. Argument bytes are
bounded to 128; timeouts are 100–30000 ms. No more than 16 jobs may be retained.
A queued job expires before it may begin on the XAML dispatcher. Cancelled and
expired jobs cannot later execute. Completed/cancelled entries not polled expire
after 60 seconds. `submit` does not wait for an executing UI action.

`poll` returns 0 pending, 2 executing, 1 completed with UTF-8 JSON in `out`,
-1 unknown/expired result, -2 buffer too small (`written` gives required
bytes), or -3 cancelled/expired before execution. A successful result poll and
a -3 poll consume the job. `cancel` returns 0 if cancelled before execution,
1 if already completed, 2 if executing, and -1 if unknown. A caller must not
claim cancellation of an executing action or claim that a submitted job has
completed. Call `cancel` after disconnect or timeout. Job state is bounded and
the dispatcher callback rechecks its deadline and authority generation.

The listener lifecycle activates host authority after bind and invalidates it
before revoking/stopping. Invalidation cancels pending jobs and synchronizes
with any action already executing; it may wait on a worker for that action,
but the UI dispatcher never waits for a network caller. An action that has
already begun cannot be cancelled. The game bridge must treat it as executing
until completion and must not promise that it was stopped.

| ID | UTF-8 argument | Actual effect |
| --- | --- | --- |
| 1 | empty | Read launcher snapshot. |
| 2 | `home`, `settings`, `servers`, or `saves` | Open launcher page. |
| 3 | `0`, `1`, `2`, or `3` | Select and persist a renderer that passed its device probe. |
| 4 | empty | Submit the ordinary Play choice; it does not assert game startup. |
| 5 | empty | Submit the ordinary account-management choice. |
| 6 | `add` or `choose` | Submit the corresponding choice in account-management dialog (prompt 1). |
| 7 | empty | Choose offline account in add-account dialog (prompt 8). |
| 8 | zero-based decimal index | Select a visible account in account-choice dialog (prompt 5). |
| 9 | offline player name | Submit a 3–16 ASCII letter/digit/underscore name in offline-account dialog (prompt 7). |
| 10 | `continue` or `not_now` | Continue the first-run notice (prompt 6), or defer the telemetry prompt (prompt 9), respectively. |
| 11 | exact UTF-8 save folder name | Submit Play for an existing eligible save under the app's `game/saves` directory. |
| 12 | exact saved server address | Submit Play for an address currently in the launcher's saved-server cache. |
| 13 | server address | Submit the launcher's ordinary direct-connect Play choice after address validation. |
| 14 | empty | List bounded saved-world folder names and the launcher's cached saved servers. |

Results contain `status` (`completed`, `unavailable`, or `failed`) and
`detail`. Snapshots additionally contain `prompt`, `prompt_generation`,
`choice`, `profile`, `profile_kind`, `account_options`, `accounts` (only in
prompt 5), `renderer_known`, `renderer_available`, `renderer`,
`renderer_options`, `game_view_active`, `game_frame_visible`, and `page`.
For dialog and Play choices, `completed` means the UI choice was submitted,
not that a profile was saved, selected, or that gameplay started. Check later
snapshots or game status for those outcomes. Unsupported features include
Microsoft sign-in automation and direct creation or selection bypassing the
existing account flow.

Destination listing returns `worlds` (up to 32 UTF-8 names), `servers` (up to
32 `{name,address,selectable}` objects), and `worlds_truncated` /
`servers_truncated`. World enumeration examines at most 256 entries; names
longer than the job's 128-byte argument limit are omitted. Server addresses
longer than that limit are listed with `selectable: false`. The server cache is
the launcher's existing list; opening the Servers page refreshes it. World
selection accepts a single exact folder component, rejects reparse points and
requires a directory to exist. No arbitrary path or new world is created.
Launch responses confirm only that the existing UI Play choice was submitted;
later game state must confirm world opening or server connection. World
creation belongs to the game's title-screen flow, not this launcher API.
