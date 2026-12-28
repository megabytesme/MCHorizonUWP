#include "BridgeLoader.h"
#include <windows.h>
#include <windows.applicationmodel.h>
#include <windows.data.json.h>
#include <windows.storage.h>
#include <windows.system.profile.h>
#ifdef HORIZON_UWP_MCP
#include "../mcp/host/McpListener.h"
#endif
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using namespace Windows::ApplicationModel;
using namespace Windows::Data::Json;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Windows::System::Profile;

extern "C" void __cdecl horizon_uwp_trace_shell_event(const char* event);

namespace horizon_uwp::bridge {
namespace {

void trace_bridge(const std::wstring& msg) {
    std::string utf8;
    utf8.reserve(msg.size() + 16);
    utf8 += "BridgeLoader: ";
    for (wchar_t ch : msg) {
        utf8.push_back(ch < 128 ? static_cast<char>(ch) : '?');
    }
    horizon_uwp_trace_shell_event(utf8.c_str());
}

struct BridgeApi {
    // Core exports (game-bridge-exports.def)
    int32_t(__cdecl* controller_face_swap)(const uint16_t*, size_t, int32_t) = nullptr;
    unsigned(__cdecl* controller_navigation_read)() = nullptr;
    void(__cdecl* controller_navigation_stop)() = nullptr;
    size_t(__cdecl* controller_test_read)(unsigned char*, size_t) = nullptr;
    void(__cdecl* controller_test_stop)() = nullptr;
    int32_t(__cdecl* telemetry_state)(const uint16_t*, size_t, uint32_t*, int32_t*) = nullptr;
    int32_t(__cdecl* telemetry_save)(const uint16_t*, size_t, uint32_t) = nullptr;
    int32_t(__cdecl* telemetry_delete)(const uint16_t*, size_t) = nullptr;
    int32_t(__cdecl* bug_report_submit)(const uint16_t*, size_t, const uint16_t*, size_t, const uint16_t*, size_t, int32_t) = nullptr;
    size_t(__cdecl* port_ref)(unsigned char*, size_t) = nullptr;
    int(__cdecl* prepare)(const uint16_t*, size_t) = nullptr;
    int32_t(__cdecl* prepare_native_renderer)() = nullptr;
    int(__cdecl* probe_renderer)(void*, unsigned, unsigned, unsigned) = nullptr;
    size_t(__cdecl* release_label)(unsigned char*, size_t) = nullptr;
    int32_t(__cdecl* run)(const uint16_t*, size_t, const uint16_t*, size_t) = nullptr;
    int32_t(__cdecl* run_prepared)(const uint16_t*, size_t, const uint16_t*, size_t, uint32_t) = nullptr;
    ptrdiff_t(__cdecl* server_icon_read)(const uint16_t*, size_t, const uint8_t*, size_t, uint8_t*, size_t) = nullptr;
    int32_t(__cdecl* server_list_add)(const uint16_t*, size_t, const uint8_t*, size_t, const uint8_t*, size_t) = nullptr;
    ptrdiff_t(__cdecl* server_list_read)(const uint16_t*, size_t, uint8_t*, size_t) = nullptr;
    int32_t(__cdecl* server_list_remove)(const uint16_t*, size_t, const uint8_t*, size_t) = nullptr;
    ptrdiff_t(__cdecl* server_status)(const uint8_t*, size_t, uint8_t*, size_t) = nullptr;
    size_t(__cdecl* upstream_ref)(unsigned char*, size_t) = nullptr;
    size_t(__cdecl* upstream_release)(unsigned char*, size_t) = nullptr;
    ptrdiff_t(__cdecl* world_summary)(const uint16_t*, size_t, uint8_t*, size_t) = nullptr;

#ifdef HORIZON_UWP_MCP
    // MCP exports (game-bridge-mcp-exports.def)
    void(__cdecl* mcp_connection)(void*, void*, horizon_mcp_read_fn, horizon_mcp_write_fn) = nullptr;
    void(__cdecl* mcp_activate)() = nullptr;
    int32_t(__cdecl* mcp_oauth_ready)() = nullptr;
    int32_t(__cdecl* mcp_register_ui_thread)() = nullptr;
    int32_t(__cdecl* mcp_prepare_settings)(const uint16_t*, size_t) = nullptr;
    void(__cdecl* mcp_revoke)() = nullptr;
    int32_t(__cdecl* mcp_revoke_checked)() = nullptr;
    int32_t(__cdecl* mcp_game_quiescent)() = nullptr;
    void(__cdecl* mcp_close_fast)() = nullptr;
    int32_t(__cdecl* mcp_scoped_mode)() = nullptr;
    int32_t(__cdecl* mcp_scoped_active)() = nullptr;
    int32_t(__cdecl* mcp_prepare_activation)(const uint16_t*, size_t, void**) = nullptr;
    int32_t(__cdecl* mcp_activate_checked)(void*) = nullptr;
    void(__cdecl* mcp_discard_activation)(void*) = nullptr;
    const void*(__cdecl* mcp_preparation_acquire)() = nullptr;
    void(__cdecl* mcp_preparation_release)(const void*) = nullptr;
    int(__cdecl* mcp_preparation_current)(const void*) = nullptr;
    int(__cdecl* mcp_preparation_closed)() = nullptr;
    void(__cdecl* mcp_preparation_fail)() = nullptr;
    const void*(__cdecl* mcp_continuation_capture)() = nullptr;
    const void*(__cdecl* mcp_continuation_retain)(const void*) = nullptr;
    int(__cdecl* mcp_continuation_current)(const void*) = nullptr;
    int(__cdecl* mcp_continuation_current_on_ui)(const void*) = nullptr;
    int(__cdecl* mcp_continuation_preparation_matches)(const void*, const void*) = nullptr;
    void(__cdecl* mcp_continuation_release)(const void*) = nullptr;
    int(__cdecl* mcp_play_handoff_enabled)() = nullptr;
    int(__cdecl* mcp_prepared_play_owner)(const void*, const void**) = nullptr;
    int(__cdecl* mcp_prepared_play_current)(const void*, const void*) = nullptr;
    int(__cdecl* mcp_prepared_play_discard)(const void*, const void*) = nullptr;
    int(__cdecl* mcp_destructive_begin)(void**) = nullptr;
    int(__cdecl* mcp_destructive_ready)(const void*) = nullptr;
    void(__cdecl* mcp_destructive_end)(void*, int) = nullptr;
#endif
};

std::mutex g_mutex;
std::vector<EngineVersionInfo> g_engines;
std::vector<EngineVersionInfo> g_protocol_engines;
bool g_discovered = false;
bool g_logged_load_failure = false;
std::wstring g_selected_id;
std::wstring g_loaded_id;
std::wstring g_last_error;
HMODULE g_module = nullptr;
BridgeApi g_api{};
std::atomic<bool> g_loaded{false};

bool file_exists(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) != 0 &&
           (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool dir_exists(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) != 0 &&
           (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring trim_ascii(const std::string& raw) {
    size_t start = 0;
    while (start < raw.size() && (raw[start] == ' ' || raw[start] == '\t' || raw[start] == '\r' || raw[start] == '\n')) {
        ++start;
    }
    size_t end = raw.size();
    while (end > start && (raw[end - 1] == ' ' || raw[end - 1] == '\t' || raw[end - 1] == '\r' || raw[end - 1] == '\n')) {
        --end;
    }
    std::wstring out;
    out.reserve(end - start);
    for (size_t i = start; i < end; ++i) {
        if (static_cast<unsigned char>(raw[i]) < 128) {
            out.push_back(static_cast<wchar_t>(raw[i]));
        }
    }
    return out;
}

std::wstring read_small_text_file(const std::wstring& path) {
    HANDLE file = CreateFile2(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              OPEN_EXISTING, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    char buffer[256] = {};
    DWORD read = 0;
    const BOOL ok = ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr);
    CloseHandle(file);
    if (!ok || read == 0) return {};
    return trim_ascii(std::string(buffer, buffer + read));
}

void write_small_text_file(const std::wstring& path, const std::wstring& text) {
    HANDLE file = CreateFile2(path.c_str(), GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE,
                              CREATE_ALWAYS, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    std::string utf8;
    utf8.reserve(text.size() + 1);
    for (wchar_t ch : text) {
        if (ch < 128) utf8.push_back(static_cast<char>(ch));
    }
    utf8.push_back('\n');
    DWORD written = 0;
    WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    CloseHandle(file);
}

std::wstring read_utf8_file_wide(const std::wstring& path) {
    HANDLE file = CreateFile2(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              OPEN_EXISTING, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 256 * 1024) {
        CloseHandle(file);
        return {};
    }
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    const BOOL ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok || read == 0) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(read), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(read), wide.data(), needed);
    return wide;
}

std::wstring json_get_string(JsonObject^ obj, const wchar_t* key, const std::wstring& fallback = L"") {
    auto k = ref new Platform::String(key);
    if (!obj->HasKey(k)) return fallback;
    auto val = obj->GetNamedValue(k);
    if (val->ValueType == JsonValueType::String) {
        return val->GetString()->Data();
    }
    return fallback;
}

int32_t json_get_i32(JsonObject^ obj, const wchar_t* key, int32_t fallback = 0) {
    auto k = ref new Platform::String(key);
    if (!obj->HasKey(k)) return fallback;
    auto val = obj->GetNamedValue(k);
    if (val->ValueType == JsonValueType::Number) {
        return static_cast<int32_t>(val->GetNumber());
    }
    return fallback;
}

bool json_get_bool(JsonObject^ obj, const wchar_t* key, bool fallback = false) {
    auto k = ref new Platform::String(key);
    if (!obj->HasKey(k)) return fallback;
    auto val = obj->GetNamedValue(k);
    if (val->ValueType == JsonValueType::Boolean) {
        return val->GetBoolean();
    }
    return fallback;
}

bool parse_engine_manifest_file(const std::wstring& manifest_path, EngineVersionInfo& info) {
    const std::wstring text = read_utf8_file_wide(manifest_path);
    if (text.empty()) return false;
    JsonObject^ obj = nullptr;
    if (!JsonObject::TryParse(ref new Platform::String(text.c_str()), &obj) || obj == nullptr) {
        return false;
    }

    info.contract_version = static_cast<uint32_t>(json_get_i32(obj, L"contract_version", ENGINE_CONTRACT_VERSION));
    info.launcher_abi_min = static_cast<uint32_t>(json_get_i32(obj, L"launcher_abi_min", LAUNCHER_ABI));
    info.launcher_abi_max = static_cast<uint32_t>(json_get_i32(obj, L"launcher_abi_max", LAUNCHER_ABI));
    const std::wstring id = json_get_string(obj, L"id");
    if (!id.empty()) info.id = id;
    info.engine_version = json_get_string(obj, L"engine_version", L"1.0.0");
    info.release_tag = json_get_string(obj, L"release_tag");
    const std::wstring display = json_get_string(obj, L"display_name");
    if (!display.empty()) info.display_name = display;
    info.channel = json_get_string(obj, L"channel", info.id == L"26.3" ? L"legacy-mods" : L"latest");
    info.minecraft_version = json_get_string(obj, L"minecraft_version", info.id);
    info.protocol_version = json_get_i32(obj, L"protocol_version", 0);
    info.data_version = json_get_i32(obj, L"data_version", 0);
    info.horizon_commit = json_get_string(obj, L"horizon_commit");
    info.resource_schema = static_cast<uint32_t>(json_get_i32(obj, L"resource_schema", 7));
    info.archive_format = json_get_string(obj, L"archive_format", L"hzdata-v2");
    const std::wstring entry = json_get_string(obj, L"entrypoint");
    if (!entry.empty()) info.entrypoint = entry;
    info.sha256 = json_get_string(obj, L"sha256");
    info.oracles_url = json_get_string(obj, L"oracles_url");
    info.oracles_sha256 = json_get_string(obj, L"oracles_sha256");
    info.changelog.clear();
    if (obj->HasKey(L"changelog")) {
        auto cl_val = obj->GetNamedValue(L"changelog");
        if (cl_val->ValueType == JsonValueType::Array) {
            auto arr = cl_val->GetArray();
            for (unsigned i = 0; i < arr->Size && info.changelog.size() < 8; ++i) {
                auto item = arr->GetAt(i);
                if (item->ValueType == JsonValueType::String) {
                    info.changelog.push_back(item->GetString()->Data());
                }
            }
        }
    }

    if (obj->HasKey(L"capabilities")) {
        auto cap_val = obj->GetNamedValue(L"capabilities");
        if (cap_val->ValueType == JsonValueType::Object) {
            auto caps = cap_val->GetObject();
            info.capabilities.content_mods = json_get_bool(caps, L"content_mods", true);
            info.capabilities.wasm_mods = json_get_bool(caps, L"wasm_mods", false);
            info.capabilities.shader_packs = json_get_bool(caps, L"shader_packs", true);
            info.capabilities.baked_native_mods.clear();
            if (caps->HasKey(L"baked_native_mods")) {
                auto arr_val = caps->GetNamedValue(L"baked_native_mods");
                if (arr_val->ValueType == JsonValueType::Array) {
                    auto arr = arr_val->GetArray();
                    for (unsigned i = 0; i < arr->Size; ++i) {
                        auto item = arr->GetAt(i);
                        if (item->ValueType == JsonValueType::String) {
                            info.capabilities.baked_native_mods.push_back(item->GetString()->Data());
                        }
                    }
                }
            }
        }
    }

    info.abi_compatible = (info.contract_version == ENGINE_CONTRACT_VERSION) &&
                          (info.launcher_abi_min <= LAUNCHER_ABI) &&
                          (LAUNCHER_ABI <= info.launcher_abi_max);
    return true;
}

std::wstring format_display_name(const std::wstring& id, bool from_dependency) {
    std::wstring label;
    if (id == L"26.3") {
        label = L"Minecraft 26.3 (Mod Ecosystem)";
    } else if (id == L"26.4.1") {
        label = L"Minecraft 26.4.1";
    } else if (id == L"default") {
        label = L"Bundled Horizon Engine";
    } else {
        label = L"Minecraft " + id;
    }
    (void)from_dependency;
    return label;
}

std::wstring find_bridge_dll_in_dir(const std::wstring& dir) {
    const std::wstring standard = dir + L"\\horizon_uwp_game_bridge.dll";
    if (file_exists(standard)) return L"horizon_uwp_game_bridge.dll";

    WIN32_FIND_DATAW find_data{};
    HANDLE find = FindFirstFileExW((dir + L"\\horizon_bridge_*.dll").c_str(),
                                   FindExInfoBasic, &find_data, FindExSearchNameMatch, nullptr, 0);
    if (find != INVALID_HANDLE_VALUE) {
        std::wstring found = find_data.cFileName;
        FindClose(find);
        return found;
    }
    return {};
}

bool has_engine_id(const std::vector<EngineVersionInfo>& engines, const std::wstring& id) {
    for (const auto& entry : engines) {
        if (entry.id == id) return true;
    }
    return false;
}

void scan_engines_dir(const std::wstring& root_path, bool is_packaged_relative,
                      bool from_dependency, std::vector<EngineVersionInfo>& out) {
    const std::wstring engines_root = root_path + L"\\engines";
    if (!dir_exists(engines_root)) return;

    WIN32_FIND_DATAW find_data{};
    HANDLE find = FindFirstFileExW((engines_root + L"\\*").c_str(),
                                   FindExInfoBasic, &find_data, FindExSearchNameMatch, nullptr, 0);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if ((find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        std::wstring ver = find_data.cFileName;
        if (ver == L"." || ver == L"..") continue;
        const std::wstring ver_dir = engines_root + L"\\" + ver;
        EngineVersionInfo info{};
        info.id = ver;
        info.minecraft_version = ver;
        info.display_name = format_display_name(ver, from_dependency);
        info.channel = (ver == L"26.3") ? L"legacy-mods" : L"latest";
        info.is_packaged_relative = true;
        info.from_dependency = from_dependency;
        info.package_root = ver_dir;

        const std::wstring manifest_path = ver_dir + L"\\engine.json";
        if (file_exists(manifest_path)) {
            parse_engine_manifest_file(manifest_path, info);
        }

        std::wstring dll_name = info.entrypoint;
        if (dll_name.empty() || !file_exists(ver_dir + L"\\" + dll_name)) {
            dll_name = find_bridge_dll_in_dir(ver_dir);
        }
        if (dll_name.empty()) continue;
        if (has_engine_id(out, info.id)) continue;

        info.entrypoint = dll_name;
        info.dll_path = L"engines\\" + ver + L"\\" + dll_name;
        const std::wstring wasm_std = ver_dir + L"\\horizon-wasm-std.wasm";
        if (file_exists(wasm_std)) {
            info.wasm_std_path = wasm_std;
        }
        const std::wstring res_dir = ver_dir + L"\\resources";
        if (file_exists(res_dir + L"\\horizon-data.bin") || file_exists(res_dir + L"\\horizon-resources.json")) {
            info.resources_dir = res_dir;
        }
        out.push_back(std::move(info));
    } while (FindNextFileW(find, &find_data) != 0);
    FindClose(find);
}

std::wstring version_from_package_name(const std::wstring& pkg_name) {
    const wchar_t* prefix = L"Horizon.Engine.";
    const size_t prefix_len = wcslen(prefix);
    if (pkg_name.size() <= prefix_len || pkg_name.compare(0, prefix_len, prefix) != 0) {
        return {};
    }
    std::wstring tail = pkg_name.substr(prefix_len);
    for (wchar_t& ch : tail) {
        if (ch == L'-' || ch == L'_') ch = L'.';
    }
    return tail;
}

void discover_locked() {
    if (g_discovered) return;
    g_discovered = true;
    g_engines.clear();

    try {
        auto current_pkg = Package::Current;
        const std::wstring installed = current_pkg->InstalledLocation->Path->Data();
        const std::wstring publisher = current_pkg->Id->Publisher->Data();

        // 1. Modular Optional Packages / Framework dependencies via Package::Current->Dependencies
        auto deps = current_pkg->Dependencies;
        trace_bridge(L"discover: deps=" + std::to_wstring(deps->Size) + L" installed=" + installed);
        for (unsigned i = 0; i < deps->Size; ++i) {
            auto dep = deps->GetAt(i);
            const std::wstring dep_pub = dep->Id->Publisher->Data();
            const std::wstring dep_name = dep->Id->Name->Data();
            trace_bridge(L"dep[" + std::to_wstring(i) + L"] name=" + dep_name +
                         L" opt=" + (dep->IsOptional ? L"1" : L"0") +
                         L" fw=" + (dep->IsFramework ? L"1" : L"0") +
                         L" pub_match=" + (dep_pub == publisher ? L"1" : L"0"));
            if (dep_pub != publisher) continue;
            const std::wstring dep_root = dep->InstalledLocation->Path->Data();

            // Check engines\<ver>\... inside Optional Package (collision-free LoadPackagedLibrary path)
            scan_engines_dir(dep_root, true, true, g_engines);

            // Check root-level engine.json + bridge DLL inside a Horizon.Engine.<ver> optional/framework package
            EngineVersionInfo root_info{};
            root_info.from_dependency = true;
            root_info.is_packaged_relative = true;
            root_info.package_root = dep_root;
            const std::wstring root_manifest = dep_root + L"\\engine.json";
            const bool has_manifest = file_exists(root_manifest) && parse_engine_manifest_file(root_manifest, root_info);
            std::wstring root_dll = has_manifest ? root_info.entrypoint : L"";
            if (root_dll.empty() || !file_exists(dep_root + L"\\" + root_dll)) {
                root_dll = find_bridge_dll_in_dir(dep_root);
            }
            if (!root_dll.empty()) {
                if (root_info.id.empty()) {
                    root_info.id = read_small_text_file(dep_root + L"\\engine-version.txt");
                    if (root_info.id.empty()) root_info.id = version_from_package_name(dep_name);
                    if (root_info.id.empty()) root_info.id = dep_name;
                }
                if (root_info.display_name.empty()) {
                    root_info.display_name = format_display_name(root_info.id, true);
                }
                if (root_info.minecraft_version.empty()) {
                    root_info.minecraft_version = root_info.id;
                }
                if (!has_engine_id(g_engines, root_info.id)) {
                    root_info.entrypoint = root_dll;
                    root_info.dll_path = root_dll;
                    const std::wstring wasm_std = dep_root + L"\\horizon-wasm-std.wasm";
                    if (file_exists(wasm_std)) root_info.wasm_std_path = wasm_std;
                    const std::wstring res_dir = dep_root + L"\\resources";
                    if (file_exists(res_dir + L"\\horizon-data.bin") || file_exists(res_dir + L"\\horizon-resources.json")) {
                        root_info.resources_dir = res_dir;
                    }
                    g_engines.push_back(std::move(root_info));
                }
            }
        }

        // 2. Developer override / bundled multi-version layout: InstalledLocation\engines\<ver>\...
        scan_engines_dir(installed, true, false, g_engines);

        // 3. Single-version root fallback: InstalledLocation\horizon_uwp_game_bridge.dll
        const std::wstring root_dll = find_bridge_dll_in_dir(installed);
        if (!root_dll.empty() && g_engines.empty()) {
            EngineVersionInfo info{};
            info.package_root = installed;
            const std::wstring root_manifest = installed + L"\\engine.json";
            if (file_exists(root_manifest)) {
                parse_engine_manifest_file(root_manifest, info);
            }
            if (info.id.empty()) {
                info.id = read_small_text_file(installed + L"\\engine-version.txt");
                if (info.id.empty()) info.id = L"default";
            }
            if (info.display_name.empty()) {
                info.display_name = format_display_name(info.id, false);
            }
            if (info.minecraft_version.empty()) {
                info.minecraft_version = info.id;
            }
            info.is_packaged_relative = true;
            info.from_dependency = false;
            info.entrypoint = root_dll;
            info.dll_path = root_dll;
            const std::wstring wasm_std = installed + L"\\horizon-wasm-std.wasm";
            if (file_exists(wasm_std)) info.wasm_std_path = wasm_std;
            const std::wstring res_dir = installed + L"\\resources";
            if (file_exists(res_dir + L"\\horizon-data.bin") || file_exists(res_dir + L"\\horizon-resources.json")) {
                info.resources_dir = res_dir;
            }
            g_engines.push_back(std::move(info));
        }

        // 4. Standalone protocol-activated engine packages (MCHorizonUWP.Engine.<ver>)
        for (const auto& pe : g_protocol_engines) {
            if (!has_engine_id(g_engines, pe.id)) {
                g_engines.push_back(pe);
            }
        }

        std::sort(g_engines.begin(), g_engines.end(),
                  [](const EngineVersionInfo& a, const EngineVersionInfo& b) {
                      return a.id > b.id;
                  });
    } catch (...) {
        // Leave whatever was discovered.
    }

    // Resolve persisted selection:
    // Priority 1: LocalState\selected-engine.txt (automation / MCP / Device Portal friendly)
    // Priority 2: LocalSettings["selected-engine-version"]
    // Priority 3: "26.4.1" if available, otherwise first available engine.
    std::wstring candidate;
    try {
        const std::wstring local_path = ApplicationData::Current->LocalFolder->Path->Data();
        candidate = read_small_text_file(local_path + L"\\selected-engine.txt");
        if (candidate.empty()) {
            auto values = ApplicationData::Current->LocalSettings->Values;
            if (values->HasKey(L"selected-engine-version")) {
                auto obj = values->Lookup(L"selected-engine-version");
                auto str = dynamic_cast<Platform::String^>(obj);
                if (str && str->Length() > 0) {
                    candidate = str->Data();
                }
            }
        }
    } catch (...) {}

    if (!candidate.empty()) {
        g_selected_id = candidate;
    } else if (has_engine_id(g_engines, L"26.4.1") || g_engines.empty()) {
        g_selected_id = L"26.4.1";
    } else {
        g_selected_id = g_engines.front().id;
    }
}

const EngineVersionInfo* find_engine_exact_locked(const std::wstring& id) {
    for (const auto& entry : g_engines) {
        if (entry.id == id) return &entry;
    }
    return nullptr;
}

const EngineVersionInfo* find_engine_locked(const std::wstring& id) {
    if (const auto* exact = find_engine_exact_locked(id)) return exact;
    return g_engines.empty() ? nullptr : &g_engines.front();
}

template <typename Fn>
bool resolve_proc(HMODULE mod, const char* name, Fn& out, bool required = true) {
    FARPROC proc = GetProcAddress(mod, name);
    if (!proc) {
        if (required) {
            g_last_error = L"Missing required bridge export: ";
            for (const char* p = name; *p; ++p) g_last_error.push_back(static_cast<wchar_t>(*p));
        }
        return !required;
    }
    out = reinterpret_cast<Fn>(proc);
    return true;
}

bool load_locked() {
    if (g_loaded.load(std::memory_order_acquire)) return true;
    discover_locked();
    const EngineVersionInfo* target = find_engine_exact_locked(g_selected_id);
    if (!target) {
        g_last_error = L"Selected Horizon engine '" + g_selected_id + L"' is not installed.";
        if (!g_logged_load_failure) { g_logged_load_failure = true; trace_bridge(g_last_error); }
        return false;
    }
    if (!target->abi_compatible) {
        g_last_error = L"Launcher Update Required";
        if (!g_logged_load_failure) { g_logged_load_failure = true; trace_bridge(g_last_error); }
        return false;
    }

    if (target->from_dependency) {
        g_last_error = L"Engine '" + target->id + L"' runs in its standalone engine package via protocol handoff.";
        if (!g_logged_load_failure) { g_logged_load_failure = true; trace_bridge(g_last_error); }
        return false;
    }

    // LoadPackagedLibrary loads the local bridge DLL from this package's InstalledLocation.
    trace_bridge(L"LoadPackagedLibrary(" + target->dll_path + L") root=" + target->package_root);
    HMODULE mod = LoadPackagedLibrary(target->dll_path.c_str(), 0);
    if (!mod) {
        const DWORD err = GetLastError();
        wchar_t buf[256];
        swprintf_s(buf, L"Failed to load bridge DLL '%ls' (Win32 error 0x%08X).",
                   target->dll_path.c_str(), static_cast<unsigned>(err));
        g_last_error = buf;
        trace_bridge(g_last_error);
        return false;
    }
    trace_bridge(L"LoadPackagedLibrary SUCCEEDED for " + target->id);

    BridgeApi api{};
    bool ok = true;
    ok &= resolve_proc(mod, "horizon_uwp_controller_face_swap", api.controller_face_swap);
    ok &= resolve_proc(mod, "horizon_uwp_controller_navigation_read", api.controller_navigation_read);
    ok &= resolve_proc(mod, "horizon_uwp_controller_navigation_stop", api.controller_navigation_stop);
    ok &= resolve_proc(mod, "horizon_uwp_controller_test_read", api.controller_test_read);
    ok &= resolve_proc(mod, "horizon_uwp_controller_test_stop", api.controller_test_stop);
    ok &= resolve_proc(mod, "horizon_uwp_telemetry_state", api.telemetry_state);
    ok &= resolve_proc(mod, "horizon_uwp_telemetry_save", api.telemetry_save);
    ok &= resolve_proc(mod, "horizon_uwp_telemetry_delete", api.telemetry_delete);
    ok &= resolve_proc(mod, "horizon_uwp_bug_report_submit", api.bug_report_submit);
    ok &= resolve_proc(mod, "horizon_uwp_port_ref", api.port_ref);
    ok &= resolve_proc(mod, "horizon_uwp_prepare", api.prepare);
    ok &= resolve_proc(mod, "horizon_uwp_prepare_native_renderer", api.prepare_native_renderer);
    ok &= resolve_proc(mod, "horizon_uwp_probe_renderer", api.probe_renderer);
    ok &= resolve_proc(mod, "horizon_uwp_release_label", api.release_label);
    ok &= resolve_proc(mod, "horizon_uwp_run", api.run);
    ok &= resolve_proc(mod, "horizon_uwp_run_prepared", api.run_prepared);
    ok &= resolve_proc(mod, "horizon_uwp_server_icon_read", api.server_icon_read);
    ok &= resolve_proc(mod, "horizon_uwp_server_list_add", api.server_list_add);
    ok &= resolve_proc(mod, "horizon_uwp_server_list_read", api.server_list_read);
    ok &= resolve_proc(mod, "horizon_uwp_server_list_remove", api.server_list_remove);
    ok &= resolve_proc(mod, "horizon_uwp_server_status", api.server_status);
    ok &= resolve_proc(mod, "horizon_uwp_upstream_ref", api.upstream_ref);
    ok &= resolve_proc(mod, "horizon_uwp_upstream_release", api.upstream_release);
    ok &= resolve_proc(mod, "horizon_uwp_world_summary", api.world_summary);

#ifdef HORIZON_UWP_MCP
    // MCP exports are optional if a non-MCP bridge DLL is loaded into an MCP-capable host.
    resolve_proc(mod, "horizon_uwp_mcp_connection", api.mcp_connection, false);
    resolve_proc(mod, "horizon_uwp_mcp_activate", api.mcp_activate, false);
    resolve_proc(mod, "horizon_uwp_mcp_oauth_ready", api.mcp_oauth_ready, false);
    resolve_proc(mod, "horizon_uwp_mcp_register_ui_thread", api.mcp_register_ui_thread, false);
    resolve_proc(mod, "horizon_uwp_mcp_prepare_settings", api.mcp_prepare_settings, false);
    resolve_proc(mod, "horizon_uwp_mcp_revoke", api.mcp_revoke, false);
    resolve_proc(mod, "horizon_uwp_mcp_revoke_checked", api.mcp_revoke_checked, false);
    resolve_proc(mod, "horizon_uwp_mcp_game_quiescent", api.mcp_game_quiescent, false);
    resolve_proc(mod, "horizon_uwp_mcp_close_fast", api.mcp_close_fast, false);
    resolve_proc(mod, "horizon_uwp_mcp_scoped_mode", api.mcp_scoped_mode, false);
    resolve_proc(mod, "horizon_uwp_mcp_scoped_active", api.mcp_scoped_active, false);
    resolve_proc(mod, "horizon_uwp_mcp_prepare_activation", api.mcp_prepare_activation, false);
    resolve_proc(mod, "horizon_uwp_mcp_activate_checked", api.mcp_activate_checked, false);
    resolve_proc(mod, "horizon_uwp_mcp_discard_activation", api.mcp_discard_activation, false);
    resolve_proc(mod, "horizon_uwp_mcp_preparation_acquire", api.mcp_preparation_acquire, false);
    resolve_proc(mod, "horizon_uwp_mcp_preparation_release", api.mcp_preparation_release, false);
    resolve_proc(mod, "horizon_uwp_mcp_preparation_current", api.mcp_preparation_current, false);
    resolve_proc(mod, "horizon_uwp_mcp_preparation_closed", api.mcp_preparation_closed, false);
    resolve_proc(mod, "horizon_uwp_mcp_preparation_fail", api.mcp_preparation_fail, false);
    resolve_proc(mod, "horizon_uwp_mcp_continuation_capture", api.mcp_continuation_capture, false);
    resolve_proc(mod, "horizon_uwp_mcp_continuation_retain", api.mcp_continuation_retain, false);
    resolve_proc(mod, "horizon_uwp_mcp_continuation_current", api.mcp_continuation_current, false);
    resolve_proc(mod, "horizon_uwp_mcp_continuation_current_on_ui", api.mcp_continuation_current_on_ui, false);
    resolve_proc(mod, "horizon_uwp_mcp_continuation_preparation_matches", api.mcp_continuation_preparation_matches, false);
    resolve_proc(mod, "horizon_uwp_mcp_continuation_release", api.mcp_continuation_release, false);
    resolve_proc(mod, "horizon_uwp_mcp_play_handoff_enabled", api.mcp_play_handoff_enabled, false);
    resolve_proc(mod, "horizon_uwp_mcp_prepared_play_owner", api.mcp_prepared_play_owner, false);
    resolve_proc(mod, "horizon_uwp_mcp_prepared_play_current", api.mcp_prepared_play_current, false);
    resolve_proc(mod, "horizon_uwp_mcp_prepared_play_discard", api.mcp_prepared_play_discard, false);
    resolve_proc(mod, "horizon_uwp_mcp_destructive_begin", api.mcp_destructive_begin, false);
    resolve_proc(mod, "horizon_uwp_mcp_destructive_ready", api.mcp_destructive_ready, false);
    resolve_proc(mod, "horizon_uwp_mcp_destructive_end", api.mcp_destructive_end, false);
#endif

    if (!ok) {
        FreeLibrary(mod);
        return false;
    }

    g_module = mod;
    g_api = api;
    g_loaded_id = target->id;
    g_last_error.clear();
    g_loaded.store(true, std::memory_order_release);
    return true;
}

size_t copy_ascii_label(const std::wstring& src, unsigned char* buffer, size_t capacity) {
    if (!buffer || capacity == 0) return 0;
    const size_t n = (std::min)(src.size(), capacity);
    for (size_t i = 0; i < n; ++i) {
        buffer[i] = static_cast<unsigned char>(src[i] < 128 ? src[i] : L'?');
    }
    return n;
}

PackageCatalog^ g_catalog = nullptr;
std::function<void()> g_catalog_callback;

void trigger_catalog_refresh() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_discovered = false;
        discover_locked();
        cb = g_catalog_callback;
    }
    if (cb) {
        try { cb(); } catch (...) {}
    }
}

} // namespace

const std::vector<EngineVersionInfo>& discover_engines() {
    std::lock_guard<std::mutex> lock(g_mutex);
    discover_locked();
    return g_engines;
}

std::vector<EngineVersionInfo> refresh_engines() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_discovered = false;
    g_logged_load_failure = false;
    discover_locked();
    return g_engines;
}

