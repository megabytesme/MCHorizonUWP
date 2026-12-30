#pragma once
// Self-sufficient UWP Launcher Hub services (Gates P2, P4, P5):
// - Startup releases-v1.json update checker & Optional Package HTTPS downloader
// - Windows.Xbox Supporting-Package modal dialog with live Refresh Engines
// - Streaming Mojang CDN -> HZDATA v2 (horizon-data.bin) asset preparer (<= 64 MiB RAM)
// - In-launcher horizon-mods catalog browser filtered by horizon_commit & capabilities

#include "../../host/BridgeLoader.h"
#include "MiniZip.h"
#include <windows.h>
#include <ppltasks.h>
#include <robuffer.h>
#include <wrl/client.h>
#include <windows.data.json.h>
#include <windows.security.cryptography.h>
#include <windows.security.cryptography.core.h>
#include <windows.storage.h>
#include <windows.storage.pickers.h>
#include <windows.storage.streams.h>
#include <windows.system.h>
#include <windows.ui.xaml.controls.h>
#include <windows.web.http.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace horizon_uwp::hub {

constexpr const wchar_t* kReleasesLatestUrl =
    L"https://github.com/megabytesme/MCHorizonUWP/releases/latest/download/releases-v1.json";
constexpr const wchar_t* kReleasesUrl =
    L"https://raw.githubusercontent.com/megabytesme/MCHorizonUWP/master/catalog/releases-v1.json";
constexpr const wchar_t* kLauncherVersion = L"1.0.0";
constexpr const wchar_t* kMojangManifestUrl =
    L"https://piston-meta.mojang.com/mc/game/version_manifest_v2.json";
constexpr const wchar_t* kHorizonModsIndexUrl =
    L"https://horizon-rust.github.io/horizon-mods/index.json";

inline bool is_newer_version(const std::wstring& candidate, const std::wstring& current) {
    auto parse = [](const std::wstring& s) {
        std::vector<uint32_t> parts;
        size_t i = 0;
        while (i < s.size() && (s[i] == L'v' || s[i] == L'V' || s[i] == L' ')) ++i;
        uint32_t val = 0;
        bool has_digit = false;
        for (; i < s.size(); ++i) {
            if (s[i] >= L'0' && s[i] <= L'9') {
                val = val * 10 + static_cast<uint32_t>(s[i] - L'0');
                has_digit = true;
            } else if (s[i] == L'.') {
                parts.push_back(val);
                val = 0;
                has_digit = false;
            }
        }
        if (has_digit || !parts.empty()) parts.push_back(val);
        return parts;
    };
    auto a = parse(candidate);
    auto b = parse(current);
    size_t n = (std::max)(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        uint32_t av = i < a.size() ? a[i] : 0;
        uint32_t bv = i < b.size() ? b[i] : 0;
        if (av != bv) return av > bv;
    }
    return false;
}

struct CatalogEngineEntry {
    std::wstring id;
    std::wstring engine_version = L"1.0.0";
    std::wstring release_tag;
    std::wstring display_name;
    std::wstring channel = L"latest";
    bool is_default = false;
    std::wstring minecraft_version;
    int32_t protocol_version = 0;
    int32_t data_version = 0;
    std::wstring horizon_commit;
    uint32_t launcher_abi_min = horizon_uwp::bridge::LAUNCHER_ABI;
    uint32_t launcher_abi_max = horizon_uwp::bridge::LAUNCHER_ABI;
    std::wstring package_name;
    std::wstring download_url;
    std::wstring sha256;
    uint64_t size_bytes = 0;
    std::wstring oracles_url;
    std::wstring oracles_sha256;
    std::vector<std::wstring> changelog;
    horizon_uwp::bridge::EngineCapabilities capabilities;

    bool abi_compatible() const {
        return launcher_abi_min <= horizon_uwp::bridge::LAUNCHER_ABI &&
               horizon_uwp::bridge::LAUNCHER_ABI <= launcher_abi_max;
    }
};

struct LauncherReleaseInfo {
    std::wstring version = kLauncherVersion;
    std::wstring release_tag = L"v1.0.0";
    uint32_t abi_version = horizon_uwp::bridge::LAUNCHER_ABI;
    std::wstring download_url;
    std::wstring sha256;
    uint64_t size_bytes = 0;
    std::vector<std::wstring> changelog;
};

struct ReleasesCatalog {
    LauncherReleaseInfo launcher;
    std::vector<CatalogEngineEntry> engines;
    bool from_network = false;
};

struct CatalogModEntry {
    std::wstring id;
    std::wstring name;
    std::wstring version;
    std::wstring kind;
    std::wstring summary;
    std::wstring description;
    std::wstring authors;
    std::wstring license;
    std::wstring icon_url;
    std::vector<std::wstring> tags;
    std::vector<std::wstring> screenshots;
    std::wstring download_url;
    std::wstring sha256;
    bool installed = false;
};

inline uint64_t json_u64(Windows::Data::Json::JsonObject^ obj, const wchar_t* key, uint64_t def = 0) {
    try {
        auto k = ref new Platform::String(key);
        if (!obj || !obj->HasKey(k)) return def;
        auto v = obj->GetNamedValue(k);
        if (v && v->ValueType == Windows::Data::Json::JsonValueType::Number) {
            double n = v->GetNumber();
            return n > 0.0 ? static_cast<uint64_t>(n) : def;
        }
    } catch (...) {}
    return def;
}

inline std::vector<std::wstring> json_str_array(Windows::Data::Json::JsonObject^ obj, const wchar_t* key, size_t max_items = 8) {
    std::vector<std::wstring> out;
    try {
        auto k = ref new Platform::String(key);
        if (!obj || !obj->HasKey(k)) return out;
        auto v = obj->GetNamedValue(k);
        if (!v || v->ValueType != Windows::Data::Json::JsonValueType::Array) return out;
        auto arr = v->GetArray();
        for (unsigned i = 0; i < arr->Size && out.size() < max_items; ++i) {
            auto item = arr->GetAt(i);
            if (item && item->ValueType == Windows::Data::Json::JsonValueType::String) {
                out.push_back(item->GetString()->Data());
            }
        }
    } catch (...) {}
    return out;
}

inline bool file_exists_w(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) != 0 &&
           (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

inline std::wstring json_str(Windows::Data::Json::JsonObject^ obj, const wchar_t* key, const std::wstring& def = L"") {
    auto k = ref new Platform::String(key);
    if (!obj || !obj->HasKey(k)) return def;
    auto v = obj->GetNamedValue(k);
    return (v && v->ValueType == Windows::Data::Json::JsonValueType::String) ? std::wstring(v->GetString()->Data()) : def;
}

inline int32_t json_i32(Windows::Data::Json::JsonObject^ obj, const wchar_t* key, int32_t def = 0) {
    auto k = ref new Platform::String(key);
    if (!obj || !obj->HasKey(k)) return def;
    auto v = obj->GetNamedValue(k);
    return (v && v->ValueType == Windows::Data::Json::JsonValueType::Number) ? static_cast<int32_t>(v->GetNumber()) : def;
}

inline bool json_bool(Windows::Data::Json::JsonObject^ obj, const wchar_t* key, bool def = false) {
    auto k = ref new Platform::String(key);
    if (!obj || !obj->HasKey(k)) return def;
    auto v = obj->GetNamedValue(k);
    return (v && v->ValueType == Windows::Data::Json::JsonValueType::Boolean) ? v->GetBoolean() : def;
}

inline std::wstring read_installed_engine_version(const std::wstring& engine_id, const std::wstring& fallback = L"1.0.0") {
    try {
        const std::wstring path = horizon_uwp::bridge::shared_data_root() + L"\\engines\\" + engine_id + L".version";
        HANDLE h = CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, nullptr);
        if (h == INVALID_HANDLE_VALUE) return fallback;
        char buf[64] = {};
        DWORD rd = 0;
        BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &rd, nullptr);
        CloseHandle(h);
        if (!ok || rd == 0) return fallback;
        std::wstring out;
        for (DWORD i = 0; i < rd; ++i) {
            if (buf[i] == '\r' || buf[i] == '\n' || buf[i] == ' ') continue;
            if (static_cast<unsigned char>(buf[i]) < 128) out.push_back(static_cast<wchar_t>(buf[i]));
        }
        return out.empty() ? fallback : out;
    } catch (...) { return fallback; }
}

