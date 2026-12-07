# Horizon game bridge

This static library exposes the real Horizon game loop to the UWP host through
`horizon_uwp_run`. The host supplies absolute UTF-16 paths to the prepared
resources and an app-local writable game directory. Startup errors are passed
back to the host for logging in app-local storage.

The bridge uses the local UWP winit and wgpu-hal ports. It has linked and run
inside an x64 and an ARM64 UWP host, with separate experimental rendering paths. Audio and HTTPS require their
explicit UWP features and matching native host adapters.

Build with a desktop MSVC developer environment so Cargo can build its host
tools, using a copy of the patched Rust source described in
`../rust-std/README.md`. For example, with the prepared library directory:

```powershell
$env:RUSTC_BOOTSTRAP = '1'
$env:__CARGO_TESTS_ONLY_SRC_ROOT = '<absolute path to patched rust-src/library>'
cargo build --manifest-path uwp/game-bridge/Cargo.toml --release `
  -Z build-std=std,panic_abort --target x86_64-uwp-windows-msvc
```

Use `aarch64-uwp-windows-msvc` for ARM64. Cargo's internal source override is
unsupported and is tied to the toolchain version; the tested patches match
Rust 1.99.1. Build the native host and package the resulting static library
as described in `../host/README.md`. The native D3D11 path has also run on ARM32.

For an isolated local-test package, place an empty `startup-trace.enabled` file
in its app-local `game` directory before launching the app. The bridge enables
Horizon's existing startup trace at `game/startup-trace.jsonl`, including the
boot renderer, device, terrain/entity pipelines, and title/world handoff steps.
On a fresh install where `game` does not yet exist, place the marker in the
app's `LocalState` root instead; the trace is then `LocalState/startup-trace.jsonl`.
The game-directory marker takes precedence when both exist. Regular packages
ignore both markers. Remove the selected marker before the next app launch to
disable tracing; each traced process overwrites the previous trace.

The trace stays in app storage and is not uploaded. It contains named timings,
numeric counters, and thread names; it does not capture screenshots or copy the
game log. Thread names can be supplied by components, so review them before
sharing the file. This diagnostic does not reduce startup work.

The UWP source patch adds static begin/end/error marks for renderer construction,
surface-release queue waits, and pipeline phases. Numeric resize records show
requested and processed dimensions and whether the surface remains unconfigured;
they do not prove a new frame reached the display. New marks contain no error
payloads, shader source, paths, or player/server data.