void set_protocol_engines(const std::vector<EngineVersionInfo>& engines) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_protocol_engines = engines;
    g_discovered = false;
    g_logged_load_failure = false;
    discover_locked();
}

void register_package_catalog_watcher(std::function<void()> on_changed) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_catalog_callback = std::move(on_changed);
    if (g_catalog != nullptr) return;
    try {
        g_catalog = PackageCatalog::OpenForCurrentPackage();
        if (g_catalog != nullptr) {
            g_catalog->PackageInstalling += ref new TypedEventHandler<PackageCatalog^, PackageInstallingEventArgs^>(
                [](PackageCatalog^, PackageInstallingEventArgs^ args) {
                    if (args && args->IsComplete) trigger_catalog_refresh();
                });
            g_catalog->PackageUpdating += ref new TypedEventHandler<PackageCatalog^, PackageUpdatingEventArgs^>(
                [](PackageCatalog^, PackageUpdatingEventArgs^ args) {
                    if (args && args->IsComplete) trigger_catalog_refresh();
                });
            g_catalog->PackageUninstalling += ref new TypedEventHandler<PackageCatalog^, PackageUninstallingEventArgs^>(
                [](PackageCatalog^, PackageUninstallingEventArgs^ args) {
                    if (args && args->IsComplete) trigger_catalog_refresh();
                });
        }
    } catch (...) {
        g_catalog = nullptr;
    }
}