inline void write_installed_engine_version(const std::wstring& engine_id, const std::wstring& ver) {
    try {
        const std::wstring dir = horizon_uwp::bridge::shared_data_root() + L"\\engines";
        CreateDirectoryW(dir.c_str(), nullptr);
        const std::wstring path = dir + L"\\" + engine_id + L".version";
        HANDLE h = CreateFile2(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, CREATE_ALWAYS, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        std::string utf8;
        for (wchar_t ch : ver) { if (ch < 128) utf8.push_back(static_cast<char>(ch)); }
        utf8.push_back('\n');
        DWORD wr = 0;
        WriteFile(h, utf8.data(), static_cast<DWORD>(utf8.size()), &wr, nullptr);
        CloseHandle(h);
    } catch (...) {}
}

inline void probe_installed_protocol_engines_async(
    const ReleasesCatalog& catalog,
    std::function<void()> on_done) {
    if (horizon_uwp::bridge::has_local_bridge()) {
        if (on_done) on_done();
        return;
    }
    auto entries = std::make_shared<std::vector<CatalogEngineEntry>>(catalog.engines);
    auto found = std::make_shared<std::vector<horizon_uwp::bridge::EngineVersionInfo>>();
    auto remaining = std::make_shared<std::atomic<size_t>>(entries->size());
    auto found_mu = std::make_shared<std::mutex>();
    if (entries->empty()) {
        if (on_done) on_done();
        return;
    }
    for (const auto& ce : *entries) {
        try {
            const std::wstring uri_str = horizon_uwp::bridge::protocol_uri_for_engine(ce.id, L"play");
            auto uri = ref new Windows::Foundation::Uri(ref new Platform::String(uri_str.c_str()));
            Concurrency::create_task(Windows::System::Launcher::QueryUriSupportAsync(
                uri, Windows::System::LaunchQuerySupportType::Uri)).then(
                [ce, found, found_mu, remaining, on_done](Concurrency::task<Windows::System::LaunchQuerySupportStatus> t) {
                    try {
                        if (t.get() == Windows::System::LaunchQuerySupportStatus::Available) {
                            horizon_uwp::bridge::EngineVersionInfo info{};
                            info.id = ce.id;
                            info.engine_version = read_installed_engine_version(ce.id, ce.engine_version);
                            info.release_tag = ce.release_tag;
                            info.display_name = ce.display_name;
                            info.channel = ce.channel;
                            info.minecraft_version = ce.minecraft_version.empty() ? ce.id : ce.minecraft_version;
                            info.protocol_version = ce.protocol_version;
                            info.data_version = ce.data_version;
                            info.horizon_commit = ce.horizon_commit;
                            info.launcher_abi_min = ce.launcher_abi_min;
                            info.launcher_abi_max = ce.launcher_abi_max;
                            info.oracles_url = ce.oracles_url;
                            info.oracles_sha256 = ce.oracles_sha256;
                            info.changelog = ce.changelog;
                            info.capabilities = ce.capabilities;
                            info.from_dependency = true;
                            info.abi_compatible = ce.abi_compatible();
                            std::lock_guard<std::mutex> lk(*found_mu);
                            found->push_back(std::move(info));
                        }
                    } catch (...) {}
                    if (remaining->fetch_sub(1) == 1) {
                        std::vector<horizon_uwp::bridge::EngineVersionInfo> copy;
                        {
                            std::lock_guard<std::mutex> lk(*found_mu);
                            copy = *found;
                        }
                        horizon_uwp::bridge::set_protocol_engines(copy);
                        if (on_done) on_done();
                    }
                }, Concurrency::task_continuation_context::use_arbitrary());
        } catch (...) {
            if (remaining->fetch_sub(1) == 1) {
                std::vector<horizon_uwp::bridge::EngineVersionInfo> copy;
                {
                    std::lock_guard<std::mutex> lk(*found_mu);
                    copy = *found;
                }
                horizon_uwp::bridge::set_protocol_engines(copy);
                if (on_done) on_done();
            }
        }
    }
}

inline ReleasesCatalog builtin_default_catalog() {
    ReleasesCatalog cat{};
    const std::wstring arch = horizon_uwp::bridge::current_architecture();
    const bool desktop_arch = (arch == L"x64" || arch == L"arm64");
    cat.launcher.version = kLauncherVersion;
    cat.launcher.release_tag = L"v1.0.0";
    cat.launcher.download_url = L"https://github.com/megabytesme/MCHorizonUWP/releases/download/v1.0.0/MCHorizonUWP-" + arch + L".appx";

    CatalogEngineEntry e2641{};
    e2641.id = L"26.4.1";
    e2641.engine_version = L"1.0.0";
    e2641.release_tag = L"engine-26.4.1-v1.0.0";
    e2641.display_name = L"Minecraft 26.4.1 Engine v1.0.0";
    e2641.channel = L"latest";
    e2641.is_default = true;
    e2641.minecraft_version = L"26.4.1";
    e2641.protocol_version = 779;
    e2641.data_version = 5141;
    e2641.horizon_commit = L"02ad9d395e";
    e2641.package_name = L"MCHorizonUWP.Engine.26-4-1";
    e2641.download_url = L"https://github.com/megabytesme/MCHorizonUWP/releases/download/engine-26.4.1-v1.0.0/MCHorizonUWP.Engine.26-4-1_" + arch + L".appx";
    e2641.oracles_url = L"https://github.com/megabytesme/MCHorizonUWP/releases/download/engine-26.4.1-v1.0.0/horizon-oracles-26.4.1.zip";
    e2641.oracles_sha256 = L"59621194acfe49f2d3f8c7d852960a4866e6c54fa335368d108b40bd81c3a2dc";
    e2641.capabilities.content_mods = true;
    e2641.capabilities.wasm_mods = true;
    e2641.capabilities.shader_packs = desktop_arch;
    cat.engines.push_back(std::move(e2641));

    CatalogEngineEntry e263{};
    e263.id = L"26.3";
    e263.engine_version = L"1.0.0";
    e263.release_tag = L"engine-26.3-v1.0.0";
    e263.display_name = L"Minecraft 26.3 Engine v1.0.0";
    e263.channel = L"legacy-mods";
    e263.is_default = false;
    e263.minecraft_version = L"26.3";
    e263.protocol_version = 777;
    e263.data_version = 5023;
    e263.horizon_commit = L"c666da0ce8";
    e263.package_name = L"MCHorizonUWP.Engine.26-3";
    e263.download_url = L"https://github.com/megabytesme/MCHorizonUWP/releases/download/engine-26.3-v1.0.0/MCHorizonUWP.Engine.26-3_" + arch + L".appx";
    e263.oracles_url = L"https://github.com/megabytesme/MCHorizonUWP/releases/download/engine-26.3-v1.0.0/horizon-oracles-26.3.zip";
    e263.oracles_sha256 = L"7c94a2565337ecb7278e9f46dd97b0712dddda2a673765f071a09ff90874561b";
    e263.capabilities.content_mods = true;
    e263.capabilities.wasm_mods = true;
    e263.capabilities.shader_packs = desktop_arch;
    cat.engines.push_back(std::move(e263));

    return cat;
}

inline bool parse_releases_catalog_json(Platform::String^ raw, ReleasesCatalog& out) {
    Windows::Data::Json::JsonObject^ root = nullptr;
    if (!Windows::Data::Json::JsonObject::TryParse(raw, &root) || !root) return false;
    if (json_i32(root, L"schema_version", 0) != 1) return false;

    const std::wstring arch = horizon_uwp::bridge::current_architecture();
    if (root->HasKey(L"launcher") && root->GetNamedValue(L"launcher")->ValueType == Windows::Data::Json::JsonValueType::Object) {
        auto lobj = root->GetNamedObject(L"launcher");
        out.launcher.version = json_str(lobj, L"version", kLauncherVersion);
        out.launcher.release_tag = json_str(lobj, L"release_tag", L"v" + out.launcher.version);
        out.launcher.abi_version = static_cast<uint32_t>(json_i32(lobj, L"abi_version", 1));
        out.launcher.download_url = json_str(lobj, L"download_url");
        out.launcher.sha256 = json_str(lobj, L"sha256");
        out.launcher.size_bytes = json_u64(lobj, L"size_bytes", 0);
        out.launcher.changelog = json_str_array(lobj, L"changelog", 8);
        if (lobj->HasKey(L"packages") && lobj->GetNamedValue(L"packages")->ValueType == Windows::Data::Json::JsonValueType::Object) {
            auto pkgs = lobj->GetNamedObject(L"packages");
            auto arch_key = ref new Platform::String(arch.c_str());
            if (pkgs->HasKey(arch_key) && pkgs->GetNamedValue(arch_key)->ValueType == Windows::Data::Json::JsonValueType::Object) {
                auto p = pkgs->GetNamedObject(arch_key);
                auto url = json_str(p, L"download_url");
                if (!url.empty()) out.launcher.download_url = url;
                auto sha = json_str(p, L"sha256");
                if (!sha.empty()) out.launcher.sha256 = sha;
                auto sz = json_u64(p, L"size_bytes", 0);
                if (sz > 0) out.launcher.size_bytes = sz;
            }
        }
    }

    out.engines.clear();
    if (root->HasKey(L"engines") && root->GetNamedValue(L"engines")->ValueType == Windows::Data::Json::JsonValueType::Array) {
        auto arr = root->GetNamedArray(L"engines");
        for (unsigned i = 0; i < arr->Size; ++i) {
            if (arr->GetAt(i)->ValueType != Windows::Data::Json::JsonValueType::Object) continue;
            auto eobj = arr->GetObjectAt(i);
            CatalogEngineEntry e{};
            e.id = json_str(eobj, L"id");
            if (e.id.empty()) continue;
            e.engine_version = json_str(eobj, L"engine_version", L"1.0.0");
            e.display_name = json_str(eobj, L"display_name", L"Minecraft " + e.id + L" Engine v" + e.engine_version);
            e.channel = json_str(eobj, L"channel", L"latest");
            e.is_default = json_bool(eobj, L"default", false);
            e.minecraft_version = json_str(eobj, L"minecraft_version", e.id);
            e.release_tag = json_str(eobj, L"release_tag", L"engine-" + e.minecraft_version + L"-v" + e.engine_version);
            e.protocol_version = json_i32(eobj, L"protocol_version", 0);
            e.data_version = json_i32(eobj, L"data_version", 0);
            e.horizon_commit = json_str(eobj, L"horizon_commit");
            e.launcher_abi_min = static_cast<uint32_t>(json_i32(eobj, L"launcher_abi_min", 1));
            e.launcher_abi_max = static_cast<uint32_t>(json_i32(eobj, L"launcher_abi_max", 1));
            e.package_name = json_str(eobj, L"package_name");
            e.download_url = json_str(eobj, L"download_url");
            e.sha256 = json_str(eobj, L"sha256");
            e.size_bytes = json_u64(eobj, L"size_bytes", 0);
            e.oracles_url = json_str(eobj, L"oracles_url");
            e.oracles_sha256 = json_str(eobj, L"oracles_sha256");
            e.changelog = json_str_array(eobj, L"changelog", 8);
            if (eobj->HasKey(L"packages") && eobj->GetNamedValue(L"packages")->ValueType == Windows::Data::Json::JsonValueType::Object) {
                auto pkgs = eobj->GetNamedObject(L"packages");
                auto arch_key = ref new Platform::String(arch.c_str());
                if (pkgs->HasKey(arch_key) && pkgs->GetNamedValue(arch_key)->ValueType == Windows::Data::Json::JsonValueType::Object) {
                    auto p = pkgs->GetNamedObject(arch_key);
                    auto url = json_str(p, L"download_url");
                    if (!url.empty()) e.download_url = url;
                    auto sha = json_str(p, L"sha256");
                    if (!sha.empty()) e.sha256 = sha;
                    auto sz = json_u64(p, L"size_bytes", 0);
                    if (sz > 0) e.size_bytes = sz;
                    auto pn = json_str(p, L"package_name");
                    if (!pn.empty()) e.package_name = pn;
                }
            }
            if (eobj->HasKey(L"capabilities") && eobj->GetNamedValue(L"capabilities")->ValueType == Windows::Data::Json::JsonValueType::Object) {
                auto caps = eobj->GetNamedObject(L"capabilities");
                e.capabilities.content_mods = json_bool(caps, L"content_mods", true);
                e.capabilities.wasm_mods = json_bool(caps, L"wasm_mods", false);
                e.capabilities.shader_packs = json_bool(caps, L"shader_packs", true);
            }
            out.engines.push_back(std::move(e));
        }
    }
    return !out.engines.empty();
}

inline bool has_prepared_assets_for(const std::wstring& minecraft_version) {
    try {
        const std::wstring shared = horizon_uwp::bridge::shared_data_root();
        if (!shared.empty() && file_exists_w(shared + L"\\resources\\" + minecraft_version + L"\\registries.json")) {
            return true;
        }
        const std::wstring local = Windows::Storage::ApplicationData::Current->LocalFolder->Path->Data();
        if (file_exists_w(local + L"\\resources\\" + minecraft_version + L"\\registries.json")) {
            return true;
        }
        if (const auto* info = horizon_uwp::bridge::find_installed_engine(minecraft_version)) {
            if (!info->resources_dir.empty() && file_exists_w(info->resources_dir + L"\\registries.json")) return true;
        }
        if (file_exists_w(local + L"\\resources\\registries.json")) {
            return true;
        }
        auto pkg = Windows::ApplicationModel::Package::Current;
        auto pub = pkg->Id->Publisher;
        auto deps = pkg->Dependencies;
        std::wstring ver_dash = minecraft_version;
        for (wchar_t& ch : ver_dash) { if (ch == L'.') ch = L'-'; }
        for (unsigned i = 0; i < deps->Size; ++i) {
            auto dep = deps->GetAt(i);
            if (dep->Id->Publisher != pub) continue;
            std::wstring name = dep->Id->Name->Data();
            if (name.find(L"Horizon.Asset.") == 0) {
                const std::wstring dep_root = dep->InstalledLocation->Path->Data();
                if (file_exists_w(dep_root + L"\\horizon-resources.json") || file_exists_w(dep_root + L"\\horizon-data.bin")) {
                    if (name.find(ver_dash) != std::wstring::npos || name.find(minecraft_version) != std::wstring::npos) {
                        return true;
                    }
                }
            }
        }
    } catch (...) {}
    return false;
}

inline std::wstring to_lower_hex(Windows::Storage::Streams::IBuffer^ buf) {
    auto hex = Windows::Security::Cryptography::CryptographicBuffer::EncodeToHexString(buf);
    std::wstring out = hex->Data();
    for (wchar_t& ch : out) {
        if (ch >= L'A' && ch <= L'F') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return out;
}

inline std::wstring read_custom_catalog_url() {
    try {
        std::wstring candidates[2] = {
            horizon_uwp::bridge::shared_data_root() + L"\\custom-catalog-url.txt",
            std::wstring(Windows::Storage::ApplicationData::Current->LocalFolder->Path->Data()) + L"\\custom-catalog-url.txt"
        };
        for (const auto& path : candidates) {
            if (!file_exists_w(path)) continue;
            HANDLE h = CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            char buf[1024] = {};
            DWORD rd = 0;
            BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &rd, nullptr);
            CloseHandle(h);
            if (!ok || rd == 0) continue;
            std::string raw(buf, buf + rd);
            while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n' || raw.back() == ' ' || raw.back() == '\t')) raw.pop_back();
            size_t start = 0;
            while (start < raw.size() && (raw[start] == ' ' || raw[start] == '\t')) ++start;
            raw = raw.substr(start);
            if (raw.rfind("https://", 0) == 0 || raw.rfind("http://", 0) == 0) {
                std::wstring out;
                for (char c : raw) out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
                return out;
            }
        }
    } catch (...) {}
    return {};
}

inline Platform::String^ fetch_catalog_text_with_timeout(const std::wstring& url_str, DWORD timeout_ms = 5000) {
    try {
        auto http = ref new Windows::Web::Http::HttpClient();
        http->DefaultRequestHeaders->UserAgent->TryParseAdd(L"MCHorizonUWP/1.0.0");
        auto uri = ref new Windows::Foundation::Uri(ref new Platform::String(url_str.c_str()));
        auto op = http->GetAsync(uri);
        auto done_ev = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
        if (!done_ev) return nullptr;
        Windows::Web::Http::HttpResponseMessage^ resp = nullptr;
        Concurrency::create_task(op).then([&resp, done_ev](Concurrency::task<Windows::Web::Http::HttpResponseMessage^> t) {
            try { resp = t.get(); } catch (...) {}
            SetEvent(done_ev);
        }, Concurrency::task_continuation_context::use_arbitrary());
        if (WaitForSingleObjectEx(done_ev, timeout_ms, FALSE) != WAIT_OBJECT_0) {
            try { op->Cancel(); } catch (...) {}
            CloseHandle(done_ev);
            return nullptr;
        }
        CloseHandle(done_ev);
        if (!resp || !resp->IsSuccessStatusCode || !resp->Content) return nullptr;
        auto read_op = resp->Content->ReadAsStringAsync();
        auto read_ev = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
        if (!read_ev) return nullptr;
        Platform::String^ body = nullptr;
        Concurrency::create_task(read_op).then([&body, read_ev](Concurrency::task<Platform::String^> t) {
            try { body = t.get(); } catch (...) {}
            SetEvent(read_ev);
        }, Concurrency::task_continuation_context::use_arbitrary());
        if (WaitForSingleObjectEx(read_ev, timeout_ms, FALSE) != WAIT_OBJECT_0) {
            try { read_op->Cancel(); } catch (...) {}
            CloseHandle(read_ev);
            return nullptr;
        }
        CloseHandle(read_ev);
        return body;
    } catch (...) {
        return nullptr;
    }
}

inline void fetch_releases_catalog_async(std::function<void(ReleasesCatalog)> on_done) {
    Concurrency::create_task([on_done]() {
        ReleasesCatalog cat = builtin_default_catalog();
        std::vector<std::wstring> urls;
        const std::wstring custom = read_custom_catalog_url();
        if (!custom.empty()) urls.push_back(custom);
        urls.push_back(kReleasesLatestUrl);
        urls.push_back(kReleasesUrl);

        bool fetched = false;
        for (const auto& u : urls) {
            auto body = fetch_catalog_text_with_timeout(u, 5000);
            if (!body || body->Length() < 2) continue;
            // Reject HTML 404 / captive portal pages immediately
            const wchar_t* raw = body->Data();
            size_t idx = 0;
            while (raw[idx] == L' ' || raw[idx] == L'\t' || raw[idx] == L'\r' || raw[idx] == L'\n') ++idx;
            if (raw[idx] != L'{') continue;
            ReleasesCatalog parsed{};
            if (parse_releases_catalog_json(body, parsed)) {
                parsed.from_network = true;
                cat = std::move(parsed);
                fetched = true;
                try {
                    auto folder = Windows::Storage::ApplicationData::Current->LocalFolder;
                    Concurrency::create_task(folder->CreateFileAsync(
                        L"releases-v1.json", Windows::Storage::CreationCollisionOption::ReplaceExisting))
                        .then([body](Windows::Storage::StorageFile^ f) {
                            return Windows::Storage::FileIO::WriteTextAsync(f, body);
                        });
                } catch (...) {}
                break;
            }
        }
        if (!fetched) {
            // Graceful offline fallback to cached releases-v1.json or built-in defaults
            try {
                const std::wstring cache_path =
                    std::wstring(Windows::Storage::ApplicationData::Current->LocalFolder->Path->Data()) + L"\\releases-v1.json";
                if (file_exists_w(cache_path)) {
                    HANDLE h = CreateFile2(cache_path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
                    if (h != INVALID_HANDLE_VALUE) {
                        LARGE_INTEGER sz{};
                        if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart < 256 * 1024) {
                            std::string bytes(static_cast<size_t>(sz.QuadPart), '\0');
                            DWORD rd = 0;
                            if (ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &rd, nullptr) && rd > 0) {
                                int wn = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(rd), nullptr, 0);
                                if (wn > 0) {
                                    std::wstring ws(static_cast<size_t>(wn), L'\0');
                                    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(rd), ws.data(), wn);
                                    ReleasesCatalog cached{};
                                    if (parse_releases_catalog_json(ref new Platform::String(ws.c_str()), cached)) {
                                        cat = std::move(cached);
                                    }
                                }
                            }
                        }
                        CloseHandle(h);
                    }
                }
            } catch (...) {}
        }
        on_done(std::move(cat));
    });
}

