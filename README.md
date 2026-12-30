# MCHorizonUWP

**MCHorizonUWP** is an unofficial Universal Windows Platform (UWP) port of [Horizon](https://github.com/horizon-rust/horizon), a Minecraft: Java Edition client written in Rust.

**Disclaimer:** This is an unofficial community project. It is not affiliated with or endorsed by Mojang Studios or Microsoft. Minecraft and its related names are trademarks of their respective owners.

---

## Downloads (Two-Track Releases)

MCHorizonUWP decouples **Launcher releases (Track A)** from **Per-Engine releases (Track B)** ([docs/releasing.md](docs/releasing.md)):

### Track A — Evergreen Launcher Downloads (`Latest`)
- **Windows x64 / Xbox Dev Mode:** [MCHorizonUWP-x64.appx](https://github.com/MegaBytesMe/MCHorizonUWP/releases/latest/download/MCHorizonUWP-x64.appx)
- **Windows ARM64 (Surface Pro X / Snapdragon):** [MCHorizonUWP-arm64.appx](https://github.com/MegaBytesMe/MCHorizonUWP/releases/latest/download/MCHorizonUWP-arm64.appx)
- **Windows x86 (32-bit):** [MCHorizonUWP-x86.appx](https://github.com/MegaBytesMe/MCHorizonUWP/releases/latest/download/MCHorizonUWP-x86.appx)
- **Windows 10 Mobile ARM32 (Lumia 950 / 950 XL):** [MCHorizonUWP-arm.appx](https://github.com/MegaBytesMe/MCHorizonUWP/releases/latest/download/MCHorizonUWP-arm.appx)
- **Signing Certificate (Sideloading):** [windows-app-signing.cer](https://github.com/MegaBytesMe/MCHorizonUWP/releases/latest/download/windows-app-signing.cer)

### Track B — Individual Engine Releases
Desktop and Mobile download engines automatically in-app. **Xbox Dev Mode** users can install the `_x64.appx` engine package directly via Xbox Device Portal (`https://<xbox-ip>:11443`):

| Engine | Channel | Release | Xbox Dev Mode (`x64`) |
| --- | --- | --- | --- |
| **Minecraft 26.4.1 Engine v1.0.0** | `latest` | [`engine-26.4.1-v1.0.0`](https://github.com/MegaBytesMe/MCHorizonUWP/releases/tag/engine-26.4.1-v1.0.0) | [`MCHorizonUWP.Engine.26-4-1_x64.appx`](https://github.com/MegaBytesMe/MCHorizonUWP/releases/download/engine-26.4.1-v1.0.0/MCHorizonUWP.Engine.26-4-1_x64.appx) |
| **Minecraft 26.3 Engine v1.0.0** | `legacy-mods` | [`engine-26.3-v1.0.0`](https://github.com/MegaBytesMe/MCHorizonUWP/releases/tag/engine-26.3-v1.0.0) | [`MCHorizonUWP.Engine.26-3_x64.appx`](https://github.com/MegaBytesMe/MCHorizonUWP/releases/download/engine-26.3-v1.0.0/MCHorizonUWP.Engine.26-3_x64.appx) |

---

## Self-Sufficient Unified Launcher (Zero-Compiler Setup)

MCHorizonUWP ships a single lightweight **Main Shell** (`MCHorizonUWP-<arch>.appx`, ~1 MB, zero bundled game engines) that runs identically on **Windows Desktop (`x64` / `ARM64` / `x86`)**, **Windows 10 Mobile / Lumia 950 XL (`ARM32`)**, and **Xbox (`x64`)**:

1. **Install `MCHorizonUWP`** (and trust the signing certificate `windows-app-signing.cer` if sideloading).
2. **Pick a Minecraft version** using the **Engine Version Pill** next to `PLAY` on the Home dock (`Minecraft 26.4.1 Engine v1.0.0` by default, or `Minecraft 26.3 Engine v1.0.0`).
3. **Install the Engine Optional Package**:
   - **Windows Desktop / Mobile:** Click **`Install Engine`** — the launcher downloads the signed `Horizon.Engine.<id>_<arch>.appx` from `catalog/releases-v1.json`, verifies SHA-256, invokes Windows App Installer, and auto-detects the attached Optional Package via `PackageCatalog`.
   - **Xbox (`Windows.Xbox`):** The launcher detects Xbox automatically and opens a controller-friendly modal showing how to install `Horizon.Engine.<id>_x64.appx` as a supporting package via Xbox Device Portal (`https://<xbox-ip>:11443`) with a live **`Refresh Engines`** button.
4. **Prepare Assets (`HZDATA v2`)**: Sign in with a Microsoft account owning Minecraft: Java Edition and click **`Prepare Assets`** to stream Mojang's official client assets directly into `LocalState\resources\<version>\horizon-data.bin` (`HZDATA v2`) + `horizon-resources.json` (with legacy `Horizon.Asset.*` fallback and PC import support).
5. **Browse & Install Mods**: Open the **Mods** tab to install compatible Content `.hmod`, sandboxed WASM `.hmod` (`x64`/`ARM64`), and `.hshader` shader packs from `horizon-rust/horizon-mods` into per-version `LocalState\mods\<id>\` and `LocalState\shaderpacks\`.

---

## Shared `engine.json` Contract

MCHorizonUWP and MCHorizonWiiU share one identical cross-platform engine contract:
- Specification: [docs/engine-contract.md](docs/engine-contract.md)
- JSON Schema: [catalog/engine-contract.schema.json](catalog/engine-contract.schema.json)
- Release Catalog: [catalog/releases-v1.json](catalog/releases-v1.json)

Both launchers enforce `launcher_abi_min <= LAUNCHER_ABI <= launcher_abi_max` (`LAUNCHER_ABI = 1`) and display **`Launcher Update Required`** instead of loading incompatible engines.

---

## Supported Devices & Architectures

| Architecture | Target Devices | Renderers | Modding |
| --- | --- | --- | --- |
| **`x64`** | Windows 10/11 PCs, Xbox One / Series | DirectX 12, DirectX 11, ANGLE | Content `.hmod`, `pulley64` WASM `.hmod`, `.hshader`, Native |
| **`ARM64`** | Windows on ARM PCs, Surface Pro X / 9 / 11 | DirectX 12, DirectX 11, ANGLE | Content `.hmod`, `pulley64` WASM `.hmod`, `.hshader`, Native |
| **`x86`** | 32-bit Windows 10/11 PCs & Tablets | DirectX 11, ANGLE | Content `.hmod`, bounded `pulley32` WASM `.hmod`, Native |
| **`ARM32`** | Lumia 950 / 950 XL (Windows 10 Mobile) | DirectX 11 (FL 9_1 / FL 11_1) | Content `.hmod`, bounded `pulley32` WASM `.hmod`, Native |

---

## Building From Source (Optional — For Developers & Custom Native Mods)

See [docs/building.md](docs/building.md) for full prerequisites, patch application, and `native-mod` instructions. Quick start:

```powershell
# Build & test the WinUI 3 Builder
cd uwp\builder
.\build.ps1 -Configuration Release -Publish
dotnet run --project .\Tests\Horizon.Builder.Tests.csproj -c Release

# Package a Path 2 Main Shell (zero bundled engines)
.\uwp\host\package.ps1 -Architecture x64 -Game -ShellOnly -IdentityName MCHorizonUWP -Publisher "CN=MegaBytesMe" -PackageVersion 1.0.0.0 -McpListener

# Package a signed Optional Engine Package
.\uwp\host\package-engine.ps1 -EngineId 26.4.1 -BridgeDll <path-to-dll> -Architecture x64 -Sign
```

---

## Licensing

MCHorizonUWP uses a split licensing model:
- **MCHorizonUWP original code** (`uwp/builder/`, `uwp/host/`, `uwp/pregame/`, `tools/`, etc.) is licensed under the **MIT License** ([LICENSE](LICENSE)).
- **Post-`fb1135c6020` upstream Horizon engine patches & builds** (including `26.3` / `c666da0` and `26.4.1` / `02ad9d3`) are licensed under **LGPL-3.0-or-later** ([LICENSES/LGPL-3.0.txt](LICENSES/LGPL-3.0.txt) and [LICENSES/GPL-3.0.txt](LICENSES/GPL-3.0.txt)).

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for full third-party attribution.