bool is_xbox_device() {
    try {
        auto family = AnalyticsInfo::VersionInfo->DeviceFamily;
        return family != nullptr && std::wstring(family->Data()) == L"Windows.Xbox";
    } catch (...) {
        return false;
    }
}

std::wstring current_architecture() {
    try {
        switch (Package::Current->Id->Architecture) {
        case Windows::System::ProcessorArchitecture::X64: return L"x64";
        case Windows::System::ProcessorArchitecture::Arm64: return L"arm64";
        case Windows::System::ProcessorArchitecture::Arm: return L"arm";
        case Windows::System::ProcessorArchitecture::X86: return L"x86";
        default: break;
        }
    } catch (...) {}
#if defined(_M_AMD64)
    return L"x64";
#elif defined(_M_ARM64)
    return L"arm64";
#elif defined(_M_ARM)
    return L"arm";
#else
    return L"x86";
#endif
}

std::wstring selected_engine_id() {
    std::lock_guard<std::mutex> lock(g_mutex);
    discover_locked();
    return g_selected_id;
}

bool select_engine_id(const std::wstring& id) {
    std::lock_guard<std::mutex> lock(g_mutex);
    discover_locked();
    if (id.empty()) return false;
    g_selected_id = id;
    try {
        auto values = ApplicationData::Current->LocalSettings->Values;
        values->Insert(L"selected-engine-version", ref new Platform::String(id.c_str()));
        const std::wstring local_path = ApplicationData::Current->LocalFolder->Path->Data();
        write_small_text_file(local_path + L"\\selected-engine.txt", id);
    } catch (...) {}
    return !g_loaded.load(std::memory_order_acquire) || g_loaded_id == id;
}

