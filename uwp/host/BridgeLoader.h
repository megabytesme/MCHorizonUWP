#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace horizon_uwp::bridge {

constexpr uint32_t LAUNCHER_ABI = 1;
constexpr uint32_t ENGINE_CONTRACT_VERSION = 1;

struct EngineCapabilities {
    bool content_mods = true;
    bool wasm_mods = false;
    bool shader_packs = true;
    std::vector<std::wstring> baked_native_mods;
};

struct EngineVersionInfo {
    std::wstring id;                // e.g. L"26.4.1", L"26.3", L"26.3-custom"
    std::wstring engine_version = L"1.0.0"; // e.g. L"1.0.0"
    std::wstring release_tag;       // e.g. L"engine-26.4.1-v1.0.0"
    std::wstring display_name;      // e.g. L"Minecraft 26.4.1"
    std::wstring channel;           // L"latest" | L"legacy-mods" | L"experimental" | L"custom"
    std::wstring minecraft_version; // e.g. L"26.4.1"
    int32_t protocol_version = 0;
    int32_t data_version = 0;
    std::wstring horizon_commit;
    uint32_t contract_version = ENGINE_CONTRACT_VERSION;
    uint32_t launcher_abi_min = LAUNCHER_ABI;
    uint32_t launcher_abi_max = LAUNCHER_ABI;
    uint32_t resource_schema = 7;
    std::wstring archive_format = L"hzdata-v2";
    std::wstring entrypoint;        // e.g. L"horizon_uwp_game_bridge.dll"
    std::wstring sha256;
    std::wstring oracles_url;
    std::wstring oracles_sha256;
    std::vector<std::wstring> changelog;
    std::wstring dll_path;          // package-relative path OR full dependency DLL path
    std::wstring package_root;      // full path to engine directory or Optional Package root
    std::wstring resources_dir;     // optional sibling resources directory
    std::wstring wasm_std_path;     // optional path to horizon-wasm-std.wasm
    EngineCapabilities capabilities;
    bool is_packaged_relative = true;
    bool from_dependency = false;
    bool abi_compatible = true;
};

// Discovers all available Horizon engine bridge DLLs from:
//   1. Package::Current->Dependencies (Signed UWP Optional / Framework Packages with engine.json)
//   2. Main package: engines\<ver>\engine.json + horizon_uwp_game_bridge.dll (dev override)
//   3. Main package root fallback: horizon_uwp_game_bridge.dll
const std::vector<EngineVersionInfo>& discover_engines();

// Forces re-discovery of installed Optional Packages and local engines.
// Returns the updated engine list.
std::vector<EngineVersionInfo> refresh_engines();

// Registers (or replaces) the set of standalone protocol-activated engine packages
// detected via Windows::System::Launcher::QueryUriSupportAsync.
void set_protocol_engines(const std::vector<EngineVersionInfo>& engines);

// Registers PackageCatalog listeners so installing/removing an Optional Package
// automatically refreshes discovery and invokes the callback on change.
void register_package_catalog_watcher(std::function<void()> on_changed);

// Returns true if the current device family is Windows.Xbox.
bool is_xbox_device();

// Returns the current UWP package architecture string (L"x64", L"arm64", L"arm", L"x86").
std::wstring current_architecture();

// Returns the selected engine ID (from LocalState\selected-engine.txt,
// LocalSettings["selected-engine-version"], or default "26.4.1").
std::wstring selected_engine_id();

// Persists the selected engine ID to LocalSettings and LocalState\selected-engine.txt.
// Allows selecting catalog IDs even before the engine Optional Package is installed.
// Returns true if the selection takes effect immediately (no conflicting DLL loaded yet),
// or false if a different engine DLL is already loaded in-process (takes effect on restart).
bool select_engine_id(const std::wstring& id);

// Returns true if an engine bridge DLL is currently loaded.
bool is_engine_loaded();

// Returns true if this package contains a local horizon_uwp_game_bridge.dll
// (true inside an Engine package or dev bundle, false in ShellOnly launcher).
bool has_local_bridge();

// Builds the protocol activation URI for an installed Optional Engine Package
// (e.g. "mchorizon-engine-26-4-1://play" or "mchorizon-engine-26-4-1://signin").
std::wstring protocol_uri_for_engine(const std::wstring& id, const std::wstring& action);

// Returns the shared PublisherCacheFolder("MCHorizon") path when available,
// falling back to ApplicationData::Current->LocalFolder->Path.
std::wstring shared_data_root();

// Returns the ID of the currently loaded engine DLL, or empty string if none is loaded yet.
std::wstring loaded_engine_id();

// Returns the EngineVersionInfo for the currently selected (or loaded) installed engine, or nullptr.
const EngineVersionInfo* active_engine_info();

// Finds an installed engine by ID, or nullptr if not installed.
const EngineVersionInfo* find_installed_engine(const std::wstring& id);

// Loads the selected engine DLL via LoadPackagedLibrary and resolves
// all BridgeApi exports, enforcing launcher_abi_min <= LAUNCHER_ABI <= launcher_abi_max.
bool ensure_loaded();

// Returns the last load error string, or empty if none.
std::wstring last_error();

} // namespace horizon_uwp::bridge