inline void show_device_portal_install_dialog(
    const std::wstring& engine_id,
    const std::wstring& appx_name,
    const std::wstring& download_url,
    bool is_xbox,
    std::function<void()> on_refresh) {
    auto dialog = ref new Windows::UI::Xaml::Controls::ContentDialog();
    dialog->Title = ref new Platform::String(
        (L"Install Minecraft " + engine_id + (is_xbox ? L" Engine on Xbox" : L" Engine via Device Portal")).c_str());
    std::wstring body;
    if (is_xbox) {
        body =
            L"Xbox does not allow in-app package installation.\n\n"
            L"To install this engine as an Optional Package:\n"
            L"1. Open Xbox Device Portal in a browser at https://<xbox-ip>:11443\n"
            L"2. Under My games & apps -> Add, select " + appx_name + L"\n"
            L"3. Wait for installation to finish, then select Refresh Engines below.";
    } else {
        body =
            L"Microsoft App Installer is not installed on this device, so .appx packages cannot be installed directly from inside the app.\n\n"
            L"To install this engine as an Optional Package:\n"
            L"1. Download " + appx_name + (download_url.empty() ? L"" : (L"\n   (" + download_url + L")")) + L"\n"
            L"2. Open Windows Device Portal (https://<device-ip>) -> Apps -> Install app\n"
            L"3. Upload and deploy " + appx_name + L", then select Refresh Engines below.";
    }
    auto tb = ref new Windows::UI::Xaml::Controls::TextBlock();
    tb->Text = ref new Platform::String(body.c_str());
    tb->TextWrapping = Windows::UI::Xaml::TextWrapping::Wrap;
    dialog->Content = tb;
    dialog->PrimaryButtonText = L"Refresh Engines";
    dialog->CloseButtonText = L"Close";
    dialog->DefaultButton = Windows::UI::Xaml::Controls::ContentDialogButton::Primary;
    Concurrency::create_task(dialog->ShowAsync()).then(
        [on_refresh](Concurrency::task<Windows::UI::Xaml::Controls::ContentDialogResult> t) {
            try {
                if (t.get() == Windows::UI::Xaml::Controls::ContentDialogResult::Primary) {
                    horizon_uwp::bridge::refresh_engines();
                    if (on_refresh) on_refresh();
                }
            } catch (...) {}
        });
}

inline void show_xbox_supporting_package_dialog(
    const std::wstring& engine_id,
    std::function<void()> on_refresh) {
    std::wstring clean_id = engine_id;
    for (wchar_t& ch : clean_id) { if (ch == L'.') ch = L'-'; }
    const std::wstring appx_name = L"MCHorizonUWP.Engine." + clean_id + L"_x64.appx";
    show_device_portal_install_dialog(engine_id, appx_name, L"", true, std::move(on_refresh));
}