const EngineVersionInfo* find_installed_engine(const std::wstring& id) {
    std::lock_guard<std::mutex> lock(g_mutex);
    discover_locked();
    return find_engine_exact_locked(id);
}

bool is_engine_loaded() {
    return g_loaded.load(std::memory_order_acquire);
}

bool has_local_bridge() {
    std::lock_guard<std::mutex> lock(g_mutex);
    discover_locked();
    for (const auto& eng : g_engines) {
        if (!eng.from_dependency) return true;
    }
    return false;
}

std::wstring protocol_uri_for_engine(const std::wstring& id, const std::wstring& action) {
    std::wstring clean;
    clean.reserve(id.size());
    for (wchar_t ch : id) {
        if ((ch >= L'A' && ch <= L'Z')) clean.push_back(static_cast<wchar_t>(ch - L'A' + L'a'));
        else if ((ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9')) clean.push_back(ch);
        else clean.push_back(L'-');
    }
    return L"mchorizon-engine-" + clean + L"://" + action;
}

std::wstring shared_data_root() {
    try {
        auto shared = ApplicationData::Current->GetPublisherCacheFolder(L"MCHorizon");
        if (shared && shared->Path && shared->Path->Length() > 0) {
            return shared->Path->Data();
        }
    } catch (...) {}
    try {
        return ApplicationData::Current->LocalFolder->Path->Data();
    } catch (...) {
        return {};
    }
}

std::wstring loaded_engine_id() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_loaded_id;
}

const EngineVersionInfo* active_engine_info() {
    std::lock_guard<std::mutex> lock(g_mutex);
    discover_locked();
    if (g_loaded.load(std::memory_order_acquire) && !g_loaded_id.empty()) {
        return find_engine_locked(g_loaded_id);
    }
    return find_engine_locked(g_selected_id);
}

bool ensure_loaded() {
    if (g_loaded.load(std::memory_order_acquire)) return true;
    std::lock_guard<std::mutex> lock(g_mutex);
    return load_locked();
}

std::wstring last_error() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_last_error;
}

} // namespace horizon_uwp::bridge

