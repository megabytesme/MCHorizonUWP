# Building MCHorizonUWP from Source

This guide covers building the **MCHorizonUWP** unified launcher, optional engine packages (`26.3` and `26.4.1`), and custom statically-linked Rust native mods (`kind = "native-mod"`).

## Prerequisites

- **Windows 10/11 (x64)** with **Visual Studio 2022 / 2026** (C++ UWP Desktop & Mobile workloads) and **Windows 10 SDK `10.0.19041.0`** (plus `10.0.26100.0` for `arm64`).
- **Rust toolchain** (`rustup` + `nightly` / `1.99.1` with `rust-src` component for `*-uwp-windows-msvc` targets).
- **.NET 8/9 SDK** (for `uwp/builder` and `tools/catalog-signer`).
- **Python 3.10+** (for patch verification and staging scripts).

## 1. Upstream Horizon Patches

Committed Horizon patches live under `patches/`:

| Engine ID | Upstream Commit | Patch Path |
| --- | --- | --- |
| `26.4.1` (Latest) | `02ad9d395efdaf57fb65793063ca027f51be1ee9` | `patches/nightly-2026-12-23/horizon-uwp-0.2.0.patch` |
| `26.3` (Mod Ecosystem) | `c666da0ce8ba97d5542e9d321d40f9df10455e29` | `patches/nightly-2026-12-20/horizon-uwp-0.1.20.patch` |

Apply a patch to a clean upstream Horizon checkout using:

```powershell
git -C <horizon-checkout> apply --check C:\path\to\MCHorizonUWP\patches\nightly-2026-12-23\horizon-uwp-0.2.0.patch
git -C <horizon-checkout> apply C:\path\to\MCHorizonUWP\patches\nightly-2026-12-23\horizon-uwp-0.2.0.patch
```

## 2. Building & Packaging the Unified Launcher (`MCHorizonUWP`)

The lightweight Main Shell (`MCHorizonUWP_1.0.0.0_<arch>.appx`) bundles zero game engines and downloads `Horizon.Engine.<id>_<arch>.appx` on demand from `catalog/releases-v1.json`.

```powershell
# Package the x64 or arm Main Shell
.\uwp\host\package.ps1 -Architecture x64 -Game -ShellOnly `
    -IdentityName MCHorizonUWP -Publisher "CN=MegaBytesMe" `
    -PackageVersion 1.0.0.0 -McpListener
```

## 3. Building & Packaging Optional Engine Packages

After compiling `horizon_uwp_game_bridge.dll` for the target architecture (`x64`, `arm64`, or `arm`) using `uwp/host/strict-bridge-link.ps1`, package and sign it as an Optional Package:

```powershell
.\uwp\host\package-engine.ps1 -EngineId 26.4.1 `
    -BridgeDll <path-to-horizon_uwp_game_bridge.dll> `
    -Architecture x64 -Sign
```

## 4. Compiling Native Rust Mods (`kind = "native-mod"`)

UWP AppContainers disallow loading arbitrary unsigned DLLs at runtime. To compile custom `native-mod` crates (such as `uwp/mods/horizon-gyro-aim` or community `horizon-mod-api` Rust mods):

1. Open **Horizon Builder** (`uwp/builder`):
   ```powershell
   cd uwp\builder
   .\build.ps1 -Configuration Release -Publish
   ```
2. Select your target architecture (`x64`, `arm64`, or `arm`), add your `horizon-mod.toml` (`kind = "native-mod"`) source or `.hmod` package, and run the local build. The builder stages native mods via `uwp/native-mod-probe/stage-source.py` / `stage-packaged.py` and statically links them into the engine bridge.
3. Sandboxed **WASM `.hmod`** (`kind = "wasm-mod"`) and **Content `.hmod`** mods do not require recompiling — drop them into `LocalState\mods\<engine-id>\` or install them directly from the in-app **Mods** tab.

## 5. Verification & Tests

```powershell
# Repository hygiene check
python tools/check_public_tree.py

# Engine contract & releases-v1.json schema tests
python -m unittest tools/test_engine_contract.py

# Builder unit tests
dotnet run --project uwp/builder/Tests/Horizon.Builder.Tests.csproj -c Release
```
