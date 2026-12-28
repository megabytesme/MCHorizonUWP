#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace horizon_uwp::bridge {

struct EngineVersionInfo {
    std::wstring id;            // e.g. L"26.3", L"26.4.1", or L"default"
    std::wstring display_name;  // e.g. L"26.3 (Mod Ecosystem Final)"
    std::wstring dll_path;      // package-relative path OR full dependency DLL path
    std::wstring resources_dir; // optional sibling resources directory
    bool is_packaged_relative = true;
    bool from_dependency = false;
};

// Discovers all available Horizon engine bridge DLLs from:
//   1. Main package: engines\<ver>\horizon_uwp_game_bridge.dll (or horizon_bridge_*.dll)
//   2. Package::Current->Dependencies (Framework / Optional Packages)
//   3. Main package root fallback: horizon_uwp_game_bridge.dll
const std::vector<EngineVersionInfo>& discover_engines();

// Returns the selected engine ID (from LocalState\selected-engine.txt,
// LocalSettings["selected-engine-version"], or default).
std::wstring selected_engine_id();

// Persists the selected engine ID to LocalSettings and LocalState\selected-engine.txt.
// Returns true if the selection takes effect immediately (no conflicting DLL loaded yet),
// or false if a different engine DLL is already loaded in-process (takes effect on restart).
bool select_engine_id(const std::wstring& id);

// Returns true if an engine bridge DLL is currently loaded.
bool is_engine_loaded();

// Returns the ID of the currently loaded engine DLL, or empty string if none is loaded yet.
std::wstring loaded_engine_id();

// Returns the EngineVersionInfo for the currently selected (or loaded) engine, or nullptr.
const EngineVersionInfo* active_engine_info();

// Loads the selected engine DLL via LoadPackagedLibrary / LoadLibraryExW and resolves
// all BridgeApi exports. Thread-safe and idempotent.
bool ensure_loaded();

// Returns the last load error string, or empty if none.
std::wstring last_error();

} // namespace horizon_uwp::bridge