// ============================================================================
// Dynamic extern "C" forwarding thunks (replaces static horizon_uwp_game_bridge.dll.lib)
// ============================================================================

extern "C" {

int32_t __cdecl horizon_uwp_controller_face_swap(const uint16_t* a, size_t b, int32_t c) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.controller_face_swap) return -1;
    return horizon_uwp::bridge::g_api.controller_face_swap(a, b, c);
}

unsigned __cdecl horizon_uwp_controller_navigation_read() {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.controller_navigation_read) return 0;
    return horizon_uwp::bridge::g_api.controller_navigation_read();
}

void __cdecl horizon_uwp_controller_navigation_stop() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.controller_navigation_stop) return;
    horizon_uwp::bridge::g_api.controller_navigation_stop();
}

size_t __cdecl horizon_uwp_controller_test_read(unsigned char* a, size_t b) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.controller_test_read) return 0;
    return horizon_uwp::bridge::g_api.controller_test_read(a, b);
}

void __cdecl horizon_uwp_controller_test_stop() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.controller_test_stop) return;
    horizon_uwp::bridge::g_api.controller_test_stop();
}

int32_t __cdecl horizon_uwp_telemetry_state(const uint16_t* a, size_t b, uint32_t* c, int32_t* d) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.telemetry_state) return -1;
    return horizon_uwp::bridge::g_api.telemetry_state(a, b, c, d);
}

