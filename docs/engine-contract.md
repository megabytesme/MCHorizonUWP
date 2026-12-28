# Horizon Engine Contract (`engine.json` v1 & `releases-v1.json`)

This specification defines the shared cross-platform contract between Horizon unified launchers (`MCHorizonUWP` XamlShell and `MCHorizonWiiU` Horizon Night) and modular game engine packages.

Both repositories carry an identical copy of this document and `catalog/engine-contract.schema.json`.

---

## 1. Launcher ABI Enforcement

Every unified launcher declares a compile-time integer constant `LAUNCHER_ABI` (currently `1`).

Before activating or chain-loading any discovered engine, the launcher MUST validate:

```text
engine.contract_version == 1
engine.launcher_abi_min <= LAUNCHER_ABI <= engine.launcher_abi_max
```

If an engine's `launcher_abi_min` or `launcher_abi_max` does not include `LAUNCHER_ABI`, the launcher MUST NOT load or execute the engine entrypoint. Instead, it displays **`Launcher Update Required`** in the UI and offers to update the launcher from `releases-v1.json`.

---

## 2. `engine.json` (Contract Version 1)

Each engine package (an Optional Package / `engines/<id>/` folder on UWP, or `/wiiu/apps/HorizonWiiU/engines/<id>/` on Wii U) ships an `engine.json` manifest at its root:

```json
{
  "contract_version": 1,
  "launcher_abi_min": 1,
  "launcher_abi_max": 1,
  "id": "26.4.1",
  "display_name": "Minecraft 26.4.1",
  "channel": "latest",
  "minecraft_version": "26.4.1",
  "protocol_version": 779,
  "data_version": 5141,
  "horizon_commit": "02ad9d395e",
  "resource_schema": 7,
  "archive_format": "hzdata-v2",
  "entrypoint": "horizon_uwp_game_bridge.dll",
  "sha256": "<64-char-lowercase-hex>",
  "capabilities": {
    "content_mods": true,
    "wasm_mods": true,
    "shader_packs": true,
    "baked_native_mods": []
  }
}
```

### Field Reference

| Field | Type | Description |
| --- | --- | --- |
| `contract_version` | integer (`1`) | Schema version of `engine.json`. |
| `launcher_abi_min` | integer (`>= 1`) | Minimum `LAUNCHER_ABI` required to host this engine. |
| `launcher_abi_max` | integer (`>= launcher_abi_min`) | Maximum `LAUNCHER_ABI` supported by this engine. |
| `id` | string (`^[A-Za-z0-9][A-Za-z0-9._-]{0,47}$`) | Unique engine identifier (e.g., `"26.4.1"`, `"26.3"`). |
| `display_name` | string | Human-readable title shown in the Home Version Pill and picker. |
| `channel` | `"latest" \| "legacy-mods" \| "experimental" \| "custom"` | Release channel badge. |
| `minecraft_version` | string | Upstream Minecraft version string (e.g., `"26.4.1"`, `"26.3"`). |
| `protocol_version` | integer | Minecraft network protocol version (`779` for `26.4.1`, `777` for `26.3`). |
| `data_version` | integer | World `DataVersion` ceiling (`5141` for `26.4.1`, `5023` for `26.3`). Worlds with a higher `DataVersion` are refused to prevent downgrade corruption. |
| `horizon_commit` | string | Upstream `horizon-rust/horizon` commit prefix used for mod compatibility filtering. |
| `resource_schema` | integer (`7`) | Expected `horizon-resources.json` / `horizon-data.bin` resource schema version. |
| `archive_format` | `"hzdata-v2"` | Packed resource archive format (`HZDATA` v2 indexed binary archive). |
| `entrypoint` | string | Relative filename of the executable payload (`horizon_uwp_game_bridge.dll` on UWP; `horizon-engine-<id>.rpx` on Wii U). |
| `sha256` | string | Lowercase 64-character hex SHA-256 digest of `entrypoint` (or empty string for local unsigned dev builds). |
| `capabilities.content_mods` | boolean | Whether runtime content `.hmod` packages are supported. |
| `capabilities.wasm_mods` | boolean | Whether sandboxed WASM `.hmod` packages (`pulley` / `pulley32be`) are supported. |
| `capabilities.shader_packs` | boolean | Whether `.hshader` shader packs are supported (`true` on UWP x64/ARM64, `false` on Wii U GX2). |
| `capabilities.baked_native_mods` | string[] | List of `mod_id@version` native Rust mods statically linked into this engine binary. |

---

## 3. `releases-v1.json`

Hosted at `catalog/releases-v1.json` in each platform repository and fetched on launcher startup (with graceful offline fallback):

```json
{
  "schema_version": 1,
  "platform": "uwp",
  "launcher": {
    "version": "0.4.0",
    "abi_version": 1,
    "download_url": "https://github.com/megabytesme/MCHorizonUWP/releases/download/launcher-v0.4.0/MCHorizonUWP_0.4.0.0_x64.appx",
    "sha256": "..."
  },
  "engines": [
    {
      "id": "26.4.1",
      "display_name": "Minecraft 26.4.1",
      "channel": "latest",
      "default": true,
      "minecraft_version": "26.4.1",
      "protocol_version": 779,
      "data_version": 5141,
      "horizon_commit": "02ad9d395e",
      "launcher_abi_min": 1,
      "launcher_abi_max": 1,
      "resource_schema": 7,
      "archive_format": "hzdata-v2",
      "download_url": "...",
      "sha256": "...",
      "size_bytes": 0,
      "capabilities": {
        "content_mods": true,
        "wasm_mods": true,
        "shader_packs": true,
        "baked_native_mods": []
      }
    }
  ]
}
```

### Discovery & Selection Precedence

1. **Installed engines** discovered locally (`Package::Current().Dependencies()` Optional Packages + `engines\<id>\` on UWP; `/wiiu/apps/HorizonWiiU/engines/<id>/` on Wii U) are merged with remote catalog entries from `releases-v1.json`.
2. **Default selection**: If the user has no persisted selection, the launcher selects the catalog entry marked `"default": true` (`26.4.1`, channel `"latest"`).
3. **Contextual primary CTA**:
   - Engine not installed -> **`Install Engine`** / **`Download Engine`** (or Xbox Supporting Package modal on `Windows.Xbox`)
   - Engine ABI incompatible -> **`Launcher Update Required`**
   - Engine installed, `horizon-data.bin` missing -> **`Prepare Assets`**
   - Engine installed and assets ready -> **`PLAY`**