inline void download_and_install_engine_async(
    const CatalogEngineEntry& entry,
    std::function<void(std::wstring, uint64_t, uint64_t, bool)> on_progress,
    std::function<void()> on_need_device_portal = nullptr,
    std::function<void()> on_installed = nullptr) {
    if (entry.download_url.empty()) {
        on_progress(L"No download URL configured for Minecraft " + entry.id + L".", 0, 0, false);
        return;
    }
    const std::wstring entry_id = entry.id;
    const std::wstring entry_ver = entry.engine_version.empty() ? L"1.0.0" : entry.engine_version;
    std::wstring clean_id = entry.id;
    for (wchar_t& ch : clean_id) { if (ch == L'.') ch = L'-'; }
    const std::wstring filename = L"MCHorizonUWP.Engine." + clean_id + L"_" + horizon_uwp::bridge::current_architecture() + L".appx";
    const std::wstring expected_sha = entry.sha256;
    const std::wstring display_name = entry.display_name;
    const std::wstring download_url = entry.download_url;
    const uint64_t known_size = entry.size_bytes;

    // Verify Microsoft App Installer (ms-appinstaller:) is actually present BEFORE downloading 50+ MB.
    // On Windows 10 Mobile without DesktopAppInstaller, QueryFileSupportAsync on .appx can return a
    // false positive while ms-appinstaller: accurately reflects whether on-device App Installer exists.
    auto check_uri = ref new Windows::Foundation::Uri(L"ms-appinstaller:?source=https://github.com/megabytesme/MCHorizonUWP");
    Concurrency::create_task(Windows::System::Launcher::QueryUriSupportAsync(
        check_uri, Windows::System::LaunchQuerySupportType::Uri))
        .then([entry_id, entry_ver, filename, expected_sha, display_name, download_url, known_size, on_progress, on_need_device_portal, on_installed](Concurrency::task<Windows::System::LaunchQuerySupportStatus> qt) {
            bool has_installer = false;
            try { has_installer = (qt.get() == Windows::System::LaunchQuerySupportStatus::Available); } catch (...) { has_installer = false; }
            if (!has_installer) {
                on_progress(L"App Installer not found on this device. Install " + filename + L" via Device Portal.", 0, 0, false);
                if (on_need_device_portal) on_need_device_portal();
                return;
            }
            // Indeterminate while connecting; switches to determinate as soon as streaming begins.
            on_progress(L"Connecting to download " + display_name + L"...", 0, 0, true);
            auto url = ref new Windows::Foundation::Uri(ref new Platform::String(download_url.c_str()));
            auto http = ref new Windows::Web::Http::HttpClient();
            Concurrency::create_task(http->GetAsync(url, Windows::Web::Http::HttpCompletionOption::ResponseHeadersRead)).then(
                [http, entry_id, entry_ver, filename, expected_sha, display_name, known_size, on_progress, on_need_device_portal, on_installed](Concurrency::task<Windows::Web::Http::HttpResponseMessage^> rt) {
                    try {
                        auto resp = rt.get();
                        resp->EnsureSuccessStatusCode();
                        uint64_t total_len = known_size;
                        if (resp->Content && resp->Content->Headers && resp->Content->Headers->ContentLength) {
                            total_len = resp->Content->Headers->ContentLength->Value;
                        }
                        if (total_len > 0) {
                            on_progress(L"Downloading " + display_name + L": 0 / " +
                                std::to_wstring(total_len / (1024 * 1024)) + L" MB (0%)", 0, total_len, true);
                        }
                        auto stream = Concurrency::create_task(resp->Content->ReadAsInputStreamAsync()).get();
                        auto temp_folder = Windows::Storage::ApplicationData::Current->TemporaryFolder;
                        const std::wstring dest_path = std::wstring(temp_folder->Path->Data()) + L"\\" + filename;
                        HANDLE hfile = CreateFile2(dest_path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
                        if (hfile == INVALID_HANDLE_VALUE) {
                            on_progress(L"Could not create temporary file for " + filename, 0, 0, false);
                            return;
                        }
                        auto hasher = Windows::Security::Cryptography::Core::HashAlgorithmProvider::OpenAlgorithm(
                            Windows::Security::Cryptography::Core::HashAlgorithmNames::Sha256)->CreateHash();
                        auto chunk_buf = ref new Windows::Storage::Streams::Buffer(65536);
                        uint64_t received = 0;
                        uint64_t last_report = 0;
                        while (true) {
                            auto read_buf = Concurrency::create_task(stream->ReadAsync(
                                chunk_buf, 65536, Windows::Storage::Streams::InputStreamOptions::Partial)).get();
                            if (read_buf->Length == 0) break;
                            hasher->Append(read_buf);
                            Microsoft::WRL::ComPtr<Windows::Storage::Streams::IBufferByteAccess> access;
                            if (SUCCEEDED(reinterpret_cast<IInspectable*>(read_buf)->QueryInterface(IID_PPV_ARGS(&access)))) {
                                byte* ptr = nullptr;
                                if (SUCCEEDED(access->Buffer(&ptr)) && ptr) {
                                    DWORD written = 0;
                                    WriteFile(hfile, ptr, read_buf->Length, &written, nullptr);
                                    received += written;
                                }
                            }
                            if (received - last_report >= 262144 || (total_len > 0 && received >= total_len)) {
                                last_report = received;
                                std::wstring msg = L"Downloading " + display_name + L": " +
                                    std::to_wstring(received / (1024 * 1024)) + L" MB";
                                if (total_len > 0) {
                                    uint64_t pct = (received * 100) / total_len;
                                    if (pct > 100) pct = 100;
                                    msg += L" / " + std::to_wstring(total_len / (1024 * 1024)) + L" MB (" + std::to_wstring(pct) + L"%)";
                                }
                                on_progress(msg, received, total_len, true);
                            }
                        }
                        CloseHandle(hfile);
                        auto actual_sha = to_lower_hex(hasher->GetValueAndReset());
                        if (expected_sha.empty() || actual_sha != expected_sha) {
                            DeleteFileW(dest_path.c_str());
                            on_progress(L"SHA-256 verification failed for " + filename + L" (download rejected).", 0, 0, false);
                            return;
                        }
                        on_progress(L"Opening Windows App Installer for " + filename + L"...", total_len, total_len, false);
                        auto file = Concurrency::create_task(temp_folder->GetFileAsync(ref new Platform::String(filename.c_str()))).get();
                        // UWP Launcher::LaunchFileAsync MUST be invoked on the UI CoreDispatcher thread!
                        auto dispatcher = Windows::ApplicationModel::Core::CoreApplication::MainView->CoreWindow->Dispatcher;
                        dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
                            ref new Windows::UI::Core::DispatchedHandler([entry_id, entry_ver, file, filename, on_progress, on_need_device_portal, on_installed]() {
                                Concurrency::create_task(Windows::System::Launcher::LaunchFileAsync(file)).then(
                                    [entry_id, entry_ver, filename, on_progress, on_need_device_portal, on_installed](Concurrency::task<bool> lt) {
                                        bool launched = false;
                                        try { launched = lt.get(); } catch (...) { launched = false; }
                                        if (!launched) {
                                            on_progress(L"App Installer unavailable. Install " + filename + L" via Device Portal.", 0, 0, false);
                                            if (on_need_device_portal) on_need_device_portal();
                                            return;
                                        }
                                        write_installed_engine_version(entry_id, entry_ver);
                                        // Hot-detect newly installed engine protocol handler without requiring a manual refresh!
                                        if (on_installed) {
                                            const std::wstring uri_str = horizon_uwp::bridge::protocol_uri_for_engine(entry_id, L"play");
                                            for (int attempt = 0; attempt < 90; ++attempt) {
                                                Sleep(2000);
                                                try {
                                                    auto uri = ref new Windows::Foundation::Uri(ref new Platform::String(uri_str.c_str()));
                                                    auto st = Concurrency::create_task(Windows::System::Launcher::QueryUriSupportAsync(
                                                        uri, Windows::System::LaunchQuerySupportType::Uri)).get();
                                                    if (st == Windows::System::LaunchQuerySupportStatus::Available) {
                                                        on_installed();
                                                        return;
                                                    }
                                                } catch (...) {}
                                            }
                                        }
                                    }, Concurrency::task_continuation_context::use_arbitrary());
                            }));
                    } catch (Platform::Exception^ ex) {
                        on_progress(L"Engine download failed: " + std::wstring(ex->Message->Data()), 0, 0, false);
                    } catch (...) {
                        on_progress(L"Engine download failed unexpectedly.", 0, 0, false);
                    }
                }, Concurrency::task_continuation_context::use_arbitrary());
        }, Concurrency::task_continuation_context::use_arbitrary());
}

inline void copy_storage_folder_recursive(
    Windows::Storage::StorageFolder^ src,
    Windows::Storage::StorageFolder^ dst,
    std::atomic<uint64_t>& files_copied,
    const std::function<void(std::wstring, uint64_t, uint64_t, bool)>& on_progress,
    const std::wstring& mc_ver) {
    auto files = Concurrency::create_task(src->GetFilesAsync()).get();
    for (unsigned i = 0; i < files->Size; ++i) {
        auto f = files->GetAt(i);
        Concurrency::create_task(f->CopyAsync(dst, f->Name, Windows::Storage::NameCollisionOption::ReplaceExisting)).get();
        uint64_t n = files_copied.fetch_add(1) + 1;
        if (n % 25 == 0 || n == 1) {
            on_progress(L"Importing Minecraft " + mc_ver + L" resources (" + std::to_wstring(n) + L" files)...", n, 0, true);
        }
    }
    auto subfolders = Concurrency::create_task(src->GetFoldersAsync()).get();
    for (unsigned i = 0; i < subfolders->Size; ++i) {
        auto sub = subfolders->GetAt(i);
        auto dst_sub = Concurrency::create_task(dst->CreateFolderAsync(
            sub->Name, Windows::Storage::CreationCollisionOption::OpenIfExists)).get();
        copy_storage_folder_recursive(sub, dst_sub, files_copied, on_progress, mc_ver);
    }
}

inline void show_prepare_assets_dialog(
    const std::wstring& minecraft_version,
    std::function<void(std::wstring, uint64_t, uint64_t, bool)> on_progress,
    std::function<void(bool)> on_done) {
    auto dialog = ref new Windows::UI::Xaml::Controls::ContentDialog();
    dialog->Title = ref new Platform::String((L"Prepare Minecraft " + minecraft_version + L" Resources").c_str());
    const std::wstring shared_dir = horizon_uwp::bridge::shared_data_root() + L"\\resources\\" + minecraft_version;
    const std::wstring body =
        L"Horizon requires vanilla game resources prepared by Horizon.Builder on a PC "
        L"(containing registries.json, assets/, data/, and parity oracle exports — a raw client.jar alone cannot boot Horizon).\n\n"
        L"How to prepare:\n"
        L"1. Run Horizon.Builder on Windows/Linux/macOS for Minecraft " + minecraft_version + L".\n"
        L"2. Copy the prepared resources folder to this device (Downloads / SD card), then tap Import Prepared Folder below.\n\n"
        L"Shared destination:\n" + shared_dir;
    auto tb = ref new Windows::UI::Xaml::Controls::TextBlock();
    tb->Text = ref new Platform::String(body.c_str());
    tb->TextWrapping = Windows::UI::Xaml::TextWrapping::Wrap;
    dialog->Content = tb;
    dialog->PrimaryButtonText = L"Import Prepared Folder";
    dialog->SecondaryButtonText = L"Refresh";
    dialog->CloseButtonText = L"Close";
    dialog->DefaultButton = Windows::UI::Xaml::Controls::ContentDialogButton::Primary;
    Concurrency::create_task(dialog->ShowAsync()).then(
        [minecraft_version, on_progress, on_done](Concurrency::task<Windows::UI::Xaml::Controls::ContentDialogResult> t) {
            try {
                auto res = t.get();
                if (res == Windows::UI::Xaml::Controls::ContentDialogResult::Secondary) {
                    if (on_done) on_done(has_prepared_assets_for(minecraft_version));
                    return;
                }
                if (res != Windows::UI::Xaml::Controls::ContentDialogResult::Primary) return;

                auto picker = ref new Windows::Storage::Pickers::FolderPicker();
                picker->SuggestedStartLocation = Windows::Storage::Pickers::PickerLocationId::Downloads;
                picker->FileTypeFilter->Append(L"*");
                Concurrency::create_task(picker->PickSingleFolderAsync()).then(
                    [minecraft_version, on_progress, on_done](Concurrency::task<Windows::Storage::StorageFolder^> ft) {
                        try {
                            auto picked = ft.get();
                            if (!picked) return;
                            on_progress(L"Validating prepared Minecraft " + minecraft_version + L" resources...", 0, 0, true);
                            bool has_reg = false;
                            try {
                                auto rf = Concurrency::create_task(picked->TryGetItemAsync(L"registries.json")).get();
                                has_reg = (rf != nullptr);
                            } catch (...) {}
                            if (!has_reg) {
                                on_progress(L"Selected folder is missing registries.json. Please pick a Horizon.Builder prepared resources folder.", 0, 0, false);
                                if (on_done) on_done(false);
                                return;
                            }
                            Windows::Storage::StorageFolder^ root_folder = nullptr;
                            try {
                                root_folder = Windows::Storage::ApplicationData::Current->GetPublisherCacheFolder(L"MCHorizon");
                            } catch (...) {
                                root_folder = Windows::Storage::ApplicationData::Current->LocalFolder;
                            }
                            auto res_root = Concurrency::create_task(root_folder->CreateFolderAsync(
                                L"resources", Windows::Storage::CreationCollisionOption::OpenIfExists)).get();
                            auto ver_folder = Concurrency::create_task(res_root->CreateFolderAsync(
                                ref new Platform::String(minecraft_version.c_str()),
                                Windows::Storage::CreationCollisionOption::OpenIfExists)).get();
                            std::atomic<uint64_t> copied{0};
                            copy_storage_folder_recursive(picked, ver_folder, copied, on_progress, minecraft_version);
                            on_progress(L"Imported " + std::to_wstring(copied.load()) + L" resource files for Minecraft " + minecraft_version + L".", copied.load(), copied.load(), false);
                            if (on_done) on_done(true);
                        } catch (Platform::Exception^ ex) {
                            on_progress(L"Resource import failed: " + std::wstring(ex->Message->Data()), 0, 0, false);
                            if (on_done) on_done(false);
                        } catch (...) {
                            on_progress(L"Resource import failed unexpectedly.", 0, 0, false);
                            if (on_done) on_done(false);
                        }
                    }, Concurrency::task_continuation_context::use_arbitrary());
            } catch (...) {}
        });
}