int32_t __cdecl horizon_uwp_telemetry_save(const uint16_t* a, size_t b, uint32_t c) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.telemetry_save) return -1;
    return horizon_uwp::bridge::g_api.telemetry_save(a, b, c);
}

int32_t __cdecl horizon_uwp_telemetry_delete(const uint16_t* a, size_t b) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.telemetry_delete) return -1;
    return horizon_uwp::bridge::g_api.telemetry_delete(a, b);
}

int32_t __cdecl horizon_uwp_bug_report_submit(
    const uint16_t* a, size_t b, const uint16_t* c, size_t d, const uint16_t* e, size_t f, int32_t g) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.bug_report_submit) return -1;
    return horizon_uwp::bridge::g_api.bug_report_submit(a, b, c, d, e, f, g);
}

size_t __cdecl horizon_uwp_port_ref(unsigned char* a, size_t b) {
    if (horizon_uwp::bridge::is_engine_loaded() && horizon_uwp::bridge::g_api.port_ref) {
        return horizon_uwp::bridge::g_api.port_ref(a, b);
    }
    return horizon_uwp::bridge::copy_ascii_label(L"unified", a, b);
}

int __cdecl horizon_uwp_prepare(const uint16_t* a, size_t b) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.prepare) return -1;
    return horizon_uwp::bridge::g_api.prepare(a, b);
}

