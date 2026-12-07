# MCP parity and qualification status

Reference: `MCHorizonWiiU-canonical`, commit
`2d420f904776b1b7cfc732a15dab47fd6f9abb29`. This matrix describes source
integration, not a claim of device acceptance.

| Capability | UWP state | Remaining evidence or work |
| --- | --- | --- |
| MCP JSON-RPC versions and tool envelopes | Adapted from Wii U protocol; direct initialization and discovery exercised on signed desktop, emulator and Lumia candidates | Complete compatibility and final-package qualification. |
| TLS listener | Embedded private IPv4, TLS 1.2, bounded workers; direct pinned connections exercised on desktop, the 15063 x86 emulator and Lumia | Final lifecycle, continuous availability and device qualification. |
| Authentication | Protected desktop bearer, encrypted enrollment, and optional Wii U-derived per-client OAuth and consent | Legacy bearer survived Lumia restart and compatible updates; per-client OAuth was exercised on desktop and emulator. Physical per-client OAuth and final-package qualification remain. |
| Host status and startup trace | UWP-specific tools and bounded event filtering; retrieved during physical Lumia renderer startup | Further GPU telemetry and final lifecycle validation. |
| Game controls | Selected Wii U-compatible `game_` names and upstream argument schemas use the existing game-thread handlers; synthetic key/mouse buttons require the experimental `mcp-input-test` build feature | Integrated build, actual input ownership and revocation, lifecycle and device tests; remaining game tools. |
| Launcher and profile management | Bounded semantic XAML jobs for first-run prompts, offline accounts, renderer, Play, saves and servers; action execution currently requires the desktop bearer | Per-client scoped actions remain disabled, including a renderer-only prototype; qualify actual UI behavior and physical execution. |
| Screenshots and resource-pack interaction | In-memory game screenshot mapped to MCP image; existing UI inspection and click tools may expose the pack prompt | Actual GPU capture, ARM memory/latency, and verification that prompt widgets can be inspected and clicked during connection. |
| Persistent access, rotation and revocation | Per-client records, transactional recovery and revocation integrated in source | Native crash durability, restart/update persistence and physical Lumia qualification remain unverified. |

The listener has no external proxy or companion-server dependency. Direct
connections and real launcher actions were exercised on intermediate signed
packages, but they do not establish full feature parity, physical gameplay, or
acceptance of the final source and packages. The Lumia runs Windows Mobile
16241 ARM; the comparison emulator runs 15063 x86.

The canonical Wii U launcher exposes `versions`, `settings`, `instance_list`,
`worlds_list`, `multiplayer_list`, `instance_select`, `multiplayer_add`, and
`play`. UWP's `uwp_launcher_snapshot` and `uwp_launcher_action` provide some
related behavior under different names and schemas; they are not 1:1 tool
compatibility. A `game_wait_ready` implementation has been added to the working
tree with the canonical schema and passed static review and seven source-derived
host tests; its UWP integration and device behavior remain unverified. UWP exposes
additional game tools, including feature-gated
synthetic input tools. The canonical pinned tool-schema file in `docs/mcp`
matches the copy recovered from its repository patch and that patch's Git blob
ID. A static
comparison of common game tools found extra optional `sneak` arguments in UWP's
`game_place` and `game_interact`; a complete schema comparison and runtime
compatibility check remain outstanding.

For the launcher family, UWP currently has one bundled application rather
than a selectable instance inventory. Its destination view can list a bounded
set of save names and cached servers, but it does not provide the Wii U tools'
full metadata or per-instance semantics. It has no equivalent server-add
operation. Its Play actions submit a launcher choice and require a later game
status check; they do not accept all canonical `play` arguments or establish
that a game or connection has started.

A source-derived comparison against the canonical nightly recipe found all 38
advertised game tools in the current workspace source. Of their input schemas,
36 match exactly; `game_place` and `game_interact` add optional `sneak`.
The current source declares `game_hello` and `game_status` output schemas and
validates structured replies; one description is adapted for UWP. Target
runtime verification remains outstanding. Eight tool descriptions retain
UWP-specific or current command details. `game_options_get` was moved to the
observation scope in source with focused host tests. The intermediate x86
emulator build predates `game_wait_ready`, the scope change and structured
replies. The full pinned upstream corpus is larger than the Wii U runtime's
advertised game catalog; its additional absent tools are tracked separately in
the source comparison.