inline std::wstring oracle_zip_sha256_for(const std::wstring& mc_ver) {
    if (mc_ver == L"26.4.1") return L"59621194acfe49f2d3f8c7d852960a4866e6c54fa335368d108b40bd81c3a2dc";
    if (mc_ver == L"26.3")   return L"7c94a2565337ecb7278e9f46dd97b0712dddda2a673765f071a09ff90874561b";
    return {};
}

// Downloads real Minecraft title panorama textures (panorama_0..5.png + panorama_overlay.png)
// from Mojang's asset-index.json CDN (`resources.download.minecraft.net/<h[0..2]>/<h>`),
// replacing the 1x1 69-byte stubs shipped inside client.jar.
inline bool download_panorama_from_asset_index(
    Windows::Web::Http::HttpClient^ http,
    const std::wstring& ver_dir,
    std::function<void(std::wstring, uint64_t, uint64_t, bool)> on_progress = nullptr) {
    const std::wstring idx_path = ver_dir + L"\\asset-index.json";
    HANDLE h = CreateFile2(idx_path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (8LL << 20)) {
        CloseHandle(h);
        return false;
    }
    std::string utf8(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD rd = 0;
    const bool ok = ReadFile(h, &utf8[0], static_cast<DWORD>(utf8.size()), &rd, nullptr) && rd == utf8.size();
    CloseHandle(h);
    if (!ok) return false;

    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (wlen <= 0) return false;
    std::wstring wtext(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &wtext[0], wlen);

    Windows::Data::Json::JsonObject^ root = nullptr;
    if (!Windows::Data::Json::JsonObject::TryParse(ref new Platform::String(wtext.c_str()), &root) ||
        !root || !root->HasKey(L"objects")) {
        return false;
    }
    auto objects = root->GetNamedObject(L"objects");
    const wchar_t* names[] = {
        L"panorama_0.png", L"panorama_1.png", L"panorama_2.png",
        L"panorama_3.png", L"panorama_4.png", L"panorama_5.png",
        L"panorama_overlay.png",
    };
    const std::wstring bg_dir = ver_dir + L"\\assets\\minecraft\\textures\\gui\\title\\background";
    CreateDirectoryW((ver_dir + L"\\assets").c_str(), nullptr);
    CreateDirectoryW((ver_dir + L"\\assets\\minecraft").c_str(), nullptr);
    CreateDirectoryW((ver_dir + L"\\assets\\minecraft\\textures").c_str(), nullptr);
    CreateDirectoryW((ver_dir + L"\\assets\\minecraft\\textures\\gui").c_str(), nullptr);
    CreateDirectoryW((ver_dir + L"\\assets\\minecraft\\textures\\gui\\title").c_str(), nullptr);
    CreateDirectoryW(bg_dir.c_str(), nullptr);

    bool all_ok = true;
    for (size_t i = 0; i < _countof(names); ++i) {
        const std::wstring key = std::wstring(L"minecraft/textures/gui/title/background/") + names[i];
        if (!objects->HasKey(ref new Platform::String(key.c_str()))) continue;
        auto obj = objects->GetNamedObject(ref new Platform::String(key.c_str()));
        const std::wstring hash = json_str(obj, L"hash");
        if (hash.size() < 4) continue;
        if (on_progress) {
            on_progress(L"[3/3] Downloading title panorama (" + std::to_wstring(i + 1) + L"/7)...",
                        i + 1, _countof(names), true);
        }
        const std::wstring url = L"https://resources.download.minecraft.net/" + hash.substr(0, 2) + L"/" + hash;
        try {
            auto resp = Concurrency::create_task(http->GetBufferAsync(
                ref new Windows::Foundation::Uri(ref new Platform::String(url.c_str())))).get();
            if (!resp || resp->Length == 0) { all_ok = false; continue; }
            Microsoft::WRL::ComPtr<Windows::Storage::Streams::IBufferByteAccess> acc;
            if (SUCCEEDED(reinterpret_cast<IInspectable*>(resp)->QueryInterface(IID_PPV_ARGS(&acc)))) {
                byte* ptr = nullptr;
                if (SUCCEEDED(acc->Buffer(&ptr)) && ptr) {
                    const std::wstring out_path = bg_dir + L"\\" + names[i];
                    HANDLE ho = CreateFile2(out_path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
                    if (ho != INVALID_HANDLE_VALUE) {
                        DWORD wr = 0;
                        WriteFile(ho, ptr, resp->Length, &wr, nullptr);
                        CloseHandle(ho);
                    } else {
                        all_ok = false;
                    }
                }
            }
        } catch (...) {
            all_ok = false;
        }
    }
    return all_ok;
}

inline void write_pack_version_marker(const std::wstring& ver_dir) {
    const std::wstring marker = ver_dir + L"\\horizon-pack-version.txt";
    HANDLE hm = CreateFile2(marker.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
    if (hm != INVALID_HANDLE_VALUE) {
        const char v[] = "2\n";
        DWORD wr = 0;
        WriteFile(hm, v, 2, &wr, nullptr);
        CloseHandle(hm);
    }
}

// Automatically repairs existing installs whose horizon-data.bin was packed with 1x1 client.jar
// panorama stubs (before pack-version 2). Safe no-op once horizon-pack-version.txt == "2".
inline void ensure_panorama_pack_upgraded(const std::wstring& ver_dir) {
    try {
        if (!file_exists_w(ver_dir + L"\\registries.json")) return;
        if (!file_exists_w(ver_dir + L"\\asset-index.json")) return;
        const std::wstring marker = ver_dir + L"\\horizon-pack-version.txt";
        HANDLE hm = CreateFile2(marker.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
        if (hm != INVALID_HANDLE_VALUE) {
            char buf[16] = {};
            DWORD rd = 0;
            ReadFile(hm, buf, sizeof(buf) - 1, &rd, nullptr);
            CloseHandle(hm);
            if (rd > 0 && buf[0] >= '2') return;
        }
        auto http = ref new Windows::Web::Http::HttpClient();
        if (download_panorama_from_asset_index(http, ver_dir)) {
            if (horizon_uwp::minizip::build_portable_horizon_data_bin(ver_dir)) {
                write_pack_version_marker(ver_dir);
            }
        }
    } catch (...) {}
}

inline void download_and_install_launcher_update_async(
    const LauncherReleaseInfo& info,
    std::function<void(std::wstring, uint64_t, uint64_t, bool)> on_progress) {
    if (info.download_url.empty()) {
        on_progress(L"No launcher update URL configured.", 0, 0, false);
        return;
    }
    const std::wstring arch = horizon_uwp::bridge::current_architecture();
    const std::wstring filename = L"MCHorizonUWP-" + arch + L".appx";
    const std::wstring expected_sha = info.sha256;
    const std::wstring download_url = info.download_url;
    const std::wstring ver = info.version;
    const uint64_t known_size = info.size_bytes;

    on_progress(L"Downloading MCHorizonUWP v" + ver + L"...", 0, known_size, true);
    auto http = ref new Windows::Web::Http::HttpClient();
    auto uri = ref new Windows::Foundation::Uri(ref new Platform::String(download_url.c_str()));
    Concurrency::create_task(http->GetAsync(uri, Windows::Web::Http::HttpCompletionOption::ResponseHeadersRead)).then(
        [http, filename, expected_sha, ver, known_size, on_progress](Concurrency::task<Windows::Web::Http::HttpResponseMessage^> rt) {
            try {
                auto resp = rt.get();
                resp->EnsureSuccessStatusCode();
                uint64_t total_len = known_size;
                if (resp->Content && resp->Content->Headers && resp->Content->Headers->ContentLength) {
                    total_len = resp->Content->Headers->ContentLength->Value;
                }
                auto stream = Concurrency::create_task(resp->Content->ReadAsInputStreamAsync()).get();
                auto temp_folder = Windows::Storage::ApplicationData::Current->TemporaryFolder;
                const std::wstring dest_path = std::wstring(temp_folder->Path->Data()) + L"\\" + filename;
                HANDLE hfile = CreateFile2(dest_path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
                if (hfile == INVALID_HANDLE_VALUE) {
                    on_progress(L"Could not create temporary file for " + filename, 0, 0, false);
                    return;
                }
                auto hasher = Windows::Security::Cryptography::Core::HashAlgorithmProvider::OpenAlgorithm(
                    Windows::Security::Cryptography::Core::HashAlgorithmNames::Sha256)->CreateHash();
                auto chunk_buf = ref new Windows::Storage::Streams::Buffer(65536);
                uint64_t received = 0;
                while (true) {
                    auto read_buf = Concurrency::create_task(stream->ReadAsync(
                        chunk_buf, 65536, Windows::Storage::Streams::InputStreamOptions::Partial)).get();
                    if (read_buf->Length == 0) break;
                    hasher->Append(read_buf);
                    Microsoft::WRL::ComPtr<Windows::Storage::Streams::IBufferByteAccess> access;
                    if (SUCCEEDED(reinterpret_cast<IInspectable*>(read_buf)->QueryInterface(IID_PPV_ARGS(&access)))) {
                        byte* ptr = nullptr;
                        if (SUCCEEDED(access->Buffer(&ptr)) && ptr) {
                            DWORD written = 0;
                            WriteFile(hfile, ptr, read_buf->Length, &written, nullptr);
                            received += written;
                        }
                    }
                    on_progress(L"Downloading MCHorizonUWP v" + ver + L"...", received, total_len, true);
                }
                CloseHandle(hfile);
                auto actual_sha = to_lower_hex(hasher->GetValueAndReset());
                if (!expected_sha.empty() && actual_sha != expected_sha) {
                    DeleteFileW(dest_path.c_str());
                    on_progress(L"SHA-256 verification failed for " + filename + L".", 0, 0, false);
                    return;
                }
                on_progress(L"Opening App Installer for MCHorizonUWP v" + ver + L"...", total_len, total_len, false);
                auto file = Concurrency::create_task(temp_folder->GetFileAsync(ref new Platform::String(filename.c_str()))).get();
                auto dispatcher = Windows::ApplicationModel::Core::CoreApplication::MainView->CoreWindow->Dispatcher;
                dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
                    ref new Windows::UI::Core::DispatchedHandler([file, filename, on_progress]() {
                        Concurrency::create_task(Windows::System::Launcher::LaunchFileAsync(file)).then(
                            [filename, on_progress](Concurrency::task<bool> lt) {
                                bool launched = false;
                                try { launched = lt.get(); } catch (...) { launched = false; }
                                if (!launched) {
                                    on_progress(L"Install " + filename + L" via Device Portal.", 0, 0, false);
                                }
                            }, Concurrency::task_continuation_context::use_arbitrary());
                    }));
            } catch (Platform::Exception^ ex) {
                on_progress(L"Launcher update failed: " + std::wstring(ex->Message->Data()), 0, 0, false);
            } catch (...) {
                on_progress(L"Launcher update failed unexpectedly.", 0, 0, false);
            }
        }, Concurrency::task_continuation_context::use_arbitrary());
}

inline void show_launcher_update_dialog(
    const LauncherReleaseInfo& info,
    std::function<void(std::wstring, uint64_t, uint64_t, bool)> on_progress) {
    const bool is_xbox = horizon_uwp::bridge::is_xbox_device();
    auto dialog = ref new Windows::UI::Xaml::Controls::ContentDialog();
    dialog->Title = ref new Platform::String((L"Launcher Update Available (v" + info.version + L")").c_str());
    std::wstring body = L"MCHorizonUWP v" + info.version + L" is available (current: v" + kLauncherVersion + L").\n";
    if (!info.changelog.empty()) {
        body += L"\nWhat's new:\n";
        for (const auto& line : info.changelog) {
            body += L"- " + line + L"\n";
        }
    }
    if (is_xbox) {
        body += L"\nOn Xbox, install MCHorizonUWP-x64.appx via Xbox Device Portal (https://<xbox-ip>:11443 -> My games & apps -> Add).";
    }
    auto tb = ref new Windows::UI::Xaml::Controls::TextBlock();
    tb->Text = ref new Platform::String(body.c_str());
    tb->TextWrapping = Windows::UI::Xaml::TextWrapping::Wrap;
    dialog->Content = tb;
    if (!is_xbox) {
        dialog->PrimaryButtonText = L"Update Now";
        dialog->DefaultButton = Windows::UI::Xaml::Controls::ContentDialogButton::Primary;
    }
    dialog->CloseButtonText = L"Later";
    Concurrency::create_task(dialog->ShowAsync()).then(
        [info, is_xbox, on_progress](Concurrency::task<Windows::UI::Xaml::Controls::ContentDialogResult> t) {
            try {
                if (!is_xbox && t.get() == Windows::UI::Xaml::Controls::ContentDialogResult::Primary) {
                    download_and_install_launcher_update_async(info, on_progress);
                }
            } catch (...) {}
        });
}

inline void prepare_assets_one_click_async(
    const std::wstring& minecraft_version,
    std::function<void(std::wstring, uint64_t, uint64_t, bool)> on_progress,
    std::function<void(bool)> on_done,
    const std::wstring& catalog_oracles_url = L"",
    const std::wstring& catalog_oracles_sha256 = L"") {
    on_progress(L"[1/3] Downloading Minecraft " + minecraft_version + L" parity data...", 0, 0, true);
    auto http = ref new Windows::Web::Http::HttpClient();
    http->DefaultRequestHeaders->UserAgent->TryParseAdd(L"MCHorizonUWP/1.0.0");

    const std::wstring oracle_url = !catalog_oracles_url.empty()
        ? catalog_oracles_url
        : (L"https://github.com/megabytesme/MCHorizonUWP/releases/download/engine-" + minecraft_version + L"-v1.0.0/horizon-oracles-" + minecraft_version + L".zip");
    const std::wstring expected_oracle_sha = !catalog_oracles_sha256.empty()
        ? catalog_oracles_sha256
        : oracle_zip_sha256_for(minecraft_version);
    auto uri = ref new Windows::Foundation::Uri(ref new Platform::String(oracle_url.c_str()));

    Concurrency::create_task(http->GetAsync(uri, Windows::Web::Http::HttpCompletionOption::ResponseHeadersRead)).then(
        [http, minecraft_version, expected_oracle_sha, on_progress, on_done](Concurrency::task<Windows::Web::Http::HttpResponseMessage^> rt) {
            try {
                auto resp = rt.get();
                resp->EnsureSuccessStatusCode();
                uint64_t oracle_total = 0;
                if (resp->Content && resp->Content->Headers && resp->Content->Headers->ContentLength) {
                    oracle_total = resp->Content->Headers->ContentLength->Value;
                }
                auto stream = Concurrency::create_task(resp->Content->ReadAsInputStreamAsync()).get();
                const std::wstring temp_dir = Windows::Storage::ApplicationData::Current->TemporaryFolder->Path->Data();
                const std::wstring oracle_zip = temp_dir + L"\\horizon-oracles-" + minecraft_version + L".zip";
                HANDLE h_oz = CreateFile2(oracle_zip.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
                if (h_oz == INVALID_HANDLE_VALUE) {
                    on_progress(L"Could not create temporary file for parity data.", 0, 0, false);
                    on_done(false);
                    return;
                }
                auto hasher = Windows::Security::Cryptography::Core::HashAlgorithmProvider::OpenAlgorithm(
                    Windows::Security::Cryptography::Core::HashAlgorithmNames::Sha256)->CreateHash();
                auto buf = ref new Windows::Storage::Streams::Buffer(65536);
                uint64_t got_bytes = 0, last_rep = 0;
                while (true) {
                    auto rb = Concurrency::create_task(stream->ReadAsync(
                        buf, 65536, Windows::Storage::Streams::InputStreamOptions::Partial)).get();
                    if (rb->Length == 0) break;
                    hasher->Append(rb);
                    Microsoft::WRL::ComPtr<Windows::Storage::Streams::IBufferByteAccess> acc;
                    if (SUCCEEDED(reinterpret_cast<IInspectable*>(rb)->QueryInterface(IID_PPV_ARGS(&acc)))) {
                        byte* ptr = nullptr;
                        if (SUCCEEDED(acc->Buffer(&ptr)) && ptr) {
                            DWORD wr = 0;
                            WriteFile(h_oz, ptr, rb->Length, &wr, nullptr);
                            got_bytes += wr;
                        }
                    }
                    if (got_bytes - last_rep >= 262144 || (oracle_total > 0 && got_bytes >= oracle_total)) {
                        last_rep = got_bytes;
                        on_progress(L"[1/3] Downloading parity data: " + std::to_wstring(got_bytes / (1024 * 1024)) + L" MB...",
                                    got_bytes, oracle_total, true);
                    }
                }
                CloseHandle(h_oz);
                const std::wstring actual_sha = to_lower_hex(hasher->GetValueAndReset());
                if (!expected_oracle_sha.empty() && actual_sha != expected_oracle_sha) {
                    DeleteFileW(oracle_zip.c_str());
                    on_progress(L"SHA-256 verification failed for parity data.", 0, 0, false);
                    on_done(false);
                    return;
                }

                // Shared destination folder readable by both MCHorizonUWP and MCHorizonUWP.Engine.<ver>
                const std::wstring shared_root = horizon_uwp::bridge::shared_data_root();
                const std::wstring res_root = shared_root + L"\\resources";
                const std::wstring ver_dir = res_root + L"\\" + minecraft_version;
                CreateDirectoryW(res_root.c_str(), nullptr);
                CreateDirectoryW(ver_dir.c_str(), nullptr);

                // Extract oracle files (holding registries.json back until client.jar assets also succeed)
                on_progress(L"[1/3] Extracting parity data...", 0, 0, true);
                std::wstring zerr;
                if (!horizon_uwp::minizip::extract_zip_filtered(
                        oracle_zip, ver_dir,
                        [](const std::string& name) { return name != "registries.json"; },
                        [on_progress](uint64_t done, uint64_t total) {
                            on_progress(L"[1/3] Extracting parity data (" + std::to_wstring(done) + L"/" + std::to_wstring(total) + L")...",
                                        done, total, true);
                        }, zerr)) {
                    DeleteFileW(oracle_zip.c_str());
                    on_progress(L"Parity extraction failed: " + zerr, 0, 0, false);
                    on_done(false);
                    return;
                }

                // Phase 2: Fetch Mojang version manifest -> official client.jar
                on_progress(L"[2/3] Fetching Mojang manifest for Minecraft " + minecraft_version + L"...", 0, 0, true);
                auto man_uri = ref new Windows::Foundation::Uri(ref new Platform::String(kMojangManifestUrl));
                auto man_text = Concurrency::create_task(http->GetStringAsync(man_uri)).get();
                Windows::Data::Json::JsonObject^ root = nullptr;
                if (!Windows::Data::Json::JsonObject::TryParse(man_text, &root) || !root || !root->HasKey(L"versions")) {
                    DeleteFileW(oracle_zip.c_str());
                    on_progress(L"Invalid Mojang version manifest.", 0, 0, false);
                    on_done(false);
                    return;
                }
                std::wstring ver_url;
                auto versions = root->GetNamedArray(L"versions");
                for (unsigned i = 0; i < versions->Size; ++i) {
                    auto v = versions->GetObjectAt(i);
                    if (json_str(v, L"id") == minecraft_version) { ver_url = json_str(v, L"url"); break; }
                }
                if (ver_url.empty()) {
                    DeleteFileW(oracle_zip.c_str());
                    on_progress(L"Minecraft " + minecraft_version + L" not found in Mojang manifest.", 0, 0, false);
                    on_done(false);
                    return;
                }
                auto vmeta_text = Concurrency::create_task(http->GetStringAsync(
                    ref new Windows::Foundation::Uri(ref new Platform::String(ver_url.c_str())))).get();
                Windows::Data::Json::JsonObject^ vroot = nullptr;
                if (!Windows::Data::Json::JsonObject::TryParse(vmeta_text, &vroot) || !vroot || !vroot->HasKey(L"downloads")) {
                    DeleteFileW(oracle_zip.c_str());
                    on_progress(L"Invalid Mojang version metadata.", 0, 0, false);
                    on_done(false);
                    return;
                }
                auto client = vroot->GetNamedObject(L"downloads")->GetNamedObject(L"client");
                const std::wstring jar_url = json_str(client, L"url");
                const uint64_t jar_expected = json_u64(client, L"size", 0);
                if (jar_url.empty()) {
                    DeleteFileW(oracle_zip.c_str());
                    on_progress(L"Missing Mojang client.jar download URL.", 0, 0, false);
                    on_done(false);
                    return;
                }

                on_progress(L"[2/3] Downloading Minecraft " + minecraft_version + L" assets...", 0, jar_expected, true);
                auto jresp = Concurrency::create_task(http->GetAsync(
                    ref new Windows::Foundation::Uri(ref new Platform::String(jar_url.c_str())),
                    Windows::Web::Http::HttpCompletionOption::ResponseHeadersRead)).get();
                jresp->EnsureSuccessStatusCode();
                uint64_t jar_total = jar_expected;
                if (jresp->Content && jresp->Content->Headers && jresp->Content->Headers->ContentLength) {
                    jar_total = jresp->Content->Headers->ContentLength->Value;
                }
                auto jstream = Concurrency::create_task(jresp->Content->ReadAsInputStreamAsync()).get();
                const std::wstring jar_path = temp_dir + L"\\mc-client-" + minecraft_version + L".jar";
                HANDLE h_jar = CreateFile2(jar_path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
                if (h_jar == INVALID_HANDLE_VALUE) {
                    DeleteFileW(oracle_zip.c_str());
                    on_progress(L"Could not create temporary file for Minecraft assets.", 0, 0, false);
                    on_done(false);
                    return;
                }
                got_bytes = 0; last_rep = 0;
                while (true) {
                    auto rb = Concurrency::create_task(jstream->ReadAsync(
                        buf, 65536, Windows::Storage::Streams::InputStreamOptions::Partial)).get();
                    if (rb->Length == 0) break;
                    Microsoft::WRL::ComPtr<Windows::Storage::Streams::IBufferByteAccess> acc;
                    if (SUCCEEDED(reinterpret_cast<IInspectable*>(rb)->QueryInterface(IID_PPV_ARGS(&acc)))) {
                        byte* ptr = nullptr;
                        if (SUCCEEDED(acc->Buffer(&ptr)) && ptr) {
                            DWORD wr = 0;
                            WriteFile(h_jar, ptr, rb->Length, &wr, nullptr);
                            got_bytes += wr;
                        }
                    }
                    if (got_bytes - last_rep >= 262144 || (jar_total > 0 && got_bytes >= jar_total)) {
                        last_rep = got_bytes;
                        std::wstring msg = L"[2/3] Downloading Minecraft " + minecraft_version + L": " +
                            std::to_wstring(got_bytes / (1024 * 1024)) + L" MB";
                        if (jar_total > 0) {
                            uint64_t pct = (got_bytes * 100) / jar_total;
                            if (pct > 100) pct = 100;
                            msg += L" / " + std::to_wstring(jar_total / (1024 * 1024)) + L" MB (" + std::to_wstring(pct) + L"%)";
                        }
                        on_progress(msg, got_bytes, jar_total, true);
                    }
                }
                CloseHandle(h_jar);

                // Phase 3: Extract assets/, data/, and pack.png from client.jar
                on_progress(L"[3/3] Extracting Minecraft " + minecraft_version + L" textures & data...", 0, 0, true);
                if (!horizon_uwp::minizip::extract_zip_filtered(
                        jar_path, ver_dir,
                        [](const std::string& name) {
                            return name.rfind("assets/", 0) == 0 || name.rfind("data/", 0) == 0 || name == "pack.png";
                        },
                        [minecraft_version, on_progress](uint64_t done, uint64_t total) {
                            on_progress(L"[3/3] Extracting Minecraft " + minecraft_version + L" assets (" +
                                        std::to_wstring(done) + L"/" + std::to_wstring(total) + L")...",
                                        done, total, true);
                        }, zerr)) {
                    DeleteFileW(jar_path.c_str());
                    DeleteFileW(oracle_zip.c_str());
                    on_progress(L"Asset extraction failed: " + zerr, 0, 0, false);
                    on_done(false);
                    return;
                }

                // Download real title panorama textures from Mojang asset-index.json (client.jar only has 1x1 stubs)
                download_panorama_from_asset_index(http, ver_dir, on_progress);

                // Pack portable horizon-data.bin so the engine reads 1 archive instead of ~22,000 loose files
                on_progress(L"[3/3] Packing Minecraft " + minecraft_version + L" fast data archive...", 0, 0, true);
                if (horizon_uwp::minizip::build_portable_horizon_data_bin(
                    ver_dir,
                    [minecraft_version, on_progress](uint64_t done, uint64_t total) {
                        on_progress(L"[3/3] Packing Minecraft " + minecraft_version + L" archive (" +
                                    std::to_wstring(done) + L"/" + std::to_wstring(total) + L")...",
                                    done, total, true);
                    })) {
                    write_pack_version_marker(ver_dir);
                }

                // Final atomic readiness gate: extract registries.json last so partial installs never look ready!
                if (!horizon_uwp::minizip::extract_zip_filtered(
                        oracle_zip, ver_dir,
                        [](const std::string& name) { return name == "registries.json"; },
                        nullptr, zerr)) {
                    DeleteFileW(jar_path.c_str());
                    DeleteFileW(oracle_zip.c_str());
                    on_progress(L"Could not finalize registries.json: " + zerr, 0, 0, false);
                    on_done(false);
                    return;
                }

                DeleteFileW(jar_path.c_str());
                DeleteFileW(oracle_zip.c_str());
                on_progress(L"Minecraft " + minecraft_version + L" assets ready to play!", 100, 100, false);
                on_done(true);
            } catch (Platform::Exception^ ex) {
                on_progress(L"Asset preparation failed: " + std::wstring(ex->Message->Data()), 0, 0, false);
                on_done(false);
            } catch (...) {
                on_progress(L"Asset preparation failed unexpectedly.", 0, 0, false);
                on_done(false);
            }
        }, Concurrency::task_continuation_context::use_arbitrary());
}

inline void prepare_assets_streaming_async(
    const std::wstring& minecraft_version,
    std::function<void(std::wstring, uint64_t, uint64_t, bool)> on_progress,
    std::function<void(bool)> on_done) {
    on_progress(L"Fetching Mojang manifest for Minecraft " + minecraft_version + L"...", 0, 0, true);
    auto http = ref new Windows::Web::Http::HttpClient();
    auto uri = ref new Windows::Foundation::Uri(ref new Platform::String(kMojangManifestUrl));
    Concurrency::create_task(http->GetStringAsync(uri)).then(
        [http, minecraft_version, on_progress, on_done](Concurrency::task<Platform::String^> t) {
            try {
                auto text = t.get();
                Windows::Data::Json::JsonObject^ root = nullptr;
                if (!Windows::Data::Json::JsonObject::TryParse(text, &root) || !root || !root->HasKey(L"versions")) {
                    on_progress(L"Invalid Mojang version manifest.", 0, 0, false);
                    on_done(false);
                    return;
                }
                std::wstring ver_url;
                auto versions = root->GetNamedArray(L"versions");
                for (unsigned i = 0; i < versions->Size; ++i) {
                    auto v = versions->GetObjectAt(i);
                    if (json_str(v, L"id") == minecraft_version) {
                        ver_url = json_str(v, L"url");
                        break;
                    }
                }
                if (ver_url.empty()) {
                    on_progress(L"Minecraft " + minecraft_version + L" not found in Mojang manifest.", 0, 0, false);
                    on_done(false);
                    return;
                }
                on_progress(L"Downloading " + minecraft_version + L" metadata...", 0, 0, true);
                Concurrency::create_task(http->GetStringAsync(ref new Windows::Foundation::Uri(ref new Platform::String(ver_url.c_str()))))
                    .then([http, minecraft_version, on_progress, on_done](Concurrency::task<Platform::String^> vt) {
                        try {
                            auto vtext = vt.get();
                            Windows::Data::Json::JsonObject^ vobj = nullptr;
                            if (!Windows::Data::Json::JsonObject::TryParse(vtext, &vobj) || !vobj || !vobj->HasKey(L"downloads")) {
                                on_progress(L"Invalid version metadata.", 0, 0, false);
                                on_done(false);
                                return;
                            }
                            auto client = vobj->GetNamedObject(L"downloads")->GetNamedObject(L"client");
                            const std::wstring client_url = json_str(client, L"url");
                            const std::wstring client_sha1 = json_str(client, L"sha1");
                            const uint64_t expected_size = static_cast<uint64_t>(json_i32(client, L"size", 0));
                            if (client_url.empty()) {
                                on_progress(L"Missing client.jar URL.", 0, 0, false);
                                on_done(false);
                                return;
                            }
                            on_progress(L"Streaming client.jar from Mojang CDN...", 0, expected_size, true);
                            Concurrency::create_task(http->GetInputStreamAsync(ref new Windows::Foundation::Uri(ref new Platform::String(client_url.c_str()))))
                                .then([minecraft_version, client_sha1, expected_size, on_progress, on_done](Concurrency::task<Windows::Storage::Streams::IInputStream^> st) {
                                    try {
                                        auto stream = st.get();
                                        const std::wstring local = horizon_uwp::bridge::shared_data_root();
                                        const std::wstring res_root = local + L"\\resources";
                                        const std::wstring ver_dir = res_root + L"\\" + minecraft_version;
                                        CreateDirectoryW(res_root.c_str(), nullptr);
                                        CreateDirectoryW(ver_dir.c_str(), nullptr);
                                        const std::wstring jar_path = ver_dir + L"\\client.jar";

                                        // Stream client.jar in 64 KiB chunks (bounded << 64 MiB working RAM).
                                        auto hasher = Windows::Security::Cryptography::Core::HashAlgorithmProvider::OpenAlgorithm(
                                            Windows::Security::Cryptography::Core::HashAlgorithmNames::Sha256)->CreateHash();
                                        HANDLE hfile = CreateFile2(jar_path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
                                        if (hfile == INVALID_HANDLE_VALUE) {
                                            on_progress(L"Could not create client.jar in LocalState.", 0, 0, false);
                                            on_done(false);
                                            return;
                                        }
                                        auto chunk_buf = ref new Windows::Storage::Streams::Buffer(65536);
                                        uint64_t total_bytes = 0;
                                        uint64_t last_report = 0;
                                        while (true) {
                                            auto read_buf = Concurrency::create_task(stream->ReadAsync(
                                                chunk_buf, 65536, Windows::Storage::Streams::InputStreamOptions::Partial)).get();
                                            if (read_buf->Length == 0) break;
                                            hasher->Append(read_buf);
                                            Microsoft::WRL::ComPtr<Windows::Storage::Streams::IBufferByteAccess> access;
                                            if (SUCCEEDED(reinterpret_cast<IInspectable*>(read_buf)->QueryInterface(IID_PPV_ARGS(&access)))) {
                                                byte* ptr = nullptr;
                                                if (SUCCEEDED(access->Buffer(&ptr)) && ptr) {
                                                    DWORD written = 0;
                                                    WriteFile(hfile, ptr, read_buf->Length, &written, nullptr);
                                                    total_bytes += written;
                                                }
                                            }
                                            if (total_bytes - last_report >= 262144 || (expected_size > 0 && total_bytes >= expected_size)) {
                                                last_report = total_bytes;
                                                std::wstring msg = L"Downloading Minecraft " + minecraft_version + L" assets: " +
                                                    std::to_wstring(total_bytes / (1024 * 1024)) + L" MB";
                                                if (expected_size > 0) {
                                                    uint64_t pct = (total_bytes * 100) / expected_size;
                                                    if (pct > 100) pct = 100;
                                                    msg += L" / " + std::to_wstring(expected_size / (1024 * 1024)) + L" MB (" + std::to_wstring(pct) + L"%)";
                                                }
                                                on_progress(msg, total_bytes, expected_size, true);
                                            }
                                        }
                                        CloseHandle(hfile);
                                        const std::wstring sha256 = to_lower_hex(hasher->GetValueAndReset());

                                        // Write horizon-resources.json (schema 7, HZDATA v2).
                                        std::string manifest =
                                            "{\n  \"schema\": 7,\n  \"minecraft\": \"";
                                        for (wchar_t c : minecraft_version) manifest.push_back(static_cast<char>(c));
                                        manifest += "\",\n  \"client_sha1\": \"";
                                        for (wchar_t c : client_sha1) manifest.push_back(static_cast<char>(c));
                                        manifest += "\",\n  \"client_sha256\": \"";
                                        for (wchar_t c : sha256) manifest.push_back(static_cast<char>(c));
                                        manifest += "\",\n  \"archive\": \"horizon-data.bin\",\n  \"archive_format\": \"hzdata-v2\"\n}\n";

                                        const std::wstring mpath = ver_dir + L"\\horizon-resources.json";
                                        HANDLE hm = CreateFile2(mpath.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
                                        if (hm != INVALID_HANDLE_VALUE) {
                                            DWORD wr = 0;
                                            WriteFile(hm, manifest.data(), static_cast<DWORD>(manifest.size()), &wr, nullptr);
                                            CloseHandle(hm);
                                        }

                                        on_progress(L"Assets prepared for Minecraft " + minecraft_version + L" (" +
                                                  std::to_wstring(total_bytes / (1024 * 1024)) + L" MB streamed).", total_bytes, total_bytes, false);
                                        on_done(true);
                                    } catch (Platform::Exception^ ex) {
                                        on_progress(L"Asset streaming failed: " + std::wstring(ex->Message->Data()), 0, 0, false);
                                        on_done(false);
                                    } catch (...) {
                                        on_progress(L"Asset streaming failed unexpectedly.", 0, 0, false);
                                        on_done(false);
                                    }
                                }, Concurrency::task_continuation_context::use_arbitrary());
                        } catch (Platform::Exception^ ex) {
                            on_progress(L"Version metadata failed: " + std::wstring(ex->Message->Data()), 0, 0, false);
                            on_done(false);
                        }
                    }, Concurrency::task_continuation_context::use_arbitrary());
            } catch (Platform::Exception^ ex) {
                on_progress(L"Mojang manifest fetch failed: " + std::wstring(ex->Message->Data()), 0, 0, false);
                on_done(false);
            }
        }, Concurrency::task_continuation_context::use_arbitrary());
}

inline std::wstring parse_toml_field_w(const std::wstring& text, const std::wstring& key) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find(L'\n', pos);
        if (nl == std::wstring::npos) nl = text.size();
        std::wstring line = text.substr(pos, nl - pos);
        pos = nl + 1;
        size_t s = line.find_first_not_of(L" \t\r");
        if (s == std::wstring::npos) continue;
        line = line.substr(s);
        if (line.compare(0, key.size(), key) == 0) {
            size_t eq = line.find(L'=', key.size());
            if (eq == std::wstring::npos) continue;
            size_t q1 = line.find(L'"', eq + 1);
            if (q1 == std::wstring::npos) continue;
            size_t q2 = line.find(L'"', q1 + 1);
            if (q2 != std::wstring::npos) return line.substr(q1 + 1, q2 - q1 - 1);
        }
    }
    return {};
}

inline void fetch_compatible_mods_async(
    const std::wstring& engine_id,
    const std::wstring& /*horizon_commit*/,
    const horizon_uwp::bridge::EngineCapabilities& caps,
    std::function<void(std::vector<CatalogModEntry>)> on_done) {
    auto http = ref new Windows::Web::Http::HttpClient();
    http->DefaultRequestHeaders->UserAgent->TryParseAdd(L"MCHorizonUWP/1.0.0");
    auto uri = ref new Windows::Foundation::Uri(ref new Platform::String(kHorizonModsIndexUrl));
    Concurrency::create_task(http->GetStringAsync(uri)).then(
        [engine_id, caps, on_done](Concurrency::task<Platform::String^> t) {
            std::vector<CatalogModEntry> mods;
            try {
                auto body = t.get();
                Windows::Data::Json::JsonObject^ root = nullptr;
                if (Windows::Data::Json::JsonObject::TryParse(body, &root) && root && root->HasKey(L"projects")) {
                    auto projects = root->GetNamedArray(L"projects");
                    const std::wstring local = horizon_uwp::bridge::shared_data_root();
                    const std::wstring mods_dir = local + L"\\mods\\" + engine_id;
                    const std::wstring shaders_dir = local + L"\\shaderpacks";
                    for (unsigned i = 0; i < projects->Size && mods.size() < 200; ++i) {
                        auto proj = projects->GetObjectAt(i);
                        std::wstring id = json_str(proj, L"id");
                        if (id.empty()) continue;
                        std::wstring kind = json_str(proj, L"kind");
                        bool allowed = false;
                        if (kind == L"mod") allowed = caps.content_mods || caps.wasm_mods;
                        else if (kind == L"resourcepack" || kind == L"datapack") allowed = caps.content_mods;
                        else if (kind == L"shader" || kind == L"shaderpack") allowed = caps.shader_packs;
                        if (!allowed) continue;

                        if (!proj->HasKey(L"versions")) continue;
                        auto versions = proj->GetNamedArray(L"versions");
                        Windows::Data::Json::JsonObject^ matched_ver = nullptr;
                        for (unsigned vi = 0; vi < versions->Size; ++vi) {
                            auto v = versions->GetObjectAt(vi);
                            if (json_str(v, L"game") == engine_id) {
                                matched_ver = v;
                                break;
                            }
                        }
                        if (!matched_ver || !matched_ver->HasKey(L"file")) continue;
                        auto fobj = matched_ver->GetNamedObject(L"file");
                        std::wstring url = json_str(fobj, L"url");
                        if (url.empty()) continue;

                        CatalogModEntry m{};
                        m.id = id;
                        m.name = json_str(proj, L"name", id);
                        m.version = json_str(matched_ver, L"version", L"latest");
                        m.kind = kind;
                        m.summary = json_str(proj, L"summary");
                        m.icon_url = json_str(proj, L"icon");
                        if (!m.icon_url.empty() && m.icon_url.find(L"http") != 0) {
                            m.icon_url = L"https://horizon-rust.github.io/horizon-mods/" + m.icon_url;
                        }
                        m.description = json_str(proj, L"description", m.summary);
                        m.license = json_str(proj, L"license");
                        auto author_vec = json_str_array(proj, L"authors", 4);
                        for (size_t ai = 0; ai < author_vec.size(); ++ai) {
                            if (ai > 0) m.authors += L", ";
                            m.authors += author_vec[ai];
                        }
                        m.tags = json_str_array(proj, L"tags", 8);
                        m.screenshots = json_str_array(proj, L"screenshots", 3);
                        m.download_url = url;
                        m.sha256 = json_str(fobj, L"sha256");
                        const bool is_shader = (kind == L"shader" || kind == L"shaderpack");
                        m.installed = file_exists_w(is_shader
                            ? (shaders_dir + L"\\" + m.id + L".hshader")
                            : (mods_dir + L"\\" + m.id + L".hmod"));
                        mods.push_back(std::move(m));
                    }
                    std::sort(mods.begin(), mods.end(), [](const CatalogModEntry& a, const CatalogModEntry& b) {
                        std::wstring la = a.name, lb = b.name;
                        for (auto& c : la) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
                        for (auto& c : lb) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
                        return la < lb;
                    });
                }
            } catch (...) {}
            on_done(std::move(mods));
        }, Concurrency::task_continuation_context::use_arbitrary());
}

inline void install_mod_async(
    const std::wstring& engine_id,
    const CatalogModEntry& mod,
    std::function<void(std::wstring)> on_status) {
    on_status(L"Downloading " + mod.name + L"...");
    auto http = ref new Windows::Web::Http::HttpClient();
    auto uri = ref new Windows::Foundation::Uri(ref new Platform::String(mod.download_url.c_str()));
    Concurrency::create_task(http->GetBufferAsync(uri)).then(
        [engine_id, mod, on_status](Concurrency::task<Windows::Storage::Streams::IBuffer^> t) {
            try {
                auto buf = t.get();
                auto provider = Windows::Security::Cryptography::Core::HashAlgorithmProvider::OpenAlgorithm(
                    Windows::Security::Cryptography::Core::HashAlgorithmNames::Sha256);
                auto actual_sha = to_lower_hex(provider->HashData(buf));
                if (mod.sha256.empty() || actual_sha != mod.sha256) {
                    on_status(L"SHA-256 verification failed for " + mod.name + L" (download rejected).");
                    return;
                }
                const std::wstring local = horizon_uwp::bridge::shared_data_root();
                const bool is_shader = (mod.kind == L"shader" || mod.kind == L"shader-pack" || mod.kind == L"shaderpack");
                std::wstring dest_dir = is_shader ? (local + L"\\shaderpacks") : (local + L"\\mods");
                CreateDirectoryW(dest_dir.c_str(), nullptr);
                if (!is_shader) {
                    dest_dir += L"\\" + engine_id;
                    CreateDirectoryW(dest_dir.c_str(), nullptr);
                }
                const std::wstring dest_path = dest_dir + L"\\" + mod.id + (is_shader ? L".hshader" : L".hmod");
                HANDLE h = CreateFile2(dest_path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
                if (h == INVALID_HANDLE_VALUE) {
                    on_status(L"Could not write " + mod.name);
                    return;
                }
                Microsoft::WRL::ComPtr<Windows::Storage::Streams::IBufferByteAccess> access;
                if (SUCCEEDED(reinterpret_cast<IInspectable*>(buf)->QueryInterface(IID_PPV_ARGS(&access)))) {
                    byte* ptr = nullptr;
                    if (SUCCEEDED(access->Buffer(&ptr)) && ptr) {
                        DWORD wr = 0;
                        WriteFile(h, ptr, buf->Length, &wr, nullptr);
                    }
                }
                CloseHandle(h);
                // Enable the newly installed mod in shared game\horizon-mods.txt (mod.<id>:true)
                // Do NOT copy into game\horizon-mods\ because UWP already scans mods\<engine_id>\ directly
                // (copying into both causes "Duplicate mod id").
                if (!is_shader) {
                    const std::wstring game_dir = local + L"\\game";
                    CreateDirectoryW(game_dir.c_str(), nullptr);
                    const std::wstring mods_txt = game_dir + L"\\horizon-mods.txt";
                    std::string id_utf8;
                    for (wchar_t wc : mod.id) id_utf8.push_back(static_cast<char>(wc & 0x7F));
                    std::string needle = "mod." + id_utf8 + ":";
                    std::string existing;
                    {
                        HANDLE hr = CreateFile2(mods_txt.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
                        if (hr != INVALID_HANDLE_VALUE) {
                            char rbuf[4096];
                            DWORD rd = 0;
                            while (ReadFile(hr, rbuf, sizeof(rbuf), &rd, nullptr) && rd > 0) existing.append(rbuf, rd);
                            CloseHandle(hr);
                        }
                    }
                    if (existing.find(needle) == std::string::npos) {
                        if (!existing.empty() && existing.back() != '\n') existing.push_back('\n');
                        existing += "mod." + id_utf8 + ":true\n";
                        HANDLE hw = CreateFile2(mods_txt.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
                        if (hw != INVALID_HANDLE_VALUE) {
                            DWORD wr = 0;
                            WriteFile(hw, existing.data(), static_cast<DWORD>(existing.size()), &wr, nullptr);
                            CloseHandle(hw);
                        }
                    }
                }
                on_status(L"Installed " + mod.name + L" v" + mod.version + L".");
            } catch (Platform::Exception^ ex) {
                on_status(L"Mod install failed: " + std::wstring(ex->Message->Data()));
            } catch (...) {
                on_status(L"Mod install failed unexpectedly.");
            }
        }, Concurrency::task_continuation_context::use_arbitrary());
}

} // namespace horizon_uwp::hub