int32_t __cdecl horizon_uwp_prepare_native_renderer() {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.prepare_native_renderer) return -1;
    return horizon_uwp::bridge::g_api.prepare_native_renderer();
}

int __cdecl horizon_uwp_probe_renderer(void* a, unsigned b, unsigned c, unsigned d) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.probe_renderer) return 0;
    return horizon_uwp::bridge::g_api.probe_renderer(a, b, c, d);
}

size_t __cdecl horizon_uwp_release_label(unsigned char* a, size_t b) {
    if (horizon_uwp::bridge::is_engine_loaded() && horizon_uwp::bridge::g_api.release_label) {
        return horizon_uwp::bridge::g_api.release_label(a, b);
    }
    const auto id = horizon_uwp::bridge::selected_engine_id();
    return horizon_uwp::bridge::copy_ascii_label(id.empty() ? L"MCHorizonUWP" : (L"Horizon " + id), a, b);
}

int32_t __cdecl horizon_uwp_run(const uint16_t* a, size_t b, const uint16_t* c, size_t d) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.run) return -1;
    return horizon_uwp::bridge::g_api.run(a, b, c, d);
}

int32_t __cdecl horizon_uwp_run_prepared(
    const uint16_t* a, size_t b, const uint16_t* c, size_t d, uint32_t e) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.run_prepared) return -1;
    return horizon_uwp::bridge::g_api.run_prepared(a, b, c, d, e);
}

ptrdiff_t __cdecl horizon_uwp_server_icon_read(
    const uint16_t* a, size_t b, const uint8_t* c, size_t d, uint8_t* e, size_t f) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.server_icon_read) return -1;
    return horizon_uwp::bridge::g_api.server_icon_read(a, b, c, d, e, f);
}

int32_t __cdecl horizon_uwp_server_list_add(
    const uint16_t* a, size_t b, const uint8_t* c, size_t d, const uint8_t* e, size_t f) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.server_list_add) return -1;
    return horizon_uwp::bridge::g_api.server_list_add(a, b, c, d, e, f);
}

ptrdiff_t __cdecl horizon_uwp_server_list_read(const uint16_t* a, size_t b, uint8_t* c, size_t d) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.server_list_read) return -1;
    return horizon_uwp::bridge::g_api.server_list_read(a, b, c, d);
}

int32_t __cdecl horizon_uwp_server_list_remove(const uint16_t* a, size_t b, const uint8_t* c, size_t d) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.server_list_remove) return -1;
    return horizon_uwp::bridge::g_api.server_list_remove(a, b, c, d);
}

ptrdiff_t __cdecl horizon_uwp_server_status(const uint8_t* a, size_t b, uint8_t* c, size_t d) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.server_status) return -1;
    return horizon_uwp::bridge::g_api.server_status(a, b, c, d);
}

size_t __cdecl horizon_uwp_upstream_ref(unsigned char* a, size_t b) {
    if (horizon_uwp::bridge::is_engine_loaded() && horizon_uwp::bridge::g_api.upstream_ref) {
        return horizon_uwp::bridge::g_api.upstream_ref(a, b);
    }
    const auto id = horizon_uwp::bridge::selected_engine_id();
    return horizon_uwp::bridge::copy_ascii_label(id, a, b);
}

size_t __cdecl horizon_uwp_upstream_release(unsigned char* a, size_t b) {
    if (horizon_uwp::bridge::is_engine_loaded() && horizon_uwp::bridge::g_api.upstream_release) {
        return horizon_uwp::bridge::g_api.upstream_release(a, b);
    }
    const auto id = horizon_uwp::bridge::selected_engine_id();
    return horizon_uwp::bridge::copy_ascii_label(id, a, b);
}

ptrdiff_t __cdecl horizon_uwp_world_summary(const uint16_t* a, size_t b, uint8_t* c, size_t d) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.world_summary) return -1;
    return horizon_uwp::bridge::g_api.world_summary(a, b, c, d);
}

#ifdef HORIZON_UWP_MCP
void __cdecl horizon_uwp_mcp_connection(void* a, void* b, horizon_mcp_read_fn c, horizon_mcp_write_fn d) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.mcp_connection) return;
    horizon_uwp::bridge::g_api.mcp_connection(a, b, c, d);
}

void __cdecl horizon_uwp_mcp_activate() {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.mcp_activate) return;
    horizon_uwp::bridge::g_api.mcp_activate();
}

int32_t __cdecl horizon_uwp_mcp_oauth_ready() {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.mcp_oauth_ready) return 0;
    return horizon_uwp::bridge::g_api.mcp_oauth_ready();
}

int32_t __cdecl horizon_uwp_mcp_register_ui_thread() {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.mcp_register_ui_thread) return 0;
    return horizon_uwp::bridge::g_api.mcp_register_ui_thread();
}

int32_t __cdecl horizon_uwp_mcp_prepare_settings(const uint16_t* a, size_t b) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.mcp_prepare_settings) return 0;
    return horizon_uwp::bridge::g_api.mcp_prepare_settings(a, b);
}

void __cdecl horizon_uwp_mcp_revoke() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_revoke) return;
    horizon_uwp::bridge::g_api.mcp_revoke();
}

int32_t __cdecl horizon_uwp_mcp_revoke_checked() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_revoke_checked) return 0;
    return horizon_uwp::bridge::g_api.mcp_revoke_checked();
}

int32_t __cdecl horizon_uwp_mcp_game_quiescent() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_game_quiescent) return 1;
    return horizon_uwp::bridge::g_api.mcp_game_quiescent();
}

void __cdecl horizon_uwp_mcp_close_fast() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_close_fast) return;
    horizon_uwp::bridge::g_api.mcp_close_fast();
}

int32_t __cdecl horizon_uwp_mcp_scoped_mode() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_scoped_mode) return 0;
    return horizon_uwp::bridge::g_api.mcp_scoped_mode();
}

int32_t __cdecl horizon_uwp_mcp_scoped_active() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_scoped_active) return 0;
    return horizon_uwp::bridge::g_api.mcp_scoped_active();
}

int32_t __cdecl horizon_uwp_mcp_prepare_activation(const uint16_t* a, size_t b, void** c) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.mcp_prepare_activation) return 0;
    return horizon_uwp::bridge::g_api.mcp_prepare_activation(a, b, c);
}

int32_t __cdecl horizon_uwp_mcp_activate_checked(void* a) {
    if (!horizon_uwp::bridge::ensure_loaded() || !horizon_uwp::bridge::g_api.mcp_activate_checked) return 0;
    return horizon_uwp::bridge::g_api.mcp_activate_checked(a);
}

void __cdecl horizon_uwp_mcp_discard_activation(void* a) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_discard_activation) return;
    horizon_uwp::bridge::g_api.mcp_discard_activation(a);
}

const void* __cdecl horizon_uwp_mcp_preparation_acquire() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_preparation_acquire) return nullptr;
    return horizon_uwp::bridge::g_api.mcp_preparation_acquire();
}

void __cdecl horizon_uwp_mcp_preparation_release(const void* a) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_preparation_release) return;
    horizon_uwp::bridge::g_api.mcp_preparation_release(a);
}

int __cdecl horizon_uwp_mcp_preparation_current(const void* a) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_preparation_current) return 0;
    return horizon_uwp::bridge::g_api.mcp_preparation_current(a);
}

int __cdecl horizon_uwp_mcp_preparation_closed() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_preparation_closed) return 0;
    return horizon_uwp::bridge::g_api.mcp_preparation_closed();
}

void __cdecl horizon_uwp_mcp_preparation_fail() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_preparation_fail) return;
    horizon_uwp::bridge::g_api.mcp_preparation_fail();
}

const void* __cdecl horizon_uwp_mcp_continuation_capture() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_continuation_capture) return nullptr;
    return horizon_uwp::bridge::g_api.mcp_continuation_capture();
}

const void* __cdecl horizon_uwp_mcp_continuation_retain(const void* a) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_continuation_retain) return nullptr;
    return horizon_uwp::bridge::g_api.mcp_continuation_retain(a);
}

int __cdecl horizon_uwp_mcp_continuation_current(const void* a) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_continuation_current) return 0;
    return horizon_uwp::bridge::g_api.mcp_continuation_current(a);
}

int __cdecl horizon_uwp_mcp_continuation_current_on_ui(const void* a) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_continuation_current_on_ui) return 0;
    return horizon_uwp::bridge::g_api.mcp_continuation_current_on_ui(a);
}

int __cdecl horizon_uwp_mcp_continuation_preparation_matches(const void* a, const void* b) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_continuation_preparation_matches) return 0;
    return horizon_uwp::bridge::g_api.mcp_continuation_preparation_matches(a, b);
}

void __cdecl horizon_uwp_mcp_continuation_release(const void* a) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_continuation_release) return;
    horizon_uwp::bridge::g_api.mcp_continuation_release(a);
}

int __cdecl horizon_uwp_mcp_play_handoff_enabled() {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_play_handoff_enabled) return 0;
    return horizon_uwp::bridge::g_api.mcp_play_handoff_enabled();
}

int __cdecl horizon_uwp_mcp_prepared_play_owner(const void* a, const void** b) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_prepared_play_owner) return 0;
    return horizon_uwp::bridge::g_api.mcp_prepared_play_owner(a, b);
}

int __cdecl horizon_uwp_mcp_prepared_play_current(const void* a, const void* b) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_prepared_play_current) return 0;
    return horizon_uwp::bridge::g_api.mcp_prepared_play_current(a, b);
}

int __cdecl horizon_uwp_mcp_prepared_play_discard(const void* a, const void* b) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_prepared_play_discard) return 0;
    return horizon_uwp::bridge::g_api.mcp_prepared_play_discard(a, b);
}

int __cdecl horizon_uwp_mcp_destructive_begin(void** a) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_destructive_begin) return 0;
    return horizon_uwp::bridge::g_api.mcp_destructive_begin(a);
}

int __cdecl horizon_uwp_mcp_destructive_ready(const void* a) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_destructive_ready) return 0;
    return horizon_uwp::bridge::g_api.mcp_destructive_ready(a);
}

void __cdecl horizon_uwp_mcp_destructive_end(void* a, int b) {
    if (!horizon_uwp::bridge::is_engine_loaded() || !horizon_uwp::bridge::g_api.mcp_destructive_end) return;
    horizon_uwp::bridge::g_api.mcp_destructive_end(a, b);
}
#endif

} // extern "C"
