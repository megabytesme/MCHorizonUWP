// Native UWP XAML shell. Windows Mobile reuses the primary CoreWindow for the game.
#using <Microsoft.UI.Xaml.winmd>
#include <windows.h>
#include <collection.h>
#include <d3d11_1.h>
#include <dxgi1_4.h>
#include <ppltasks.h>
#include <windows.applicationmodel.h>
#include <windows.applicationmodel.activation.h>
#include <windows.applicationmodel.core.h>
#include <windows.data.json.h>
#include <windows.data.xml.dom.h>
#include <windows.devices.sensors.h>
#include <windows.foundation.metadata.h>
#include <windows.graphics.display.h>
#include <windows.graphics.imaging.h>
#include <windows.storage.h>
#include <windows.storage.streams.h>
#include <windows.system.profile.h>
#include <windows.system.threading.h>
#include <windows.security.credentials.h>
#ifdef HORIZON_UWP_MCP
#include <windows.security.cryptography.h>
#include "../../mcp/host/McpListener.h"
#include "McpStartupPolicy.h"
#include "McpLauncherJobs.h"
#include "McpScopedRendererUpdate.h"
#include "McpScopedLauncherJobs.h"
#include "McpScopedPlayJobs.h"
#endif
#include "McpPreparationFlow.h"
#include "McpPlayHandoff.h"
#include <windows.ui.h>
#include <windows.ui.core.h>
#include <windows.ui.text.h>
#include <windows.ui.viewmanagement.h>
#include <windows.ui.notifications.h>
#include <windows.ui.startscreen.h>
#include <windows.system.h>
#include <windows.ui.xaml.h>
#include <windows.ui.xaml.automation.h>
#include <windows.ui.xaml.input.h>
#include <windows.ui.xaml.automation.peers.h>
#include <windows.ui.xaml.automation.provider.h>
#include <windows.ui.xaml.controls.h>
#include <windows.ui.xaml.controls.primitives.h>
#include <windows.ui.xaml.documents.h>
#include <windows.ui.xaml.media.dxinterop.h>
#include <windows.ui.xaml.markup.h>
#include <windows.ui.xaml.media.h>
#include <windows.ui.xaml.media.imaging.h>
#include <windows.web.http.h>
#include <windows.web.http.filters.h>
#include <robuffer.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cwctype>
#include <cstring>
#include <mutex>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "../../host/Narrator.h"
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
#include "../../host/BridgeLoader.h"
#include "LauncherHub.h"
#endif

using namespace Windows::ApplicationModel::Activation;
using namespace Windows::ApplicationModel::Core;
using namespace Windows::Foundation;
using namespace Windows::Graphics::Display;
using namespace Windows::Graphics::Imaging;

using namespace Windows::Storage;
using namespace Windows::Storage::Streams;
using namespace Windows::UI::StartScreen;
using namespace Windows::Data::Json;
using namespace Windows::Data::Xml::Dom;
using namespace Windows::System::Threading;
using namespace Windows::Security::Credentials;
using namespace Windows::UI;
using namespace Windows::UI::Core;
using namespace Windows::UI::ViewManagement;
using namespace Windows::UI::Notifications;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Controls::Primitives;
using namespace Windows::UI::Xaml::Input;
using namespace Windows::UI::Xaml::Automation::Peers;
using namespace Windows::UI::Xaml::Automation::Provider;
using namespace Windows::UI::Xaml::Media;
using namespace Windows::UI::Xaml::Media::Imaging;
using namespace Windows::UI::Xaml::Documents;
using namespace Windows::Web::Http;
using namespace Windows::Web::Http::Filters;
using namespace Concurrency;
namespace muxc = Microsoft::UI::Xaml::Controls;

extern "C" void __cdecl horizon_uwp_attach_shell(CoreWindow^ window);
extern "C" void __cdecl horizon_uwp_open_game_view();
extern "C" void __cdecl horizon_uwp_trace_shell_event(const char* event);
#ifndef HORIZON_UWP_SHELL_PROBE
extern "C" int __cdecl horizon_uwp_cache_vanilla_icon();
#endif
extern "C" int __cdecl horizon_uwp_prepare(const uint16_t*, size_t);
extern "C" int __cdecl horizon_uwp_pick_files(const wchar_t*, size_t, unsigned);
extern "C" int __cdecl horizon_uwp_pick_save_folder(const wchar_t*, size_t, unsigned);
#ifndef HORIZON_UWP_SHELL_PROBE
extern "C" size_t __cdecl horizon_uwp_controller_test_read(unsigned char*, size_t);
extern "C" void __cdecl horizon_uwp_controller_test_stop();
extern "C" int32_t __cdecl horizon_uwp_controller_face_swap(const uint16_t*, size_t, int32_t);
extern "C" int32_t __cdecl horizon_uwp_telemetry_state(const uint16_t*, size_t, uint32_t*, int32_t*);
extern "C" int32_t __cdecl horizon_uwp_telemetry_save(const uint16_t*, size_t, uint32_t);
extern "C" int32_t __cdecl horizon_uwp_telemetry_delete(const uint16_t*, size_t);
extern "C" int32_t __cdecl horizon_uwp_bug_report_submit(
    const uint16_t*, size_t, const uint16_t*, size_t, const uint16_t*, size_t, int32_t);
extern "C" unsigned __cdecl horizon_uwp_controller_navigation_read();
extern "C" void __cdecl horizon_uwp_controller_navigation_stop();
#endif
extern "C" size_t __cdecl horizon_uwp_release_label(unsigned char*, size_t);
extern "C" size_t __cdecl horizon_uwp_upstream_release(unsigned char*, size_t);
extern "C" size_t __cdecl horizon_uwp_upstream_ref(unsigned char*, size_t);
extern "C" size_t __cdecl horizon_uwp_port_ref(unsigned char*, size_t);
extern "C" int __cdecl horizon_uwp_probe_renderer(void*, unsigned, unsigned, unsigned);
extern "C" ptrdiff_t __cdecl horizon_uwp_server_list_read(const uint16_t*, size_t, uint8_t*, size_t);
extern "C" int32_t __cdecl horizon_uwp_server_list_add(const uint16_t*, size_t, const uint8_t*, size_t, const uint8_t*, size_t);
extern "C" int32_t __cdecl horizon_uwp_server_list_remove(const uint16_t*, size_t, const uint8_t*, size_t);
extern "C" ptrdiff_t __cdecl horizon_uwp_server_icon_read(const uint16_t*, size_t, const uint8_t*, size_t, uint8_t*, size_t);
extern "C" ptrdiff_t __cdecl horizon_uwp_server_status(const uint8_t*, size_t, uint8_t*, size_t);
extern "C" ptrdiff_t __cdecl horizon_uwp_world_summary(const uint16_t*, size_t, uint8_t*, size_t);
extern "C" int32_t __cdecl horizon_uwp_dispatch_ui_sync(void(__cdecl*)(void*), void*);
extern "C" void __cdecl horizon_uwp_register_game_surface(void*);
#ifdef HORIZON_UWP_MCP
extern "C" int __cdecl horizon_vault_get(const unsigned char*, size_t, unsigned char**, size_t*);
extern "C" void __cdecl horizon_vault_free(void*, size_t);
extern "C" void __cdecl horizon_uwp_mcp_connection(void*, void*, horizon_mcp_read_fn, horizon_mcp_write_fn);
extern "C" void __cdecl horizon_uwp_mcp_revoke();
extern "C" void __cdecl horizon_uwp_mcp_activate();
extern "C" int32_t __cdecl horizon_uwp_mcp_oauth_ready();
extern "C" int32_t __cdecl horizon_uwp_mcp_register_ui_thread();
extern "C" int32_t __cdecl horizon_uwp_mcp_prepare_settings(const uint16_t*, size_t);
extern "C" int32_t __cdecl horizon_uwp_mcp_revoke_checked();
extern "C" int32_t __cdecl horizon_uwp_mcp_game_quiescent();
extern "C" void __cdecl horizon_uwp_mcp_close_fast();
extern "C" int32_t __cdecl horizon_uwp_mcp_scoped_mode();
extern "C" int32_t __cdecl horizon_uwp_mcp_scoped_active();
extern "C" int32_t __cdecl horizon_uwp_mcp_prepare_activation(const uint16_t*, size_t, void**);
extern "C" int32_t __cdecl horizon_uwp_mcp_activate_checked(void*);
extern "C" void __cdecl horizon_uwp_mcp_discard_activation(void*);
extern "C" int __cdecl horizon_uwp_mcp_destructive_begin(void**);
extern "C" int __cdecl horizon_uwp_mcp_destructive_ready(const void*);
extern "C" void __cdecl horizon_uwp_mcp_destructive_end(void*,int);
extern "C" int __cdecl horizon_auth_state_lease_held();
extern "C" int __cdecl horizon_mcp_enrollment_prepare();
extern "C" int __cdecl horizon_mcp_enrollment_pending();
extern "C" int __cdecl horizon_mcp_enrollment_ready();
extern "C" int __cdecl horizon_mcp_enrollment_process();
#endif
#if defined(HORIZON_UWP_NATIVE_D3D11) || defined(HORIZON_UWP_ANGLE) || defined(HORIZON_UWP_DX12) || defined(HORIZON_UWP_WGPU_D3D11)
#define HORIZON_UWP_HAS_SWAPCHAIN_PANEL 1
#endif
#ifdef HORIZON_UWP_HAS_SWAPCHAIN_PANEL
extern "C" void* __cdecl horizon_uwp_acquire_game_swapchain_panel();
extern "C" void __cdecl horizon_uwp_release_game_swapchain_panel(void*);
#endif
#ifdef HORIZON_UWP_TOUCH_MOD
extern "C" int __cdecl horizon_uwp_gyro_available();
extern "C" void __cdecl horizon_uwp_gyro_set_orientation(int);
#endif

namespace {
#ifdef HORIZON_UWP_MCP
void mcp_launcher_set_authority(bool enabled);
bool mcp_launcher_try_close();
bool mcp_lifecycle_wants_start();
std::shared_ptr<std::atomic<bool>> cancel_preparation_ui();
void finish_destructive_process(std::shared_ptr<void> intent_owner);
struct McpDestructiveOwner {
    void* intent=nullptr;
    std::atomic<int> result{0};
    ~McpDestructiveOwner() {horizon_uwp_mcp_destructive_end(intent,result.load());}
};
struct McpDestructive {
    std::shared_ptr<McpDestructiveOwner> owner;
    std::shared_ptr<std::atomic<bool>> ui;
    DWORD worker=0;
    bool begin() {
        if (horizon_uwp_mcp_scoped_mode() && horizon_mcp_preparation::current) return false;
        worker=GetCurrentThreadId();
        owner=std::make_shared<McpDestructiveOwner>();
        if (horizon_uwp_mcp_destructive_begin(&owner->intent)!=1) return false;
        if (!horizon_uwp_mcp_scoped_mode()) return true;
        ui=cancel_preparation_ui(); return bool(ui);
    }
    bool wait() {
        if (!horizon_uwp_mcp_scoped_mode()) return true;
        if (!owner || !owner->intent || GetCurrentThreadId()!=worker) return false;
        const auto deadline=GetTickCount64()+2000;
        do {
            if (ui && ui->load(std::memory_order_acquire) && horizon_uwp_mcp_destructive_ready(owner->intent)==1) return true;
            Sleep(2);
        } while (GetTickCount64()<deadline);
        return false;
    }
};
struct McpActivation {
    void* ticket = nullptr;
    McpActivation() = default;
    McpActivation(const McpActivation&) = delete;
    McpActivation& operator=(const McpActivation&) = delete;
    ~McpActivation() { horizon_uwp_mcp_discard_activation(ticket); }
    int prepare(Platform::String^ root) { return horizon_uwp_mcp_prepare_activation(reinterpret_cast<const uint16_t*>(root->Data()), root->Length(), &ticket); }
    int activate() { auto owned = ticket; ticket = nullptr; return horizon_uwp_mcp_activate_checked(owned); }
};
// Credential Locker is the authority for both enabling the listener and its
// identity. Missing or invalid provisioning must never expose an endpoint.
struct McpSecret {
    std::vector<unsigned char> bytes;
    ~McpSecret() { if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size()); }
};

int mcp_read_secret_status(const char* key, McpSecret& value) {
    unsigned char* raw = nullptr;
    size_t length = 0;
    const int status = horizon_vault_get(reinterpret_cast<const unsigned char*>(key), strlen(key), &raw, &length);
    if (status != 0 || !raw || !length || length > 65536) {
        if (raw) horizon_vault_free(raw, length);
        return status == 1 && !raw && !length ? 1 : -1;
    }
    try { value.bytes.assign(raw, raw + length); }
    catch (...) { horizon_vault_free(raw, length); throw; }
    horizon_vault_free(raw, length);
    return 0;
}
bool mcp_read_secret(const char* key, McpSecret& value) { return mcp_read_secret_status(key, value) == 0; }

bool mcp_decode_der(const McpSecret& encoded, McpSecret& decoded) {
    struct WipedText {
        std::wstring value;
        ~WipedText() { if (!value.empty()) SecureZeroMemory(&value[0], value.size() * sizeof(wchar_t)); }
    } text;
    auto& base64 = text.value;
    base64.reserve(encoded.bytes.size());
    for (auto ch : encoded.bytes) {
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
              (ch >= '0' && ch <= '9') || ch == '+' || ch == '/' || ch == '=')) return false;
        base64.push_back(static_cast<wchar_t>(ch));
    }
    try {
        auto buffer = Windows::Security::Cryptography::CryptographicBuffer::DecodeFromBase64String(
            ref new Platform::String(base64.data(), static_cast<unsigned>(base64.size())));
        auto reader = DataReader::FromBuffer(buffer);
        auto bytes = ref new Platform::Array<unsigned char>(buffer->Length);
        reader->ReadBytes(bytes);
        decoded.bytes.assign(bytes->Data, bytes->Data + bytes->Length);
        if (bytes->Length) SecureZeroMemory(bytes->Data, bytes->Length);
        return !decoded.bytes.empty();
    } catch (...) {
        return false;
    }
}

bool start_mcp_from_vault() {
    // Worker-only. Use the same explicit game settings directory passed to
    // horizon_uwp_prepare, before any listener can accept scoped clients.
    try {
        auto settings_local = ApplicationData::Current->LocalFolder->Path;
        auto settings_game = Platform::String::Concat(settings_local, L"\\game");
        McpActivation activation;
        if (activation.prepare(settings_game) != 1) return false;
        McpSecret address, port, cert64, key64, bearer, cert, key;
        if (!mcp_read_secret("mcp.listen.address.v1", address) ||
            !mcp_read_secret("mcp.listen.port.v1", port) ||
            !mcp_read_secret("mcp.tls.cert.v1", cert64) ||
            !mcp_read_secret("mcp.tls.key.v1", key64)) {
            horizon_uwp_trace_shell_event("MCP disabled: protected configuration unavailable");
            return false;
        }
        unsigned port_number = 0;
        for (auto ch : port.bytes) {
            if (ch < '0' || ch > '9' || port_number > 6553) return false;
            port_number = port_number * 10 + ch - '0';
        }
        if (!port_number || port_number > 65535 || !mcp_decode_der(cert64, cert) || !mcp_decode_der(key64, key)) return false;
        std::string bind_address(address.bytes.begin(), address.bytes.end());
        if (bind_address.find('\0') != std::string::npos) return false;
        const auto bearer_status = mcp_read_secret_status("mcp.pc.bearer.v1", bearer);
        const bool bearer_valid = bearer_status == 0 && bearer.bytes.size() == 64 &&
            std::all_of(bearer.bytes.begin(), bearer.bytes.end(), [](unsigned char ch) {
                return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
            });
        const auto credential_state = bearer_status == 1 ? McpCredentialState::Absent :
            bearer_status != 0 ? McpCredentialState::StoreError :
            bearer_valid ? McpCredentialState::Valid : McpCredentialState::Invalid;
        const auto decision = mcp_startup_decision(credential_state);
        if (decision == McpStartupDecision::Reject) return false;
        // OAuth-only startup must arm the session guard and validate the exact
        // protected policy, issuer and trust before any socket becomes live.
        const bool oauth_only = decision == McpStartupDecision::CheckOAuth;
        if (oauth_only && !mcp_oauth_authorized(horizon_uwp_mcp_oauth_ready())) return false;
        const int result = horizon_mcp_listener_start(bind_address.c_str(), static_cast<uint16_t>(port_number),
            cert.bytes.data(), cert.bytes.size(), key.bytes.data(), key.bytes.size(),
            horizon_uwp_mcp_connection, nullptr);
        if (result == 0) {
            if (!mcp_lifecycle_wants_start()) { horizon_uwp_mcp_close_fast(); horizon_mcp_listener_stop(); (void)horizon_uwp_mcp_revoke_checked(); return false; }
            mcp_launcher_set_authority(true);
            if (activation.activate() != 1) {
                horizon_uwp_mcp_close_fast(); mcp_launcher_set_authority(false);
                horizon_mcp_listener_stop(); (void)horizon_uwp_mcp_revoke_checked(); return false;
            }
        }
        else if (oauth_only) horizon_uwp_mcp_revoke();
        horizon_uwp_trace_shell_event(result == 0 ? "MCP listener started" : "MCP listener start failed");
        return result == 0;
    } catch (...) { horizon_uwp_trace_shell_event("MCP protected configuration failed"); return false; }
}

std::mutex mcp_lifecycle_mutex;
std::atomic<bool> mcp_desired{false};
std::atomic<bool> mcp_closed{false};
std::atomic<bool> mcp_poll_queued{false};
bool mcp_started = false; // guarded by mcp_lifecycle_mutex
bool mcp_enrollment_ready = false;
bool mcp_enrollment_waiting_game = false; // worker lifecycle mutex only
ThreadPoolTimer^ mcp_enrollment_timer;
bool mcp_lifecycle_wants_start() { return mcp_desired.load() && !mcp_closed.load(); }

// Caller owns lifecycle mutex and is a worker. Scoped fast-close must precede
// listener stop; stop interrupts sockets and releases TLS completion owners.
// Checked revoke then marks/invalidate/drains storage and exact captured gates.
bool stop_mcp_on_worker() {
    const bool scoped = horizon_uwp_mcp_scoped_mode() != 0;
    horizon_uwp_mcp_close_fast();
    const bool legacy_quiesced = scoped ? mcp_launcher_try_close() : (mcp_launcher_set_authority(false), true);
    if (scoped && mcp_started) { horizon_mcp_listener_stop(); mcp_started = false; }
    const bool stopped = horizon_uwp_mcp_revoke_checked() == 1 && legacy_quiesced;
    if (!scoped && mcp_started) { horizon_mcp_listener_stop(); mcp_started = false; }
    if (!stopped) {
        mcp_closed.store(true);
        horizon_uwp_trace_shell_event("MCP shutdown unconfirmed: restart required; authorization data retained");
    }
    return stopped;
}
bool mcp_settings_allowed_on_worker() {
    if (!horizon_uwp_mcp_scoped_mode()) return true;
    if (horizon_uwp_mcp_preparation_closed()) return false;
    try {
        auto local = ApplicationData::Current->LocalFolder->Path;
        auto root = Platform::String::Concat(local, L"\\game");
        return horizon_uwp_mcp_prepare_settings(reinterpret_cast<const uint16_t*>(root->Data()), root->Length()) == 1;
    } catch (...) { horizon_uwp_mcp_close_fast(); return false; }
}

// Both bind and stop may block on I/O or workers. Serialize them away from the
// XAML thread and reconcile the latest lifecycle state after every transition.
void schedule_mcp_lifecycle(bool desired, Windows::ApplicationModel::SuspendingDeferral^ deferral = nullptr, bool poll = false) {
    if (!poll) {
        mcp_desired.store(desired && !mcp_closed.load());
        if (!desired) horizon_uwp_mcp_close_fast();
    }
    else if (mcp_poll_queued.exchange(true)) return;
    try {
        ThreadPool::RunAsync(ref new WorkItemHandler([deferral, poll](IAsyncAction^) {
            try {
                std::lock_guard<std::mutex> guard(mcp_lifecycle_mutex);
                const bool scoped = horizon_uwp_mcp_scoped_mode() != 0;
                const bool settings_allowed = mcp_settings_allowed_on_worker();
                if (scoped && mcp_started && (!settings_allowed || !horizon_uwp_mcp_scoped_active())) (void)stop_mcp_on_worker();
                if (mcp_lifecycle_wants_start()) {
                    bool enrollment_processed = false;
                    if (!mcp_enrollment_ready) mcp_enrollment_ready = horizon_mcp_enrollment_prepare() == 0;
                    if (mcp_enrollment_ready && horizon_mcp_enrollment_pending()) {
                        McpDestructive destructive;
                        const bool intent=destructive.begin();
                        const bool quiesced = intent && (mcp_enrollment_waiting_game || stop_mcp_on_worker());
                        const bool ready=quiesced && destructive.wait();
                        mcp_enrollment_waiting_game = intent && !ready;
                        if (ready) {
                            destructive.owner->result.store(-1); // uncertain until native commit confirms
                            const auto result = horizon_mcp_enrollment_process();
                            if (result==1 || result==2) destructive.owner->result.store(1);
                            mcp_enrollment_ready = horizon_mcp_enrollment_ready() != 0;
                            enrollment_processed = true;
                            horizon_uwp_trace_shell_event(result == 1 ? "MCP authorization imported" :
                                result == 2 ? "MCP authorization revoked" : "MCP enrollment rejected");
                            if (scoped) {
                                mcp_closed.store(true);mcp_desired.store(false);
                                finish_destructive_process(destructive.owner);
                            }
                        } else horizon_uwp_trace_shell_event("MCP enrollment pending: execution has not confirmed quiescence");
                    } else mcp_enrollment_waiting_game = false;
                    if (!mcp_started && settings_allowed && !mcp_enrollment_waiting_game && (!scoped || !horizon_uwp_mcp_preparation_closed()) && mcp_lifecycle_wants_start() && (!poll || enrollment_processed || scoped)) mcp_started = start_mcp_from_vault();
                } else {
                    if (!scoped || mcp_started) {
                        (void)stop_mcp_on_worker();
                        horizon_uwp_trace_shell_event("MCP listener stopped");
                    }
                }
            } catch (...) {
                if (horizon_uwp_mcp_scoped_mode()) {
                    horizon_uwp_mcp_close_fast();
                    try { (void)stop_mcp_on_worker(); } catch (...) { mcp_closed.store(true); }
                }
                horizon_uwp_trace_shell_event("MCP lifecycle operation failed");
            }
            if (poll) mcp_poll_queued.store(false);
            if (deferral) deferral->Complete();
        }));
    } catch (...) {
        if (poll) mcp_poll_queued.store(false);
        if (deferral) deferral->Complete();
        horizon_uwp_trace_shell_event("MCP lifecycle scheduling failed");
    }
}
#endif
char last_shell_stage[128] = "process startup";
constexpr double custom_title_bar_height = 32.0;

void trace_platform_error(const char* stage, Platform::Exception^ error) {
    try {
        char detail[512] = {};
        if (error && error->Message) {
            WideCharToMultiByte(CP_UTF8, 0, error->Message->Data(), -1,
                detail, static_cast<int>(sizeof(detail)), nullptr, nullptr);
        }
        char event[768];
        sprintf_s(event, sizeof(event), "%s at %s: HRESULT 0x%08X; %s",
            stage, last_shell_stage, error ? static_cast<unsigned>(error->HResult) : 0u,
            detail[0] ? detail : "no error message");
        horizon_uwp_trace_shell_event(event);
    } catch (...) {}
}

void probe_stage(const wchar_t* value) {
    try {
        WideCharToMultiByte(CP_UTF8, 0, value, -1, last_shell_stage,
            static_cast<int>(sizeof(last_shell_stage)), nullptr, nullptr);
        horizon_uwp_trace_shell_event(last_shell_stage);
#ifdef HORIZON_UWP_SHELL_PROBE
        auto base = ApplicationData::Current->LocalFolder->Path;
        auto path = Platform::String::Concat(base, L"\\shell-stage.txt");
        HANDLE h = CreateFile2(path->Data(), GENERIC_WRITE, FILE_SHARE_READ, CREATE_ALWAYS, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(h, value, static_cast<DWORD>(wcslen(value) * sizeof(wchar_t)), &written, nullptr);
            CloseHandle(h);
        }
#endif
    } catch (...) {}
}
#define PROBE_STAGE(value) probe_stage(value)
std::atomic<int> choice{-1};
std::atomic<unsigned> prompt_generation{0};
std::mutex prompt_choice_mutex;
#ifdef HORIZON_UWP_MCP
McpPlayHandoff mcp_play_handoff;
#endif
std::atomic<unsigned> skin_generation{0};
CoreDispatcher^ dispatcher;
struct ViewColor {
    int32_t kind = -1;
    float white = 0;
    float peak = 0;
    float minimum = 0;
};
std::mutex view_color_mutex;
ViewColor view_color;

float valid_nits(float nits) {
    return std::isfinite(nits) && nits >= 0 ? nits : 0;
}

void update_view_color(DisplayInformation^ display) {
    ViewColor next;
    try {
        auto info = display->GetAdvancedColorInfo();
        if (info) {
            next.kind = static_cast<int32_t>(info->CurrentAdvancedColorKind);
            next.white = valid_nits(info->SdrWhiteLevelInNits);
            next.peak = valid_nits(info->MaxLuminanceInNits);
            next.minimum = valid_nits(info->MinLuminanceInNits);
        }
    } catch (Platform::Exception^) { next = {}; }
    std::lock_guard<std::mutex> lock(view_color_mutex);
    view_color = next;
}

// DisplayInformation belongs to the window's apartment. The render worker reads
// only the cached values, including while the XAML dispatcher is suspended.
void watch_view_color(Window^ window) {
    using Windows::Foundation::Metadata::ApiInformation;
    try {
        if (!ApiInformation::IsMethodPresent(L"Windows.Graphics.Display.DisplayInformation", L"GetAdvancedColorInfo") ||
            !ApiInformation::IsEventPresent(L"Windows.Graphics.Display.DisplayInformation", L"AdvancedColorInfoChanged")) {
            horizon_uwp_trace_shell_event("Advanced Color unavailable for this Windows view");
            return;
        }
        auto display = DisplayInformation::GetForCurrentView();
        display->AdvancedColorInfoChanged += ref new TypedEventHandler<DisplayInformation^, Platform::Object^>(
            [](DisplayInformation^ sender, Platform::Object^) { update_view_color(sender); });
        window->VisibilityChanged += ref new WindowVisibilityChangedEventHandler(
            [display](Platform::Object^, VisibilityChangedEventArgs^ args) {
                if (args->Visible) update_view_color(display);
            });
        update_view_color(display);
    } catch (Platform::Exception^ error) {
        trace_platform_error("Advanced Color query registration", error);
    }
}

Page^ page;
Grid^ shell_root;
Grid^ app_title_bar;
FrameworkElement^ launcher_content;
Grid^ game_loading_overlay;
ProgressRing^ game_loading_spinner;
// UI-thread state belongs to a Play session, not a swap-chain size/orientation.
bool game_view_active = false;
bool game_frame_visible = false;
ColumnDefinition^ title_bar_left_padding;
ColumnDefinition^ title_bar_right_padding;
ContentControl^ content;
#ifdef HORIZON_UWP_MCP
// These references belong to the currently installed home view, on the UI thread.
TextBlock^ mcp_home_renderer_status;
AppBarButton^ mcp_home_start_button;
#endif
#ifdef HORIZON_UWP_HAS_SWAPCHAIN_PANEL
SwapChainPanel^ game_surface;
HRESULT detach_game_swapchain() {
    if (!game_surface) return S_OK;
    Microsoft::WRL::ComPtr<ISwapChainPanelNative> panel;
    const HRESULT query = reinterpret_cast<IUnknown*>(game_surface)->QueryInterface(IID_PPV_ARGS(&panel));
    if (FAILED(query)) return query;
    return panel->SetSwapChain(nullptr);
}
extern "C" void __cdecl horizon_uwp_set_game_surface_metrics(
    uint32_t width, uint32_t height, double scale_x, double scale_y, double input_origin_y);
extern "C" void __cdecl horizon_uwp_set_game_surface_active(int active);
#ifdef HORIZON_UWP_DISPLAY_DIAGNOSTICS
extern "C" void __cdecl horizon_uwp_trace_game_surface(
    double actual_width, double actual_height, double scale_x, double scale_y,
    uint32_t pixel_width, uint32_t pixel_height);
extern "C" void __cdecl horizon_uwp_trace_game_swapchain(uint32_t width, uint32_t height);
#endif

void update_game_surface_metrics() {
    if (!game_surface) return;
    const double scale_x = game_surface->CompositionScaleX;
    const double scale_y = game_surface->CompositionScaleY;
    const double pixel_width = game_surface->ActualWidth * scale_x;
    const double pixel_height = game_surface->ActualHeight * scale_y;
    if (!std::isfinite(pixel_width) || !std::isfinite(pixel_height) ||
        !std::isfinite(scale_x) || !std::isfinite(scale_y) ||
        pixel_width < 1.0 || pixel_height < 1.0 || scale_x <= 0.0 || scale_y <= 0.0)
        return;
#ifdef HORIZON_UWP_DISPLAY_DIAGNOSTICS
    horizon_uwp_trace_game_surface(
        game_surface->ActualWidth, game_surface->ActualHeight, scale_x, scale_y,
        static_cast<uint32_t>(std::ceil(pixel_width)),
        static_cast<uint32_t>(std::ceil(pixel_height)));
#endif
    horizon_uwp_set_game_surface_metrics(
        static_cast<uint32_t>(std::ceil(pixel_width)),
        static_cast<uint32_t>(std::ceil(pixel_height)), scale_x, scale_y,
        game_surface->Margin.Top * scale_y);
}
#endif
muxc::NavigationView^ navigation;
muxc::NavigationViewItem^ profile_navigation;
muxc::NavigationViewItem^ servers_navigation;
muxc::NavigationViewItem^ saves_navigation;
muxc::NavigationViewItem^ mods_navigation;
muxc::NavigationViewItem^ home_navigation;
Flyout^ profile_flyout;
bool profile_flyout_open = false;
Button^ fallback_profile;
ContentDialog^ active_dialog;
#ifndef HORIZON_UWP_SHELL_PROBE
ContentDialog^ controller_test_dialog;
ScrollViewer^ controller_test_scroll;
ScrollViewer^ controller_page_scroll;
DispatcherTimer^ controller_navigation_timer;
bool controller_navigation_sounds = true;
bool controller_is_last_input = false;
bool controller_face_buttons_swapped = false;
ULONGLONG controller_test_standard_east_since = 0;

int read_controller_face_swap() {
    auto game_path = Platform::String::Concat(ApplicationData::Current->LocalFolder->Path, L"\\game");
    const auto value = horizon_uwp_controller_face_swap(
        reinterpret_cast<const uint16_t*>(game_path->Data()), game_path->Length(), -1);
    if (value >= 0) controller_face_buttons_swapped = value != 0;
    return value;
}

// These are XAML control sounds, separate from Minecraft's in-game audio.
void update_controller_sounds() {
    ElementSoundPlayer::State = controller_navigation_sounds && controller_is_last_input
        ? ElementSoundPlayerState::On : ElementSoundPlayerState::Off;
}

void set_controller_last_input(bool controller) {
    if (controller_is_last_input == controller) return;
    controller_is_last_input = controller;
    update_controller_sounds();
}
#endif
int dialog_result = -1;
Platform::String^ profile = L"Profile";
ImageSource^ profile_skin;
Platform::String^ account_labels;
std::string offline_input;
TextBox^ offline_name_box;
Platform::String^ prompt_text = L"";
unsigned prompt_kind = 0;
unsigned displayed_generation = 0;
#ifdef HORIZON_UWP_MCP
unsigned mcp_account_option_count = 0;
std::vector<std::wstring> mcp_account_options;
#endif
char page_switch_error[256] = {};
constexpr unsigned kRendererCount = 4;
bool renderer_known = false;
bool renderer_available = false;
bool renderer_availability[kRendererCount] = {};
std::atomic<unsigned> selected_renderer{0};
std::wstring selected_d3d11_fl = L"auto";
Platform::String^ renderer_failure;

void apply_d3d11_feature_level_env(const std::wstring& fl) {
    selected_d3d11_fl = fl.empty() ? L"auto" : fl;
    if (selected_d3d11_fl == L"auto") {
        _wputenv_s(L"HORIZON_DX11_FEATURE_LEVEL", L"");
        _wputenv_s(L"WGPU_DX11_FEATURE_LEVEL", L"");
    } else {
        _wputenv_s(L"HORIZON_DX11_FEATURE_LEVEL", selected_d3d11_fl.c_str());
        _wputenv_s(L"WGPU_DX11_FEATURE_LEVEL", selected_d3d11_fl.c_str());
    }
}

void save_shared_setting_text(const wchar_t* filename, const std::wstring& value) {
    try {
        const std::wstring root = horizon_uwp::bridge::shared_data_root();
        if (root.empty()) return;
        const std::wstring path = root + L"\\" + filename;
        HANDLE h = CreateFile2(path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            std::string utf8;
            for (wchar_t ch : value) if (ch < 128) utf8.push_back(static_cast<char>(ch));
            DWORD wr = 0;
            WriteFile(h, utf8.data(), static_cast<DWORD>(utf8.size()), &wr, nullptr);
            CloseHandle(h);
        }
    } catch (...) {}
}

std::wstring load_shared_setting_text(const wchar_t* filename) {
    try {
        const std::wstring root = horizon_uwp::bridge::shared_data_root();
        if (root.empty()) return {};
        const std::wstring path = root + L"\\" + filename;
        HANDLE h = CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, nullptr);
        if (h == INVALID_HANDLE_VALUE) return {};
        char buf[64] = {};
        DWORD rd = 0;
        const BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &rd, nullptr);
        CloseHandle(h);
        if (!ok || rd == 0) return {};
        std::wstring out;
        for (DWORD i = 0; i < rd; ++i) {
            if (buf[i] != '\r' && buf[i] != '\n' && buf[i] != ' ') out.push_back(static_cast<wchar_t>(buf[i]));
        }
        return out;
    } catch (...) { return {}; }
}
TextBlock^ renderer_status;
#ifdef HORIZON_UWP_TOUCH_MOD
std::mutex gyro_settings_mutex;
bool gyro_supported = false;
bool gyro_enabled = false;
double gyro_sensitivity = 1.0;
double touch_sensitivity = 1.0;
double touch_control_scale = 1.0;
#endif

struct NativeRendererProbe {
    HRESULT result;
    D3D_FEATURE_LEVEL selected;
};

NativeRendererProbe probe_native_renderer() {
    const D3D_FEATURE_LEVEL requested[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
        D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1,
    };
    D3D_FEATURE_LEVEL selected = static_cast<D3D_FEATURE_LEVEL>(0);
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, requested, ARRAYSIZE(requested), D3D11_SDK_VERSION,
        &device, &selected, &context);
    if (FAILED(result)) {
        // Retry without 11_1 for older D3D11 runtimes.
        result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, requested + 1, ARRAYSIZE(requested) - 1, D3D11_SDK_VERSION,
            &device, &selected, &context);
    }
    // This probes device support only. The game uses a XAML composition panel.
    return { result, selected };
}

// The native renderer deliberately requests 9_1 for compatibility. Probe
// separately so diagnostics report what the device can actually support.
void trace_hardware_feature_level() {
    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
        D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1,
    };
    D3D_FEATURE_LEVEL selected = static_cast<D3D_FEATURE_LEVEL>(0);
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
        &device, &selected, &context);
    char event[120];
    sprintf_s(event, "D3D11 hardware feature level 0x%04X (HRESULT 0x%08X)",
        static_cast<unsigned>(selected), static_cast<unsigned>(result));
    horizon_uwp_trace_shell_event(event);
}
enum class AppAppearance { Automatic, Windows10, Windows10Fluent, Windows11SunValley };
AppAppearance selected_appearance = AppAppearance::Automatic;
AppAppearance startup_appearance = AppAppearance::Automatic;
bool show_settings = false;
bool show_logs = false;
bool show_news = false;
bool show_servers = false;
bool show_saves = false;
bool show_mods = false;
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
horizon_uwp::hub::ReleasesCatalog hub_catalog = horizon_uwp::hub::builtin_default_catalog();
bool hub_catalog_fetched = false;
bool hub_launcher_update_dismissed = false;
std::vector<horizon_uwp::hub::CatalogModEntry> hub_mods;
bool hub_mods_loaded = false;
std::wstring hub_status_banner;
std::wstring hub_mods_search;
int hub_mods_filter = 0; // 0=All, 1=Mods, 2=Resource/Data Packs, 3=Shaders, 4=Installed
bool hub_progress_active = false;
std::wstring hub_download_title;
uint64_t hub_progress_received = 0;
uint64_t hub_progress_total = 0;
std::wstring pending_protocol_action;
TextBlock^ hub_status_text_block;
ProgressBar^ hub_progress_bar;
#endif
bool has_winui = false;
std::atomic<bool> update_checks_enabled{true};
Platform::String^ update_notice_text;
std::atomic<int> game_exit_behavior{0};
bool supports_game_restart() {
#if defined(_M_ARM)
    return false;
#else
    return Windows::Foundation::Metadata::ApiInformation::IsMethodPresent(
        L"Windows.ApplicationModel.Core.CoreApplication", L"RequestRestartAsync");
#endif
}
unsigned profile_kind = 0;
unsigned live_tile_options = 7;
bool tile_skin_available = false;
struct SavedServer { std::wstring name; std::wstring address; };
std::wstring vanilla_unknown_icon;
std::wstring server_fallback_icon() { return vanilla_unknown_icon.empty() ? L"ms-appx:///Assets/ServerPlaceholder.png" : vanilla_unknown_icon; }
std::wstring world_fallback_icon() { return vanilla_unknown_icon.empty() ? L"ms-appx:///Assets/WorldPlaceholder.png" : vanilla_unknown_icon; }
struct ServerDetails { std::wstring motd; std::wstring players; std::wstring image = server_fallback_icon(); bool online = false; bool pending = false; ULONGLONG checked = 0; };
struct ServerView { TextBlock^ motd; TextBlock^ players; Image^ image; Image^ placeholder; };
std::vector<SavedServer> server_entries;
std::map<std::wstring, ServerDetails> server_details;
std::map<std::wstring, ServerView> server_views;
std::atomic<unsigned> tile_generation{0};
std::wstring quick_connect_address;
std::wstring quick_play_world;
std::wstring pending_tile_launch;
bool quick_benchmark = false;
uint32_t telemetry_dialog_mask = 0;
UISettings^ ui_settings;
AccessibilitySettings^ accessibility;

void refresh();
Button^ action_button(Platform::String^ label, RoutedEventHandler^ handler);
void update_navigation_surface(DependencyObject^ node);
void update_profile_navigation();
Platform::String^ decode(const unsigned char* bytes, size_t length);
void update_live_tile();
void persist_tile_skin(WriteableBitmap^ image, unsigned generation);
void clear_tile_skin();
void request_server_status(const std::wstring& address);
void try_pending_tile_launch(unsigned generation);
void show_message(Platform::String^ title, Platform::String^ message);
void update_server_secondary_tile(const SavedServer& server, const ServerDetails& details);
std::wstring secondary_tile_id(const std::wstring& kind, const std::wstring& target);

Platform::String^ installed_release() {
    unsigned char buffer[256];
    const auto length = horizon_uwp_release_label(buffer, sizeof(buffer));
    return length && length <= sizeof(buffer) ? decode(buffer, length) : ref new Platform::String(L"Horizon");
}

bool renderer_packaged(unsigned renderer) {
    switch (renderer) {
        case 0:
#ifdef HORIZON_UWP_NATIVE_D3D11
            return true;
#else
            return false;
#endif
        case 1:
#ifdef HORIZON_UWP_ANGLE
            return true;
#else
            return false;
#endif
        case 2:
#ifdef HORIZON_UWP_DX12
            return true;
#else
            return false;
#endif
        case 3:
#ifdef HORIZON_UWP_WGPU_D3D11
            return true;
#else
            return false;
#endif
        default: return false;
    }
}
Platform::String^ renderer_label(unsigned renderer) {
    switch (renderer) {
        case 0: return L"Direct3D 11 (native, feature level 9_1)";
        case 1: return L"ANGLE (OpenGL ES 3.0)";
        case 2: return L"Direct3D 12";
        case 3: return L"Direct3D 11 (wgpu)";
        default: return L"Unknown renderer";
    }
}
unsigned default_renderer() {
#ifdef HORIZON_UWP_DEFAULT_RENDERER_WGPU_D3D11
    return 3;
#elif defined(HORIZON_UWP_DEFAULT_RENDERER_DX12)
    return 2;
#elif defined(HORIZON_UWP_DEFAULT_RENDERER_ANGLE)
    return 1;
#elif defined(_M_ARM) && defined(HORIZON_UWP_WGPU_D3D11)
    return 3;
#elif !defined(_M_ARM) && defined(HORIZON_UWP_DX12)
    return 2;
#elif defined(HORIZON_UWP_NATIVE_D3D11)
    return 0;
#elif defined(HORIZON_UWP_WGPU_D3D11)
    return 3;
#elif defined(HORIZON_UWP_DX12)
    return 2;
#else
    return 0;
#endif
}

void load_latest_log(TextBox^ output) {
    output->Text = L"Loading the latest game log\u2026";
    auto root = ApplicationData::Current->LocalFolder->Path;
    auto path = Platform::String::Concat(root, L"\\game\\logs\\latest.log");
    ThreadPool::RunAsync(ref new WorkItemHandler(horizon_mcp_preparation::work<IAsyncAction^>([path, output](IAsyncAction^) {
        Platform::String^ result = L"No game log is available yet.";
        HANDLE file = CreateFile2(path->Data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER size = {};
            if (GetFileSizeEx(file, &size)) {
                constexpr DWORD limit = 65536;
                LARGE_INTEGER offset = {}; offset.QuadPart = size.QuadPart > limit ? size.QuadPart - limit : 0;
                if (SetFilePointerEx(file, offset, nullptr, FILE_BEGIN)) {
                    std::string bytes(limit, '\0'); DWORD count = 0;
                    if (ReadFile(file, &bytes[0], limit, &count, nullptr)) {
                        int needed = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), count, nullptr, 0);
                        if (needed > 0) {
                            std::wstring wide(needed, L'\0');
                            MultiByteToWideChar(CP_UTF8, 0, bytes.data(), count, &wide[0], needed);
                            result = ref new Platform::String(wide.data(), needed);
                        } else if (count == 0) result = L"The latest game log is empty.";
                    }
                }
            }
            CloseHandle(file);
        }
        try { dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([output, result]() { output->Text = result; }))); }
        catch (...) {}
    })));
}

void load_shell_log(TextBox^ output) {
    output->Text = L"Loading launcher lifecycle log…";
    auto path = Platform::String::Concat(
        ApplicationData::Current->LocalFolder->Path, L"\\horizon-uwp-lifecycle.log");
    ThreadPool::RunAsync(ref new WorkItemHandler(horizon_mcp_preparation::work<IAsyncAction^>([path, output](IAsyncAction^) {
        Platform::String^ result = L"No launcher lifecycle events have been recorded yet.";
        HANDLE file = CreateFile2(path->Data(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER size = {};
            if (GetFileSizeEx(file, &size)) {
                constexpr DWORD limit = 65536;
                LARGE_INTEGER offset = {};
                offset.QuadPart = size.QuadPart > limit ? size.QuadPart - limit : 0;
                if (SetFilePointerEx(file, offset, nullptr, FILE_BEGIN)) {
                    std::string bytes(limit, '\0');
                    DWORD count = 0;
                    if (ReadFile(file, &bytes[0], limit, &count, nullptr)) {
                        const int needed = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), count, nullptr, 0);
                        if (needed > 0) {
                            std::wstring wide(needed, L'\0');
                            MultiByteToWideChar(CP_UTF8, 0, bytes.data(), count, &wide[0], needed);
                            result = ref new Platform::String(wide.data(), needed);
                        }
                    }
                }
            }
            CloseHandle(file);
        }
        try {
            dispatcher->RunAsync(CoreDispatcherPriority::Normal,
                ref new DispatchedHandler(horizon_mcp_preparation::ui([output, result]() { output->Text = result; })));
        } catch (...) {}
    })));
}

void load_installed_notes(TextBlock^ output) {
    try {
        auto package = Windows::ApplicationModel::Package::Current->InstalledLocation;
        auto context = task_continuation_context::use_current();
        horizon_mcp_preparation::setup([&]() { return create_task(package->GetFileAsync(L"horizon-release-notes.txt")).then(horizon_mcp_preparation::continuation<StorageFile^>([](StorageFile^ file) {
            return horizon_mcp_preparation::setup([=]() {return create_task(FileIO::ReadTextAsync(file));});
        }), context).then(horizon_mcp_preparation::continuation<task<Platform::String^>>([output](task<Platform::String^> pending) {
            try {
                auto body = pending.get();
                constexpr size_t notes_limit = 1024u * 1024u;
                std::wstring clean; clean.reserve((std::min)(static_cast<size_t>(body->Length()), notes_limit));
                const std::wstring markdown(body->Data(), body->Length());
                bool code = false;
                for (size_t i = 0; i < markdown.size() && clean.size() < notes_limit;) {
                    const wchar_t ch = markdown[i];
                    if (ch == L'`') { code = !code; ++i; continue; }
                    if (!code && ch == L'<') {
                        const auto tag_end = markdown.find(L'>', i + 1);
                        if (tag_end != std::wstring::npos && tag_end - i < 40) {
                            std::wstring tag = markdown.substr(i, tag_end - i + 1);
                            if (tag.find(L"<br") == 0 || tag.find(L"</p") == 0 || tag.find(L"</li") == 0 ||
                                tag.find(L"</summary") == 0 || tag.find(L"</details") == 0 || tag.find(L"<li") == 0)
                                clean.append(L"\n");
                            i = tag_end + 1;
                            continue;
                        }
                    }
                    if (!code && ch == L'[') {
                        const auto label_end = markdown.find(L"](", i + 1);
                        const auto url_end = label_end == std::wstring::npos ? label_end : markdown.find(L')', label_end + 2);
                        if (url_end != std::wstring::npos) {
                            clean.append(markdown, i + 1, label_end - i - 1);
                            i = url_end + 1;
                            continue;
                        }
                    }
                    if (!code && (ch == L'*' || ch == L'_' || ch == L'~')) { ++i; continue; }
                    if (!code && ch == L'#' && (i == 0 || markdown[i - 1] == L'\n')) {
                        while (i < markdown.size() && markdown[i] == L'#') ++i;
                        if (i < markdown.size() && markdown[i] == L' ') ++i;
                        continue;
                    }
                    if (!code && ch == L'-' && i + 1 < markdown.size() && markdown[i + 1] == L' ') {
                        clean.append(L"\u2022 "); i += 2; continue;
                    }
                    if (!code && ch == L'&') {
                        const auto entity_end = markdown.find(L';', i + 1);
                        if (entity_end != std::wstring::npos && entity_end - i < 12) {
                            const auto entity = markdown.substr(i, entity_end - i + 1);
                            if (entity == L"&amp;") clean.push_back(L'&');
                            else if (entity == L"&lt;") clean.push_back(L'<');
                            else if (entity == L"&gt;") clean.push_back(L'>');
                            else if (entity == L"&quot;") clean.push_back(L'\"');
                            else if (entity == L"&#39;" || entity == L"&apos;") clean.push_back(L'\'');
                            else { clean.append(entity); i = entity_end + 1; continue; }
                            i = entity_end + 1;
                            continue;
                        }
                    }
                    clean.push_back(ch); ++i;
                }
                output->Text = ref new Platform::String(clean.data(), static_cast<unsigned>(clean.size()));
            } catch (...) { output->Text = L"Release notes were not included with this build."; }
        }), context); });
    } catch (...) { output->Text = L"Release notes were not included with this build."; }
}

bool supports_acrylic() {
    return Windows::Foundation::Metadata::ApiInformation::IsTypePresent(L"Windows.UI.Xaml.Media.AcrylicBrush") &&
        Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(L"Windows.UI.Xaml.Media.AcrylicBrush", L"BackgroundSource");
}
bool supports_system_backdrop() {
    // WinUI 2 exposes no public IsSupported method. Its BackdropMaterial probes
    // the compositor and assigns an opaque fallback when Mica is unavailable;
    // ask that implementation rather than guessing from the Windows build.
    if (!Window::Current) return false;
    static int cached = -1;
    if (cached >= 0) return cached != 0;
    try {
        auto probe = ref new Page();
        muxc::BackdropMaterial::SetApplyToRootOrPageBackground(probe, true);
        auto brush = dynamic_cast<SolidColorBrush^>(probe->Background);
        const bool supported = brush && brush->Color.A == 0;
        muxc::BackdropMaterial::SetApplyToRootOrPageBackground(probe, false);
        cached = supported ? 1 : 0;
        return supported;
    } catch (Platform::Exception^) { cached = 0; return false; }
}
AppAppearance resolved_appearance(AppAppearance requested) {
    if (requested == AppAppearance::Windows10) return requested;
    if (requested == AppAppearance::Windows10Fluent && supports_acrylic()) return requested;
    if (requested == AppAppearance::Windows11SunValley) {
        if (supports_system_backdrop()) return requested;
        return supports_acrylic() ? AppAppearance::Windows10Fluent : AppAppearance::Windows10;
    }
    if (supports_system_backdrop()) return AppAppearance::Windows11SunValley;
    if (supports_acrylic()) return AppAppearance::Windows10Fluent;
    return AppAppearance::Windows10;
}
bool dark_mode() {
    const auto color = ui_settings->GetColorValue(UIColorType::Background);
    return static_cast<int>(color.R) + color.G + color.B < 384;
}
Color color(unsigned value) {
    return ColorHelper::FromArgb(255, (value >> 16) & 255, (value >> 8) & 255, value & 255);
}
Brush^ system_theme_surface(bool card) {
    try {
        auto resources = Application::Current->Resources;
        const wchar_t* keys[] = {
            card ? L"CardBackgroundFillColorDefaultBrush" : L"ApplicationPageBackgroundThemeBrush",
            card ? L"SystemControlBackgroundAltHighBrush" : L"SystemControlBackgroundBaseLowBrush",
        };
        for (const auto* key : keys) {
            auto resource_key = ref new Platform::String(key);
            if (resources->HasKey(resource_key)) {
                auto brush = dynamic_cast<Brush^>(resources->Lookup(resource_key));
                if (brush) return brush;
            }
        }
    } catch (Platform::Exception^) {}
    return nullptr;
}
Brush^ surface(bool card) {
    if (accessibility && accessibility->HighContrast)
        return ref new SolidColorBrush(ui_settings->GetColorValue(UIColorType::Background));
    const bool dark = dark_mode();
    const auto appearance = resolved_appearance(selected_appearance);
    if (appearance == AppAppearance::Windows10 || appearance == AppAppearance::Windows11SunValley) {
        if (auto brush = system_theme_surface(card)) return brush;
    }
    const unsigned solid = dark ? (card ? 0x282828 : 0x202020) : (card ? 0xffffff : 0xf2f2f2);
    if (appearance == AppAppearance::Windows10Fluent && supports_acrylic()) {
        auto brush = ref new AcrylicBrush();
        brush->BackgroundSource = card ? AcrylicBackgroundSource::Backdrop : AcrylicBackgroundSource::HostBackdrop;
        brush->TintColor = color(dark ? (card ? 0x282828 : 0x202020) : 0xffffff);
        brush->TintOpacity = dark ? (card ? 0.8 : 0.6) : (card ? 0.75 : 0.5);
        brush->FallbackColor = color(solid);
        return brush;
    }
    if (appearance == AppAppearance::Windows11SunValley && card)
        return ref new SolidColorBrush(color(dark ? 0x2c2c2c : 0xffffff));
    return ref new SolidColorBrush(color(solid));
}
double card_radius() {
    const auto appearance = resolved_appearance(selected_appearance);
    return appearance == AppAppearance::Windows11SunValley ? 8 : 0;
}

Platform::String^ decode(const unsigned char* bytes, size_t length) {
    if (!bytes || !length || length > 4096) return nullptr;
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        reinterpret_cast<const char*>(bytes), static_cast<int>(length), nullptr, 0);
    if (count <= 0) return nullptr;
    std::wstring buffer(count, L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        reinterpret_cast<const char*>(bytes), static_cast<int>(length), &buffer[0], count) != count) return nullptr;
    return ref new Platform::String(buffer.data(), count);
}

std::string encode_utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string result(length, '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), result.data(), length, nullptr, nullptr) != length) return {};
    return result;
}

std::wstring decode_utf8(const uint8_t* bytes, size_t length) {
    auto value = decode(bytes, length);
    return value ? std::wstring(value->Data(), value->Length()) : std::wstring();
}

#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
void show_downloads_dialog() {
    try {
        auto dialog = ref new ContentDialog();
        dialog->Title = L"Downloads";
        auto body = ref new StackPanel();
        body->Spacing = 10;

        auto title_tb = ref new TextBlock();
        title_tb->FontSize = 16;
        title_tb->FontWeight = Windows::UI::Text::FontWeights::SemiBold;
        title_tb->TextWrapping = TextWrapping::Wrap;
        body->Children->Append(title_tb);

        auto status_tb = ref new TextBlock();
        status_tb->FontSize = 13;
        status_tb->Opacity = 0.85;
        status_tb->TextWrapping = TextWrapping::Wrap;
        body->Children->Append(status_tb);

        auto bar = ref new ProgressBar();
        bar->Minimum = 0.0;
        bar->Maximum = 100.0;
        body->Children->Append(bar);

        auto bytes_tb = ref new TextBlock();
        bytes_tb->FontSize = 12;
        bytes_tb->Opacity = 0.7;
        body->Children->Append(bytes_tb);

        auto sync_ui = [title_tb, status_tb, bar, bytes_tb]() {
            if (hub_progress_active) {
                title_tb->Text = ref new Platform::String(
                    (hub_download_title.empty() ? L"Downloading..." : hub_download_title).c_str());
                status_tb->Text = ref new Platform::String(hub_status_banner.c_str());
                bar->Visibility = Visibility::Visible;
                if (hub_progress_total > 0) {
                    bar->IsIndeterminate = false;
                    double pct = (static_cast<double>(hub_progress_received) * 100.0) / static_cast<double>(hub_progress_total);
                    if (pct > 100.0) pct = 100.0;
                    bar->Value = pct;
                    wchar_t bbuf[96];
                    swprintf_s(bbuf, L"%.1f MB / %.1f MB (%.0f%%)",
                               static_cast<double>(hub_progress_received) / (1024.0 * 1024.0),
                               static_cast<double>(hub_progress_total) / (1024.0 * 1024.0),
                               pct);
                    bytes_tb->Text = ref new Platform::String(bbuf);
                } else {
                    bar->IsIndeterminate = true;
                    if (hub_progress_received > 0) {
                        wchar_t bbuf[64];
                        swprintf_s(bbuf, L"%.1f MB downloaded...",
                                   static_cast<double>(hub_progress_received) / (1024.0 * 1024.0));
                        bytes_tb->Text = ref new Platform::String(bbuf);
                    } else {
                        bytes_tb->Text = L"Connecting...";
                    }
                }
            } else {
                title_tb->Text = L"No active downloads";
                status_tb->Text = ref new Platform::String(
                    (hub_status_banner.empty() ? L"All downloads are complete." : hub_status_banner).c_str());
                bar->Visibility = Visibility::Collapsed;
                bytes_tb->Text = L"";
            }
        };
        sync_ui();

        auto timer = ref new DispatcherTimer();
        TimeSpan interval{};
        interval.Duration = 2500000; // 250 ms
        timer->Interval = interval;
        timer->Tick += ref new EventHandler<Platform::Object^>([sync_ui](Platform::Object^, Platform::Object^) {
            sync_ui();
        });
        timer->Start();

        dialog->Content = body;
        dialog->CloseButtonText = L"Close";
        Concurrency::create_task(dialog->ShowAsync()).then([timer](Concurrency::task<ContentDialogResult>) {
            try { timer->Stop(); } catch (...) {}
        });
    } catch (...) {}
}

void show_mod_detail_dialog(const std::wstring& active_id, const horizon_uwp::hub::CatalogModEntry& mod) {
    try {
        auto dialog = ref new ContentDialog();
        dialog->Title = ref new Platform::String((mod.name + L" v" + mod.version).c_str());
        auto scroll = ref new ScrollViewer();
        scroll->MaxHeight = 440;
        auto body = ref new StackPanel();
        body->Spacing = 8;

        auto make_tb = [](const std::wstring& s, double sz) {
            auto tb = ref new TextBlock();
            tb->Text = ref new Platform::String(s.c_str());
            tb->FontSize = sz;
            tb->TextWrapping = TextWrapping::Wrap;
            return tb;
        };

        auto header_row = ref new StackPanel();
        header_row->Orientation = Orientation::Horizontal;
        header_row->Spacing = 12;
        if (!mod.icon_url.empty()) {
            try {
                auto icon_img = ref new Image();
                icon_img->Width = 56;
                icon_img->Height = 56;
                icon_img->Stretch = Stretch::UniformToFill;
                icon_img->ImageFailed += ref new ExceptionRoutedEventHandler([icon_img](Platform::Object^, ExceptionRoutedEventArgs^) {
                    icon_img->Visibility = Visibility::Collapsed;
                });
                auto bmp = ref new BitmapImage();
                bmp->UriSource = ref new Uri(ref new Platform::String(mod.icon_url.c_str()));
                icon_img->Source = bmp;
                header_row->Children->Append(icon_img);
            } catch (...) {}
        }

        std::wstring meta = L"Minecraft " + active_id + L"  •  " + mod.kind;
        if (!mod.authors.empty()) meta += L"  •  by " + mod.authors;
        if (!mod.license.empty()) meta += L"  •  " + mod.license;
        auto meta_tb = make_tb(meta, 13);
        meta_tb->Opacity = 0.85;
        meta_tb->VerticalAlignment = VerticalAlignment::Center;
        header_row->Children->Append(meta_tb);
        body->Children->Append(header_row);

        if (!mod.tags.empty()) {
            std::wstring tag_line;
            for (size_t i = 0; i < mod.tags.size(); ++i) {
                if (i > 0) tag_line += L"  ";
                tag_line += L"#" + mod.tags[i];
            }
            auto tag_tb = make_tb(tag_line, 12);
            tag_tb->Opacity = 0.7;
            body->Children->Append(tag_tb);
        }

        const std::wstring& desc = !mod.description.empty() ? mod.description : mod.summary;
        if (!desc.empty()) {
            auto desc_tb = make_tb(desc, 14);
            body->Children->Append(desc_tb);
        }

        if (!mod.screenshots.empty()) {
            for (size_t si = 0; si < mod.screenshots.size() && si < 4; ++si) {
                try {
                    std::wstring url = mod.screenshots[si];
                    if (url.find(L"http") != 0) {
                        url = L"https://horizon-rust.github.io/horizon-mods/" + url;
                    }
                    auto img = ref new Image();
                    img->MaxHeight = 200;
                    img->Stretch = Stretch::Uniform;
                    img->ImageFailed += ref new ExceptionRoutedEventHandler([img](Platform::Object^, ExceptionRoutedEventArgs^) {
                        img->Visibility = Visibility::Collapsed;
                    });
                    auto bmp = ref new BitmapImage();
                    bmp->UriSource = ref new Uri(ref new Platform::String(url.c_str()));
                    img->Source = bmp;
                    body->Children->Append(img);
                } catch (...) {}
            }
        }

        scroll->Content = body;
        dialog->Content = scroll;
        if (!mod.installed) {
            dialog->PrimaryButtonText = L"Install";
            dialog->DefaultButton = ContentDialogButton::Primary;
        }
        dialog->CloseButtonText = L"Close";
        Concurrency::create_task(dialog->ShowAsync()).then([active_id, mod](Concurrency::task<ContentDialogResult> t) {
            try {
                if (!mod.installed && t.get() == ContentDialogResult::Primary) {
                    hub_download_title = L"Installing " + mod.name;
                    hub_progress_active = true;
                    hub_progress_received = 0;
                    hub_progress_total = 0;
                    hub_status_banner = L"Downloading " + mod.name + L"...";
                    refresh();
                    horizon_uwp::hub::install_mod_async(active_id, mod, [](std::wstring status) {
                        if (!dispatcher) return;
                        dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([status]() {
                            hub_progress_active = false;
                            hub_status_banner = status;
                            hub_mods_loaded = false;
                            refresh();
                        }));
                    });
                }
            } catch (...) {}
        });
    } catch (...) {}
}

void show_shell_only_account_dialog() {
    auto dialog = ref new ContentDialog();
    dialog->Title = L"Account";
    auto stack = ref new StackPanel();
    auto info = ref new TextBlock();
    info->TextWrapping = TextWrapping::Wrap;
    info->Margin = Thickness(0, 0, 0, 12);
    const std::wstring active_id = horizon_uwp::bridge::selected_engine_id();
    const auto* active_installed = horizon_uwp::bridge::find_installed_engine(active_id);
    if (!active_installed) {
        info->Text = L"Install a Minecraft engine package first to sign in with a Microsoft account. You can also set an offline player name below.";
    } else {
        info->Text = ref new Platform::String((L"Sign in with your Microsoft account via the installed Minecraft " + active_id + L" engine, or set an offline player name below.").c_str());
    }
    stack->Children->Append(info);
    auto box = ref new TextBox();
    box->Header = L"Offline Player Name";
    box->PlaceholderText = L"Steve";
    if (profile_kind == 2 && profile && profile->Length() > 0) box->Text = profile;
    stack->Children->Append(box);
    dialog->Content = stack;
    if (active_installed) {
        dialog->PrimaryButtonText = L"Sign in with Microsoft";
        dialog->SecondaryButtonText = L"Save Offline Name";
    } else {
        dialog->PrimaryButtonText = L"Save Offline Name";
    }
    dialog->CloseButtonText = L"Close";
    dialog->DefaultButton = ContentDialogButton::Primary;
    const bool has_engine = (active_installed != nullptr);
    Concurrency::create_task(dialog->ShowAsync()).then([box, has_engine, active_id](Concurrency::task<ContentDialogResult> t) {
        try {
            const auto res = t.get();
            if (has_engine && res == ContentDialogResult::Primary) {
                const std::wstring uri_str = horizon_uwp::bridge::protocol_uri_for_engine(active_id, L"signin");
                auto uri = ref new Windows::Foundation::Uri(ref new Platform::String(uri_str.c_str()));
                Windows::System::Launcher::LaunchUriAsync(uri);
                return;
            }
            const bool save_offline = has_engine ? (res == ContentDialogResult::Secondary) : (res == ContentDialogResult::Primary);
            if (save_offline && box->Text && box->Text->Length() > 0) {
                std::wstring name = box->Text->Data();
                if (!name.empty() && name.size() <= 32) {
                    const std::wstring local = horizon_uwp::bridge::shared_data_root();
                    const std::wstring gdir = local + L"\\game";
                    CreateDirectoryW(gdir.c_str(), nullptr);
                    const std::wstring pfile = gdir + L"\\horizon-player.txt";
                    HANDLE h = CreateFile2(pfile.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
                    if (h != INVALID_HANDLE_VALUE) {
                        std::string utf8;
                        for (wchar_t ch : name) { if (ch < 128) utf8.push_back(static_cast<char>(ch)); }
                        utf8.push_back('\n');
                        DWORD wr = 0;
                        WriteFile(h, utf8.data(), static_cast<DWORD>(utf8.size()), &wr, nullptr);
                        CloseHandle(h);
                    }
                    profile = ref new Platform::String(name.c_str());
                    profile_kind = 2;
                    update_profile_navigation();
                    refresh();
                }
            }
        } catch (...) {}
    });
}
#endif

void choose(int value, unsigned generation) {
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
    if (!horizon_uwp::bridge::has_local_bridge()) {
        if (value == 2) {
            show_shell_only_account_dialog();
            return;
        }
        if (value == 1) {
            const std::wstring active_id = horizon_uwp::bridge::selected_engine_id();
            const auto* active_installed = horizon_uwp::bridge::find_installed_engine(active_id);
            if (active_installed) {
                const std::wstring uri_str = horizon_uwp::bridge::protocol_uri_for_engine(active_id, L"play");
                horizon_uwp_trace_shell_event("launching installed Optional Engine Package via protocol");
                auto uri = ref new Windows::Foundation::Uri(ref new Platform::String(uri_str.c_str()));
                Windows::System::Launcher::LaunchUriAsync(uri);
                return;
            }
        }
    } else if (value == 2 && !horizon_uwp::bridge::is_engine_loaded()) {
        show_shell_only_account_dialog();
        return;
    }
#endif
    std::lock_guard<std::mutex> guard(prompt_choice_mutex);
    if (generation != prompt_generation.load()) {
        horizon_uwp_trace_shell_event("ignored stale start or account selection");
        return;
    }
    int expected = 0;
    if (choice.compare_exchange_strong(expected, value)) {
        char event[96];
        sprintf_s(event, "startup page accepted choice %d", value);
        horizon_uwp_trace_shell_event(event);
    }
}

Button^ button(Platform::String^ label, int value) {
    auto result = ref new Button();
    result->Content = label;
    result->Margin = Thickness(0, 8, 0, 0);
    if (value == 1 && renderer_known && !renderer_available) result->IsEnabled = false;
    const auto generation = displayed_generation;
    result->Click += ref new RoutedEventHandler([value, generation](Platform::Object^, RoutedEventArgs^) { choose(value, generation); });
    return result;
}

TextBlock^ text(Platform::String^ value, double size) {
    auto result = ref new TextBlock();
    result->Text = value;
    result->FontSize = size;
    result->TextWrapping = TextWrapping::Wrap;
    result->Margin = Thickness(0, 0, 0, 12);
    return result;
}

Border^ card(StackPanel^ contents) {
    auto border = ref new Border();
    border->Background = surface(true);
    border->CornerRadius = CornerRadius(card_radius());
    border->Padding = Thickness(16);
    border->Margin = Thickness(0, 0, 0, 20);
    try {
        auto resources = Application::Current->Resources;
        if (resources->HasKey(L"CardStrokeColorDefaultBrush")) {
            border->BorderBrush = safe_cast<Brush^>(resources->Lookup(L"CardStrokeColorDefaultBrush"));
            border->BorderThickness = Thickness(1);
        }
    } catch (Platform::Exception^) {}
    border->Child = contents;
    return border;
}

Border^ profile_card() {
    auto layout = ref new Grid();
    auto icon_column = ref new ColumnDefinition(); icon_column->Width = GridLength(1, GridUnitType::Auto);
    auto text_column = ref new ColumnDefinition(); text_column->Width = GridLength(1, GridUnitType::Star);
    auto action_column = ref new ColumnDefinition(); action_column->Width = GridLength(1, GridUnitType::Auto);
    layout->ColumnDefinitions->Append(icon_column); layout->ColumnDefinitions->Append(text_column); layout->ColumnDefinitions->Append(action_column);
    FrameworkElement^ icon;
    if (profile_skin) {
        auto image = ref new Image(); image->Source = profile_skin; image->Stretch = Stretch::Fill; icon = image;
    } else {
        auto placeholder = ref new FontIcon(); placeholder->Glyph = L"\uE77B"; placeholder->FontFamily = ref new FontFamily(L"Segoe MDL2 Assets");
        placeholder->FontSize = 24; placeholder->Opacity = 0.5; icon = placeholder;
    }
    icon->Width = 48; icon->Height = 48;
    icon->IsTapEnabled = true;
    icon->Tapped += ref new TappedEventHandler([](Platform::Object^, TappedRoutedEventArgs^) {
        choose(2, displayed_generation);
    });
    layout->Children->Append(icon);
    auto labels = ref new StackPanel(); labels->Margin = Thickness(12, 0, 0, 0); labels->VerticalAlignment = VerticalAlignment::Center;
    auto title = text(profile_kind ? profile : L"Not Signed In", 14);
    title->FontWeight = Windows::UI::Text::FontWeights::SemiBold; title->Margin = Thickness(0);
    auto subtitle = text(profile_kind == 1 ? L"Minecraft: Java Edition account" :
        profile_kind == 2 ? L"Offline account" : profile_kind == 3 ? L"Saved Microsoft account" :
        L"Connect your Microsoft account or add an offline account", 12);
    subtitle->Opacity = 0.7; subtitle->Margin = Thickness(0);
    labels->Children->Append(title); labels->Children->Append(subtitle);
    Grid::SetColumn(labels, 1); layout->Children->Append(labels);
    auto manage = button(profile_kind ? L"Manage" : L"Sign In", 2);
    manage->Margin = Thickness(15, 0, 0, 0); manage->VerticalAlignment = VerticalAlignment::Center;
    Grid::SetColumn(manage, 2); layout->Children->Append(manage);
    auto contents = ref new StackPanel(); contents->Children->Append(layout);
    return card(contents);
}

void update_profile_navigation() {
    auto label = profile_kind ? profile : ref new Platform::String(L"Account");
    if (profile_navigation) {
        profile_navigation->Content = label;
        if (profile_skin) {
            auto icon = ref new muxc::ImageIcon(); icon->Source = profile_skin; profile_navigation->Icon = icon;
        } else profile_navigation->Icon = ref new SymbolIcon(Symbol::Contact);
    }
    if (fallback_profile) fallback_profile->Content = label;
}

bool valid_server_address(const std::wstring& address) {
    if (address.empty() || address.size() > 255) return false;
    auto is_host_char = [](wchar_t ch) {
        return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') ||
            (ch >= L'0' && ch <= L'9') || ch == L'.' || ch == L'-' || ch == L'_';
    };
    auto valid_port = [&address](size_t start) {
        if (start >= address.size()) return false;
        unsigned port = 0;
        for (size_t i = start; i < address.size(); ++i) {
            if (address[i] < L'0' || address[i] > L'9') return false;
            port = port * 10 + static_cast<unsigned>(address[i] - L'0');
            if (port > 65535) return false;
        }
        return port > 0;
    };
    if (address.front() == L'[') {
        const auto close = address.find(L']');
        if (close == std::wstring::npos || close <= 1) return false;
        bool has_colon = false;
        for (size_t i = 1; i < close; ++i) {
            const wchar_t ch = address[i];
            if (ch == L':') has_colon = true;
            else if (!((ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f') ||
                       (ch >= L'A' && ch <= L'F') || ch == L'.')) return false;
        }
        if (!has_colon) return false;
        if (close + 1 == address.size()) return true;
        return address[close + 1] == L':' && valid_port(close + 2);
    }
    const auto colon = address.find(L':');
    const auto host_end = colon == std::wstring::npos ? address.size() : colon;
    if (host_end == 0) return false;
    for (size_t i = 0; i < host_end; ++i) if (!is_host_char(address[i])) return false;
    if (colon == std::wstring::npos) return true;
    if (address.find(L':', colon + 1) != std::wstring::npos) return false;
    return valid_port(colon + 1);
}

Image^ icon_placeholder(const wchar_t* uri) {
    auto image = ref new Image(); image->Width = 56; image->Height = 56;
    image->Stretch = Stretch::Uniform;
    image->Source = ref new BitmapImage(ref new Uri(ref new Platform::String(uri)));
    return image;
}

std::wstring server_icon_name(const std::wstring& address) {
    uint64_t hash = 14695981039346656037ull;
    for (wchar_t ch : address) { hash ^= static_cast<uint16_t>(ch); hash *= 1099511628211ull; }
    wchar_t name[64] = {};
    swprintf_s(name, L"horizon-server-%016llx.png", static_cast<unsigned long long>(hash));
    return name;
}

std::wstring cached_server_icon(const std::wstring& address, Platform::String^ local) {
    if (!local) return {};
    const auto name = server_icon_name(address);
    const auto path = std::wstring(local->Data(), local->Length()) + L"\\" + name;
    HANDLE file = CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size = {}; uint8_t header[24] = {}; DWORD read = 0;
    const uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    const uint8_t dimensions[] = {0, 0, 0, 64, 0, 0, 0, 64};
    const bool valid = GetFileSizeEx(file, &size) && size.QuadPart >= 24 && size.QuadPart <= 48 * 1024 &&
        ReadFile(file, header, sizeof(header), &read, nullptr) && read == sizeof(header) &&
        !memcmp(header, signature, sizeof(signature)) && !memcmp(header + 12, "IHDR", 4) &&
        !memcmp(header + 16, dimensions, sizeof(dimensions));
    CloseHandle(file);
    return valid ? std::wstring(L"ms-appdata:///local/") + name : std::wstring();
}

std::wstring save_server_icon(const std::wstring& address, const uint8_t* data, size_t length, Platform::String^ local) {
    if (!data || !length || length > 48 * 1024 || !local) return {};
    const auto name = server_icon_name(address);
    const std::wstring path = std::wstring(local->Data(), local->Length()) + L"\\" + name;
    HANDLE file = CreateFile2(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, CREATE_ALWAYS, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    DWORD written = 0;
    const bool ok = WriteFile(file, data, static_cast<DWORD>(length), &written, nullptr) && written == length;
    CloseHandle(file);
    return ok ? std::wstring(L"ms-appdata:///local/") + name : std::wstring();
}

void apply_server_details(const ServerView& view, const ServerDetails& details) {
    view.motd->Text = ref new Platform::String(details.motd.c_str());
    view.players->Text = ref new Platform::String(details.players.c_str());
    if (!details.image.empty()) {
        try {
            view.placeholder->Visibility = Visibility::Visible;
            auto bitmap = ref new BitmapImage();
            bitmap->UriSource = ref new Uri(ref new Platform::String(details.image.c_str()));
            view.image->Source = bitmap;
        } catch (Platform::Exception^) {}
    }
}

void request_server_status(const std::wstring& address) {
    auto& current = server_details[address];
    if (current.pending || (current.checked && GetTickCount64() - current.checked < 60000)) return;
    current.pending = true;
    auto local = ApplicationData::Current->LocalFolder->Path;
    const auto cached_image = current.image;
    ThreadPool::RunAsync(ref new WorkItemHandler(horizon_mcp_preparation::work<IAsyncAction^>([address, local, cached_image](IAsyncAction^) {
        ServerDetails result; result.image = cached_image;
        const auto utf8 = encode_utf8(address);
        std::vector<uint8_t> data(64 * 1024);
        const auto length = horizon_uwp_server_status(reinterpret_cast<const uint8_t*>(utf8.data()), utf8.size(), data.data(), data.size());
        if (length >= 8) {
            const size_t motd = data[0] | (static_cast<size_t>(data[1]) << 8);
            const size_t players = data[2] | (static_cast<size_t>(data[3]) << 8);
            const size_t icon = data[4] | (static_cast<size_t>(data[5]) << 8) |
                (static_cast<size_t>(data[6]) << 16) | (static_cast<size_t>(data[7]) << 24);
            if (motd + players + icon <= static_cast<size_t>(length) - 8) {
                result.motd = decode_utf8(data.data() + 8, motd);
                result.players = decode_utf8(data.data() + 8 + motd, players);
                const auto image = save_server_icon(address, data.data() + 8 + motd + players, icon, local);
                if (!image.empty()) result.image = image;
                result.online = true;
            }
        }
        if (!result.online) { result.motd = L"Server unavailable"; result.players = L""; }
        result.checked = GetTickCount64();
        try { dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([address, result]() {
            const auto exists = std::find_if(server_entries.begin(), server_entries.end(),
                [&address](const SavedServer& server) { return server.address == address; });
            if (exists == server_entries.end()) { server_details.erase(address); return; }
            server_details[address] = result;
            const auto view = server_views.find(address);
            if (view != server_views.end()) apply_server_details(view->second, result);
            // Start-screen activation can block in a shell broker call. Keep
            // optional tile notifications off the dispatcher that presents the game.
            ThreadPool::RunAsync(ref new WorkItemHandler(horizon_mcp_preparation::work<IAsyncAction^>([server = *exists, result](IAsyncAction^) {
                update_server_secondary_tile(server, result);
            })));
            if (live_tile_options & 4) update_live_tile();
        }))); } catch (...) {}
    })));
}

void load_server_entries() {
    server_entries.clear();
    try {
        auto values = ApplicationData::Current->LocalSettings->Values;
        {
            std::wstring saved_fl = load_shared_setting_text(L"d3d11-feature-level.txt");
            if (saved_fl.empty() && values->HasKey(L"d3d11-feature-level")) {
                try {
                    auto fl_str = dynamic_cast<Platform::String^>(values->Lookup(L"d3d11-feature-level"));
                    if (fl_str && fl_str->Length() > 0) saved_fl = fl_str->Data();
                } catch (...) {}
            }
            apply_d3d11_feature_level_env(saved_fl.empty() ? L"auto" : saved_fl);
            const std::wstring shared_rend = load_shared_setting_text(L"game-renderer.txt");
            if (!shared_rend.empty()) {
                try {
                    const unsigned r = static_cast<unsigned>(std::stoul(shared_rend));
                    if (r < kRendererCount) {
                        selected_renderer.store(r, std::memory_order_release);
                        values->Insert(L"game-renderer", PropertyValue::CreateUInt32(r));
                    }
                } catch (...) {}
            }
        }
        auto local = ApplicationData::Current->LocalFolder->Path;
        auto game_path = Platform::String::Concat(local, L"\\game");
        const auto* wide_path = reinterpret_cast<const uint16_t*>(game_path->Data());
        const auto path_length = game_path->Length();

        // Migrate the first launcher-only server list into Horizon's own
        // servers.dat once, keeping the old setting intact as a recoverable copy.
        if (values->HasKey(L"server-list") && !values->HasKey(L"server-list-migrated")) {
            bool migrated = true;
            auto legacy = dynamic_cast<Platform::String^>(values->Lookup(L"server-list"));
            if (legacy) {
                const std::wstring stored(legacy->Data(), legacy->Length());
                size_t start = 0;
                while (start < stored.size()) {
                    const auto end = stored.find(L'\n', start);
                    const auto line_end = end == std::wstring::npos ? stored.size() : end;
                    const auto separator = stored.find(L'\t', start);
                    if (separator != std::wstring::npos && separator < line_end) {
                        std::wstring name = stored.substr(start, separator - start);
                        std::wstring address = stored.substr(separator + 1, line_end - separator - 1);
                        if (valid_server_address(address)) {
                            auto name_utf8 = encode_utf8(name);
                            auto address_utf8 = encode_utf8(address);
                            if (name_utf8.empty() || address_utf8.empty() ||
                                horizon_uwp_server_list_add(wide_path, path_length,
                                    reinterpret_cast<const uint8_t*>(name_utf8.data()), name_utf8.size(),
                                    reinterpret_cast<const uint8_t*>(address_utf8.data()), address_utf8.size()) < 0) {
                                migrated = false;
                            }
                        }
                    }
                    if (end == std::wstring::npos) break;
                    start = end + 1;
                }
            }
            if (migrated)
                values->Insert(L"server-list-migrated", PropertyValue::CreateBoolean(true));
        }

        std::vector<uint8_t> encoded(64 * 1024);
        const auto written = horizon_uwp_server_list_read(wide_path, path_length,
            encoded.data(), encoded.size());
        if (written < 0 || static_cast<size_t>(written) > encoded.size()) return;
        size_t offset = 0;
        while (offset + 4 <= static_cast<size_t>(written) && server_entries.size() < 64) {
            const size_t name_length = encoded[offset] | (static_cast<size_t>(encoded[offset + 1]) << 8);
            const size_t address_length = encoded[offset + 2] | (static_cast<size_t>(encoded[offset + 3]) << 8);
            offset += 4;
            if (offset + name_length + address_length > static_cast<size_t>(written)) break;
            SavedServer server{
                decode_utf8(encoded.data() + offset, name_length),
                decode_utf8(encoded.data() + offset + name_length, address_length)};
            offset += name_length + address_length;
            if (!server.name.empty() && server.name.size() <= 64 &&
                valid_server_address(server.address)) server_entries.push_back(std::move(server));
        }
        for (const auto& server : server_entries) {
            auto& details = server_details[server.address];
            const auto cached = cached_server_icon(server.address, local);
            if (!cached.empty()) details.image = cached;
            else {
                auto utf8 = encode_utf8(server.address);
                std::vector<uint8_t> icon(48 * 1024);
                const auto size = horizon_uwp_server_icon_read(wide_path, path_length,
                    reinterpret_cast<const uint8_t*>(utf8.data()), utf8.size(), icon.data(), icon.size());
                if (size > 0) {
                    auto saved = save_server_icon(server.address, icon.data(), static_cast<size_t>(size), local);
                    if (!saved.empty()) details.image = saved;
                }
            }
            request_server_status(server.address);
        }
    } catch (Platform::Exception^) {}
}

bool valid_skin_url(Platform::String^ value) {
    if (!value) return false;
    const std::wstring url(value->Data(), value->Length());
    const std::wstring prefix = L"https://textures.minecraft.net/texture/";
    if (url.compare(0, prefix.size(), prefix) != 0 || url.size() <= prefix.size() || url.size() > prefix.size() + 128) return false;
    for (size_t i = prefix.size(); i < url.size(); ++i) {
        const auto c = url[i];
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'))) return false;
    }
    return true;
}

std::wstring xml_escape(const std::wstring& value) {
    std::wstring escaped;
    escaped.reserve(value.size());
    for (const auto ch : value) {
        if (ch < 0x20 && ch != L'\t' && ch != L'\n' && ch != L'\r') continue;
        switch (ch) {
        case L'&': escaped.append(L"&amp;"); break;
        case L'<': escaped.append(L"&lt;"); break;
        case L'>': escaped.append(L"&gt;"); break;
        case L'\"': escaped.append(L"&quot;"); break;
        case L'\'': escaped.append(L"&apos;"); break;
        default: escaped.push_back(ch); break;
        }
    }
    return escaped;
}

std::wstring tile_markup(const std::wstring& title, const std::wstring& detail, const std::wstring& image = {}, bool circular = false) {
    std::wstring content = L"<text hint-style=\"subtitle\">" + xml_escape(title) + L"</text>";
    if (!detail.empty()) content += L"<text hint-style=\"captionSubtle\">" + xml_escape(detail) + L"</text>";
    if (!image.empty()) content += L"<image placement=\"inline\" src=\"" + xml_escape(image) +
        (circular ? L"\" hint-crop=\"circle\"/>" : L"\"/>");
    std::wstring xml = L"<tile><visual version=\"3\">";
    for (const auto* size : { L"TileMedium", L"TileWide", L"TileLarge" })
        xml += L"<binding template=\"" + std::wstring(size) + L"\" branding=\"name\">" + content + L"</binding>";
    xml += L"</visual></tile>";
    return xml;
}

struct RecentWorld { std::wstring name; std::wstring path; FILETIME modified; };
std::vector<RecentWorld> recent_worlds(const std::wstring& save_root) {
    std::vector<RecentWorld> worlds;
    const auto pattern = save_root + L"\\*";
    WIN32_FIND_DATAW entry = {};
    HANDLE find = FindFirstFileW(pattern.c_str(), &entry);
    if (find == INVALID_HANDLE_VALUE) return {};
    do {
        if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L"..")) continue;
        worlds.push_back({ entry.cFileName, save_root + L"\\" + entry.cFileName, entry.ftLastWriteTime });
    } while (FindNextFileW(find, &entry));
    FindClose(find);
    std::sort(worlds.begin(), worlds.end(), [](const RecentWorld& left, const RecentWorld& right) {
        return CompareFileTime(&left.modified, &right.modified) > 0;
    });
    return worlds;
}

std::wstring world_tile_icon(const RecentWorld& world, Platform::String^ local) {
    const std::wstring fallback = world_fallback_icon();
    const auto input = world.path + L"\\icon.png";
    HANDLE file = CreateFile2(input.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING, nullptr);
    if (file == INVALID_HANDLE_VALUE) return fallback;
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 8 || size.QuadPart > 512 * 1024) { CloseHandle(file); return fallback; }
    std::vector<uint8_t> bytes(static_cast<size_t>(size.QuadPart)); DWORD read = 0;
    const bool loaded = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) && read == bytes.size();
    CloseHandle(file);
    const uint8_t png[] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (!loaded || memcmp(bytes.data(), png, sizeof(png))) return fallback;
    uint64_t hash = 14695981039346656037ull;
    for (wchar_t ch : world.name) { hash ^= static_cast<uint16_t>(ch); hash *= 1099511628211ull; }
    wchar_t name[64] = {}; swprintf_s(name, L"horizon-world-%016llx.png", static_cast<unsigned long long>(hash));
    const std::wstring path = std::wstring(local->Data(), local->Length()) + L"\\" + name;
    file = CreateFile2(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, CREATE_ALWAYS, nullptr);
    if (file == INVALID_HANDLE_VALUE) return fallback;
    DWORD written = 0; const bool saved = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
    CloseHandle(file);
    return saved ? std::wstring(L"ms-appdata:///local/") + name : fallback;
}

void update_pinned_world_tiles(Platform::String^ local) {
    const auto root = std::wstring(local->Data(), local->Length()) + L"\\game\\saves";
    for (const auto& world : recent_worlds(root)) {
        try {
            const auto id = secondary_tile_id(L"world", world.name);
            auto tile_id = ref new Platform::String(id.c_str());
            if (!SecondaryTile::Exists(tile_id)) continue;
            uint8_t buffer[512] = {};
            const auto length = horizon_uwp_world_summary(reinterpret_cast<const uint16_t*>(world.path.data()), world.path.size(), buffer, sizeof(buffer));
            const auto detail = length > 0 ? decode_utf8(buffer, static_cast<size_t>(length)) : L"Saved world";
            auto xml = ref new XmlDocument();
            xml->LoadXml(ref new Platform::String(tile_markup(world.name, detail, world_tile_icon(world, local)).c_str()));
            TileUpdateManager::CreateTileUpdaterForSecondaryTile(tile_id)->Update(ref new TileNotification(xml));
        } catch (Platform::Exception^) {}
    }
}

void update_live_tile() {
    const auto preparation=horizon_mcp_preparation::capture();
    horizon_mcp_preparation::Scope preparation_scope(preparation);
    if (!horizon_mcp_preparation::allowed(preparation)) return;
    const unsigned generation = tile_generation.fetch_add(1) + 1;
    const unsigned options = live_tile_options;
    const unsigned kind = profile_kind;
    const bool has_skin = tile_skin_available;
    const std::wstring account_name = profile ? std::wstring(profile->Data(), profile->Length()) : L"Profile";
    const auto servers = server_entries;
    const auto statuses = server_details;
    const auto local = ApplicationData::Current->LocalFolder->Path;
    ThreadPool::RunAsync(ref new WorkItemHandler(horizon_mcp_preparation::work<IAsyncAction^>([local](IAsyncAction^) { update_pinned_world_tiles(local); })));
    ThreadPool::RunAsync(ref new WorkItemHandler(horizon_mcp_preparation::work<IAsyncAction^>([options, kind, has_skin, account_name, servers, statuses, local, generation](IAsyncAction^) {
        try {
            if (options == 0) {
                if (tile_generation.load() == generation) {
                    auto updater = TileUpdateManager::CreateTileUpdaterForApplication();
                    if (tile_generation.load() != generation) return;
                    updater->EnableNotificationQueue(false);
                    updater->Clear();
                }
                return;
            }
            std::vector<std::wstring> updates;
            const bool include_worlds = (options & 1) != 0;
            const bool include_account = (options & 2) != 0;
            const bool include_servers = (options & 4) != 0;
            if (include_account) {
                const std::wstring title = kind ? account_name : L"Sign in to Horizon";
                const auto detail = kind == 1 || kind == 3 ? L"Minecraft account" :
                    kind == 2 ? L"Offline account" : L"Minecraft: Java Edition";
                const bool use_skin = has_skin && (kind == 1 || kind == 3);
                updates.push_back(tile_markup(title, detail, use_skin ? L"ms-appdata:///local/horizon-profile-tile.png" : L"", use_skin));
            }
            if (include_worlds) {
                const auto save_root = std::wstring(local->Data(), local->Length()) + L"\\game\\saves";
                const auto worlds = recent_worlds(save_root);
                if (worlds.empty()) updates.push_back(tile_markup(L"No worlds yet", L"Start a world in Horizon"));
                else for (size_t i = 0; i < worlds.size() && i < (include_servers ? 2u : 4u) && updates.size() < 5; ++i) {
                    const auto& world = worlds[i]; uint8_t buffer[512] = {};
                    const auto length = horizon_uwp_world_summary(reinterpret_cast<const uint16_t*>(world.path.data()), world.path.size(), buffer, sizeof(buffer));
                    const auto detail = length > 0 ? decode_utf8(buffer, static_cast<size_t>(length)) : L"Recent world";
                    updates.push_back(tile_markup(world.name, detail, world_tile_icon(world, local)));
                }
            }
            if (include_servers) {
                const size_t limit = (std::min)(servers.size(), size_t(4));
                if (limit == 0 && updates.size() < 5) updates.push_back(tile_markup(L"No servers saved", L"Add a server in Horizon"));
                else for (size_t i = 0; i < limit && updates.size() < 5; ++i) {
                    const auto found = statuses.find(servers[i].address);
                    const bool online = found != statuses.end() && found->second.online;
                    const auto detail = online ? found->second.players + L"\n" + found->second.motd : servers[i].address;
                    updates.push_back(tile_markup(servers[i].name, detail, found != statuses.end() ? found->second.image : server_fallback_icon()));
                }
            }
            if (updates.empty() || tile_generation.load() != generation) return;
            auto updater = TileUpdateManager::CreateTileUpdaterForApplication();
            updater->EnableNotificationQueue(updates.size() > 1);
            updater->Clear();
            for (const auto& markup : updates) {
                auto document = ref new XmlDocument();
                document->LoadXml(ref new Platform::String(markup.c_str()));
                updater->Update(ref new TileNotification(document));
            }
        } catch (...) { /* Live tiles are optional and must not block the launcher. */ }
    })));
}

std::wstring secondary_tile_id(const std::wstring& kind, const std::wstring& target) {
    uint64_t hash = 14695981039346656037ull;
    for (wchar_t ch : target) { hash ^= static_cast<uint16_t>(ch); hash *= 1099511628211ull; }
    wchar_t suffix[32] = {}; swprintf_s(suffix, L"%016llx", static_cast<unsigned long long>(hash));
    return L"horizon-" + kind + L"-" + suffix;
}

void update_server_secondary_tile(const SavedServer& server, const ServerDetails& details) {
    try {
        const auto id = secondary_tile_id(L"server", server.address);
        auto tile_id = ref new Platform::String(id.c_str());
        if (!SecondaryTile::Exists(tile_id)) return;
        const auto detail = details.online ? details.players + L"\n" + details.motd : L"Server unavailable";
        auto xml = ref new XmlDocument();
        xml->LoadXml(ref new Platform::String(tile_markup(server.name, detail, details.image).c_str()));
        TileUpdateManager::CreateTileUpdaterForSecondaryTile(tile_id)->Update(ref new TileNotification(xml));
    } catch (Platform::Exception^) {}
}

void refresh_secondary_tile_pin(AppBarButton^ button, const std::wstring& kind, const std::wstring& target) {
    button->Label = L"Pin to Start";
    const auto id = secondary_tile_id(kind, target);
    const Platform::WeakReference weak(button);
    horizon_mcp_preparation::setup([&]() { return create_task(horizon_mcp_preparation::continuation_void([id]() {
        return SecondaryTile::Exists(ref new Platform::String(id.c_str()));
    })).then(horizon_mcp_preparation::continuation<task<bool>>([weak](task<bool> result) {
        try {
            auto current = weak.Resolve<AppBarButton>();
            if (current && result.get()) current->Label = L"Unpin";
        } catch (...) {}
    }), task_continuation_context::use_current()); });
}

void toggle_secondary_tile(const std::wstring& kind, const std::wstring& target, const std::wstring& title) {
    try {
        const auto id = secondary_tile_id(kind, target);
        auto tile_id = ref new Platform::String(id.c_str());
        if (SecondaryTile::Exists(tile_id)) {
            auto tile = ref new SecondaryTile(tile_id);
            horizon_mcp_preparation::setup([&]() { return create_task(tile->RequestDeleteAsync()).then(horizon_mcp_preparation::continuation<task<bool>>([](task<bool> done) {
                try { if (done.get()) refresh(); } catch (...) {}
            }), task_continuation_context::use_current()); });
            return;
        }
        auto logo = ref new Uri(L"ms-appx:///Assets/Square150x150Logo.png");
        const auto args = kind + L":" + target;
        auto tile = ref new SecondaryTile(tile_id, ref new Platform::String(title.c_str()),
            ref new Platform::String(args.c_str()), logo, TileSize::Square150x150);
        tile->VisualElements->ShowNameOnSquare150x150Logo = true;
        horizon_mcp_preparation::setup([&]() { return create_task(tile->RequestCreateAsync()).then(horizon_mcp_preparation::continuation<task<bool>>([id, title, kind, target](task<bool> done) {
            try {
                if (!done.get()) return;
                std::wstring detail = target, image;
                if (kind == L"server") {
                    const auto found = server_details.find(target);
                    if (found != server_details.end() && found->second.online) {
                        detail = found->second.players + L"\n" + found->second.motd;
                        image = found->second.image;
                    }
                } else if (kind == L"world") {
                    auto local = ApplicationData::Current->LocalFolder->Path;
                    RecentWorld world{target, std::wstring(local->Data(), local->Length()) + L"\\game\\saves\\" + target, {}};
                    uint8_t data[512] = {};
                    const auto length = horizon_uwp_world_summary(reinterpret_cast<const uint16_t*>(world.path.data()), world.path.size(), data, sizeof(data));
                    if (length > 0) detail = decode_utf8(data, static_cast<size_t>(length));
                    image = world_tile_icon(world, local);
                }
                auto xml = ref new XmlDocument();
                xml->LoadXml(ref new Platform::String(tile_markup(title, detail, image).c_str()));
                TileUpdateManager::CreateTileUpdaterForSecondaryTile(ref new Platform::String(id.c_str()))->Update(ref new TileNotification(xml));
                refresh();
            } catch (...) {}
        }), task_continuation_context::use_current()); });
    } catch (Platform::Exception^) { show_message(L"Pin to Start", L"Windows could not create or remove this tile."); }
}

void persist_tile_skin(WriteableBitmap^ image, unsigned generation) {
    if (!image) return;
    try {
        auto context = task_continuation_context::use_current();
        horizon_mcp_preparation::setup([&]() { return create_task(ApplicationData::Current->LocalFolder->CreateFileAsync(
            L"horizon-profile-tile.png", CreationCollisionOption::ReplaceExisting)).then(horizon_mcp_preparation::continuation<StorageFile^>([image](StorageFile^ file) {
                return horizon_mcp_preparation::setup([=]() {return create_task(file->OpenAsync(FileAccessMode::ReadWrite)).then(horizon_mcp_preparation::continuation<IRandomAccessStream^>([image](IRandomAccessStream^ stream) {
                    return horizon_mcp_preparation::setup([=]() {return create_task(BitmapEncoder::CreateAsync(BitmapEncoder::PngEncoderId, stream)).then(horizon_mcp_preparation::continuation<BitmapEncoder^>([image, stream](BitmapEncoder^ encoder) {
                        auto reader = DataReader::FromBuffer(image->PixelBuffer);
                        auto pixels = ref new Platform::Array<unsigned char>(reader->UnconsumedBufferLength);
                        reader->ReadBytes(pixels);
                        encoder->SetPixelData(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Premultiplied,
                            image->PixelWidth, image->PixelHeight, 96.0, 96.0, pixels);
                        return horizon_mcp_preparation::setup([=]() {return create_task(encoder->FlushAsync());});
                    }));});
                }));});
            }), context).then(horizon_mcp_preparation::continuation<task<void>>([generation](task<void> pending) {
                try {
                    pending.get();
                    if (generation != skin_generation.load()) return;
                    tile_skin_available = true;
                    update_live_tile();
                } catch (...) { tile_skin_available = false; update_live_tile(); }
            }), context); });
    } catch (...) { tile_skin_available = false; }
}

void clear_tile_skin() {
    const auto preparation=horizon_mcp_preparation::capture();
    horizon_mcp_preparation::Scope preparation_scope(preparation);
    if (!horizon_mcp_preparation::allowed(preparation)) return;
    tile_skin_available = false;
    try {
        auto path = Platform::String::Concat(ApplicationData::Current->LocalFolder->Path,
            L"\\horizon-profile-tile.png");
        DeleteFileW(path->Data());
    } catch (...) { update_live_tile(); }
    update_live_tile();
}

void load_profile_skin(Platform::String^ value, unsigned generation) {
    if (!valid_skin_url(value)) return;
    try {
        auto filter = ref new HttpBaseProtocolFilter(); filter->AllowAutoRedirect = false;
        auto client = ref new HttpClient(filter);
        auto stream = ref new InMemoryRandomAccessStream();
        auto context = task_continuation_context::use_current();
        horizon_mcp_preparation::setup([&]() { return create_task(client->GetBufferAsync(ref new Uri(value))).then(horizon_mcp_preparation::continuation<IBuffer^>([stream, client](IBuffer^ bytes) {
            if (!bytes || bytes->Length == 0 || bytes->Length > 1024 * 1024) throw ref new Platform::FailureException();
            auto writer = ref new DataWriter(stream); writer->WriteBuffer(bytes);
            return horizon_mcp_preparation::setup([=]() {return create_task(writer->StoreAsync()).then(horizon_mcp_preparation::continuation<unsigned>([writer](unsigned) { writer->DetachStream(); }));});
        }), context).then(horizon_mcp_preparation::continuation_void([stream]() {
            stream->Seek(0);
            return horizon_mcp_preparation::setup([=]() {return create_task(BitmapDecoder::CreateAsync(stream));});
        }), context).then(horizon_mcp_preparation::continuation<BitmapDecoder^>([](BitmapDecoder^ decoder) {
            if (decoder->PixelWidth != 64 || (decoder->PixelHeight != 32 && decoder->PixelHeight != 64))
                throw ref new Platform::FailureException();
            auto transform = ref new BitmapTransform();
            return horizon_mcp_preparation::setup([=]() {return create_task(decoder->GetPixelDataAsync(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Premultiplied,
                transform, ExifOrientationMode::IgnoreExifOrientation, ColorManagementMode::DoNotColorManage));});
        }), context).then(horizon_mcp_preparation::continuation<task<PixelDataProvider^>>([generation](task<PixelDataProvider^> pending) {
            try {
                auto pixels = pending.get()->DetachPixelData();
                if (generation != skin_generation.load() || !pixels || pixels->Length < 64 * 32 * 4) return;
                auto image = ref new WriteableBitmap(8, 8);
                Microsoft::WRL::ComPtr<IBufferByteAccess> access;
                auto buffer = image->PixelBuffer;
                if (FAILED(reinterpret_cast<IInspectable*>(buffer)->QueryInterface(IID_PPV_ARGS(&access)))) return;
                byte* dest = nullptr;
                if (FAILED(access->Buffer(&dest)) || !dest) return;
                for (unsigned y = 0; y < 8; ++y) for (unsigned x = 0; x < 8; ++x) {
                    const unsigned base = ((y + 8) * 64 + x + 8) * 4;
                    const unsigned overlay = ((y + 8) * 64 + x + 40) * 4;
                    const unsigned alpha = pixels[overlay + 3];
                    for (unsigned c = 0; c < 4; ++c)
                        dest[(y * 8 + x) * 4 + c] = static_cast<byte>((std::min)(255u,
                            static_cast<unsigned>(pixels[overlay + c]) + (static_cast<unsigned>(pixels[base + c]) * (255 - alpha) + 127) / 255));
                }
                image->Invalidate();
                profile_skin = image;
                update_profile_navigation();
                persist_tile_skin(image, generation);
                if (prompt_kind == 0) refresh();
            } catch (...) { /* Keep the fallback icon when skin loading fails. */ }
        }), context); });
    } catch (...) { /* The account remains usable without its skin. */ }
}

#ifndef HORIZON_UWP_SHELL_PROBE
void show_controller_test() {
    auto dialog = ref new ContentDialog();
    controller_test_dialog = dialog;
    dialog->Title = L"Controller test";
    dialog->PrimaryButtonText = L"Close";
    auto body = ref new StackPanel();
    body->Children->Append(text(L"Press buttons and move sticks to test their game mappings. South, East, West and North describe button positions. Hold East to close this test.", 14));
    auto readings = text(L"Looking for controllers...", 14);
    readings->IsTextSelectionEnabled = true;
    body->Children->Append(readings);
    auto scroll = ref new ScrollViewer();
    scroll->MaxHeight = 400; scroll->Content = body;
    controller_test_scroll = scroll;
    dialog->Content = scroll;
    auto timer = ref new DispatcherTimer();
    TimeSpan interval; interval.Duration = 1000000; timer->Interval = interval;
    timer->Tick += ref new EventHandler<Platform::Object^>([readings](Platform::Object^, Platform::Object^) {
        unsigned char bytes[8192] = {};
        const auto length = horizon_uwp_controller_test_read(bytes, sizeof(bytes));
        if (!length) return;
        const int count = MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(bytes), static_cast<int>(length), nullptr, 0);
        if (count <= 0) return;
        std::wstring value(count, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(bytes), static_cast<int>(length), &value[0], count);
        readings->Text = ref new Platform::String(value.c_str());
    });
    dialog->Closed += ref new TypedEventHandler<ContentDialog^, ContentDialogClosedEventArgs^>([timer](ContentDialog^, ContentDialogClosedEventArgs^) {
        timer->Stop(); horizon_uwp_controller_test_stop(); controller_test_dialog = nullptr; controller_test_scroll = nullptr;
        controller_test_standard_east_since = 0;
    });
    timer->Start();
    dialog->ShowAsync();
}
#endif

#ifndef HORIZON_UWP_SHELL_PROBE
void controller_activate_focused() {
    auto element = dynamic_cast<FrameworkElement^>(FocusManager::GetFocusedElement());
    if (!element) return;
    if (auto item = dynamic_cast<ComboBoxItem^>(element)) {
        auto box = dynamic_cast<ComboBox^>(ItemsControl::ItemsControlFromItemContainer(item));
        if (box && item->IsEnabled) {
            const int index = box->IndexFromContainer(item);
            if (index >= 0) box->SelectedIndex = index;
            box->IsDropDownOpen = false;
            box->Focus(FocusState::Programmatic);
        }
        return;
    }
    if (auto box = dynamic_cast<ComboBox^>(element)) {
        box->IsDropDownOpen = !box->IsDropDownOpen; return;
    }
    if (auto input = dynamic_cast<TextBox^>(element)) {
        input->Focus(FocusState::Programmatic);
        if (!input->IsReadOnly) Windows::UI::ViewManagement::InputPane::GetForCurrentView()->TryShow();
        return;
    }
    auto peer = FrameworkElementAutomationPeer::CreatePeerForElement(element);
    if (!peer) return;
    if (auto toggle = dynamic_cast<IToggleProvider^>(peer->GetPattern(PatternInterface::Toggle))) { toggle->Toggle(); return; }
    if (auto invoke = dynamic_cast<IInvokeProvider^>(peer->GetPattern(PatternInterface::Invoke))) { invoke->Invoke(); return; }
    if (auto select = dynamic_cast<ISelectionItemProvider^>(peer->GetPattern(PatternInterface::SelectionItem))) select->Select();
}

bool is_in_controller_page(DependencyObject^ element) {
    while (element) {
        if (element == content) return true;
        element = VisualTreeHelper::GetParent(element);
    }
    return false;
}

bool is_in_controller_dialog(DependencyObject^ element) {
    while (element) {
        if (dynamic_cast<ContentDialog^>(element)) return true;
        element = VisualTreeHelper::GetParent(element);
    }
    return false;
}

bool scroll_controller_page(double amount) {
    if (!controller_page_scroll || controller_page_scroll->ScrollableHeight <= 0) return false;
    const auto offset = (std::max)(0.0, (std::min)(controller_page_scroll->ScrollableHeight,
        controller_page_scroll->VerticalOffset + amount));
    controller_page_scroll->ChangeView(nullptr, ref new Platform::Box<double>(offset), nullptr);
    return true;
}

bool focus_controller_page() {
    if (!content) return false;
    auto first = (show_logs || show_news) && controller_page_scroll
        ? safe_cast<Control^>(controller_page_scroll)
        : dynamic_cast<Control^>(FocusManager::FindFirstFocusableElement(content));
    if (!first || !first->Focus(FocusState::Programmatic)) return false;
    first->StartBringIntoView();
    return true;
}

void controller_cancel_focused() {
    if (controller_test_dialog) { controller_test_dialog->Hide(); return; }
    if (active_dialog) { dialog_result = -1; active_dialog->Hide(); return; }
    if (profile_flyout && profile_flyout_open) {
        profile_flyout->Hide();
        if (profile_navigation) profile_navigation->Focus(FocusState::Programmatic);
        return;
    }
    auto element = dynamic_cast<DependencyObject^>(FocusManager::GetFocusedElement());
    bool in_page = false;
    while (element) {
        if (auto dialog = dynamic_cast<ContentDialog^>(element)) { dialog->Hide(); return; }
        if (auto box = dynamic_cast<ComboBox^>(element)) {
            if (box->IsDropDownOpen) { box->IsDropDownOpen = false; return; }
        }
        if (element == content) in_page = true;
        element = VisualTreeHelper::GetParent(element);
    }
    if (in_page && navigation) {
        auto selected = dynamic_cast<Control^>(navigation->SelectedItem);
        if (!selected) selected = home_navigation;
        if (selected && selected->Focus(FocusState::Programmatic)) return;
    }
    if (navigation && home_navigation) navigation->SelectedItem = home_navigation;
}

bool handle_swapped_gamepad_key(Windows::System::VirtualKey key, bool down, bool up, bool repeat) {
    using Windows::System::VirtualKey;
    if ((launcher_content && launcher_content->Visibility != Visibility::Visible) ||
        (key != VirtualKey::GamepadA && key != VirtualKey::GamepadB)) return false;
    // Keep testing independent of the chosen layout: physical East is the
    // advertised hold-to-close gesture, while short presses remain test input.
    if (controller_test_dialog) {
        if (key == VirtualKey::GamepadB) {
            if (up) controller_test_standard_east_since = 0;
            else if (down && !controller_test_standard_east_since) controller_test_standard_east_since = GetTickCount64();
        }
        return true;
    }
    if (!controller_face_buttons_swapped) return false;
    if (down && !repeat) {
        set_controller_last_input(true);
        if (key == VirtualKey::GamepadA) controller_cancel_focused();
        else controller_activate_focused();
    }
    return true;
}

// NavigationView changes replace the entire page body. Restore controller focus
// into the new body after XAML has laid it out, so narrow/mobile panes do not
// strand focus in the navigation rail.
void focus_new_controller_page() {
    if (!controller_is_last_input || !dispatcher) return;
    dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([]() {
        if (!controller_is_last_input || !content || prompt_kind != 0) return;
        focus_controller_page();
    })));
}

void start_controller_navigation() {
    if (controller_navigation_timer) return;
    controller_navigation_timer = ref new DispatcherTimer();
    TimeSpan interval; interval.Duration = 500000; controller_navigation_timer->Interval = interval;
    controller_navigation_timer->Tick += ref new EventHandler<Platform::Object^>([](Platform::Object^, Platform::Object^) {
        static unsigned previous = 0;
        static bool previous_swap = false;
        static bool wait_for_face_release = false;
        static ULONGLONG next_repeat = 0;
        static ULONGLONG test_cancel_at = 0;
        try {
#ifdef HORIZON_UWP_HAS_SWAPCHAIN_PANEL
            if (launcher_content && launcher_content->Visibility != Visibility::Visible) {
                previous = 0; horizon_uwp_controller_navigation_stop(); return;
            }
#endif
#ifdef HORIZON_UWP_CONTROLLER_AUTOMATION
            // A test-only package reads a controller-state bitmask from its
            // isolated LocalState. Release builds never compile this path.
            unsigned keys = 0;
            const std::wstring input_path = std::wstring(ApplicationData::Current->LocalFolder->Path->Data()) + L"\\controller-automation.txt";
            const HANDLE input = CreateFile2(input_path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, nullptr);
            if (input != INVALID_HANDLE_VALUE) {
                char data[24] = {}; DWORD count = 0;
                if (ReadFile(input, data, sizeof(data) - 1, &count, nullptr)) keys = static_cast<unsigned>(strtoul(data, nullptr, 10));
                CloseHandle(input);
            }
#else
            unsigned keys = horizon_uwp_controller_navigation_read();
#endif
            const unsigned physical_keys = keys;
            const unsigned face = keys & 48;
            if (previous_swap != controller_face_buttons_swapped && face) wait_for_face_release = true;
            previous_swap = controller_face_buttons_swapped;
            if (wait_for_face_release) {
                if (!face) wait_for_face_release = false;
                else keys &= ~48u;
            } else if (controller_face_buttons_swapped) {
                keys = (keys & ~48u) | ((face & 16u) << 1) | ((face & 32u) >> 1);
            }
            if (keys) set_controller_last_input(true);
            const unsigned pressed = keys & ~previous;
            const auto now = GetTickCount64();
            unsigned directions = pressed & 15;
            if (!(keys & 15)) next_repeat = 0;
            else if (directions) next_repeat = now + 350;
            else if (next_repeat && now >= next_repeat) { directions = keys & 15; next_repeat = now + 150; }
            previous = keys;
            // Let the controller test observe buttons without activating controls.
            if (controller_test_dialog) {
                if (controller_test_scroll && (directions & 3)) {
                    const double amount = (directions & 1) ? -50.0 : 50.0;
                    const double offset = (std::max)(0.0, controller_test_scroll->VerticalOffset + amount);
                    controller_test_scroll->ChangeView(nullptr, ref new Platform::Box<double>(offset), nullptr);
                }
                if (!(physical_keys & 32)) test_cancel_at = 0;
                else if (!test_cancel_at) test_cancel_at = now + 1500;
                else if (now >= test_cancel_at) { test_cancel_at = 0; controller_cancel_focused(); }
                if (controller_test_standard_east_since && now - controller_test_standard_east_since >= 1500) {
                    controller_test_standard_east_since = 0;
                    controller_cancel_focused();
                }
                return;
            }
            test_cancel_at = 0;
            if (keys & 64) scroll_controller_page(-24.0);
            if (keys & 128) scroll_controller_page(24.0);
            if (directions) {
                bool moved = false;
                auto focused = dynamic_cast<Control^>(FocusManager::GetFocusedElement());
                const bool in_page = is_in_controller_page(focused);
                const bool in_overlay = profile_flyout_open || is_in_controller_dialog(focused);
                if (in_page && (directions & 12)) {
                    const int delta = (directions & 4) ? -1 : 1;
                    if (auto slider = dynamic_cast<Slider^>(focused)) {
                        const double step = slider->StepFrequency > 0 ? slider->StepFrequency : slider->SmallChange;
                        slider->Value = (std::max)(slider->Minimum, (std::min)(slider->Maximum,
                            slider->Value + delta * step));
                        moved = true;
                    } else if (auto box = dynamic_cast<ComboBox^>(focused)) {
                        const int next = box->SelectedIndex + delta;
                        if (!box->IsDropDownOpen && next >= 0 && next < static_cast<int>(box->Items->Size)) {
                            box->SelectedIndex = next; moved = true;
                        }
                    }
                }
                if (!moved && focused == controller_page_scroll && (directions & 3)) {
                    moved = scroll_controller_page((directions & 1) ? -80.0 : 80.0);
                }
                if (!moved && !in_page && !in_overlay && (directions & 8)) {
                    moved = focus_controller_page();
                }
                if (!moved && in_page && (directions & 3)) {
                    auto next = dynamic_cast<Control^>(FocusManager::FindNextFocusableElement(
                        (directions & 1) ? FocusNavigationDirection::Previous : FocusNavigationDirection::Next));
                    if (next && is_in_controller_page(next)) moved = next->Focus(FocusState::Programmatic);
                    if (!moved) moved = scroll_controller_page((directions & 1) ? -80.0 : 80.0);
                }
                // At the end of a page's authored tab order, keep focus in
                // the page instead of jumping unpredictably into the rail.
                const bool page_vertical = in_page && (directions & 3);
                if (!moved && !page_vertical && !focused) {
                    auto first = dynamic_cast<Control^>(FocusManager::FindFirstFocusableElement(nullptr));
                    if (first) moved = first->Focus(FocusState::Programmatic);
                } else if (!moved && !page_vertical) {
                    if (directions & 1) moved = FocusManager::TryMoveFocus(FocusNavigationDirection::Up);
                    else if (directions & 2) moved = FocusManager::TryMoveFocus(FocusNavigationDirection::Down);
                    else if (directions & 4) moved = FocusManager::TryMoveFocus(FocusNavigationDirection::Left);
                    else if (directions & 8) moved = FocusManager::TryMoveFocus(FocusNavigationDirection::Right);
                }
                if (moved) {
                    auto focused = dynamic_cast<FrameworkElement^>(FocusManager::GetFocusedElement());
                    if (focused) focused->StartBringIntoView();
                    if (controller_navigation_sounds) ElementSoundPlayer::Play(ElementSoundKind::Focus);
                }
            }
            if (pressed & 16) {
                if (controller_navigation_sounds) ElementSoundPlayer::Play(ElementSoundKind::Invoke);
                controller_activate_focused();
            }
            if (pressed & 32) {
                if (controller_navigation_sounds) ElementSoundPlayer::Play(ElementSoundKind::GoBack);
                controller_cancel_focused();
            }
        } catch (Platform::Exception^) { /* Keep the launcher usable if a control has no automation peer. */ }
    });
    controller_navigation_timer->Start();
}
#endif

struct TelemetryDialogContent {
    ScrollViewer^ scroll;
    Platform::Array<ToggleSwitch^>^ toggles;
};

TelemetryDialogContent telemetry_dialog_content(uint32_t mask) {
    auto panel = ref new StackPanel();
    panel->Children->Append(text(L"Why this helps", 16));
    panel->Children->Append(text(L"Optional diagnostics help me find crashes, slowdowns and device-specific issues so I can improve MCHorizonUWP.", 14));
    panel->Children->Append(text(L"Your privacy", 16));
    panel->Children->Append(text(L"Each category is optional and controlled separately for each service. Data is sent only for categories you enable, and each switch describes what that category sends. Bug-report logs are added only after you preview them and choose to attach them. You can change or clear your choices later in Settings.", 14));
    auto toggles = ref new Platform::Array<ToggleSwitch^>(10);
    auto add_toggle = [panel, toggles, mask](unsigned index, const wchar_t* label, const wchar_t* detail) {
        auto control = ref new ToggleSwitch();
        control->Header = ref new Platform::String(label);
        control->IsOn = (mask & (1u << index)) != 0;
        control->HorizontalAlignment = HorizontalAlignment::Stretch;
        toggles[index] = control;
        panel->Children->Append(control);
        panel->Children->Append(text(ref new Platform::String(detail), 12));
    };
    panel->Children->Append(text(L"MCHorizonUWP service", 16));
    add_toggle(4, L"Performance", L"Send the same performance summaries and device details to the MCHorizonUWP service.");
    add_toggle(5, L"Crash reports", L"Send the same scrubbed crash reports to the MCHorizonUWP service.");
    add_toggle(6, L"Bug reports", L"Send the device summary and your submitted report to the MCHorizonUWP service. A log is included only after preview and a separate choice.");
    add_toggle(7, L"Benchmark reports", L"Send version 1 benchmark results, including hardware and graphics details, to the MCHorizonUWP service.");
    add_toggle(9, L"Live player count", L"Send a separate random session ID and live player-count fields to the MCHorizonUWP service.");
    panel->Children->Append(text(L"Official Horizon service", 16));
    add_toggle(0, L"Performance", L"Frame and tick summaries, settings, memory use and device details. Raw frame timings are not sent.");
    add_toggle(1, L"Crash reports", L"Scrubbed crash messages, stack traces and graphics details. No log or world data.");
    add_toggle(2, L"Bug reports", L"Reports you submit include a device summary and your text. A log is included only after preview and a separate attachment choice.");
    add_toggle(3, L"Benchmark reports", L"Version 1 benchmark results, including hardware and graphics details.");
    add_toggle(8, L"Live player count", L"A random session ID, game version, platform and whether LAN play is open. No account, install ID or hardware details.");
    auto scroll = ref new ScrollViewer();
    scroll->Content = panel;
    scroll->MaxHeight = 560;
    return { scroll, toggles };
}

uint32_t telemetry_mask_from(Platform::Array<ToggleSwitch^>^ toggles) {
    uint32_t mask = 0;
    for (unsigned i = 0; i < 10; ++i)
        if (toggles[i] && toggles[i]->IsOn) mask |= 1u << i;
    return mask;
}

Platform::String^ telemetry_game_path() {
    return Platform::String::Concat(ApplicationData::Current->LocalFolder->Path, L"\\game");
}

void show_telemetry_delete_confirmation() {
#ifndef HORIZON_UWP_SHELL_PROBE
    auto game_path = telemetry_game_path();
    auto confirm = ref new ContentDialog();
    confirm->Title = L"Delete telemetry data?";
    confirm->Content = text(L"Horizon will clear queued reports on this device and request deletion of reports already sent to each service. If a service cannot be reached, you can retry later.", 14);
    confirm->PrimaryButtonText = L"Delete data";
    confirm->SecondaryButtonText = L"Cancel";
    horizon_mcp_preparation::setup([&]() { return create_task(confirm->ShowAsync()).then(horizon_mcp_preparation::continuation<ContentDialogResult>([game_path](ContentDialogResult result) {
        if (result != ContentDialogResult::Primary) return;
        ThreadPool::RunAsync(ref new WorkItemHandler(horizon_mcp_preparation::work<IAsyncAction^>([game_path](IAsyncAction^) {
            const int32_t result = horizon_uwp_telemetry_delete(
                reinterpret_cast<const uint16_t*>(game_path->Data()), game_path->Length());
            if (!dispatcher) return;
            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([result]() {
                show_message(L"Data collection", result == 0
                    ? L"Local reports were cleared and both services confirmed deletion."
                    : result == 1
                        ? L"Local reports were cleared. A service could not confirm deletion; choose Delete my telemetry data again to retry."
                        : L"Horizon could not clear the local telemetry queue.");
            })));
        })));
    })); });
#else
    show_message(L"Data collection", L"Telemetry deletion is unavailable in the UI probe.");
#endif
}

void show_telemetry_settings() {
#ifndef HORIZON_UWP_SHELL_PROBE
    auto game_path = telemetry_game_path();
    uint32_t mask = 0;
    int32_t confirmed = 0;
    if (horizon_uwp_telemetry_state(reinterpret_cast<const uint16_t*>(game_path->Data()),
        game_path->Length(), &mask, &confirmed) != 0) {
        show_message(L"Data collection", L"Horizon could not read the current telemetry choices.");
        return;
    }
    (void)confirmed;
    auto dialog = ref new ContentDialog();
    dialog->Title = L"Data collection";
    dialog->PrimaryButtonText = L"Save choices";
    dialog->SecondaryButtonText = L"Cancel";
    const auto content = telemetry_dialog_content(mask);
    dialog->Content = content.scroll;
    auto save_failed = std::make_shared<bool>(false);
    dialog->PrimaryButtonClick += ref new TypedEventHandler<ContentDialog^, ContentDialogButtonClickEventArgs^>(
        [game_path, toggles = content.toggles, save_failed](ContentDialog^, ContentDialogButtonClickEventArgs^) {
            if (horizon_uwp_telemetry_save(reinterpret_cast<const uint16_t*>(game_path->Data()),
                game_path->Length(), telemetry_mask_from(toggles)) != 0) *save_failed = true;
        });
    dialog->Closed += ref new TypedEventHandler<ContentDialog^, ContentDialogClosedEventArgs^>(
        [save_failed](ContentDialog^, ContentDialogClosedEventArgs^) {
            if (*save_failed) show_message(L"Data collection", L"Horizon could not save these choices.");
        });
    dialog->ShowAsync();
#else
    show_message(L"Data collection", L"Telemetry settings are unavailable in the UI probe.");
#endif
}

#ifndef HORIZON_UWP_SHELL_PROBE
struct BugReportDraft {
    Platform::String^ text = L"";
    Platform::String^ log = L"";
    bool previewed = false;
    bool log_available = false;
    bool opening_preview = false;
};

Platform::String^ read_bug_report_log(bool* available) {
    *available = false;
    const auto path = Platform::String::Concat(
        ApplicationData::Current->LocalFolder->Path, L"\\game\\logs\\latest.log");
    HANDLE file = CreateFile2(path->Data(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING, nullptr);
    if (file == INVALID_HANDLE_VALUE) return L"No latest game log is available.";

    constexpr DWORD limit = 65536;
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0) {
        CloseHandle(file);
        return L"The latest game log is empty or could not be read.";
    }
    LARGE_INTEGER offset = {};
    offset.QuadPart = size.QuadPart > limit ? size.QuadPart - limit : 0;
    std::string bytes(static_cast<size_t>(std::min<LONGLONG>(size.QuadPart, limit)), '\0');
    DWORD count = 0;
    const bool read = SetFilePointerEx(file, offset, nullptr, FILE_BEGIN)
        && ReadFile(file, &bytes[0], static_cast<DWORD>(bytes.size()), &count, nullptr) != FALSE;
    CloseHandle(file);
    if (!read || count == 0) return L"The latest game log could not be read.";

    const int needed = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), count, nullptr, 0);
    if (needed <= 0) return L"The latest game log is not valid UTF-8 and cannot be attached.";
    std::wstring wide(needed, L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, bytes.data(), count, &wide[0], needed) != needed)
        return L"The latest game log could not be decoded.";
    *available = true;
    return ref new Platform::String(wide.data(), needed);
}

void show_bug_report_dialog(const std::shared_ptr<BugReportDraft>& draft);

void show_bug_report_log_preview(const std::shared_ptr<BugReportDraft>& draft) {
    draft->log = read_bug_report_log(&draft->log_available);
    auto body = ref new StackPanel();
    body->Children->Append(text(L"Review this latest-log preview. Horizon reads at most the last 64 KiB. The log is not attached unless you later select the separate attachment option.", 14));
    auto preview = ref new TextBox();
    preview->IsReadOnly = true;
    preview->AcceptsReturn = true;
    preview->TextWrapping = TextWrapping::Wrap;
    preview->MinHeight = 280;
    preview->MaxHeight = 480;
    ScrollViewer::SetVerticalScrollBarVisibility(preview, ScrollBarVisibility::Auto);
    preview->Text = draft->log;
    Windows::UI::Xaml::Automation::AutomationProperties::SetName(preview, L"Latest game log preview");
    body->Children->Append(preview);

    auto dialog = ref new ContentDialog();
    dialog->Title = L"Review the latest game log";
    dialog->Content = body;
    dialog->PrimaryButtonText = draft->log_available ? L"I have reviewed this log" : L"Continue without a log";
    dialog->CloseButtonText = L"Back to report";
    horizon_mcp_preparation::setup([&]() { return create_task(dialog->ShowAsync()).then(
        horizon_mcp_preparation::continuation<ContentDialogResult>([draft](ContentDialogResult result) {
            draft->previewed = result == ContentDialogResult::Primary;
            show_bug_report_dialog(draft);
        }), task_continuation_context::use_current()); });
}

void show_bug_report_dialog(const std::shared_ptr<BugReportDraft>& draft) {
    auto body = ref new StackPanel();
    body->Children->Append(text(L"Describe what happened. Your report includes a device summary and only the text you enter here. It is queued only for services where Bug reports are enabled. A log is never added automatically.", 14));
    auto report = ref new TextBox();
    report->Header = L"What happened?";
    report->PlaceholderText = L"Describe the problem and what you expected to happen";
    report->AcceptsReturn = true;
    report->TextWrapping = TextWrapping::Wrap;
    report->MinHeight = 120;
    report->MaxHeight = 320;
    report->MaxLength = 4000;
    report->Text = draft->text;
    Windows::UI::Xaml::Automation::AutomationProperties::SetName(report, L"Bug report text, up to 4000 characters");
    body->Children->Append(report);
    body->Children->Append(text(L"Review the latest log first. After reviewing it, you can separately choose whether to attach it.", 13));
    auto dialog = ref new ContentDialog();
    auto preview_button = action_button(L"Preview latest game log", ref new RoutedEventHandler(
        [draft, report, dialog](Platform::Object^, RoutedEventArgs^) {
            draft->text = report->Text;
            draft->opening_preview = true;
            dialog->Hide();
        }));
    body->Children->Append(preview_button);
    auto attach = ref new CheckBox();
    attach->Content = L"Attach the log I reviewed";
    attach->IsEnabled = draft->previewed && draft->log_available;
    attach->IsChecked = false;
    Windows::UI::Xaml::Automation::AutomationProperties::SetName(attach, L"Attach the log after reviewing it");
    body->Children->Append(attach);

    dialog->Title = L"Report a problem";
    dialog->Content = body;
    dialog->PrimaryButtonText = L"Submit report";
    dialog->SecondaryButtonText = L"Cancel";
    horizon_mcp_preparation::setup([&]() { return create_task(dialog->ShowAsync()).then(
        horizon_mcp_preparation::continuation<ContentDialogResult>([draft, report, attach](ContentDialogResult result) {
            if (draft->opening_preview) {
                draft->opening_preview = false;
                show_bug_report_log_preview(draft);
                return;
            }
            if (result != ContentDialogResult::Primary) return;

            const auto report_text = report->Text;
            const auto attachment_choice = attach->IsChecked;
            const bool attach_log = attach->IsEnabled
                && attachment_choice != nullptr && attachment_choice->Value;
            auto game_path = telemetry_game_path();
            const auto code = horizon_uwp_bug_report_submit(
                reinterpret_cast<const uint16_t*>(game_path->Data()), game_path->Length(),
                reinterpret_cast<const uint16_t*>(report_text->Data()), report_text->Length(),
                attach_log ? reinterpret_cast<const uint16_t*>(draft->log->Data()) : nullptr,
                attach_log ? draft->log->Length() : 0, attach_log ? 1 : 0);
            if (code == -2) {
                show_message(L"Bug report consent required", L"Enable Bug reports for at least one service in Data collection settings, then try again.");
                return;
            }
            if (code == -3) {
                show_message(L"Report not submitted", L"Enter a non-empty report of at most 4000 characters.");
                return;
            }
            if (code == -4) {
                show_message(L"Log preview required", L"Review the latest game log before choosing to attach it.");
                return;
            }
            if (code < 0) {
                show_message(L"Report not submitted", L"Horizon could not queue this report. Check the text and try again.");
                return;
            }

            const uint32_t outcome = static_cast<uint32_t>(code);
            const uint32_t queued = outcome & 3u;
            const uint32_t declined = (outcome >> 8) & 3u;
            const uint32_t failed = (outcome >> 16) & 3u;
            if (queued == 0) {
                show_message(L"Report not submitted", (failed != 0)
                    ? L"Horizon could not save the report to the selected service queue."
                    : L"The selected service queue could not accept another report today.");
                return;
            }
            Platform::String^ result_text = queued == 3
                ? L"Your report was queued for both selected services."
                : (queued & 1u) ? L"Your report was queued for the official Horizon service."
                    : L"Your report was queued for the MCHorizonUWP service.";
            if (declined != 0 || failed != 0)
                result_text = Platform::String::Concat(result_text, L" A selected service could not queue its copy. The successful queue remains saved on this device.");
            show_message(L"Report queued", result_text);
        }), task_continuation_context::use_current()); });
}

void show_bug_report_consent_required() {
    auto dialog = ref new ContentDialog();
    dialog->Title = L"Bug report consent required";
    dialog->Content = text(L"Bug reports are not enabled for either service. Choose Bug reports for the official Horizon service or the MCHorizonUWP service before submitting. Your choices remain independent.", 14);
    dialog->PrimaryButtonText = L"Manage telemetry settings";
    dialog->CloseButtonText = L"Cancel";
    horizon_mcp_preparation::setup([&]() { return create_task(dialog->ShowAsync()).then(horizon_mcp_preparation::continuation<ContentDialogResult>([](ContentDialogResult result) {
        if (result == ContentDialogResult::Primary) show_telemetry_settings();
    }), task_continuation_context::use_current()); });
}

void show_bug_report() {
    auto game_path = telemetry_game_path();
    uint32_t mask = 0;
    int32_t confirmed = 0;
    if (horizon_uwp_telemetry_state(reinterpret_cast<const uint16_t*>(game_path->Data()),
        game_path->Length(), &mask, &confirmed) != 0) {
        show_message(L"Report a problem", L"Horizon could not read the current telemetry choices.");
        return;
    }
    if (!confirmed || (mask & ((1u << 2) | (1u << 6))) == 0) {
        show_bug_report_consent_required();
        return;
    }
    show_bug_report_dialog(std::make_shared<BugReportDraft>());
}
#endif

void show_prompt_dialog(Platform::String^ message, Platform::String^ accounts, unsigned kind, unsigned generation) {
    const auto preparation=horizon_mcp_preparation::capture();
    horizon_mcp_preparation::Scope preparation_scope(preparation);
    if (!horizon_mcp_preparation::allowed(preparation)) return;
    if (profile_flyout && profile_flyout_open) profile_flyout->Hide();
    auto dialog = ref new ContentDialog();
    dialog->Title = kind == 9 ? L"Data collection" : (kind == 1 || kind == 5) ? L"Account Management" : kind == 8 ? L"Add an account" :
        kind == 2 ? L"Microsoft sign-in" : L"Horizon";
    dialog->PrimaryButtonText = kind == 3 ? L"OK" : L"Cancel";
    if (kind == 9) {
        dialog->PrimaryButtonText = L"Confirm choices";
        dialog->SecondaryButtonText = L"Not now";
    }
    auto body = ref new StackPanel();
    body->Children->Append(text(message, 16));
    auto add_action = [dialog, body, generation, preparation](const wchar_t* label, int value) {
        auto action = ref new Button(); action->Content = ref new Platform::String(label);
        action->HorizontalAlignment = HorizontalAlignment::Stretch;
        action->Margin = Thickness(0, 0, 0, 10);
        const auto weak = Platform::WeakReference(dialog);
        action->Click += ref new RoutedEventHandler([weak, value, generation, preparation](Platform::Object^, RoutedEventArgs^) {
            horizon_mcp_preparation::Scope scope(preparation);
            if (!horizon_mcp_preparation::allowed(preparation)) return;
            auto dialog = weak.Resolve<ContentDialog>();
            if (!dialog) return;
            if (generation != prompt_generation.load()) return;
            if (offline_name_box && value == 1) {
                auto name = offline_name_box->Text;
                int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name->Data(), name->Length(), nullptr, 0, nullptr, nullptr);
                offline_input.clear();
                if (needed > 0 && needed <= 64) {
                    offline_input.resize(needed);
                    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name->Data(), name->Length(), &offline_input[0], needed, nullptr, nullptr);
                }
            }
            dialog_result = value;
            dialog->Hide();
        });
        body->Children->Append(action);
    };
    offline_name_box = nullptr;
    switch (kind) {
    case 1:
        add_action(L"Add an account", 1); add_action(L"Choose an account", 2);
        add_action(L"Remove an account", 3); break;
    case 2: break;
    case 3: break;
    case 4: add_action(L"Remove account", 1); break;
    case 5: {
        std::wstring labels = accounts ? accounts->Data() : L"";
        size_t start = 0; int index = 0;
#ifdef HORIZON_UWP_MCP
        mcp_account_options.clear();
#endif
        while (start < labels.size() && index < 16) {
            const auto end = labels.find(L'\n', start);
            auto label = labels.substr(start, end == std::wstring::npos ? end : end - start);
            const auto separator = label.find(L'\t');
            if (separator != std::wstring::npos) label.replace(separator, 1, L" \u2014 ");
#ifdef HORIZON_UWP_MCP
            mcp_account_options.push_back(label);
#endif
            add_action(label.c_str(), 100 + index++);
            if (end == std::wstring::npos) break;
            start = end + 1;
        }
#ifdef HORIZON_UWP_MCP
        mcp_account_option_count = static_cast<unsigned>(index);
#endif
        break;
    }
    case 6: add_action(L"Continue", 1); break;
    case 7:
        offline_input.clear();
        offline_name_box = ref new TextBox(); offline_name_box->Header = L"Player name"; offline_name_box->MaxLength = 16;
#ifdef HORIZON_UWP_SHELL_PROBE
        offline_name_box->Text = L"MockUser";
#endif
        body->Children->Append(offline_name_box); add_action(L"Add account", 1); break;
    case 8:
        add_action(L"Sign in with Microsoft", 1);
        add_action(L"Add an offline account", 2);
        break;
    case 9: {
        const auto content = telemetry_dialog_content(telemetry_dialog_mask);
        dialog->Content = content.scroll;
        dialog_result = -1;
        dialog->PrimaryButtonClick += ref new TypedEventHandler<ContentDialog^, ContentDialogButtonClickEventArgs^>(
            [toggles = content.toggles](ContentDialog^, ContentDialogButtonClickEventArgs^) {
                telemetry_dialog_mask = telemetry_mask_from(toggles);
                dialog_result = 1;
            });
        dialog->SecondaryButtonClick += ref new TypedEventHandler<ContentDialog^, ContentDialogButtonClickEventArgs^>(
            [](ContentDialog^, ContentDialogButtonClickEventArgs^) { dialog_result = 2; });
        break;
    }
    default: choose(-2, generation); return;
    }
    if (kind != 9) dialog->Content = body;
    if (kind != 9) dialog_result = kind == 3 ? 1 : -1;
    active_dialog = dialog;
    dialog->Closed += ref new TypedEventHandler<ContentDialog^, ContentDialogClosedEventArgs^>(
        [generation, kind, preparation](ContentDialog^, ContentDialogClosedEventArgs^) {
            horizon_mcp_preparation::Scope scope(preparation);
            const int result = dialog_result;
            active_dialog = nullptr;
            offline_name_box = nullptr;
            if (horizon_mcp_preparation::allowed(preparation) && generation == prompt_generation.load() && prompt_kind == kind) {
                prompt_kind = 0;
                refresh();
            }
            choose(result, generation);
        });
    dialog->ShowAsync();
}

void show_message(Platform::String^ title, Platform::String^ message) {
    auto dialog = ref new ContentDialog();
    dialog->Title = title;
    dialog->Content = text(message, 15);
    dialog->PrimaryButtonText = L"Close";
    dialog->ShowAsync();
}

void try_pending_tile_launch(unsigned generation) {
    if (pending_tile_launch.empty() || prompt_kind != 0 || !renderer_known || !renderer_available || choice.load() != 0) return;
    const auto argument = pending_tile_launch;
    pending_tile_launch.clear();
    if (argument.compare(0, 7, L"server:") == 0) {
        const auto address = argument.substr(7);
        const auto found = std::find_if(server_entries.begin(), server_entries.end(),
            [&address](const SavedServer& server) { return server.address == address; });
        if (found != server_entries.end() && valid_server_address(address)) {
            quick_connect_address = address; quick_play_world.clear(); quick_benchmark = false; choose(1, generation); return;
        }
    } else if (argument.compare(0, 6, L"world:") == 0) {
        const auto name = argument.substr(6);
        if (!name.empty() && name.size() <= 255 && name != L"." && name != L".." &&
            name.find_first_of(L"\\/:") == std::wstring::npos && name.find(L'\0') == std::wstring::npos) {
            auto local = ApplicationData::Current->LocalFolder->Path;
            const auto path = std::wstring(local->Data(), local->Length()) + L"\\game\\saves\\" + name;
            WIN32_FIND_DATAW info = {}; HANDLE found = FindFirstFileW(path.c_str(), &info);
            if (found != INVALID_HANDLE_VALUE) FindClose(found);
            if (found != INVALID_HANDLE_VALUE && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                quick_play_world = name; quick_connect_address.clear(); quick_benchmark = false; choose(1, generation); return;
            }
        }
    }
    show_message(L"Pinned item unavailable", L"The saved server or world for this tile is no longer available.");
}

using BuildLabelReader = size_t(__cdecl*)(unsigned char*, size_t);
Platform::String^ build_label(BuildLabelReader reader) {
    unsigned char buffer[256];
    const auto length = reader(buffer, sizeof(buffer));
    return length && length <= sizeof(buffer) ? decode(buffer, length) : ref new Platform::String(L"Not recorded");
}
Platform::String^ package_architecture() {
    switch (static_cast<unsigned>(Windows::ApplicationModel::Package::Current->Id->Architecture)) {
    case 0: return L"x86";
    case 5: return L"ARM32";
    case 9: return L"x64";
    case 11: return L"Neutral";
    case 12: return L"ARM64";
    default: return L"Unknown";
    }
}
std::wstring windows_version_label() {
    const auto packed_text = Windows::System::Profile::AnalyticsInfo::VersionInfo->DeviceFamilyVersion;
    const auto packed = _wcstoui64(packed_text->Data(), nullptr, 10);
    wchar_t version[128];
    swprintf_s(version, L"%s %llu.%llu.%llu.%llu",
        Windows::System::Profile::AnalyticsInfo::VersionInfo->DeviceFamily->Data(),
        static_cast<unsigned long long>((packed >> 48) & 0xffff),
        static_cast<unsigned long long>((packed >> 32) & 0xffff),
        static_cast<unsigned long long>((packed >> 16) & 0xffff),
        static_cast<unsigned long long>(packed & 0xffff));
    return version;
}
void open_web_link(const std::wstring& address) {
    try {
        horizon_mcp_preparation::setup([&]() { return create_task(Windows::System::Launcher::LaunchUriAsync(ref new Uri(ref new Platform::String(address.c_str())))); });
    } catch (...) {}
}
std::wstring upstream_release_url() {
    auto release = build_label(horizon_uwp_upstream_release);
    auto commit = build_label(horizon_uwp_upstream_ref);
    std::wstring date(release->Data(), release->Length());
    constexpr wchar_t prefix[] = L"nightly-";
    if (date.rfind(prefix, 0) == 0) date.erase(0, 8);
    std::wstring hash(commit->Data(), commit->Length());
    if (hash.size() > 7) hash.resize(7);
    return L"https://github.com/horizon-rust/horizon/tree/nightly-source/" + date + L"-" + hash;
}
void show_about() {
    const auto package_version = Windows::ApplicationModel::Package::Current->Id->Version;
    wchar_t version[64];
    swprintf_s(version, L"%u.%u.%u.%u", package_version.Major, package_version.Minor,
        package_version.Build, package_version.Revision);
    auto upstream_ref = build_label(horizon_uwp_upstream_ref);
    auto port_ref = build_label(horizon_uwp_port_ref);
    const std::wstring upstream_text(upstream_ref->Data(), upstream_ref->Length());
    const std::wstring port_text(port_ref->Data(), port_ref->Length());
    auto about_text = ref new TextBlock();
    about_text->TextWrapping = TextWrapping::Wrap;
    about_text->FontSize = 14;
    auto add_run = [about_text](const std::wstring& value, bool bold = false, double size = 14.0) {
        auto run = ref new Run();
        run->Text = ref new Platform::String(value.c_str());
        run->FontSize = size;
        if (bold) run->FontWeight = Windows::UI::Text::FontWeights::Bold;
        about_text->Inlines->Append(run);
    };
    auto add_break = [about_text]() { about_text->Inlines->Append(ref new LineBreak()); };
    auto add_link = [about_text](const std::wstring& label, const std::wstring& target) {
        auto link = ref new Hyperlink();
        link->NavigateUri = ref new Uri(ref new Platform::String(target.c_str()));
        auto run = ref new Run();
        run->Text = ref new Platform::String(label.c_str());
        link->Inlines->Append(run);
        about_text->Inlines->Append(link);
    };
    auto release = installed_release();
    auto architecture = package_architecture();
    add_run(L"MCHorizonUWP", true, 18);
    add_break();
    add_run(std::wstring(L"Version ") + version + L" (" + windows_version_label() + L") " +
        std::wstring(architecture->Data(), architecture->Length()));
    add_break();
    add_run(L"Horizon 26.3 (nightly build)");
    add_break();
    add_run(L"Horizon release: ");
    add_run(std::wstring(release->Data(), release->Length()));
    add_break();
    add_run(L"Horizon commit: ");
    add_link(upstream_text, L"https://github.com/horizon-rust/horizon/commit/" + upstream_text);
    add_break();
    add_run(L"UWP integration: ");
    add_link(port_text, L"https://github.com/horizon-rust/horizon/commits/" + port_text);
    add_break(); add_break();
    add_run(L"Copyright \u00A9 2026 Horizon contributors");
    add_break(); add_break();
    add_run(L"A community-built Windows client for Horizon. Minecraft is a trademark of Microsoft Corporation and Mojang AB. This project is not affiliated with or endorsed by them.");
    add_break(); add_break();
    add_run(L"Source code available on ");
    add_link(L"GitHub", L"https://github.com/horizon-rust/horizon");
    add_break();
    add_run(L"Found a bug? Report it here: ");
    add_link(L"Issue Tracker", L"https://github.com/horizon-rust/horizon/issues");
    add_break(); add_break();
    add_link(L"License: MIT", L"https://github.com/horizon-rust/horizon/blob/main/LICENSE");

    auto scroll = ref new ScrollViewer();
    scroll->MaxHeight = 600;
    scroll->MaxWidth = 560;
    scroll->VerticalScrollBarVisibility = ScrollBarVisibility::Auto;
    scroll->Content = about_text;
    auto dialog = ref new ContentDialog();
    dialog->Title = L"About";
    dialog->Content = scroll;
    dialog->PrimaryButtonText = L"OK";
    dialog->ShowAsync();
}

void show_server_dialog(bool direct_connect) {
    auto content = ref new StackPanel();
    content->Spacing = 8;
    auto name = ref new TextBox();
    name->Header = L"Server name";
    name->MaxLength = 64;
    name->Visibility = direct_connect ? Visibility::Collapsed : Visibility::Visible;
    auto address = ref new TextBox();
    address->Header = L"Server address";
    address->PlaceholderText = L"example.org:25565";
    address->MaxLength = 255;
    content->Children->Append(name);
    content->Children->Append(address);

    auto dialog = ref new ContentDialog();
    dialog->Title = direct_connect ? L"Direct connect" : L"Add server";
    dialog->Content = content;
    dialog->PrimaryButtonText = direct_connect ? L"Connect" : L"Add";
    dialog->CloseButtonText = L"Cancel";
    auto operation = dialog->ShowAsync();
    auto context = task_continuation_context::use_current();
    horizon_mcp_preparation::setup([&]() { return create_task(operation).then(horizon_mcp_preparation::continuation<ContentDialogResult>([direct_connect, name, address](ContentDialogResult result) {
        if (result != ContentDialogResult::Primary) return;
        std::wstring server_name(name->Text->Data(), name->Text->Length());
        std::wstring server_address(address->Text->Data(), address->Text->Length());
        while (!server_address.empty() && iswspace(server_address.front())) server_address.erase(0, 1);
        while (!server_address.empty() && iswspace(server_address.back())) server_address.pop_back();
        if (!valid_server_address(server_address)) {
            show_message(L"Server address", L"Enter a valid hostname or IP address with an optional port.");
            return;
        }
        if (direct_connect) {
            quick_connect_address = std::move(server_address);
            quick_play_world.clear(); quick_benchmark = false;
            choose(1, displayed_generation);
            return;
        }
        for (auto& ch : server_name) if (ch == L'\t' || ch == L'\r' || ch == L'\n') ch = L' ';
        if (server_name.empty()) server_name = server_address;
        if (server_name.size() > 64) server_name.resize(64);
        auto name_utf8 = encode_utf8(server_name);
        auto address_utf8 = encode_utf8(server_address);
        auto local = ApplicationData::Current->LocalFolder->Path;
        auto game_path = Platform::String::Concat(local, L"\\game");
        const auto result_code = name_utf8.empty() || address_utf8.empty() ? -1 :
            horizon_uwp_server_list_add(reinterpret_cast<const uint16_t*>(game_path->Data()),
                game_path->Length(), reinterpret_cast<const uint8_t*>(name_utf8.data()), name_utf8.size(),
                reinterpret_cast<const uint8_t*>(address_utf8.data()), address_utf8.size());
        if (result_code == 1) {
            show_message(L"Server already saved", L"That server address is already in your server list.");
            return;
        }
        if (result_code != 0) {
            show_message(L"Could not save server", L"Horizon could not update the Minecraft server list.");
            return;
        }
        load_server_entries();
        update_live_tile();
        refresh();
    }), context); });
}

void import_content(unsigned kind) {
    try {
        auto context = task_continuation_context::use_current();
        horizon_mcp_preparation::setup([&]() { return create_task(ApplicationData::Current->LocalFolder->CreateFolderAsync(L"game", CreationCollisionOption::OpenIfExists))
            .then(horizon_mcp_preparation::continuation<StorageFolder^>([kind](StorageFolder^ game) {
                return horizon_mcp_preparation::setup([=]() {return create_task(game->CreateFolderAsync(kind == 1 ? L"horizon-mods" : L"resourcepacks", CreationCollisionOption::OpenIfExists));});
            }), context).then(horizon_mcp_preparation::continuation<task<StorageFolder^>>([kind](task<StorageFolder^> result) {
                try {
                    auto folder = result.get();
                    auto path = folder->Path;
                    if (horizon_uwp_pick_files(path->Data(), path->Length(), kind) != 0)
                        show_message(L"Import content", L"The file picker could not be opened.");
                } catch (...) { show_message(L"Import content", L"The content folder could not be opened."); }
            }), context); });
    } catch (...) { show_message(L"Import content", L"The content folder could not be opened."); }
}

std::uint64_t directory_bytes(const std::wstring& root, unsigned depth = 0) {
    if (depth > 64) return 0;
    std::wstring pattern = root;
    if (!pattern.empty() && pattern.back() != L'\\') pattern.push_back(L'\\');
    pattern.push_back(L'*');
    WIN32_FIND_DATAW entry = {};
    HANDLE find = FindFirstFileW(pattern.c_str(), &entry);
    if (find == INVALID_HANDLE_VALUE) return 0;
    std::uint64_t total = 0;
    do {
        if (!wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L"..")) continue;
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            std::wstring child = root;
            if (!child.empty() && child.back() != L'\\') child.push_back(L'\\');
            child += entry.cFileName;
            total += directory_bytes(child, depth + 1);
        } else {
            total += (static_cast<std::uint64_t>(entry.nFileSizeHigh) << 32) | entry.nFileSizeLow;
        }
    } while (FindNextFileW(find, &entry));
    FindClose(find);
    return total;
}
std::wstring format_bytes(std::uint64_t bytes) {
    const wchar_t* units[] = { L"B", L"KiB", L"MiB", L"GiB", L"TiB" };
    double value = static_cast<double>(bytes);
    unsigned unit = 0;
    while (value >= 1024.0 && unit + 1 < _countof(units)) { value /= 1024.0; ++unit; }
    wchar_t formatted[64];
    if (unit == 0) swprintf_s(formatted, L"%llu %s", static_cast<unsigned long long>(bytes), units[unit]);
    else swprintf_s(formatted, L"%.1f %s", value, units[unit]);
    return formatted;
}
void count_content(Platform::String^ name, TextBlock^ output) {
    try {
        auto base = ApplicationData::Current->LocalFolder->Path;
        auto path = Platform::String::Concat(Platform::String::Concat(base, L"\\game\\"), name);
        auto context = task_continuation_context::use_current();
        horizon_mcp_preparation::setup([&]() { return create_task(StorageFolder::GetFolderFromPathAsync(path)).then(horizon_mcp_preparation::continuation<StorageFolder^>([](StorageFolder^ folder) {
            return horizon_mcp_preparation::setup([=]() {return create_task(folder->GetItemsAsync());});
        }), context).then(horizon_mcp_preparation::continuation<task<Windows::Foundation::Collections::IVectorView<IStorageItem^>^>>([output, path](task<Windows::Foundation::Collections::IVectorView<IStorageItem^>^> pending) {
            try {
                const auto count = pending.get()->Size;
                const auto bytes = directory_bytes(std::wstring(path->Data(), path->Length()));
                wchar_t value[128];
                swprintf_s(value, L"%u item%s · %s", count, count == 1 ? L"" : L"s", format_bytes(bytes).c_str());
                output->Text = ref new Platform::String(value);
            } catch (...) { output->Text = L"No items yet or folder unavailable."; }
        }), context); });
    } catch (...) { output->Text = L"Storage information is unavailable."; }
}
Button^ action_button(Platform::String^ label, RoutedEventHandler^ handler);
void refresh_save_list(StackPanel^ output) {
    if (live_tile_options != 0) update_live_tile();
    output->Children->Clear();
    output->Children->Append(text(L"Calculating save sizes…", 14));
    auto local = ApplicationData::Current->LocalFolder->Path;
    auto root = Platform::String::Concat(Platform::String::Concat(local, L"\\game\\"), L"saves");
    ThreadPool::RunAsync(ref new WorkItemHandler(horizon_mcp_preparation::work<IAsyncAction^>([output, root, local](IAsyncAction^) {
        struct SaveInfo { std::wstring name; std::wstring path; std::uint64_t bytes; };
        std::vector<SaveInfo> saves;
        const std::wstring save_root(root->Data(), root->Length());
        std::wstring pattern = save_root + L"\\*";
        WIN32_FIND_DATAW entry = {};
        HANDLE find = FindFirstFileW(pattern.c_str(), &entry);
        std::uint64_t total = 0;
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                    (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                    !wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L"..")) continue;
                SaveInfo item; item.name = entry.cFileName; item.path = save_root + L"\\" + item.name;
                item.bytes = directory_bytes(item.path); total += item.bytes; saves.push_back(std::move(item));
            } while (FindNextFileW(find, &entry));
            FindClose(find);
        }
        try {
            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([output, saves, total, local]() {
                output->Children->Clear();
                output->Children->Append(action_button(L"Import save", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) {
                    auto local = ApplicationData::Current->LocalFolder->Path;
                    horizon_mcp_preparation::setup([&]() { return create_task(ApplicationData::Current->LocalFolder->CreateFolderAsync(L"game", CreationCollisionOption::OpenIfExists)).then(horizon_mcp_preparation::continuation<StorageFolder^>([](StorageFolder^ game) {
                        return horizon_mcp_preparation::setup([=]() {return create_task(game->CreateFolderAsync(L"saves", CreationCollisionOption::OpenIfExists));});
                    })).then(horizon_mcp_preparation::continuation<task<StorageFolder^>>([](task<StorageFolder^> pending) {
                        try {
                            auto saves = pending.get(); auto path = saves->Path;
                            if (horizon_uwp_pick_save_folder(path->Data(), path->Length(), 1) != 0)
                                show_message(L"Import save", L"The save folder picker could not be opened.");
                        } catch (...) { show_message(L"Import save", L"The app's saves folder could not be opened."); }
                    })); });
                })));
                if (saves.empty()) output->Children->Append(text(L"No worlds yet.", 14));
                for (const auto& save : saves) {
                    auto row = ref new StackPanel();
                    auto details = ref new Grid();
                    auto icon_column = ref new ColumnDefinition(); icon_column->Width = GridLength(1, GridUnitType::Auto);
                    auto info_column = ref new ColumnDefinition(); info_column->Width = GridLength(1, GridUnitType::Star);
                    details->ColumnDefinitions->Append(icon_column); details->ColumnDefinitions->Append(info_column);
                    auto icon_box = ref new Grid(); icon_box->Width = 56; icon_box->Height = 56; icon_box->Margin = Thickness(0, 0, 12, 0);
                    auto fallback_icon = world_fallback_icon();
                    auto placeholder = icon_placeholder(fallback_icon.c_str());
                    auto image = ref new Image(); image->Width = 56; image->Height = 56; image->Stretch = Stretch::Uniform;
                    image->ImageOpened += ref new RoutedEventHandler([placeholder](Platform::Object^, RoutedEventArgs^) {
                        placeholder->Visibility = Visibility::Collapsed;
                    });
                    image->ImageFailed += ref new ExceptionRoutedEventHandler([placeholder](Platform::Object^, ExceptionRoutedEventArgs^) {
                        placeholder->Visibility = Visibility::Visible;
                    });
                    icon_box->Children->Append(placeholder); icon_box->Children->Append(image);
                    details->Children->Append(icon_box);
                    auto label = text(ref new Platform::String((save.name + L" · " + format_bytes(save.bytes)).c_str()), 14);
                    label->VerticalAlignment = VerticalAlignment::Center;
                    auto info = ref new StackPanel(); Grid::SetColumn(info, 1); info->VerticalAlignment = VerticalAlignment::Center;
                    info->Children->Append(label);
                    details->Children->Append(info);
                    row->Children->Append(details);
                    RecentWorld world{save.name, save.path, {}};
                    const auto icon_uri = world_tile_icon(world, local);
                    if (!icon_uri.empty()) {
                        try {
                            auto bitmap = ref new BitmapImage();
                            bitmap->UriSource = ref new Uri(ref new Platform::String(icon_uri.c_str()));
                            image->Source = bitmap;
                        } catch (Platform::Exception^) {}
                    }
                    auto commands = ref new CommandBar();
                    auto play = ref new AppBarButton(); play->Label = L"Play"; play->Icon = ref new SymbolIcon(Symbol::Play);
                    const auto name = save.name; const auto generation = displayed_generation;
                    play->IsEnabled = !renderer_known || renderer_available;
                    play->Click += ref new RoutedEventHandler([name, generation](Platform::Object^, RoutedEventArgs^) {
                        quick_play_world = name; quick_connect_address.clear(); quick_benchmark = false; choose(1, generation);
                    });
                    commands->PrimaryCommands->Append(play);
                    auto pin = ref new AppBarButton();
                    refresh_secondary_tile_pin(pin, L"world", name);
                    pin->Icon = ref new SymbolIcon(Symbol::Pin);
                    pin->Click += ref new RoutedEventHandler([name](Platform::Object^, RoutedEventArgs^) { toggle_secondary_tile(L"world", name, name); });
                    commands->PrimaryCommands->Append(pin);
                    auto path = save.path;
                    auto export_button = ref new AppBarButton(); export_button->Label = L"Export"; export_button->Icon = ref new SymbolIcon(Symbol::Save);
                    export_button->Click += ref new RoutedEventHandler([path](Platform::Object^, RoutedEventArgs^) {
                        if (horizon_uwp_pick_save_folder(path.c_str(), path.size(), 2) != 0)
                            show_message(L"Export save", L"The save folder picker could not be opened.");
                    });
                    commands->PrimaryCommands->Append(export_button); row->Children->Append(commands);
                    output->Children->Append(row);
                }
                output->Children->Append(text(ref new Platform::String((L"Total saves: " + format_bytes(total)).c_str()), 14));
            })));
        } catch (...) {}
    })));
}

bool clear_directory_contents(const std::wstring& root, const std::wstring& retained_lease, unsigned depth = 0) {
    if (depth > 64) return false;
    std::wstring pattern = root;
    if (!pattern.empty() && pattern.back() != L'\\') pattern.push_back(L'\\');
    pattern.push_back(L'*');
    WIN32_FIND_DATAW entry = {};
    HANDLE find = FindFirstFileW(pattern.c_str(), &entry);
    if (find == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    bool success = true;
    do {
        if (!wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L"..")) continue;
        std::wstring child = root;
        if (!child.empty() && child.back() != L'\\') child.push_back(L'\\');
        child += entry.cFileName;
        // The MCP authority lease remains exclusively held until process exit.
        // It contains no credentials, and retaining it avoids opening a second
        // authority while an explicit data reset is still in progress.
        if (!retained_lease.empty() && _wcsicmp(child.c_str(), retained_lease.c_str()) == 0) continue;
        const bool directory = (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const bool link = (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        if (directory && !link) {
            success = clear_directory_contents(child, retained_lease, depth + 1) && success;
            const auto separator = retained_lease.find_last_of(L"\\/");
            const auto lease_parent = separator == std::wstring::npos ? std::wstring() : retained_lease.substr(0, separator);
            if (lease_parent.empty() || _wcsicmp(child.c_str(), lease_parent.c_str()) != 0)
                success = (RemoveDirectoryW(child.c_str()) != 0) && success;
        } else if (directory) {
            success = (RemoveDirectoryW(child.c_str()) != 0) && success;
        } else {
            SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
            success = (DeleteFileW(child.c_str()) != 0) && success;
        }
    } while (FindNextFileW(find, &entry));
    FindClose(find);
    return success;
}

#ifdef HORIZON_UWP_MCP
void disable_preparation_controls(DependencyObject^ root) {
    if (!root) return;
    if (auto element=dynamic_cast<UIElement^>(root)) element->IsHitTestVisible=false;
    if (auto control=dynamic_cast<Control^>(root)) control->IsEnabled=false;
    const auto count=VisualTreeHelper::GetChildrenCount(root);
    for(int index=0;index<count;++index) disable_preparation_controls(VisualTreeHelper::GetChild(root,index));
}
std::shared_ptr<std::atomic<bool>> cancel_preparation_ui() {
    if (!dispatcher) return {};
    auto completed=std::make_shared<std::atomic<bool>>(false);
    try {
        // Exclusive control callback: it must not capture a read lease and
        // deadlock its own drain. All earlier synchronous UI work ends first.
        dispatcher->RunAsync(CoreDispatcherPriority::Normal,ref new DispatchedHandler([completed]() {
            try {
                disable_preparation_controls(launcher_content);
                if (navigation) navigation->IsEnabled=false;
                auto retired=[&]{std::lock_guard<std::mutex> guard(prompt_choice_mutex);++prompt_generation;choice.store(-1);return mcp_play_handoff.clear();}();
                ++skin_generation;
                if (active_dialog) {dialog_result=-1;active_dialog->Hide();}
                completed->store(true,std::memory_order_release);
            } catch (...) {horizon_uwp_mcp_preparation_fail();}
        }));
    } catch (...) {return {};}
    return completed;
}
void finish_destructive_process(std::shared_ptr<void> intent_owner) {
    if (!dispatcher) return;
    try {
        dispatcher->RunAsync(CoreDispatcherPriority::Normal,ref new DispatchedHandler([intent_owner]() {
#if !defined(_M_ARM)
            try {
                auto restart=CoreApplication::RequestRestartAsync(L"");
                restart->Completed=ref new AsyncOperationCompletedHandler<AppRestartFailureReason>(
                    [intent_owner](IAsyncOperation<AppRestartFailureReason>^ result,Windows::Foundation::AsyncStatus status) {
                        try {if(status==Windows::Foundation::AsyncStatus::Completed && result->GetResults()==AppRestartFailureReason::RestartPending)return;}catch(...){}
                        CoreApplication::Exit();
                    });
                return;
            } catch (...) {}
#endif
            CoreApplication::Exit();
        }));
    } catch (...) {horizon_uwp_trace_shell_event("MCP configuration committed; restart the app to resume");}
}
#endif

bool reset_owned_data() {
    try {
        std::shared_ptr<void> intent_owner;
#ifdef HORIZON_UWP_MCP
        McpDestructive destructive;
        if (!destructive.begin()) return false;
        // Reset removes the whole vault resource. Quiesce authenticated
        // requests and invalidate their queued actions before deleting it.
        mcp_closed.store(true);
        mcp_desired.store(false);
        horizon_uwp_mcp_close_fast();
        {
            std::lock_guard<std::mutex> guard(mcp_lifecycle_mutex);
            if (!stop_mcp_on_worker() || !destructive.wait()) return false;
        }
        destructive.owner->result.store(-1);
        intent_owner=destructive.owner;
#endif
        // No reset-side persistent effect is allowed in the confirmation
        // continuation. This worker reaches these only after exclusive ready.
        tile_generation.fetch_add(1);
        try {
            auto updater=TileUpdateManager::CreateTileUpdaterForApplication();
            updater->EnableNotificationQueue(false);updater->Clear();
        } catch (...) { /* Optional tile cleanup does not block owned-data reset. */ }
        auto vault = ref new PasswordVault();
        try {
            auto entries = vault->FindAllByResource(L"dev.playhorizon.uwp.accounts");
            for (unsigned i = 0; i < entries->Size; ++i) vault->Remove(entries->GetAt(i));
        } catch (Platform::Exception^ error) {
            if (error->HResult != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) return false;
        }
        auto app = ApplicationData::Current;
        std::wstring retained_lease;
#ifdef HORIZON_UWP_MCP
        if (horizon_auth_state_lease_held()) {
            auto local_folder = app->LocalFolder->Path;
            retained_lease.assign(local_folder->Data(), local_folder->Length());
            retained_lease += L"\\mcp-security\\authority.lease";
        }
#endif
        const std::wstring roots[] = {
            std::wstring(app->LocalFolder->Path->Data()),
            std::wstring(app->RoamingFolder->Path->Data()),
            std::wstring(app->LocalCacheFolder->Path->Data()),
            std::wstring(app->TemporaryFolder->Path->Data()),
        };
        for (const auto& root : roots) if (!clear_directory_contents(root, retained_lease)) return false;
        try {
            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([intent_owner]() {
                live_tile_options = 0;
                ApplicationData::Current->LocalSettings->Values->Clear();
                ApplicationData::Current->RoamingSettings->Values->Clear();
#ifdef HORIZON_UWP_MCP
                if(intent_owner) std::static_pointer_cast<McpDestructiveOwner>(intent_owner)->result.store(1);
#endif
                CoreApplication::Exit();
            }));
        } catch (...) { return false; }
        return true;
    } catch (...) { return false; }
}

void confirm_reset_data() {
    auto dialog = ref new ContentDialog();
    dialog->Title = L"Reset all Horizon data?";
    dialog->Content = text(L"This deletes this app's worlds, settings, logs, cache and saved accounts. It does not delete the separately installed shared Minecraft assets package or any exported copies.", 15);
    dialog->PrimaryButtonText = L"Reset and close";
    dialog->CloseButtonText = L"Cancel";
    auto result = dialog->ShowAsync();
    result->Completed = ref new Windows::Foundation::AsyncOperationCompletedHandler<ContentDialogResult>([](IAsyncOperation<ContentDialogResult>^ pending, Windows::Foundation::AsyncStatus status) {
        if (status != Windows::Foundation::AsyncStatus::Completed || pending->GetResults() != ContentDialogResult::Primary) return;
        ThreadPool::RunAsync(ref new WorkItemHandler([](IAsyncAction^) {
            if (!reset_owned_data()) {
                try { dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() {
                    show_message(L"Reset failed", L"Some app data could not be removed. No shared assets package was changed.");
                })); } catch (...) {}
            }
        }));
    });
}
void refresh_app_storage(TextBlock^ output) {
    output->Text = L"Calculating app storage…";
    auto local = ApplicationData::Current->LocalFolder->Path;
    auto roaming = ApplicationData::Current->RoamingFolder->Path;
    auto cache = ApplicationData::Current->LocalCacheFolder->Path;
    auto temporary = ApplicationData::Current->TemporaryFolder->Path;
    auto installed = Windows::ApplicationModel::Package::Current->InstalledLocation->Path;
    ThreadPool::RunAsync(ref new WorkItemHandler(horizon_mcp_preparation::work<IAsyncAction^>([output, local, roaming, cache, temporary, installed](IAsyncAction^) {
        std::uint64_t framework = 0;
        try {
            auto dependencies = Windows::ApplicationModel::Package::Current->Dependencies;
            auto publisher = Windows::ApplicationModel::Package::Current->Id->Publisher;
            for (unsigned i = 0; i < dependencies->Size; ++i) {
                auto dependency = dependencies->GetAt(i);
                auto name = dependency->Id->Name;
                if (name->Length() >= 14 && wcsncmp(name->Data(), L"Horizon.Asset.", 14) == 0 &&
                    wcscmp(dependency->Id->Publisher->Data(), publisher->Data()) == 0)
                    framework += directory_bytes(std::wstring(dependency->InstalledLocation->Path->Data()));
            }
        } catch (...) {}
        const auto local_size = directory_bytes(std::wstring(local->Data()));
        const auto roaming_size = directory_bytes(std::wstring(roaming->Data()));
        const auto cache_size = directory_bytes(std::wstring(cache->Data()));
        const auto temp_size = directory_bytes(std::wstring(temporary->Data()));
        const auto app_data = local_size + roaming_size + cache_size + temp_size;
        const auto client_package = directory_bytes(std::wstring(installed->Data()));
        const auto combined = app_data + client_package + framework;
        std::wstring result = L"App data (local, roaming, cache and temporary): " + format_bytes(app_data) + L"\nInstalled Horizon client: " + format_bytes(client_package) + L"  ·  Shared Horizon assets: " + format_bytes(framework) + L"\nCombined app data and installed packages: " + format_bytes(combined) + L"\nSecure account entries are stored by Windows and are not included in file-size totals.";
        try { dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([output, result]() { output->Text = ref new Platform::String(result.c_str()); }))); }
        catch (...) {}
    })));
}
Button^ action_button(Platform::String^ label, RoutedEventHandler^ handler) {
    auto result = ref new Button();
    result->Content = label;
    result->Margin = Thickness(0, 8, 0, 0);
    result->Click += handler;
    return result;
}

void apply_theme() {
    if (!page) return;
    try {
        if (has_winui) muxc::BackdropMaterial::SetApplyToRootOrPageBackground(page, false);
        page->ClearValue(Control::BackgroundProperty);
        if (accessibility && accessibility->HighContrast) {
            page->Background = surface(false);
            if (navigation) update_navigation_surface(navigation);
            return;
        }
        const auto appearance = resolved_appearance(selected_appearance);
        if (appearance == AppAppearance::Windows11SunValley && has_winui && supports_system_backdrop()) {
            muxc::BackdropMaterial::SetApplyToRootOrPageBackground(page, true);
        } else page->Background = surface(false);
        if (navigation) update_navigation_surface(navigation);
    } catch (Platform::Exception^) {
        page->ClearValue(Control::BackgroundProperty);
    }
}

void update_navigation_surface(DependencyObject^ node) {
    if (!node) return;
    auto element = dynamic_cast<FrameworkElement^>(node);
    if (element) {
        auto split = dynamic_cast<SplitView^>(element);
        if (split && element->Name == L"RootSplitView") {
            // Keep the left pane opaque enough to separate navigation from the
            // Mica page backdrop; leaving this null made Sun Valley transparent.
            split->PaneBackground = surface(false);
            auto content_grid = dynamic_cast<Grid^>(split->Content);
            if (content_grid && content_grid->Name == L"ContentGrid") {
                const auto appearance = resolved_appearance(selected_appearance);
                content_grid->Background = appearance == AppAppearance::Windows10
                    || (accessibility && accessibility->HighContrast) ? surface(false)
                    : ref new SolidColorBrush(Colors::Transparent);
            }
            return;
        }
        if (dynamic_cast<ContentPresenter^>(element) && element->Name == L"ContentPresenter") return;
    }
    const int count = VisualTreeHelper::GetChildrenCount(node);
    for (int i = 0; i < count; ++i) update_navigation_surface(VisualTreeHelper::GetChild(node, i));
}

Border^ narrator_card() {
    namespace speech = horizon_uwp::narrator;
    auto panel = ref new StackPanel();
    panel->Children->Append(text(L"Narrator", 18));
    auto voices = ref new ComboBox();
    voices->Header = L"Narrator voice";
    auto status = text(L"", 14);
    auto preview = std::make_shared<std::unique_ptr<speech::Speech>>();
    auto timer = ref new DispatcherTimer();
    TimeSpan interval{};
    interval.Duration = 500000; // 50 ms
    timer->Interval = interval;
    timer->Tick += ref new EventHandler<Platform::Object^>([preview, status](Platform::Object^ sender, Platform::Object^) {
        if (!*preview) return;
        const auto result = (*preview)->poll();
        if (result == S_FALSE) return;
        safe_cast<DispatcherTimer^>(sender)->Stop();
        preview->reset();
        if (FAILED(result)) status->Text = L"The narrator voice could not be played.";
    });
    panel->Unloaded += ref new RoutedEventHandler([preview, timer](Platform::Object^, RoutedEventArgs^) {
        timer->Stop();
        preview->reset();
    });
    auto add_voice = [voices](Platform::String^ label, Platform::String^ id) {
        auto item = ref new ComboBoxItem();
        item->Content = label;
        item->Tag = id;
        voices->Items->Append(item);
    };
    add_voice(L"System default", L"");
    int selected = 0;
    try {
        const auto saved = speech::saved_voice();
        const auto installed = speech::SpeechSynthesizer::AllVoices;
        for (unsigned i = 0; i < installed->Size; ++i) {
            const auto voice = installed->GetAt(i);
            if (voice->Id == saved) selected = static_cast<int>(voices->Items->Size);
            auto label = voice->DisplayName + L" (" + voice->Language + L")";
            add_voice(label, voice->Id);
        }
        if (voices->Items->Size == 1) status->Text = L"Windows reports no installed narrator voices.";
    } catch (Platform::Exception^) {
        voices->IsEnabled = false;
        status->Text = L"Windows narrator voices are unavailable.";
    }
    voices->SelectedIndex = selected;
    auto saved_index = std::make_shared<int>(selected);
    voices->SelectionChanged += ref new SelectionChangedEventHandler(
        [saved_index, preview, timer, status](Platform::Object^ sender, SelectionChangedEventArgs^) {
            auto combo = safe_cast<ComboBox^>(sender);
            auto item = dynamic_cast<ComboBoxItem^>(combo->SelectedItem);
            if (!item || combo->SelectedIndex == *saved_index) return;
            timer->Stop();
            preview->reset();
            try {
                speech::save_voice(safe_cast<Platform::String^>(item->Tag));
                *saved_index = combo->SelectedIndex;
                status->Text = L"";
            } catch (Platform::Exception^) {
                combo->SelectedIndex = *saved_index;
                status->Text = L"The narrator voice preference could not be saved.";
            }
        });
    auto play = action_button(L"Preview voice", ref new RoutedEventHandler(
        [preview, timer, status](Platform::Object^, RoutedEventArgs^) {
            timer->Stop();
            preview->reset();
            try {
                *preview = std::make_unique<speech::Speech>();
                (*preview)->start(L"This is the Horizon narrator.", 1.0);
                status->Text = L"";
                timer->Start();
            } catch (Platform::Exception^) {
                preview->reset();
                status->Text = L"The narrator voice could not be played.";
            }
        }));
    play->IsEnabled = voices->IsEnabled && voices->Items->Size > 1;
    panel->Children->Append(voices);
    panel->Children->Append(play);
    panel->Children->Append(status);
    return card(panel);
}

void refresh() {
    const auto preparation=horizon_mcp_preparation::capture();
    horizon_mcp_preparation::Scope preparation_scope(preparation);
    if (!horizon_mcp_preparation::allowed(preparation)) return;
    if (!content) return;
#ifdef HORIZON_UWP_MCP
    mcp_home_renderer_status = nullptr;
    mcp_home_start_button = nullptr;
    TextBlock^ home_renderer_status = nullptr;
#endif
#ifndef HORIZON_UWP_SHELL_PROBE
    read_controller_face_swap();
#endif
    server_views.clear();
    auto panel = ref new StackPanel();
    panel->Margin = Thickness(24);
    panel->MaxWidth = 780;
    panel->HorizontalAlignment = HorizontalAlignment::Stretch;
    if (show_settings && prompt_kind == 0) {
        panel->Children->Append(text(L"Settings", 28));
        panel->Children->Append(profile_card());
        auto appearance_card = ref new StackPanel();
        appearance_card->Children->Append(text(L"Appearance", 18));
        auto themes = ref new ComboBox();
        themes->Header = L"App style";
        for (auto label : { L"Automatic", L"Windows 10", L"Windows 10 (Fluent)", L"Windows 11 (Sun Valley)" }) {
            auto item = ref new ComboBoxItem(); item->Content = ref new Platform::String(label);
            themes->Items->Append(item);
        }
        safe_cast<ComboBoxItem^>(themes->Items->GetAt(2))->IsEnabled = supports_acrylic();
        // Keep all three named styles selectable. On Windows 10, the Sun
        // Valley choice uses the Acrylic treatment available on that OS.
        safe_cast<ComboBoxItem^>(themes->Items->GetAt(3))->IsEnabled = true;
        themes->SelectedIndex = static_cast<int>(selected_appearance);
        themes->SelectionChanged += ref new SelectionChangedEventHandler([themes](Platform::Object^, SelectionChangedEventArgs^) {
            if (themes->SelectedIndex < 0 || themes->SelectedIndex > 3) return;
            selected_appearance = static_cast<AppAppearance>(themes->SelectedIndex);
            ApplicationData::Current->LocalSettings->Values->Insert(L"pregame-theme", PropertyValue::CreateInt32(themes->SelectedIndex));
            apply_theme();
            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([]() { refresh(); })));
        });
        appearance_card->Children->Append(themes);
        if ((resolved_appearance(selected_appearance) == AppAppearance::Windows11SunValley) !=
            (resolved_appearance(startup_appearance) == AppAppearance::Windows11SunValley))
            appearance_card->Children->Append(text(L"Colours and materials have updated. Restart the app to finish applying the control styles.", 14));
        if (selected_appearance == AppAppearance::Windows11SunValley && !supports_system_backdrop())
            appearance_card->Children->Append(text(L"This device uses the closest available system material.", 14));
        appearance_card->Children->Append(text(L"Automatic uses the available system materials. The app follows your light, dark and high contrast settings.", 14));
        panel->Children->Append(card(appearance_card));
        auto launch_card = ref new StackPanel();
        launch_card->Children->Append(text(L"Launch settings", 18));
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
        {
            const auto& engines = horizon_uwp::bridge::discover_engines();
            if (!engines.empty()) {
                auto versions = ref new ComboBox();
                versions->Header = L"Minecraft Version";
                const std::wstring current_ver = horizon_uwp::bridge::selected_engine_id();
                int ver_selected_index = 0;
                for (size_t i = 0; i < engines.size(); ++i) {
                    auto item = ref new ComboBoxItem();
                    item->Content = ref new Platform::String(engines[i].display_name.c_str());
                    item->Tag = ref new Platform::String(engines[i].id.c_str());
                    if (engines[i].id == current_ver) ver_selected_index = static_cast<int>(i);
                    versions->Items->Append(item);
                }
                versions->SelectedIndex = ver_selected_index;
                auto version_status = text(
                    Platform::String::Concat(L"Active Horizon engine: ", ref new Platform::String(current_ver.c_str())),
                    14);
                versions->SelectionChanged += ref new SelectionChangedEventHandler(
                    [versions, version_status](Platform::Object^, SelectionChangedEventArgs^) {
                        auto item = dynamic_cast<ComboBoxItem^>(versions->SelectedItem);
                        auto tag = item ? dynamic_cast<Platform::String^>(item->Tag) : nullptr;
                        if (!tag) return;
                        const std::wstring chosen = tag->Data();
                        const bool immediate = horizon_uwp::bridge::select_engine_id(chosen);
                        if (immediate) {
                            version_status->Text = Platform::String::Concat(L"Selected Minecraft ", tag);
                        } else {
                            version_status->Text = Platform::String::Concat(
                                L"Selected Minecraft ",
                                Platform::String::Concat(tag, L". Restart Horizon to launch this version."));
                        }
                    });
                launch_card->Children->Append(versions);
                launch_card->Children->Append(version_status);
            }
        }
#endif
        auto renderers = ref new ComboBox(); renderers->Header = L"Renderer";
        int selected_index = -1;
        for (unsigned id = 0; id != kRendererCount; ++id) {
            if (!renderer_packaged(id)) continue;
            auto item = ref new ComboBoxItem();
            item->Content = renderer_label(id);
            item->Tag = PropertyValue::CreateUInt32(id);
            item->IsEnabled = renderer_known && renderer_availability[id];
            if (id == selected_renderer.load(std::memory_order_acquire)) selected_index = static_cast<int>(renderers->Items->Size);
            renderers->Items->Append(item);
        }
        if (renderers->Items->Size == 0) {
            auto item = ref new ComboBoxItem(); item->Content = L"No renderer is included in this package"; item->IsEnabled = false;
            renderers->Items->Append(item);
        }
        if (selected_index < 0) selected_index = 0;
        renderers->SelectedIndex = selected_index;
        launch_card->Children->Append(renderers);

        // Advanced Direct3D 11 Feature Level selector — visible ONLY when a D3D11 renderer (0 or 3) is active.
        auto d3d11_fl_box = ref new ComboBox();
        d3d11_fl_box->Header = L"Advanced: Direct3D 11 Feature Level";
        d3d11_fl_box->Margin = Thickness(0, 8, 0, 0);
        struct FlOption { const wchar_t* tag; const wchar_t* label; };
        const FlOption fl_options[] = {
            { L"auto", L"Auto (Device Default)" },
            { L"11_1", L"Feature Level 11_1" },
            { L"11_0", L"Feature Level 11_0" },
            { L"10_1", L"Feature Level 10_1" },
            { L"10_0", L"Feature Level 10_0" },
            { L"9_3",  L"Feature Level 9_3" },
            { L"9_1",  L"Feature Level 9_1 (Legacy Mobile)" },
        };
        int fl_sel = 0;
        for (size_t fi = 0; fi < _countof(fl_options); ++fi) {
            auto fitem = ref new ComboBoxItem();
            fitem->Content = ref new Platform::String(fl_options[fi].label);
            fitem->Tag = ref new Platform::String(fl_options[fi].tag);
            if (selected_d3d11_fl == fl_options[fi].tag) fl_sel = static_cast<int>(fi);
            d3d11_fl_box->Items->Append(fitem);
        }
        d3d11_fl_box->SelectedIndex = fl_sel;
        const unsigned cur_rend = selected_renderer.load(std::memory_order_acquire);
        d3d11_fl_box->Visibility = (cur_rend == 0 || cur_rend == 3) ? Visibility::Visible : Visibility::Collapsed;
        d3d11_fl_box->SelectionChanged += ref new SelectionChangedEventHandler(
            [d3d11_fl_box](Platform::Object^, SelectionChangedEventArgs^) {
                auto fitem = dynamic_cast<ComboBoxItem^>(d3d11_fl_box->SelectedItem);
                auto ftag = fitem ? dynamic_cast<Platform::String^>(fitem->Tag) : nullptr;
                if (!ftag) return;
                const std::wstring fl_val(ftag->Data());
                apply_d3d11_feature_level_env(fl_val);
                ApplicationData::Current->LocalSettings->Values->Insert(L"d3d11-feature-level", ftag);
                save_shared_setting_text(L"d3d11-feature-level.txt", fl_val);
            });
        launch_card->Children->Append(d3d11_fl_box);

        renderers->SelectionChanged += ref new SelectionChangedEventHandler(
            [renderers, d3d11_fl_box](Platform::Object^, SelectionChangedEventArgs^) {
                auto item = dynamic_cast<ComboBoxItem^>(renderers->SelectedItem);
                if (!item || !item->Tag) return;
                const unsigned id = safe_cast<IPropertyValue^>(item->Tag)->GetUInt32();
                if (id >= kRendererCount || !renderer_availability[id]) return;
                selected_renderer.store(id, std::memory_order_release);
                renderer_available = true;
                ApplicationData::Current->LocalSettings->Values->Insert(L"game-renderer", PropertyValue::CreateUInt32(id));
                save_shared_setting_text(L"game-renderer.txt", std::to_wstring(id));
                d3d11_fl_box->Visibility = (id == 0 || id == 3) ? Visibility::Visible : Visibility::Collapsed;
                if (renderer_status) renderer_status->Text = Platform::String::Concat(renderer_label(id), L" passed this device's graphics check.");
            });
        renderer_status = text(renderer_known
            ? (renderer_available ? Platform::String::Concat(renderer_label(selected_renderer.load()), L" passed this device's graphics check.")
                : (renderer_failure ? renderer_failure : L"No compatible packaged renderer was detected."))
            : L"The client is checking the graphics adapters available to this app.", 14);
        launch_card->Children->Append(renderer_status);
        panel->Children->Append(card(launch_card));
        panel->Children->Append(narrator_card());
#ifndef HORIZON_UWP_SHELL_PROBE
        auto controller_card = ref new StackPanel();
        controller_card->Children->Append(text(L"Controllers", 18));
        controller_card->Children->Append(text(L"Test connected controllers and their game mappings.", 14));
        controller_card->Children->Append(text(L"Use the right stick to scroll. Press Back to return to page navigation.", 14));
        controller_card->Children->Append(action_button(L"Test controller", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) { show_controller_test(); })));
        auto face_swap = ref new ToggleSwitch();
        face_swap->Header = L"Swap A/B and X/Y";
        auto game_path = Platform::String::Concat(ref new Platform::String(horizon_uwp::bridge::shared_data_root().c_str()), L"\\game");
        const auto face_swap_value = horizon_uwp_controller_face_swap(
            reinterpret_cast<const uint16_t*>(game_path->Data()), game_path->Length(), -1);
        face_swap->IsEnabled = face_swap_value >= 0;
        face_swap->IsOn = face_swap_value > 0;
        auto restoring_face_swap = std::make_shared<bool>(false);
        face_swap->Toggled += ref new RoutedEventHandler([face_swap, game_path, restoring_face_swap](Platform::Object^, RoutedEventArgs^) {
            if (*restoring_face_swap) return;
            const bool enabled = face_swap->IsOn;
            if (horizon_uwp_controller_face_swap(reinterpret_cast<const uint16_t*>(game_path->Data()),
                game_path->Length(), enabled ? 1 : 0) < 0) {
                *restoring_face_swap = true;
                face_swap->IsOn = !enabled;
                *restoring_face_swap = false;
                show_message(L"Controller settings", L"Horizon could not save the button layout.");
            } else controller_face_buttons_swapped = enabled;
        });
        controller_card->Children->Append(face_swap);
        auto controller_sounds = ref new ToggleSwitch();
        controller_sounds->Header = L"Controller navigation sounds";
        controller_sounds->IsOn = controller_navigation_sounds;
        controller_sounds->Toggled += ref new RoutedEventHandler([controller_sounds](Platform::Object^, RoutedEventArgs^) {
            controller_navigation_sounds = controller_sounds->IsOn;
            ApplicationData::Current->LocalSettings->Values->Insert(
                L"controller-navigation-sounds", PropertyValue::CreateBoolean(controller_navigation_sounds));
            update_controller_sounds();
        });
        controller_card->Children->Append(controller_sounds);
        panel->Children->Append(card(controller_card));
#endif
        auto telemetry_card = ref new StackPanel();
        telemetry_card->Children->Append(text(L"Data collection", 18));
        telemetry_card->Children->Append(text(L"Choose separately what the official Horizon service and the MCHorizonUWP service may receive. Bug reports are written by you, and a log is attached only after you preview it and separately choose to include it.", 14));
        telemetry_card->Children->Append(action_button(L"Manage telemetry settings", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) {
            show_telemetry_settings();
        })));
        telemetry_card->Children->Append(action_button(L"Report a problem", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) {
#ifndef HORIZON_UWP_SHELL_PROBE
            show_bug_report();
#else
            show_message(L"Report a problem", L"Bug reports are unavailable in the UI probe.");
#endif
        })));
        telemetry_card->Children->Append(action_button(L"Delete my telemetry data", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) {
            show_telemetry_delete_confirmation();
        })));
        panel->Children->Append(card(telemetry_card));
        auto updates_card = ref new StackPanel();
        updates_card->Children->Append(text(L"Updates", 18));
        auto update_toggle = ref new ToggleSwitch();
        update_toggle->Header = L"Check for updates at startup";
        update_toggle->IsOn = update_checks_enabled.load(std::memory_order_acquire);
        update_toggle->Toggled += ref new RoutedEventHandler([update_toggle](Platform::Object^, RoutedEventArgs^) {
            update_checks_enabled.store(update_toggle->IsOn, std::memory_order_release);
            ApplicationData::Current->LocalSettings->Values->Insert(
                L"update-check-enabled", PropertyValue::CreateBoolean(update_checks_enabled.load(std::memory_order_acquire)));
        });
        updates_card->Children->Append(update_toggle);
        updates_card->Children->Append(text(L"Checks Horizon stable and nightly game releases and MCHorizonUWP client releases. The next startup uses this setting.", 14));
        panel->Children->Append(card(updates_card));
        auto benchmark_card = ref new StackPanel();
        benchmark_card->Children->Append(text(L"Rendering benchmark", 18));
        benchmark_card->Children->Append(text(L"Run Horizon's standard game benchmark. It creates or replaces its own benchmark world and saves the report in the game's benchmarks folder.", 14));
        benchmark_card->Children->Append(text(L"If benchmark reporting is enabled in Data collection settings, the version 1 report is queued for each service you selected.", 14));
        const auto benchmark_generation = displayed_generation;
        auto benchmark_button = action_button(L"Start benchmark", ref new RoutedEventHandler([benchmark_generation](Platform::Object^, RoutedEventArgs^) {
            quick_connect_address.clear(); quick_play_world.clear(); quick_benchmark = true;
            choose(1, benchmark_generation);
        }));
        benchmark_button->IsEnabled = !renderer_known || renderer_available;
        benchmark_card->Children->Append(benchmark_button);
        auto reports_button = action_button(L"Open benchmark reports", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) {
            try {
                if (!Windows::Foundation::Metadata::ApiInformation::IsMethodPresent(L"Windows.System.Launcher", L"LaunchFolderAsync")) {
                    show_message(L"Benchmark reports", L"Reports are saved in the app's game\\benchmarks folder.");
                    return;
                }
                auto context = task_continuation_context::use_current();
                horizon_mcp_preparation::setup([&]() { return create_task(ApplicationData::Current->LocalFolder->CreateFolderAsync(L"game", CreationCollisionOption::OpenIfExists))
                    .then(horizon_mcp_preparation::continuation<StorageFolder^>([](StorageFolder^ game) { return horizon_mcp_preparation::setup([=]() {return create_task(game->CreateFolderAsync(L"benchmarks", CreationCollisionOption::OpenIfExists));}); }), context)
                    .then(horizon_mcp_preparation::continuation<task<StorageFolder^>>([](task<StorageFolder^> result) {
                        try { Windows::System::Launcher::LaunchFolderAsync(result.get()); }
                        catch (Platform::Exception^) { show_message(L"Benchmark reports", L"Could not open the benchmark reports folder."); }
                    }), context); });
            } catch (Platform::Exception^) { show_message(L"Benchmark reports", L"Could not open the benchmark reports folder."); }
        }));
        benchmark_card->Children->Append(reports_button);
        panel->Children->Append(card(benchmark_card));
        auto exit_card = ref new StackPanel();
        exit_card->Children->Append(text(L"When Minecraft quits", 18));
        if (supports_game_restart()) {
            auto exit_behavior = ref new ComboBox();
            exit_behavior->Header = L"After selecting Quit Game";
            for (auto label : { L"Return to Horizon home page", L"Close Horizon" }) {
                auto item = ref new ComboBoxItem(); item->Content = ref new Platform::String(label);
                exit_behavior->Items->Append(item);
            }
            exit_behavior->SelectedIndex = game_exit_behavior.load(std::memory_order_acquire);
            exit_behavior->SelectionChanged += ref new SelectionChangedEventHandler(
                [exit_behavior](Platform::Object^, SelectionChangedEventArgs^) {
                    const int selected = exit_behavior->SelectedIndex;
                    if (selected < 0 || selected > 1) return;
                    game_exit_behavior.store(selected, std::memory_order_release);
                    ApplicationData::Current->LocalSettings->Values->Insert(
                        L"game-quit-behavior", PropertyValue::CreateInt32(selected));
                });
            exit_card->Children->Append(exit_behavior);
            exit_card->Children->Append(text(
                L"Returning to Horizon restarts the launcher so the next game uses a fresh mod session.", 14));
        } else {
            exit_card->Children->Append(text(
                L"Quit Game closes Horizon. Open Horizon again to start another game.", 14));
        }
        panel->Children->Append(card(exit_card));
#ifdef HORIZON_UWP_TOUCH_MOD
        auto touch_card = ref new StackPanel();
        touch_card->Children->Append(text(L"Touch controls", 18));
        auto gyro = ref new ToggleSwitch();
        gyro->Header = L"Gyroscope aiming";
        gyro->OnContent = L"On";
        gyro->OffContent = L"Off";
        gyro->IsOn = gyro_enabled;
        gyro->IsEnabled = gyro_supported;
        auto gyro_sensitivity_slider = ref new Slider();
        gyro_sensitivity_slider->Minimum = 0.25;
        gyro_sensitivity_slider->Maximum = 3.0;
        gyro_sensitivity_slider->StepFrequency = 0.05;
        gyro_sensitivity_slider->Value = gyro_sensitivity;
        gyro_sensitivity_slider->IsEnabled = gyro_supported && gyro_enabled;
        touch_card->Children->Append(gyro);
        touch_card->Children->Append(text(gyro_supported
            ? L"Turn the device to aim while playing. This uses the device gyrometer, not a controller sensor."
            : L"This device does not report a gyrometer.", 14));
        touch_card->Children->Append(text(L"Gyroscope sensitivity", 14));
        touch_card->Children->Append(gyro_sensitivity_slider);
        gyro->Toggled += ref new RoutedEventHandler([gyro, gyro_sensitivity_slider](Platform::Object^, RoutedEventArgs^) {
            bool enabled = false;
            {
                std::lock_guard<std::mutex> guard(gyro_settings_mutex);
                gyro_enabled = gyro->IsOn && gyro_supported;
                enabled = gyro_enabled;
            }
            gyro_sensitivity_slider->IsEnabled = enabled;
            ApplicationData::Current->LocalSettings->Values->Insert(
                L"touch-gyro-enabled", PropertyValue::CreateBoolean(enabled));
        });
        gyro_sensitivity_slider->ValueChanged += ref new RangeBaseValueChangedEventHandler(
            [gyro_sensitivity_slider](Platform::Object^, RangeBaseValueChangedEventArgs^) {
                const double value = std::clamp(gyro_sensitivity_slider->Value, 0.25, 3.0);
                {
                    std::lock_guard<std::mutex> guard(gyro_settings_mutex);
                    gyro_sensitivity = value;
                }
                ApplicationData::Current->LocalSettings->Values->Insert(
                    L"touch-gyro-sensitivity", PropertyValue::CreateDouble(value));
            });
        auto look_sensitivity = ref new Slider();
        look_sensitivity->Minimum = 0.25;
        look_sensitivity->Maximum = 3.0;
        look_sensitivity->StepFrequency = 0.05;
        look_sensitivity->Value = touch_sensitivity;
        touch_card->Children->Append(text(L"Touch look sensitivity", 14));
        touch_card->Children->Append(look_sensitivity);
        look_sensitivity->ValueChanged += ref new RangeBaseValueChangedEventHandler(
            [look_sensitivity](Platform::Object^, RangeBaseValueChangedEventArgs^) {
                const double value = std::clamp(look_sensitivity->Value, 0.25, 3.0);
                {
                    std::lock_guard<std::mutex> guard(gyro_settings_mutex);
                    touch_sensitivity = value;
                }
                ApplicationData::Current->LocalSettings->Values->Insert(
                    L"touch-look-sensitivity", PropertyValue::CreateDouble(value));
            });
        auto control_size = ref new Slider();
        control_size->Minimum = 0.6;
        control_size->Maximum = 1.5;
        control_size->StepFrequency = 0.05;
        control_size->Value = touch_control_scale;
        touch_card->Children->Append(text(L"Touch control size", 14));
        touch_card->Children->Append(control_size);
        control_size->ValueChanged += ref new RangeBaseValueChangedEventHandler(
            [control_size](Platform::Object^, RangeBaseValueChangedEventArgs^) {
                const double value = std::clamp(control_size->Value, 0.6, 1.5);
                {
                    std::lock_guard<std::mutex> guard(gyro_settings_mutex);
                    touch_control_scale = value;
                }
                ApplicationData::Current->LocalSettings->Values->Insert(
                    L"touch-control-size", PropertyValue::CreateDouble(value));
            });
        panel->Children->Append(card(touch_card));
#endif
        auto tile_card = ref new StackPanel();
        tile_card->Children->Append(text(L"Live tile", 18));
        tile_card->Children->Append(text(L"Choose what Horizon rotates through on your Start tile.", 14));
        for (const auto& option : { std::pair<const wchar_t*, unsigned>{L"World names", 1},
                                    {L"Signed-in account and player head", 2},
                                    {L"Saved servers", 4} }) {
            auto toggle = ref new CheckBox();
            toggle->Content = ref new Platform::String(option.first);
            toggle->IsChecked = (live_tile_options & option.second) != 0;
            const unsigned bit = option.second;
            auto changed = ref new RoutedEventHandler([toggle, bit](Platform::Object^, RoutedEventArgs^) {
                auto is_checked = toggle->IsChecked;
                const bool enabled = is_checked != nullptr && is_checked->Value;
                live_tile_options = enabled ? (live_tile_options | bit) : (live_tile_options & ~bit);
                ApplicationData::Current->LocalSettings->Values->Insert(
                    L"live-tile-options", PropertyValue::CreateUInt32(live_tile_options));
                update_live_tile();
            });
            toggle->Checked += changed;
            toggle->Unchecked += changed;
            tile_card->Children->Append(toggle);
        }
        tile_card->Children->Append(text(L"World tiles show recent saves, their icons and game settings. Account tiles include your Minecraft face when available. Server tiles show their status, player count and icon when available.", 14));
        tile_card->Children->Append(action_button(L"Update tile now", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) { update_live_tile(); })));
        panel->Children->Append(card(tile_card));
        panel->Children->Append(text(L"Storage", 18));
        auto worlds_card = ref new StackPanel();
        worlds_card->Children->Append(text(L"Worlds and saves", 16));
        worlds_card->Children->Append(text(L"Import and export make a copy. Existing saves are never replaced.", 14));
        auto save_rows = ref new StackPanel();
        worlds_card->Children->Append(save_rows);
        panel->Children->Append(card(worlds_card)); refresh_save_list(save_rows);
        auto mods_card = ref new StackPanel();
        mods_card->Children->Append(text(L"Mods", 16));
        auto mods_count = text(L"Checking storage\u2026", 14); mods_card->Children->Append(mods_count);
        mods_card->Children->Append(action_button(L"Import mods", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) { import_content(1); })));
        panel->Children->Append(card(mods_card)); count_content(L"horizon-mods", mods_count);
        auto packs_card = ref new StackPanel();
        packs_card->Children->Append(text(L"Resource packs", 16));
        auto packs_count = text(L"Checking storage\u2026", 14); packs_card->Children->Append(packs_count);
        packs_card->Children->Append(action_button(L"Import resource packs", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) { import_content(2); })));
        panel->Children->Append(card(packs_card)); count_content(L"resourcepacks", packs_count);
        auto assets_card = ref new StackPanel();
        assets_card->Children->Append(text(L"Minecraft assets", 16));
        assets_card->Children->Append(text(L"Base assets are provided by the app or its reusable resource framework.", 14));
        panel->Children->Append(card(assets_card));
        auto storage_card = ref new StackPanel();
        storage_card->Children->Append(text(L"Storage management", 16));
        auto storage_total = text(L"Calculating app and shared asset sizes…", 14);
        storage_card->Children->Append(storage_total);
        storage_card->Children->Append(action_button(L"Reset all app data", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) { confirm_reset_data(); })));
        panel->Children->Append(card(storage_card)); refresh_app_storage(storage_total);
        auto about_card = ref new StackPanel();
        about_card->Children->Append(text(L"About", 18));
        about_card->Children->Append(action_button(L"About MCHorizonUWP", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) { show_about(); })));
        panel->Children->Append(card(about_card));
    } else if (show_servers && prompt_kind == 0) {
        load_server_entries();
        panel->Children->Append(text(L"Servers", 28));
        panel->Children->Append(text(L"Saved servers are shared with Minecraft's multiplayer screen.", 14));
        auto commands = ref new CommandBar();
        auto add_server = ref new AppBarButton();
        add_server->Label = L"Add server";
        add_server->Icon = ref new SymbolIcon(Symbol::Add);
        add_server->Click += ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) {
            show_server_dialog(false);
        });
        commands->PrimaryCommands->Append(add_server);
        auto direct_connect = ref new AppBarButton();
        direct_connect->Label = L"Direct connect";
        direct_connect->Icon = ref new SymbolIcon(Symbol::Link);
        direct_connect->Click += ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) {
            show_server_dialog(true);
        });
        commands->PrimaryCommands->Append(direct_connect);
        panel->Children->Append(commands);
        if (server_entries.empty()) panel->Children->Append(text(L"No servers saved yet.", 14));
        for (const auto& server : server_entries) {
            auto server_card = ref new StackPanel();
            auto row = ref new Grid();
            auto icon_col = ref new ColumnDefinition(); icon_col->Width = GridLength(1, GridUnitType::Auto);
            auto info_col = ref new ColumnDefinition(); info_col->Width = GridLength(1, GridUnitType::Star);
            row->ColumnDefinitions->Append(icon_col); row->ColumnDefinitions->Append(info_col);
            auto icon_box = ref new Grid(); icon_box->Width = 56; icon_box->Height = 56; icon_box->Margin = Thickness(0, 0, 12, 0);
            auto fallback_icon = server_fallback_icon();
            auto placeholder = icon_placeholder(fallback_icon.c_str());
            auto image = ref new Image(); image->Width = 56; image->Height = 56; image->Stretch = Stretch::Uniform;
            image->ImageOpened += ref new RoutedEventHandler([placeholder](Platform::Object^, RoutedEventArgs^) {
                placeholder->Visibility = Visibility::Collapsed;
            });
            image->ImageFailed += ref new ExceptionRoutedEventHandler([placeholder](Platform::Object^, ExceptionRoutedEventArgs^) {
                placeholder->Visibility = Visibility::Visible;
            });
            icon_box->Children->Append(placeholder); icon_box->Children->Append(image);
            row->Children->Append(icon_box);
            auto info = ref new StackPanel(); Grid::SetColumn(info, 1);
            info->Children->Append(text(ref new Platform::String(server.name.c_str()), 16));
            info->Children->Append(text(ref new Platform::String(server.address.c_str()), 14));
            auto motd = text(L"Checking server…", 14);
            auto players = text(L"", 14);
            info->Children->Append(motd); info->Children->Append(players);
            row->Children->Append(info); server_card->Children->Append(row);
            ServerView view{motd, players, image, placeholder};
            server_views[server.address] = view;
            const auto details = server_details.find(server.address);
            if (details != server_details.end() && !details->second.pending) apply_server_details(view, details->second);
            const auto address = server.address;
            auto server_commands = ref new CommandBar();
            auto connect = ref new AppBarButton();
            connect->Label = L"Connect";
            connect->Icon = ref new SymbolIcon(Symbol::Play);
            connect->Click += ref new RoutedEventHandler([address](Platform::Object^, RoutedEventArgs^) {
                    quick_connect_address = address;
                    quick_play_world.clear(); quick_benchmark = false;
                    choose(1, displayed_generation);
                });
            server_commands->PrimaryCommands->Append(connect);
            auto remove = ref new AppBarButton();
            remove->Label = L"Remove";
            remove->Icon = ref new SymbolIcon(Symbol::Delete);
            remove->Click += ref new RoutedEventHandler([address](Platform::Object^, RoutedEventArgs^) {
                    auto address_utf8 = encode_utf8(address);
                    auto local = ApplicationData::Current->LocalFolder->Path;
                    auto game_path = Platform::String::Concat(local, L"\\game");
                    const auto result = horizon_uwp_server_list_remove(
                        reinterpret_cast<const uint16_t*>(game_path->Data()), game_path->Length(),
                        reinterpret_cast<const uint8_t*>(address_utf8.data()), address_utf8.size());
                    if (result != 0) {
                        show_message(L"Could not remove server", L"Horizon could not update the Minecraft server list.");
                        return;
                    }
                    load_server_entries();
                    update_live_tile();
                    refresh();
                });
            server_commands->PrimaryCommands->Append(remove);
            auto pin = ref new AppBarButton();
            refresh_secondary_tile_pin(pin, L"server", address);
            pin->Icon = ref new SymbolIcon(Symbol::Pin);
            const auto server_name = server.name;
            pin->Click += ref new RoutedEventHandler([address, server_name](Platform::Object^, RoutedEventArgs^) {
                toggle_secondary_tile(L"server", address, server_name);
            });
            server_commands->PrimaryCommands->Append(pin);
            server_card->Children->Append(server_commands);
            panel->Children->Append(card(server_card));
        }
    } else if (show_saves && prompt_kind == 0) {
        panel->Children->Append(text(L"Worlds and saves", 28));
        panel->Children->Append(text(L"Play or pin a world, or import and export a copy.", 14));
        auto save_rows = ref new StackPanel(); panel->Children->Append(save_rows); refresh_save_list(save_rows);
    } else if (show_mods && prompt_kind == 0) {
        panel->Children->Append(text(L"Mods & Shaders", 28));
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
        {
            const std::wstring active_id = horizon_uwp::bridge::selected_engine_id();
            const auto* installed = horizon_uwp::bridge::find_installed_engine(active_id);
            std::wstring commit;
            horizon_uwp::bridge::EngineCapabilities caps{};
            if (installed) {
                commit = installed->horizon_commit;
                caps = installed->capabilities;
            } else {
                for (const auto& ce : hub_catalog.engines) {
                    if (ce.id == active_id) {
                        commit = ce.horizon_commit;
                        caps = ce.capabilities;
                        break;
                    }
                }
            }
            panel->Children->Append(text(
                ref new Platform::String((L"Compatible horizon-mods for Minecraft " + active_id + L" (LocalState\\mods\\" + active_id + L"\\)").c_str()),
                14));
            if (!hub_status_banner.empty()) {
                panel->Children->Append(text(ref new Platform::String(hub_status_banner.c_str()), 14));
            }

            // Search + Category Filter + Refresh controls
            auto controls = ref new StackPanel();
            controls->Orientation = Orientation::Horizontal;
            controls->Spacing = 8;
            controls->Margin = Thickness(0, 4, 0, 12);

            auto search_box = ref new TextBox();
            search_box->PlaceholderText = L"Search mods, tags, authors...";
            search_box->Width = 240;
            search_box->Text = ref new Platform::String(hub_mods_search.c_str());
            search_box->TextChanged += ref new TextChangedEventHandler([search_box](Platform::Object^, TextChangedEventArgs^) {
                hub_mods_search = search_box->Text ? std::wstring(search_box->Text->Data()) : L"";
                refresh();
            });
            controls->Children->Append(search_box);

            auto filter_box = ref new ComboBox();
            filter_box->Items->Append(L"All");
            filter_box->Items->Append(L"Mods");
            filter_box->Items->Append(L"Packs");
            filter_box->Items->Append(L"Shaders");
            filter_box->Items->Append(L"Installed");
            filter_box->SelectedIndex = hub_mods_filter;
            filter_box->SelectionChanged += ref new SelectionChangedEventHandler([filter_box](Platform::Object^, SelectionChangedEventArgs^) {
                if (filter_box->SelectedIndex >= 0 && filter_box->SelectedIndex != hub_mods_filter) {
                    hub_mods_filter = filter_box->SelectedIndex;
                    refresh();
                }
            });
            controls->Children->Append(filter_box);

            controls->Children->Append(action_button(L"Refresh", ref new RoutedEventHandler(
                [active_id, commit, caps](Platform::Object^, RoutedEventArgs^) {
                    hub_status_banner = L"Fetching horizon-mods catalog...";
                    refresh();
                    horizon_uwp::hub::fetch_compatible_mods_async(active_id, commit, caps,
                        [](std::vector<horizon_uwp::hub::CatalogModEntry> mods) {
                            if (!dispatcher) return;
                            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([mods]() {
                                hub_mods = mods;
                                hub_mods_loaded = true;
                                hub_status_banner = L"Loaded " + std::to_wstring(hub_mods.size()) + L" compatible mod(s).";
                                refresh();
                            }));
                        });
                })));
            panel->Children->Append(controls);

            if (!hub_mods_loaded) {
                hub_mods_loaded = true;
                horizon_uwp::hub::fetch_compatible_mods_async(active_id, commit, caps,
                    [](std::vector<horizon_uwp::hub::CatalogModEntry> mods) {
                        if (!dispatcher) return;
                        dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([mods]() {
                            hub_mods = mods;
                            refresh();
                        }));
                    });
            }

            // Filter mods by search query & category
            std::wstring q_lower = hub_mods_search;
            for (auto& c : q_lower) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
            auto contains_icase = [&](const std::wstring& hay) {
                if (q_lower.empty()) return true;
                std::wstring h = hay;
                for (auto& c : h) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
                return h.find(q_lower) != std::wstring::npos;
            };

            std::map<wchar_t, std::vector<horizon_uwp::hub::CatalogModEntry>> grouped;
            size_t match_count = 0;
            for (const auto& m : hub_mods) {
                if (hub_mods_filter == 1 && m.kind != L"mod") continue;
                if (hub_mods_filter == 2 && m.kind != L"resourcepack" && m.kind != L"datapack") continue;
                if (hub_mods_filter == 3 && m.kind != L"shader" && m.kind != L"shaderpack") continue;
                if (hub_mods_filter == 4 && !m.installed) continue;
                if (!q_lower.empty()) {
                    bool hit = contains_icase(m.name) || contains_icase(m.summary) || contains_icase(m.authors);
                    for (const auto& tg : m.tags) { if (contains_icase(tg)) { hit = true; break; } }
                    if (!hit) continue;
                }
                wchar_t letter = L'#';
                if (!m.name.empty()) {
                    wchar_t ch = m.name[0];
                    if (ch >= L'a' && ch <= L'z') ch = static_cast<wchar_t>(ch - L'a' + L'A');
                    if (ch >= L'A' && ch <= L'Z') letter = ch;
                }
                grouped[letter].push_back(m);
                ++match_count;
            }

            if (match_count == 0) {
                panel->Children->Append(text(
                    hub_mods.empty()
                        ? (L"No catalog mods loaded yet (click Refresh, or drop .hmod files into LocalState\\mods\\" + ref new Platform::String(active_id.c_str()) + L"\\).")
                        : L"No mods match your current search or filter.",
                    14));
            } else {
                // True native UWP SemanticZoom:
                // - ZoomedInView: ListView bound to grouped CollectionViewSource (sticky current letter header on top; tapping any header zooms out!)
                // - ZoomedOutView: GridView of all letters (tapping any letter jumps straight to that section and zooms back in!)
                auto groups = ref new Platform::Collections::Vector<Platform::Object^>();
                for (const auto& kv : grouped) {
                    auto grp = ref new Windows::Foundation::Collections::PropertySet();
                    wchar_t letter_str[2] = { kv.first, L'\0' };
                    grp->Insert(L"Key", ref new Platform::String(letter_str));
                    auto items = ref new Platform::Collections::Vector<Platform::Object^>();
                    for (const auto& mod : kv.second) {
                        auto item = ref new Windows::Foundation::Collections::PropertySet();
                        item->Insert(L"Id", ref new Platform::String(mod.id.c_str()));
                        item->Insert(L"Title", ref new Platform::String((mod.name + L" v" + mod.version).c_str()));
                        std::wstring sub = mod.kind + (mod.installed ? L"  •  Installed" : L"");
                        if (!mod.authors.empty()) sub += L"  •  " + mod.authors;
                        item->Insert(L"Subtitle", ref new Platform::String(sub.c_str()));
                        item->Insert(L"Summary", ref new Platform::String(mod.summary.c_str()));
                        item->Insert(L"IconUrl", ref new Platform::String(mod.icon_url.c_str()));
                        items->Append(item);
                    }
                    grp->Insert(L"Items", items);
                    groups->Append(grp);
                }

                auto cvs = ref new Windows::UI::Xaml::Data::CollectionViewSource();
                cvs->IsSourceGrouped = true;
                cvs->ItemsPath = ref new PropertyPath(L"Items");
                cvs->Source = groups;

                auto zoomed_in = ref new ListView();
                zoomed_in->ItemsSource = cvs->View;
                zoomed_in->IsItemClickEnabled = true;
                zoomed_in->SelectionMode = ListViewSelectionMode::None;
                zoomed_in->ShowsScrollingPlaceholders = false;

                auto group_style = ref new GroupStyle();
                group_style->HidesIfEmpty = true;
                try {
                    group_style->HeaderTemplate = safe_cast<DataTemplate^>(Windows::UI::Xaml::Markup::XamlReader::Load(
                        L"<DataTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>"
                        L"<Border Padding='8,6,8,6' Margin='0,4,0,2'>"
                        L"<TextBlock Text='{Binding Key}' FontSize='22' FontWeight='Bold' />"
                        L"</Border></DataTemplate>"));
                    zoomed_in->ItemTemplate = safe_cast<DataTemplate^>(Windows::UI::Xaml::Markup::XamlReader::Load(
                        L"<DataTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>"
                        L"<Grid Padding='8,8,8,8'>"
                        L"<Grid.ColumnDefinitions><ColumnDefinition Width='Auto'/><ColumnDefinition Width='*'/></Grid.ColumnDefinitions>"
                        L"<Border Grid.Column='0' Width='48' Height='48' CornerRadius='6' Margin='0,0,12,0' VerticalAlignment='Top' Background='#22808080'>"
                        L"<Image Source='{Binding IconUrl}' Stretch='UniformToFill' />"
                        L"</Border>"
                        L"<StackPanel Grid.Column='1' Spacing='2'>"
                        L"<TextBlock Text='{Binding Title}' FontSize='16' FontWeight='SemiBold' TextWrapping='Wrap' />"
                        L"<TextBlock Text='{Binding Subtitle}' FontSize='12' Opacity='0.75' TextWrapping='Wrap' />"
                        L"<TextBlock Text='{Binding Summary}' FontSize='13' Opacity='0.9' TextWrapping='Wrap' MaxLines='2' />"
                        L"</StackPanel></Grid></DataTemplate>"));
                } catch (...) {}
                zoomed_in->GroupStyle->Append(group_style);

                zoomed_in->ItemClick += ref new ItemClickEventHandler([active_id](Platform::Object^, ItemClickEventArgs^ args) {
                    try {
                        auto ps = dynamic_cast<Windows::Foundation::Collections::IPropertySet^>(args->ClickedItem);
                        if (!ps || !ps->HasKey(L"Id")) return;
                        auto id_str = dynamic_cast<Platform::String^>(ps->Lookup(L"Id"));
                        if (!id_str) return;
                        const std::wstring target_id = id_str->Data();
                        for (const auto& mod : hub_mods) {
                            if (mod.id == target_id) {
                                show_mod_detail_dialog(active_id, mod);
                                break;
                            }
                        }
                    } catch (...) {}
                });

                auto zoomed_out = ref new GridView();
                zoomed_out->ItemsSource = cvs->View->CollectionGroups;
                zoomed_out->SelectionMode = ListViewSelectionMode::None;
                try {
                    zoomed_out->ItemTemplate = safe_cast<DataTemplate^>(Windows::UI::Xaml::Markup::XamlReader::Load(
                        L"<DataTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>"
                        L"<Border Width='56' Height='56' CornerRadius='6' Background='{ThemeResource SystemControlHighlightAccentBrush}' Margin='4'>"
                        L"<TextBlock Text='{Binding Group.Key}' FontSize='22' FontWeight='Bold' Foreground='White' "
                        L"HorizontalAlignment='Center' VerticalAlignment='Center' />"
                        L"</Border></DataTemplate>"));
                } catch (...) {}

                auto sz = ref new SemanticZoom();
                sz->ZoomedInView = zoomed_in;
                sz->ZoomedOutView = zoomed_out;
                sz->Height = 460;
                panel->Children->Append(sz);
            }
        }
#else
        panel->Children->Append(text(L"Drop .hmod files into LocalState\\mods\\.", 14));
#endif
    } else if (show_logs && prompt_kind == 0) {
        panel->Children->Append(text(L"Logs", 28));
        panel->Children->Append(text(L"Latest game log", 18));
        auto log = ref new TextBox(); log->IsReadOnly = true; log->AcceptsReturn = true;
        log->TextWrapping = TextWrapping::Wrap; log->MinHeight = 240;
        panel->Children->Append(log);
        panel->Children->Append(text(L"Launcher and renderer handoff", 18));
        auto shell_log = ref new TextBox(); shell_log->IsReadOnly = true; shell_log->AcceptsReturn = true;
        shell_log->TextWrapping = TextWrapping::Wrap; shell_log->MinHeight = 160;
        panel->Children->Append(shell_log);
        panel->Children->Append(action_button(L"Refresh", ref new RoutedEventHandler(
            [log, shell_log](Platform::Object^, RoutedEventArgs^) {
                load_latest_log(log);
                load_shell_log(shell_log);
            })));
        load_latest_log(log);
        load_shell_log(shell_log);
    } else if (show_news && prompt_kind == 0) {
        panel->Children->Append(text(L"What's new", 28));
        panel->Children->Append(text(installed_release(), 18));
        auto notes = text(L"Loading release notes\u2026", 14);
        panel->Children->Append(notes);
        load_installed_notes(notes);
        panel->Children->Append(action_button(L"Open this Horizon release source", ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) { open_web_link(upstream_release_url()); })));
    } else if (prompt_kind == 0) {
        auto logo = ref new Image();
        auto logo_bitmap = ref new BitmapImage();
        logo_bitmap->UriSource = ref new Uri(L"ms-appx:///Assets/Square150x150Logo.png");
        logo->Source = logo_bitmap; logo->Width = 64; logo->Height = 64;
        logo->Margin = Thickness(0, 0, 0, 12);
        panel->Children->Append(logo);
        panel->Children->Append(text(L"Horizon", 32));
        panel->Children->Append(text(prompt_text, 16));
        if (update_notice_text && update_notice_text->Length() > 0) {
            auto updates = ref new StackPanel();
            updates->Children->Append(text(L"Updates available", 18));
            updates->Children->Append(text(update_notice_text, 14));
            panel->Children->Append(card(updates));
        }
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
        if (!hub_catalog_fetched) {
            hub_catalog_fetched = true;
            horizon_uwp::bridge::register_package_catalog_watcher([]() {
                if (!dispatcher) return;
                dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() {
                    hub_status_banner = L"Engine packages refreshed.";
                    refresh();
                }));
            });
            horizon_uwp::hub::probe_installed_protocol_engines_async(hub_catalog, []() {
                if (!dispatcher) return;
                dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() { refresh(); }));
            });
            horizon_uwp::hub::fetch_releases_catalog_async([](horizon_uwp::hub::ReleasesCatalog cat) {
                if (!dispatcher) return;
                dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([cat]() {
                    hub_catalog = cat;
                    horizon_uwp::hub::probe_installed_protocol_engines_async(hub_catalog, []() {
                        if (!dispatcher) return;
                        dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() { refresh(); }));
                    });
                    if (cat.from_network && horizon_uwp::hub::is_newer_version(cat.launcher.version, horizon_uwp::hub::kLauncherVersion)) {
                        hub_status_banner = L"Launcher update v" + cat.launcher.version + L" available.";
                    }
                    refresh();
                }));
            });
        }
        if (hub_catalog.from_network && !hub_launcher_update_dismissed &&
            horizon_uwp::hub::is_newer_version(hub_catalog.launcher.version, horizon_uwp::hub::kLauncherVersion)) {
            auto upd_card = ref new StackPanel();
            upd_card->Spacing = 6;
            auto title = text(ref new Platform::String((L"Launcher Update Available (v" + hub_catalog.launcher.version + L")").c_str()), 16);
            title->FontWeight = Windows::UI::Text::FontWeights::SemiBold;
            upd_card->Children->Append(title);
            for (const auto& line : hub_catalog.launcher.changelog) {
                upd_card->Children->Append(text(ref new Platform::String((L"- " + line).c_str()), 13));
            }
            auto btn_row = ref new StackPanel();
            btn_row->Orientation = Orientation::Horizontal;
            btn_row->Spacing = 8;
            auto update_now = ref new Button();
            update_now->Content = horizon_uwp::bridge::is_xbox_device() ? L"Update Instructions" : L"Update Now";
            auto launcher_copy = hub_catalog.launcher;
            update_now->Click += ref new RoutedEventHandler([launcher_copy](Platform::Object^, RoutedEventArgs^) {
                horizon_uwp::hub::show_launcher_update_dialog(launcher_copy, [](std::wstring status, uint64_t received, uint64_t total, bool active) {
                    if (!dispatcher) return;
                    dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([status, received, total, active]() {
                        hub_status_banner = status;
                        hub_progress_active = active;
                        hub_progress_received = received;
                        hub_progress_total = total;
                        refresh();
                    }));
                });
            });
            auto later_btn = ref new Button();
            later_btn->Content = L"Later";
            later_btn->Click += ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) {
                hub_launcher_update_dismissed = true;
                refresh();
            });
            btn_row->Children->Append(update_now);
            btn_row->Children->Append(later_btn);
            upd_card->Children->Append(btn_row);
            panel->Children->Append(card(upd_card));
        }
        {
            const std::wstring cur_id = horizon_uwp::bridge::selected_engine_id();
            const auto* cur_inst = horizon_uwp::bridge::find_installed_engine(cur_id);
            if (cur_inst && cur_inst->channel != L"custom" && !hub_progress_active) {
                for (const auto& ce : hub_catalog.engines) {
                    if (ce.id == cur_id && horizon_uwp::hub::is_newer_version(ce.engine_version, cur_inst->engine_version)) {
                        auto ecard = ref new StackPanel();
                        ecard->Spacing = 6;
                        auto etitle = text(ref new Platform::String(
                            (L"Engine Update Available: Minecraft " + ce.minecraft_version + L" Engine (v" + cur_inst->engine_version + L" -> v" + ce.engine_version + L")").c_str()), 15);
                        etitle->FontWeight = Windows::UI::Text::FontWeights::SemiBold;
                        ecard->Children->Append(etitle);
                        for (const auto& line : ce.changelog) {
                            ecard->Children->Append(text(ref new Platform::String((L"- " + line).c_str()), 13));
                        }
                        auto ebtn = ref new Button();
                        ebtn->Content = ref new Platform::String((L"Update Engine (v" + cur_inst->engine_version + L" -> v" + ce.engine_version + L")").c_str());
                        auto ce_copy = ce;
                        ebtn->Click += ref new RoutedEventHandler([cur_id, ce_copy](Platform::Object^, RoutedEventArgs^) {
                            if (horizon_uwp::bridge::is_xbox_device()) {
                                horizon_uwp::hub::show_xbox_supporting_package_dialog(cur_id, []() {
                                    if (!dispatcher) return;
                                    dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() { refresh(); }));
                                });
                            } else {
                                horizon_uwp::hub::download_and_install_engine_async(
                                    ce_copy,
                                    [](std::wstring status, uint64_t received, uint64_t total, bool active) {
                                        if (!dispatcher) return;
                                        dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([status, received, total, active]() {
                                            hub_status_banner = status;
                                            hub_progress_active = active;
                                            hub_progress_received = received;
                                            hub_progress_total = total;
                                            refresh();
                                        }));
                                    },
                                    nullptr,
                                    [cur_id]() {
                                        horizon_uwp::bridge::refresh_engines();
                                        horizon_uwp::hub::probe_installed_protocol_engines_async(hub_catalog, [cur_id]() {
                                            if (!dispatcher) return;
                                            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([cur_id]() {
                                                hub_status_banner = L"Minecraft " + cur_id + L" engine updated!";
                                                refresh();
                                            }));
                                        });
                                    });
                            }
                        });
                        ecard->Children->Append(ebtn);
                        panel->Children->Append(card(ecard));
                        break;
                    }
                }
            }
        }
        hub_status_text_block = nullptr;
        hub_progress_bar = nullptr;
        if (!hub_status_banner.empty() || hub_progress_active) {
            auto hub_card = ref new StackPanel();
            auto status_tb = text(ref new Platform::String(hub_status_banner.c_str()), 14);
            hub_status_text_block = status_tb;
            hub_card->Children->Append(status_tb);
            if (hub_progress_active) {
                auto pb = ref new ProgressBar();
                pb->Minimum = 0.0;
                pb->Maximum = 100.0;
                pb->Height = 8.0;
                pb->Margin = Thickness(0, 4, 0, 4);
                if (hub_progress_total > 0) {
                    pb->IsIndeterminate = false;
                    double pct = (static_cast<double>(hub_progress_received) * 100.0) / static_cast<double>(hub_progress_total);
                    if (pct > 100.0) pct = 100.0;
                    pb->Value = pct;
                } else {
                    pb->IsIndeterminate = true;
                }
                hub_progress_bar = pb;
                hub_card->Children->Append(pb);
            }
            panel->Children->Append(card(hub_card));
        }
        {
            const std::wstring active_id = horizon_uwp::bridge::selected_engine_id();
            const auto* active_installed = horizon_uwp::bridge::find_installed_engine(active_id);
            if (!active_installed && !hub_progress_active) {
                horizon_uwp::hub::CatalogEngineEntry catalog_copy{};
                if (catalog_copy.id.empty()) {
                    catalog_copy.id = active_id;
                    catalog_copy.display_name = L"Minecraft " + active_id + L" Engine v1.0.0";
                }
                for (const auto& ce : hub_catalog.engines) {
                    if (ce.id == active_id) { catalog_copy = ce; break; }
                }
                auto hero = ref new StackPanel();
                hero->Spacing = 8;
                auto ht = text(ref new Platform::String((catalog_copy.display_name + L" Required").c_str()), 18);
                ht->FontWeight = Windows::UI::Text::FontWeights::SemiBold;
                ht->Margin = Thickness(0);
                hero->Children->Append(ht);
                auto hs = text(L"Install the modular engine Optional Package to enable Play, Microsoft Sign-In, and Asset Preparation.", 13);
                hs->Opacity = 0.8;
                hs->Margin = Thickness(0, 0, 0, 4);
                hero->Children->Append(hs);
                auto install_btn = ref new Button();
                install_btn->Content = ref new Platform::String((L"Install " + catalog_copy.display_name).c_str());
                install_btn->Padding = Thickness(18, 10, 18, 10);
                install_btn->FontWeight = Windows::UI::Text::FontWeights::SemiBold;
                try {
                    auto res = Application::Current->Resources;
                    if (res->HasKey(L"AccentButtonStyle")) {
                        install_btn->Style = safe_cast<Windows::UI::Xaml::Style^>(res->Lookup(L"AccentButtonStyle"));
                    }
                } catch (...) {}
                install_btn->Click += ref new RoutedEventHandler([active_id, catalog_copy](Platform::Object^, RoutedEventArgs^) {
                    if (horizon_uwp::bridge::is_xbox_device()) {
                        horizon_uwp::hub::show_xbox_supporting_package_dialog(active_id, []() {
                            if (!dispatcher) return;
                            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() { refresh(); }));
                        });
                    } else {
                        hub_download_title = L"Installing " + catalog_copy.display_name;
                        horizon_uwp::hub::download_and_install_engine_async(
                            catalog_copy,
                            [](std::wstring status, uint64_t received, uint64_t total, bool active) {
                                if (!dispatcher) return;
                                dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([status, received, total, active]() {
                                    const bool was_active = hub_progress_active;
                                    hub_status_banner = status;
                                    hub_progress_active = active;
                                    hub_progress_received = received;
                                    hub_progress_total = total;
                                    if (was_active == active && hub_status_text_block && (!active || hub_progress_bar)) {
                                        hub_status_text_block->Text = ref new Platform::String(status.c_str());
                                        if (hub_progress_bar) {
                                            if (total > 0) {
                                                hub_progress_bar->IsIndeterminate = false;
                                                double pct = (static_cast<double>(received) * 100.0) / static_cast<double>(total);
                                                if (pct > 100.0) pct = 100.0;
                                                hub_progress_bar->Value = pct;
                                            } else {
                                                hub_progress_bar->IsIndeterminate = true;
                                            }
                                        }
                                    } else {
                                        refresh();
                                    }
                                }));
                            },
                            [active_id, catalog_copy]() {
                                if (!dispatcher) return;
                                dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([active_id, catalog_copy]() {
                                    std::wstring cid = active_id;
                                    for (wchar_t& ch : cid) { if (ch == L'.') ch = L'-'; }
                                    const std::wstring appx = L"MCHorizonUWP.Engine." + cid + L"_" + horizon_uwp::bridge::current_architecture() + L".appx";
                                    horizon_uwp::hub::show_device_portal_install_dialog(active_id, appx, catalog_copy.download_url, false, []() {
                                        if (!dispatcher) return;
                                        dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() { refresh(); }));
                                    });
                                }));
                            },
                            [active_id]() {
                                horizon_uwp::bridge::refresh_engines();
                                horizon_uwp::hub::probe_installed_protocol_engines_async(hub_catalog, [active_id]() {
                                    if (!dispatcher) return;
                                    dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([active_id]() {
                                        hub_status_banner = L"Minecraft " + active_id + L" engine installed!";
                                        refresh();
                                    }));
                                });
                            });
                    }
                });
                hero->Children->Append(install_btn);
                panel->Children->Append(card(hero));
            }
        }
#endif
        auto renderer_status = text(renderer_known
            ? (renderer_available ? Platform::String::Concat(renderer_label(selected_renderer.load()), L" is ready.")
                : (renderer_failure ? renderer_failure : L"No compatible renderer was detected."))
            : L"Checking graphics support…", 14);
        panel->Children->Append(renderer_status);
#ifdef HORIZON_UWP_MCP
        home_renderer_status = renderer_status;
#endif
        panel->Children->Append(profile_card());
    }
    auto scroll = ref new ScrollViewer();
#ifndef HORIZON_UWP_SHELL_PROBE
    controller_page_scroll = scroll;
    if (show_logs || show_news) scroll->IsTabStop = true;
#endif
    scroll->HorizontalScrollMode = ScrollMode::Disabled;
    scroll->HorizontalScrollBarVisibility = ScrollBarVisibility::Disabled;
    auto layout = ref new Grid();
    layout->Children->Append(panel);
    scroll->Content = layout;
    if (!show_settings && !show_servers && !show_saves && !show_mods && !show_logs && !show_news && prompt_kind == 0) {
        auto root = ref new Grid();
        auto body_row = ref new RowDefinition(); body_row->Height = GridLength(1, GridUnitType::Star);
        auto commands_row = ref new RowDefinition(); commands_row->Height = GridLength(1, GridUnitType::Auto);
        root->RowDefinitions->Append(body_row); root->RowDefinitions->Append(commands_row);
        root->Children->Append(scroll);
        auto commands = ref new CommandBar();
        auto start = ref new AppBarButton();
        const auto generation = displayed_generation;
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
        {
            const auto& installed_engines = horizon_uwp::bridge::discover_engines();
            const std::wstring active_id = horizon_uwp::bridge::selected_engine_id();
            const auto* active_installed = horizon_uwp::bridge::find_installed_engine(active_id);
            const horizon_uwp::hub::CatalogEngineEntry* active_catalog = nullptr;
            for (const auto& ce : hub_catalog.engines) {
                if (ce.id == active_id) { active_catalog = &ce; break; }
            }

            // Engine Version Selector Pill immediately to the left of the primary PLAY CTA!
            std::wstring pill_label;
            if (active_installed) {
                pill_label = L"Minecraft " + active_installed->minecraft_version + L" Engine v" + active_installed->engine_version;
            } else if (active_catalog) {
                pill_label = L"Minecraft " + active_catalog->minecraft_version + L" Engine v" + active_catalog->engine_version;
            } else {
                pill_label = L"Minecraft " + active_id + L" Engine";
            }
            if (!active_installed) {
                pill_label += L" (Not Installed)";
            }

            auto pill_btn = ref new Button();
            pill_btn->Content = ref new Platform::String(pill_label.c_str());
            pill_btn->Margin = Thickness(12, 6, 8, 6);
            pill_btn->MaxWidth = 360;
            auto flyout = ref new MenuFlyout();
            std::vector<std::wstring> seen_ids;
            auto add_version_item = [&](const std::wstring& id, const std::wstring& label, bool is_installed, bool abi_ok) {
                for (const auto& s : seen_ids) { if (s == id) return; }
                seen_ids.push_back(id);
                auto mi = ref new MenuFlyoutItem();
                std::wstring full = label;
                if (!abi_ok) full += L" - Launcher Update Required";
                else if (is_installed) full += L" (Installed)";
                else full += L" (Available)";
                mi->Text = ref new Platform::String(full.c_str());
                mi->Click += ref new RoutedEventHandler([id](Platform::Object^, RoutedEventArgs^) {
                    const bool immediate = horizon_uwp::bridge::select_engine_id(id);
                    hub_mods_loaded = false;
                    hub_status_banner = immediate
                        ? (L"Selected Minecraft " + id + L".")
                        : (L"Selected Minecraft " + id + L". Restart Horizon to switch active engine.");
                    refresh();
                });
                flyout->Items->Append(mi);
            };
            for (const auto& eng : installed_engines) {
                add_version_item(eng.id, eng.display_name, true, eng.abi_compatible);
            }
            for (const auto& ce : hub_catalog.engines) {
                add_version_item(ce.id, ce.display_name, horizon_uwp::bridge::find_installed_engine(ce.id) != nullptr, ce.abi_compatible());
            }
            flyout->Items->Append(ref new MenuFlyoutSeparator());
            auto refresh_item = ref new MenuFlyoutItem();
            refresh_item->Text = L"Refresh Engines";
            refresh_item->Click += ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) {
                horizon_uwp::bridge::refresh_engines();
                horizon_uwp::hub::probe_installed_protocol_engines_async(hub_catalog, []() {
                    if (!dispatcher) return;
                    dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() {
                        hub_status_banner = L"Refreshed installed engines.";
                        refresh();
                    }));
                });
            });
            flyout->Items->Append(refresh_item);
            pill_btn->Flyout = flyout;
            commands->Content = pill_btn;

            const bool abi_ok = active_installed ? active_installed->abi_compatible
                : (active_catalog ? active_catalog->abi_compatible() : true);
            const bool assets_ready = active_installed && horizon_uwp::hub::has_prepared_assets_for(active_installed->minecraft_version);

            if (!abi_ok) {
                start->Label = L"Launcher Update Required";
                start->Icon = ref new SymbolIcon(Symbol::Important);
                start->IsEnabled = false;
            } else if (!active_installed) {
                start->Label = L"Install Engine";
                start->Icon = ref new SymbolIcon(Symbol::Download);
                start->IsEnabled = true;
                auto catalog_copy = active_catalog ? *active_catalog : horizon_uwp::hub::CatalogEngineEntry{};
                if (catalog_copy.id.empty()) {
                    catalog_copy.id = active_id;
                    catalog_copy.display_name = L"Minecraft " + active_id + L" Engine v1.0.0";
                }
                start->Click += ref new RoutedEventHandler([active_id, catalog_copy](Platform::Object^, RoutedEventArgs^) {
                    if (horizon_uwp::bridge::is_xbox_device()) {
                        horizon_uwp::hub::show_xbox_supporting_package_dialog(active_id, []() {
                            if (!dispatcher) return;
                            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() { refresh(); }));
                        });
                    } else {
                        hub_download_title = L"Installing " + catalog_copy.display_name;
                        horizon_uwp::hub::download_and_install_engine_async(
                            catalog_copy,
                            [](std::wstring status, uint64_t received, uint64_t total, bool active) {
                                if (!dispatcher) return;
                                dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([status, received, total, active]() {
                                    const bool was_active = hub_progress_active;
                                    hub_status_banner = status;
                                    hub_progress_active = active;
                                    hub_progress_received = received;
                                    hub_progress_total = total;
                                    if (was_active == active && hub_status_text_block && (!active || hub_progress_bar)) {
                                        hub_status_text_block->Text = ref new Platform::String(status.c_str());
                                        if (hub_progress_bar) {
                                            if (total > 0) {
                                                hub_progress_bar->IsIndeterminate = false;
                                                double pct = (static_cast<double>(received) * 100.0) / static_cast<double>(total);
                                                if (pct > 100.0) pct = 100.0;
                                                hub_progress_bar->Value = pct;
                                            } else {
                                                hub_progress_bar->IsIndeterminate = true;
                                            }
                                        }
                                    } else {
                                        refresh();
                                    }
                                }));
                            },
                            [active_id, catalog_copy]() {
                                if (!dispatcher) return;
                                dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([active_id, catalog_copy]() {
                                    std::wstring cid = active_id;
                                    for (wchar_t& ch : cid) { if (ch == L'.') ch = L'-'; }
                                    const std::wstring appx = L"MCHorizonUWP.Engine." + cid + L"_" + horizon_uwp::bridge::current_architecture() + L".appx";
                                    horizon_uwp::hub::show_device_portal_install_dialog(active_id, appx, catalog_copy.download_url, false, []() {
                                        if (!dispatcher) return;
                                        dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() { refresh(); }));
                                    });
                                }));
                            },
                            [active_id]() {
                                horizon_uwp::bridge::refresh_engines();
                                horizon_uwp::hub::probe_installed_protocol_engines_async(hub_catalog, [active_id]() {
                                    if (!dispatcher) return;
                                    dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([active_id]() {
                                        hub_status_banner = L"Minecraft " + active_id + L" engine installed!";
                                        refresh();
                                    }));
                                });
                            });
                    }
                });
            } else if (!assets_ready) {
                start->Label = L"Prepare Assets";
                start->Icon = ref new SymbolIcon(Symbol::Download);
                start->IsEnabled = true;
                const std::wstring mc_ver = active_installed->minecraft_version;
                std::wstring oracles_url = active_installed->oracles_url;
                std::wstring oracles_sha = active_installed->oracles_sha256;
                if (active_catalog) {
                    if (!active_catalog->oracles_url.empty()) oracles_url = active_catalog->oracles_url;
                    if (!active_catalog->oracles_sha256.empty()) oracles_sha = active_catalog->oracles_sha256;
                }
                start->Click += ref new RoutedEventHandler([mc_ver, oracles_url, oracles_sha](Platform::Object^, RoutedEventArgs^) {
                    hub_download_title = L"Preparing Minecraft " + mc_ver + L" Assets";
                    horizon_uwp::hub::prepare_assets_one_click_async(
                        mc_ver,
                        [](std::wstring status, uint64_t received, uint64_t total, bool active) {
                            if (!dispatcher) return;
                            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([status, received, total, active]() {
                                const bool was_active = hub_progress_active;
                                hub_status_banner = status;
                                hub_progress_active = active;
                                hub_progress_received = received;
                                hub_progress_total = total;
                                if (was_active == active && hub_status_text_block && (!active || hub_progress_bar)) {
                                    hub_status_text_block->Text = ref new Platform::String(status.c_str());
                                    if (hub_progress_bar) {
                                        if (total > 0) {
                                            hub_progress_bar->IsIndeterminate = false;
                                            double pct = (static_cast<double>(received) * 100.0) / static_cast<double>(total);
                                            if (pct > 100.0) pct = 100.0;
                                            hub_progress_bar->Value = pct;
                                        } else {
                                            hub_progress_bar->IsIndeterminate = true;
                                        }
                                    }
                                } else {
                                    refresh();
                                }
                            }));
                        },
                        [](bool) {
                            if (!dispatcher) return;
                            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([]() { refresh(); }));
                        },
                        oracles_url,
                        oracles_sha);
                });
            } else {
                start->Label = L"PLAY";
                start->Icon = ref new SymbolIcon(Symbol::Play);
                start->IsEnabled = !renderer_known || renderer_available;
                start->Click += ref new RoutedEventHandler([generation](Platform::Object^, RoutedEventArgs^) { choose(1, generation); });
            }
        }
#else
        start->Label = L"PLAY"; start->Icon = ref new SymbolIcon(Symbol::Play);
        start->IsEnabled = !renderer_known || renderer_available;
        start->Click += ref new RoutedEventHandler([generation](Platform::Object^, RoutedEventArgs^) { choose(1, generation); });
#endif
        if (hub_progress_active) {
            auto dl_btn = ref new AppBarButton();
            dl_btn->Label = L"Downloads";
            auto ring = ref new ProgressRing();
            ring->IsActive = true;
            ring->Width = 20;
            ring->Height = 20;
            dl_btn->Content = ring;
            dl_btn->Click += ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) {
                show_downloads_dialog();
            });
            commands->PrimaryCommands->Append(dl_btn);
        }
        commands->PrimaryCommands->Append(start);
        Grid::SetRow(commands, 1); root->Children->Append(commands);
        content->Content = root;
#ifdef HORIZON_UWP_MCP
        mcp_home_renderer_status = home_renderer_status;
        mcp_home_start_button = start;
#endif
    } else content->Content = scroll;
}

#ifdef HORIZON_UWP_MCP
McpLauncherJobs mcp_launcher_jobs;
McpScopedLauncherJobs mcp_scoped_launcher_jobs;
// Worker-only lazy construction: the default-disabled pilot adds no startup
// allocation or destructor to the existing launcher paths.
McpScopedPlayJobs& mcp_scoped_play_jobs(){static McpScopedPlayJobs jobs;return jobs;}
void mcp_launcher_set_authority(bool enabled) {
    if (enabled) mcp_launcher_jobs.activate();
    else mcp_launcher_jobs.invalidate(GetTickCount64());
}
bool mcp_launcher_try_close() { return mcp_launcher_jobs.try_invalidate(GetTickCount64()); }

std::string mcp_launcher_reply(const wchar_t* status, const wchar_t* detail, bool include_snapshot = false, bool scoped = false) {
    auto result = ref new JsonObject();
    result->SetNamedValue(L"status", JsonValue::CreateStringValue(ref new Platform::String(status)));
    result->SetNamedValue(L"detail", JsonValue::CreateStringValue(ref new Platform::String(detail)));
    if (include_snapshot) {
        result->SetNamedValue(L"prompt", JsonValue::CreateNumberValue(prompt_kind));
        result->SetNamedValue(L"prompt_generation", JsonValue::CreateNumberValue(displayed_generation));
        result->SetNamedValue(L"choice", JsonValue::CreateNumberValue(choice.load()));
        if (!scoped) {
            result->SetNamedValue(L"profile", JsonValue::CreateStringValue(profile ? profile : ref new Platform::String(L"")));
            result->SetNamedValue(L"profile_kind", JsonValue::CreateNumberValue(profile_kind));
            result->SetNamedValue(L"account_options", JsonValue::CreateNumberValue(prompt_kind == 5 ? mcp_account_option_count : 0));
            auto accounts = ref new JsonArray();
            if (prompt_kind == 5) for (const auto& label : mcp_account_options)
                accounts->Append(JsonValue::CreateStringValue(ref new Platform::String(label.c_str())));
            result->SetNamedValue(L"accounts", accounts);
        }
        result->SetNamedValue(L"renderer_known", JsonValue::CreateBooleanValue(renderer_known));
        result->SetNamedValue(L"renderer_available", JsonValue::CreateBooleanValue(renderer_available));
        result->SetNamedValue(L"renderer", JsonValue::CreateNumberValue(selected_renderer.load()));
        auto renderers = ref new JsonArray();
        for (unsigned i = 0; i < kRendererCount; ++i) renderers->Append(JsonValue::CreateBooleanValue(renderer_availability[i]));
        result->SetNamedValue(L"renderer_options", renderers);
        result->SetNamedValue(L"game_view_active", JsonValue::CreateBooleanValue(game_view_active));
        result->SetNamedValue(L"game_frame_visible", JsonValue::CreateBooleanValue(game_frame_visible));
        const wchar_t* selected = show_settings ? L"settings" : show_servers ? L"servers" : show_saves ? L"saves" : show_logs ? L"logs" : show_news ? L"news" : L"home";
        result->SetNamedValue(L"page", JsonValue::CreateStringValue(ref new Platform::String(selected)));
    }
    auto json = result->Stringify();
    return encode_utf8(std::wstring(json->Data(), json->Length()));
}

bool mcp_valid_saved_world_name(const std::wstring& name) {
    if (name.empty() || name.size() > 255 || name == L"." || name == L".." ||
        name.back() == L'.' || name.back() == L' ') return false;
    for (auto ch : name)
        if (ch < 0x20 || ch == 0x7f || ch == L'\\' || ch == L'/' || ch == L':' ||
            ch == L'*' || ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|') return false;
    return true;
}

std::string mcp_launcher_destinations() {
    auto result = ref new JsonObject();
    auto worlds = ref new JsonArray(); auto servers = ref new JsonArray();
    auto local = ApplicationData::Current->LocalFolder->Path;
    const std::wstring root = std::wstring(local->Data(), local->Length()) + L"\\game\\saves";
    WIN32_FIND_DATAW entry{};
    HANDLE find = FindFirstFileW((root + L"\\*").c_str(), &entry);
    bool truncated = false;
    if (find != INVALID_HANDLE_VALUE) {
        unsigned scanned = 0;
        do {
            ++scanned;
            const std::wstring name(entry.cFileName);
            if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                !(entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                mcp_valid_saved_world_name(name) && encode_utf8(name).size() <= 128)
                worlds->Append(JsonValue::CreateStringValue(ref new Platform::String(name.c_str())));
            if (worlds->Size >= 32 || scanned >= 256) { truncated = true; break; }
            if (!FindNextFileW(find, &entry)) {
                if (GetLastError() != ERROR_NO_MORE_FILES) { FindClose(find); return mcp_launcher_reply(L"failed", L"Saved worlds could not be listed."); }
                break;
            }
        } while (true);
        FindClose(find);
    } else if (GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND) {
        return mcp_launcher_reply(L"failed", L"Saved worlds could not be listed.");
    }
    const size_t count = std::min<size_t>(server_entries.size(), 32);
    for (size_t i = 0; i < count; ++i) {
        auto item = ref new JsonObject();
        item->SetNamedValue(L"name", JsonValue::CreateStringValue(ref new Platform::String(server_entries[i].name.c_str())));
        item->SetNamedValue(L"address", JsonValue::CreateStringValue(ref new Platform::String(server_entries[i].address.c_str())));
        item->SetNamedValue(L"selectable", JsonValue::CreateBooleanValue(encode_utf8(server_entries[i].address).size() <= 128));
        servers->Append(item);
    }
    result->SetNamedValue(L"status", JsonValue::CreateStringValue(L"completed"));
    result->SetNamedValue(L"detail", JsonValue::CreateStringValue(L"Saved launcher destinations listed."));
    result->SetNamedValue(L"worlds", worlds);
    result->SetNamedValue(L"worlds_truncated", JsonValue::CreateBooleanValue(truncated));
    result->SetNamedValue(L"servers", servers);
    result->SetNamedValue(L"servers_truncated", JsonValue::CreateBooleanValue(server_entries.size() > count));
    auto json = result->Stringify();
    return encode_utf8(std::wstring(json->Data(), json->Length()));
}

std::string mcp_launcher_execute(uint32_t command, const std::string& argument, bool scoped = false) {
    if (horizon_uwp_mcp_scoped_mode() && !horizon_uwp_mcp_scoped_active()) return mcp_launcher_reply(L"unavailable", L"MCP lifecycle or No AI policy is closed.");
    if (!page || !dispatcher) return mcp_launcher_reply(L"unavailable", L"Launcher is not ready.");
    if (command == 1) return mcp_launcher_reply(L"completed", L"Launcher snapshot read.", true);
    if (game_view_active) return mcp_launcher_reply(L"unavailable", L"The game view is active.");
    if (command == 14) return mcp_launcher_destinations();
    if (command == 2) {
        if (prompt_kind != 0 || active_dialog) return mcp_launcher_reply(L"unavailable", L"A launcher dialog is active.");
        if (argument != "home" && argument != "settings" && argument != "servers" && argument != "saves")
            return mcp_launcher_reply(L"failed", L"Unknown launcher page.");
        show_settings = argument == "settings"; show_servers = argument == "servers";
        show_saves = argument == "saves"; show_logs = false; show_news = false;
        if (navigation) {
            if (show_settings) navigation->SelectedItem = navigation->SettingsItem;
            else if (show_servers) navigation->SelectedItem = servers_navigation;
            else if (show_saves) navigation->SelectedItem = saves_navigation;
            else navigation->SelectedItem = home_navigation;
        }
        refresh(); return mcp_launcher_reply(L"completed", L"Launcher page opened.", true);
    }
    if (command == 3) {
        if (prompt_kind != 0 || active_dialog || !renderer_known) return mcp_launcher_reply(L"unavailable", L"Renderer selection is not ready.");
        // Other pages cache independent controls or launch deferred refresh
        // work. Scoped effects are supported only on the installed home view.
        if (scoped && (show_settings || show_servers || show_saves || show_logs || show_news ||
            !mcp_home_renderer_status || !mcp_home_start_button || displayed_generation != prompt_generation.load()))
            return mcp_launcher_reply(L"unavailable", L"Open the launcher home page before changing the renderer.");
        if (argument.size() != 1 || argument[0] < '0' || argument[0] >= '0' + kRendererCount)
            return mcp_launcher_reply(L"failed", L"Invalid renderer index.");
        const auto id = static_cast<unsigned>(argument[0] - '0');
        if (!renderer_availability[id]) return mcp_launcher_reply(L"unavailable", L"Renderer did not pass its device probe.");
        if (scoped) {
            auto status = mcp_home_renderer_status;
            auto start = mcp_home_start_button;
            auto home_current = [status, start]() {
                return !game_view_active && prompt_kind == 0 && !active_dialog &&
                    !show_settings && !show_servers && !show_saves && !show_logs && !show_news &&
                    displayed_generation == prompt_generation.load() &&
                    mcp_home_renderer_status == status && mcp_home_start_button == start;
            };
            const auto update = mcp_scoped_renderer_update(
                [id]() { ApplicationData::Current->LocalSettings->Values->Insert(L"game-renderer", PropertyValue::CreateUInt32(id)); },
                [id, &home_current]() {
                    if (!home_current()) throw 1;
                    selected_renderer.store(id, std::memory_order_release); renderer_available = true;
                },
                [id, status, start, &home_current]() {
                    if (!home_current()) throw 1;
                    status->Text = Platform::String::Concat(renderer_label(id), L" is ready.");
                    if (!home_current()) throw 1;
                    start->IsEnabled = true;
                    if (!home_current()) throw 1;
                });
            if (update != McpScopedRendererUpdate::Completed)
                return mcp_launcher_reply(L"failed", L"Renderer or home display may have changed; check the launcher.");
            return mcp_launcher_reply(L"completed", L"Renderer selected and saved.", true, true);
        }
        ApplicationData::Current->LocalSettings->Values->Insert(L"game-renderer", PropertyValue::CreateUInt32(id));
        selected_renderer.store(id, std::memory_order_release); renderer_available = true;
        if (show_settings) refresh();
        return mcp_launcher_reply(L"completed", L"Renderer selected and saved.", true, scoped);
    }
    if (command == 11 || command == 12 || command == 13) {
        if (prompt_kind != 0 || active_dialog || !renderer_known || !renderer_available || displayed_generation != prompt_generation.load())
            return mcp_launcher_reply(L"unavailable", L"The launcher is not ready to start a destination.");
        if (argument.find('\0') != std::string::npos) return mcp_launcher_reply(L"failed", L"Invalid destination.");
        auto decoded = decode(reinterpret_cast<const unsigned char*>(argument.data()), argument.size());
        if (!decoded) return mcp_launcher_reply(L"failed", L"Invalid destination encoding.");
        std::wstring value(decoded->Data(), decoded->Length());
        if (command == 11) {
            if (!mcp_valid_saved_world_name(value)) return mcp_launcher_reply(L"failed", L"Invalid saved world name.");
            auto local = ApplicationData::Current->LocalFolder->Path;
            const std::wstring path = std::wstring(local->Data(), local->Length()) + L"\\game\\saves\\" + value;
            WIN32_FIND_DATAW info{}; HANDLE found = FindFirstFileW(path.c_str(), &info);
            if (found == INVALID_HANDLE_VALUE) return mcp_launcher_reply(L"unavailable", L"Saved world not found.");
            FindClose(found);
            if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || value != info.cFileName)
                return mcp_launcher_reply(L"unavailable", L"Saved world is not an eligible launcher save.");
        } else {
            if (!valid_server_address(value)) return mcp_launcher_reply(L"failed", L"Invalid server address.");
            if (command == 12 && std::none_of(server_entries.begin(), server_entries.end(), [&value](const SavedServer& s) { return s.address == value; }))
                return mcp_launcher_reply(L"unavailable", L"Saved server was not found in the launcher list.");
        }
        std::lock_guard<std::mutex> guard(prompt_choice_mutex);
        if (displayed_generation != prompt_generation.load()) return mcp_launcher_reply(L"unavailable", L"The launcher prompt changed.");
        const auto previous_world = quick_play_world; const auto previous_server = quick_connect_address; const auto previous_benchmark = quick_benchmark;
        quick_play_world = command == 11 ? value : std::wstring();
        quick_connect_address = command == 11 ? std::wstring() : value;
        quick_benchmark = false;
        int expected = 0;
        if (!choice.compare_exchange_strong(expected, 1)) {
            quick_play_world = previous_world; quick_connect_address = previous_server; quick_benchmark = previous_benchmark;
            return mcp_launcher_reply(L"unavailable", L"The launcher choice has already been consumed.");
        }
        return mcp_launcher_reply(L"completed", command == 11 ? L"Saved-world Play choice submitted; world opening is not yet confirmed." : L"Server Play choice submitted; connection is not yet confirmed.", true);
    }
    if (command == 4 || command == 5) {
        if (prompt_kind != 0 || active_dialog || displayed_generation != prompt_generation.load() ||
            (command == 4 && (!renderer_known || !renderer_available)))
            return mcp_launcher_reply(L"unavailable", L"The launcher is not accepting this choice.");
        std::lock_guard<std::mutex> guard(prompt_choice_mutex);
        if (displayed_generation != prompt_generation.load()) return mcp_launcher_reply(L"unavailable", L"The launcher prompt changed.");
        int expected = 0;
        if (!choice.compare_exchange_strong(expected, command == 4 ? 1 : 2))
            return mcp_launcher_reply(L"unavailable", L"The launcher choice has already been consumed.");
        return mcp_launcher_reply(L"completed", command == 4 ? L"Play choice submitted; game startup is not yet confirmed." : L"Account management choice submitted; dialog is not yet confirmed.", true);
    }
    if (!active_dialog || displayed_generation != prompt_generation.load())
        return mcp_launcher_reply(L"unavailable", L"The expected account dialog is not active.");
    int result = 0;
    const auto previous_input = offline_input;
    if (command == 6 && prompt_kind == 1) {
        if (argument == "add") result = 1;
        else if (argument == "choose") result = 2;
    } else if (command == 7 && prompt_kind == 8 && argument.empty()) result = 2;
    else if (command == 8 && prompt_kind == 5 && !argument.empty() && argument.size() <= 2) {
        unsigned index = 0; bool valid = true;
        for (auto c : argument) { if (c < '0' || c > '9') { valid = false; break; } index = index * 10 + c - '0'; }
        if (valid && index < mcp_account_option_count) result = 100 + static_cast<int>(index);
    } else if (command == 9 && prompt_kind == 7 && offline_name_box) {
        bool valid = argument.size() >= 3 && argument.size() <= 16;
        for (auto c : argument) if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) valid = false;
        if (valid) { offline_input = argument; result = 1; }
    } else if (command == 10 && prompt_kind == 6 && argument == "continue") result = 1;
    else if (command == 10 && prompt_kind == 9 && argument == "not_now") result = 2;
    if (!result) return mcp_launcher_reply(L"unavailable", L"Account action is invalid for the current dialog.");
    const int previous_result = dialog_result;
    try { dialog_result = result; active_dialog->Hide(); }
    catch (...) { dialog_result = previous_result; offline_input = previous_input; throw; }
    return mcp_launcher_reply(L"completed", command == 10 ? L"First-run choice submitted; the next screen is not yet confirmed." : L"Account dialog choice submitted; profile change is not yet confirmed.", true);
}
#endif
}

#ifdef HORIZON_UWP_MCP
extern "C" const void* __cdecl horizon_uwp_preparation_context_borrow() {
    return horizon_mcp_preparation::current ? horizon_mcp_preparation::current->get() : nullptr;
}
extern "C" int __cdecl horizon_uwp_preparation_context_push(const void* owned, void** previous) {
    return horizon_mcp_preparation::push(owned,previous);
}
extern "C" void __cdecl horizon_uwp_preparation_context_pop(void* previous) {
    horizon_mcp_preparation::pop(previous);
}
extern "C" const void* __cdecl horizon_uwp_continuation_context_borrow() {
    return horizon_mcp_preparation::compound::borrow();
}
// Internal ABI: each successful push/pop pair is same-thread, strict LIFO.
// Rust keeps its restoration guard private inside a closure-scoped entry.
extern "C" int __cdecl horizon_uwp_continuation_context_push(const void* owned, void** previous) {
    return horizon_mcp_preparation::compound::push(owned,previous);
}
extern "C" void __cdecl horizon_uwp_continuation_context_pop(void* previous) {
    horizon_mcp_preparation::compound::pop(previous);
}
extern "C" uint64_t __cdecl horizon_uwp_dialog_choice_generation(const void* preparation) {
    if(!horizon_uwp_mcp_play_handoff_enabled())return 0;
    std::lock_guard<std::mutex> guard(prompt_choice_mutex);
    return mcp_play_handoff.generation(preparation);
}
extern "C" int __cdecl horizon_uwp_dialog_choice_take(const void* preparation,uint64_t generation,int* selected,const void** owned) {
    if(selected)*selected=0;if(owned)*owned=nullptr;
    if(!horizon_uwp_mcp_play_handoff_enabled())return -1;
    auto mutation=[&]{std::lock_guard<std::mutex> guard(prompt_choice_mutex);return mcp_play_handoff.take(preparation,generation,choice,selected,owned);}();
    return mutation.status;
}
// UI-only future admission hook. Snapshot lifetime covers the synchronous
// callback, while Rust is free to use bounded admission without our slot lock.
extern "C" int __cdecl horizon_uwp_mcp_play_prompt_visit(void* context,int(__cdecl* visit)(void*,const void*,uint64_t)) {
    try {
        if(!horizon_uwp_mcp_play_handoff_enabled() || !visit || !dispatcher || !dispatcher->HasThreadAccess)return -1;
        McpPlayHandoff::Prompt prompt;
        {std::unique_lock<std::mutex> guard(prompt_choice_mutex,std::try_to_lock);if(!guard.owns_lock())return -1;prompt=mcp_play_handoff.prompt();}
        if(!prompt.preparation || !horizon_mcp_preparation::allowed(prompt.preparation))return -1;
        return visit(context,prompt.preparation.get(),prompt.generation);
    }catch(...){horizon_uwp_mcp_preparation_fail();return -1;}
}
// Consumes owned on EVERY result, including disabled, stale, or wrong thread.
extern "C" int __cdecl horizon_uwp_mcp_play_choice_publish(uint64_t generation,const void* preparation,const void* owned) {
    McpPlayHandoff::Owned incoming(owned);
    try {
        if(!horizon_uwp_mcp_play_handoff_enabled() || !dispatcher || !dispatcher->HasThreadAccess)return -1;
        auto mutation=[&]() -> McpPlayHandoff::Mutation {
            std::unique_lock<std::mutex> guard(prompt_choice_mutex,std::try_to_lock);
            if(!guard.owns_lock())return {-1,McpPlayHandoff::Retired{{},std::move(incoming)}};
            return mcp_play_handoff.publish(generation,preparation,std::move(incoming),choice);
        }();
        return mutation.status;
    }catch(...){horizon_uwp_mcp_preparation_fail();return -1;}
}
extern "C" uint64_t __cdecl horizon_uwp_mcp_play_submit(void* context,McpScopedPlayJobs::Visit visit,McpScopedPlayJobs::Release release,uint32_t timeout_ms) {
    McpScopedPlayJobs::Permit owned(context,visit,release);
    auto poison=[]() noexcept {horizon_uwp_mcp_preparation_fail();};
    try {
    if(!horizon_uwp_mcp_play_handoff_enabled() || !dispatcher || dispatcher->HasThreadAccess)return 0;
    return mcp_scoped_play_jobs().submit(std::move(owned),timeout_ms,
        []{return horizon_uwp_mcp_play_handoff_enabled() && dispatcher && !dispatcher->HasThreadAccess;},
        [](std::shared_ptr<McpScopedPlayJobs::Job> job) {
            return dispatcher->RunAsync(CoreDispatcherPriority::Normal,ref new DispatchedHandler([job] {
                McpScopedPlayJobs::execute(job,
                    [](void* context,McpScopedPlayJobs::Visit visit){return horizon_uwp_mcp_play_prompt_visit(context,visit);},
                    []{return horizon_uwp_mcp_play_handoff_enabled() && horizon_uwp_mcp_scoped_active() && dispatcher && dispatcher->HasThreadAccess;},
                    []{return GetTickCount64();},[]() noexcept {horizon_uwp_mcp_preparation_fail();});
            }));
        },
        [](IAsyncAction^ operation,std::shared_ptr<McpScopedPlayJobs::Job> job) {
            create_task(operation).then([job](task<void> completed) {
                bool success=true;try{completed.get();}catch(...){success=false;}
                McpScopedPlayJobs::completed(job,success,[]() noexcept {horizon_uwp_mcp_preparation_fail();});
            });
        },[]{return GetTickCount64();},poison);
    }catch(...){return 0;} // known pre-dispatch property/queue-allocation failure
}
extern "C" int32_t __cdecl horizon_uwp_mcp_play_poll(uint64_t id) {
    try {if(!horizon_uwp_mcp_play_handoff_enabled() || (dispatcher && dispatcher->HasThreadAccess))return -1;return mcp_scoped_play_jobs().poll(id,GetTickCount64());}
    catch(...){horizon_uwp_mcp_preparation_fail();return -1;}
}
extern "C" int32_t __cdecl horizon_uwp_mcp_play_cancel(uint64_t id) {
    try {if(!horizon_uwp_mcp_play_handoff_enabled() || (dispatcher && dispatcher->HasThreadAccess))return -1;return mcp_scoped_play_jobs().cancel(id,GetTickCount64());}
    catch(...){horizon_uwp_mcp_preparation_fail();return -1;}
}
extern "C" void __cdecl horizon_uwp_mcp_policy_changed() {
    // Game/UI event notification only. Desired suspend/close state is preserved;
    // all settings, listener and protected-state work stays on the worker.
    schedule_mcp_lifecycle(false, nullptr, true);
}
extern "C" uint64_t __cdecl horizon_uwp_mcp_launcher_scoped_snapshot(void* context,
    McpScopedLauncherJobs::Start start, McpScopedLauncherJobs::Callback finish,
    McpScopedLauncherJobs::Callback release, uint32_t timeout_ms) {
    // Stack ownership precedes allocation/property access so every rejected
    // submission releases its Rust context, even if allocation/dispatch throws.
    McpScopedLauncherJobs::Permit owned(context, start, finish, release);
    try {
        if (!owned.valid() || !dispatcher || dispatcher->HasThreadAccess) return 0;
        auto permit = std::unique_ptr<McpScopedLauncherJobs::Permit>(new McpScopedLauncherJobs::Permit(std::move(owned)));
        auto job = mcp_scoped_launcher_jobs.create(std::move(permit), GetTickCount64(), timeout_ms);
        if (!job) return 0;
        try {
            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([job]() {
                McpScopedLauncherJobs::execute(job, []() {
                    return mcp_launcher_reply(L"completed", L"Launcher snapshot read.", true, true);
                }, []() { return GetTickCount64(); });
            }));
        } catch (...) { mcp_scoped_launcher_jobs.cancel(job->id, GetTickCount64()); return 0; }
        return job->id;
    } catch (...) { return 0; }
}
extern "C" uint64_t __cdecl horizon_uwp_mcp_launcher_scoped_action(uint32_t command, const uint8_t* argument,
    size_t length, void* context, McpScopedLauncherJobs::Start start,
    McpScopedLauncherJobs::Callback finish, McpScopedLauncherJobs::Callback release, uint32_t timeout_ms) {
    McpScopedLauncherJobs::Permit owned(context, start, finish, release);
    try {
        if (!owned.valid() || !McpScopedLauncherJobs::valid_action(command, argument, length) ||
            !dispatcher || dispatcher->HasThreadAccess) return 0;
        const std::string value(reinterpret_cast<const char*>(argument), length);
        auto permit = std::unique_ptr<McpScopedLauncherJobs::Permit>(new McpScopedLauncherJobs::Permit(std::move(owned)));
        auto job = mcp_scoped_launcher_jobs.create(std::move(permit), GetTickCount64(), timeout_ms);
        if (!job) return 0;
        try {
            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([job, command, value]() {
                McpScopedLauncherJobs::execute(job, [command, value]() {
                    return mcp_launcher_execute(command, value, true);
                }, []() { return GetTickCount64(); });
            }));
        } catch (...) { mcp_scoped_launcher_jobs.cancel(job->id, GetTickCount64()); return 0; }
        return job->id;
    } catch (...) { return 0; }
}
extern "C" int32_t __cdecl horizon_uwp_mcp_launcher_scoped_poll(uint64_t id, uint8_t* buffer, size_t capacity, size_t* written) {
    try { return mcp_scoped_launcher_jobs.poll(id, GetTickCount64(), buffer, capacity, written); } catch (...) { return -1; }
}
extern "C" int32_t __cdecl horizon_uwp_mcp_launcher_scoped_cancel(uint64_t id) {
    try { return mcp_scoped_launcher_jobs.cancel(id, GetTickCount64()); } catch (...) { return -1; }
}
extern "C" uint64_t __cdecl horizon_uwp_mcp_launcher_submit(uint32_t command, const uint8_t* argument, size_t length, uint32_t timeout_ms) {
    if (!dispatcher || command < 1 || command > 14 || length > 128 || (length && !argument) || timeout_ms < 100 || timeout_ms > 30000) return 0;
    if (((command == 1 || command == 4 || command == 5 || command == 7 || command == 14) && length != 0) ||
        ((command == 2 || command == 3 || command == 6 || command == 8 || command == 9 || command == 10 || command == 11 || command == 12 || command == 13) && length == 0)) return 0;
    try {
        std::string value;
        if (length) value.assign(reinterpret_cast<const char*>(argument), length);
        auto job = mcp_launcher_jobs.create(command, std::move(value), GetTickCount64(), timeout_ms);
        if (!job) return 0;
        try {
            dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([job]() {
                mcp_launcher_jobs.execute(job,
                    [job]() { return mcp_launcher_execute(job->command, job->argument); },
                    []() { return GetTickCount64(); });
            })));
        } catch (...) { mcp_launcher_jobs.cancel(job->id, GetTickCount64()); return 0; }
        return job->id;
    } catch (...) { return 0; }
}
extern "C" int32_t __cdecl horizon_uwp_mcp_launcher_poll(uint64_t id, uint8_t* buffer, size_t capacity, size_t* written) {
    try { return mcp_launcher_jobs.poll(id, GetTickCount64(), buffer, capacity, written); } catch (...) { return -1; }
}
extern "C" int32_t __cdecl horizon_uwp_mcp_launcher_cancel(uint64_t id) {
    try { return mcp_launcher_jobs.cancel(id, GetTickCount64()); } catch (...) { return -1; }
}
extern "C" void __cdecl horizon_uwp_mcp_launcher_invalidate() {
    try { mcp_launcher_jobs.invalidate(GetTickCount64()); } catch (...) {}
}
#endif

namespace HorizonUWP {
public ref class App sealed : Application, Windows::UI::Xaml::Markup::IXamlMetadataProvider {
    Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider^ metadata_;
public:
    App() {
        // WinUI activation is deferred until OnLaunched, after the UWP XAML
        // application runtime has initialized.
        metadata_ = nullptr;
        if (Windows::System::Profile::AnalyticsInfo::VersionInfo->DeviceFamily == L"Windows.Xbox") {
            // Xbox apps otherwise default to an emulated mouse, which competes
            // with XAML's directional controller focus.
            RequiresPointerMode = ApplicationRequiresPointerMode::WhenRequested;
        }
    }
    virtual Windows::UI::Xaml::Markup::IXamlType^ GetXamlType(Windows::UI::Xaml::Interop::TypeName type) {
        return metadata_ ? metadata_->GetXamlType(type) : nullptr;
    }
    virtual Windows::UI::Xaml::Markup::IXamlType^ GetXamlType(Platform::String^ fullName) {
        return metadata_ ? metadata_->GetXamlType(fullName) : nullptr;
    }
    virtual Platform::Array<Windows::UI::Xaml::Markup::XmlnsDefinition>^ GetXmlnsDefinitions() {
        return metadata_ ? metadata_->GetXmlnsDefinitions() : ref new Platform::Array<Windows::UI::Xaml::Markup::XmlnsDefinition>(0);
    }
protected:
    virtual void OnActivated(Windows::ApplicationModel::Activation::IActivatedEventArgs^ args) override {
        try {
            if (args && args->Kind == Windows::ApplicationModel::Activation::ActivationKind::Protocol) {
                auto proto = safe_cast<Windows::ApplicationModel::Activation::ProtocolActivatedEventArgs^>(args);
                if (proto && proto->Uri && proto->Uri->Host) {
                    std::wstring host = proto->Uri->Host->Data();
                    for (wchar_t& ch : host) {
                        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
                    }
                    if (host == L"play" || host == L"signin") {
                        pending_protocol_action = host;
                        horizon_uwp_trace_shell_event(host == L"play"
                            ? "Protocol activation: play" : "Protocol activation: signin");
                    }
                }
            }
        } catch (...) {}
        OnLaunched(nullptr);
    }
    virtual void OnLaunched(LaunchActivatedEventArgs^ args) override {
        try {
        const auto preparation=horizon_mcp_preparation::capture();
        horizon_mcp_preparation::Scope preparation_scope(preparation);
        if (!horizon_mcp_preparation::allowed(preparation)) return;
        PROBE_STAGE(L"OnLaunched");
#if defined(_M_ARM) && !defined(_M_ARM64)
        // Bound worker thread pools on 32-bit Windows 10 Mobile so 8 MB stacks + parallel
        // asset/world loaders stay safely within system commit limits (2.8 GB on Lumia 950 XL).
        _wputenv_s(L"HORIZON_JOB_THREADS", L"2");
        _wputenv_s(L"HORIZON_SAVE_THREADS", L"1");
#endif
        // Log UWP AppMemoryUsageLimit and attach crash trace for diagnostics
        try {
            const uint64_t limMB = Windows::System::MemoryManager::AppMemoryUsageLimit / (1024ULL * 1024ULL);
            const uint64_t curMB = Windows::System::MemoryManager::AppMemoryUsage / (1024ULL * 1024ULL);
            char mem_msg[128];
            sprintf_s(mem_msg, "AppMemory: cur=%lluMB limit=%lluMB",
                static_cast<unsigned long long>(curMB), static_cast<unsigned long long>(limMB));
            horizon_uwp_trace_shell_event(mem_msg);
            static bool hooked_mem = false;
            if (!hooked_mem) {
                hooked_mem = true;
                Windows::System::MemoryManager::AppMemoryUsageIncreased += ref new Windows::Foundation::EventHandler<Platform::Object^>([](Platform::Object^, Platform::Object^) {
                    char m[128];
                    sprintf_s(m, "AppMemoryIncreased: level=%d cur=%lluMB limit=%lluMB",
                        static_cast<int>(Windows::System::MemoryManager::AppMemoryUsageLevel),
                        static_cast<unsigned long long>(Windows::System::MemoryManager::AppMemoryUsage / (1024ULL * 1024ULL)),
                        static_cast<unsigned long long>(Windows::System::MemoryManager::AppMemoryUsageLimit / (1024ULL * 1024ULL)));
                    horizon_uwp_trace_shell_event(m);
                });
                Application::Current->UnhandledException += ref new UnhandledExceptionEventHandler([](Platform::Object^, UnhandledExceptionEventArgs^ e) {
                    char m[256];
                    sprintf_s(m, "XAML UnhandledException hr=0x%08X", static_cast<unsigned>(e ? e->Exception.Value : 0));
                    horizon_uwp_trace_shell_event(m);
                });
            }
        } catch (...) {}
        // Mirror shared PublisherCache game\logs\latest.log into LocalState\last-game.log for diagnostics.
        try {
            auto shared_root = ApplicationData::Current->GetPublisherCacheFolder(L"MCHorizon");
            auto local_root = ApplicationData::Current->LocalFolder;
            if (shared_root && shared_root->Path && local_root && local_root->Path) {
                std::wstring src = std::wstring(shared_root->Path->Data(), shared_root->Path->Length()) + L"\\game\\logs\\latest.log";
                std::wstring dst = std::wstring(local_root->Path->Data(), local_root->Path->Length()) + L"\\last-game.log";
                COPYFILE2_EXTENDED_PARAMETERS cp{};
                cp.dwSize = sizeof(cp);
                HRESULT hr = CopyFile2(src.c_str(), dst.c_str(), &cp);
                char msg[160];
                sprintf_s(msg, "mirror last-game.log hr=0x%08X", static_cast<unsigned>(hr));
                horizon_uwp_trace_shell_event(msg);
            }
        } catch (Platform::Exception^ ex) {
            char msg[160];
            sprintf_s(msg, "mirror last-game.log exception hr=0x%08X", static_cast<unsigned>(ex->HResult));
            horizon_uwp_trace_shell_event(msg);
        } catch (...) {
            horizon_uwp_trace_shell_event("mirror last-game.log unknown exception");
        }
        auto window = Window::Current;
        if (args && args->Arguments && args->Arguments->Length() <= 1024) {
            const std::wstring argument(args->Arguments->Data(), args->Arguments->Length());
            if (argument.compare(0, 7, L"server:") == 0 || argument.compare(0, 6, L"world:") == 0)
                pending_tile_launch = argument;
        }
#if defined(_M_ARM) && !defined(_M_ARM64)
        // On the dedicated ARM32 qualification package, a one-shot request uses
        // the ordinary world launch flow for the disposable fixture.
        if (pending_tile_launch.empty() && (!args || !args->Arguments || args->Arguments->Length() == 0)) {
            auto id = Windows::ApplicationModel::Package::Current->Id;
            auto version = id->Version;
            if (std::wstring(id->Name->Data()) == L"MCHorizonUWP.Dev.Qualification019.arm" &&
                std::wstring(id->PublisherId->Data()) == L"4pd4jeb6snrqw" &&
                version.Major == 1 && version.Minor == 0 && version.Build == 4 && version.Revision == 0) {
                auto local = ApplicationData::Current->LocalFolder->Path;
                const auto marker = std::wstring(local->Data(), local->Length()) +
                    L"\\codex-qa-enter-benchmark-world.once";
                WIN32_FIND_DATAW info{};
                HANDLE found = FindFirstFileW(marker.c_str(), &info);
                if (found != INVALID_HANDLE_VALUE) FindClose(found);
                if (found != INVALID_HANDLE_VALUE &&
                    !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
                    info.nFileSizeHigh == 0 && info.nFileSizeLow == 0 &&
                    DeleteFileW(marker.c_str())) {
                    pending_tile_launch = L"world:CodexBenchmarkFixture";
                    horizon_uwp_trace_shell_event("private QA world request consumed");
                }
            }
        }
#endif
        if (page) {
            window->Activate();
            try_pending_tile_launch(displayed_generation);
            return;
        }
        dispatcher = window->Dispatcher;
        horizon_uwp_attach_shell(CoreWindow::GetForCurrentThread());
#ifdef HORIZON_UWP_MCP
        if (!dispatcher->HasThreadAccess || horizon_uwp_mcp_register_ui_thread() != 1) {
            mcp_closed.store(true);
            horizon_uwp_trace_shell_event("MCP UI registration failed closed");
        }
#endif
#ifdef HORIZON_UWP_MCP
        Suspending += ref new Windows::UI::Xaml::SuspendingEventHandler(
            [](Platform::Object^, Windows::ApplicationModel::SuspendingEventArgs^ event) {
                schedule_mcp_lifecycle(false, event->SuspendingOperation->GetDeferral());
            });
        Resuming += ref new EventHandler<Platform::Object^>([](Platform::Object^, Platform::Object^) {
            schedule_mcp_lifecycle(true);
        });
        window->Closed += ref new WindowClosedEventHandler([](Platform::Object^, CoreWindowEventArgs^) {
            mcp_closed.store(true);
            auto retired=[]{std::lock_guard<std::mutex> guard(prompt_choice_mutex);return mcp_play_handoff.clear();}();
            if (mcp_enrollment_timer) mcp_enrollment_timer->Cancel();
            schedule_mcp_lifecycle(false);
        });
        TimeSpan enrollment_period{}; enrollment_period.Duration = 20000000;
        mcp_enrollment_timer = ThreadPoolTimer::CreatePeriodicTimer(ref new TimerElapsedHandler(
            [](ThreadPoolTimer^) { if (mcp_desired.load() && !mcp_closed.load()) schedule_mcp_lifecycle(false, nullptr, true); }), enrollment_period);
        schedule_mcp_lifecycle(true);
#endif
        page = ref new Page();
        content = ref new ContentControl();
        content->HorizontalContentAlignment = HorizontalAlignment::Stretch;
        content->VerticalContentAlignment = VerticalAlignment::Stretch;
        ui_settings = ref new UISettings();
        accessibility = ref new AccessibilitySettings();
        auto values = ApplicationData::Current->LocalSettings->Values;
        {
            std::wstring saved_fl = load_shared_setting_text(L"d3d11-feature-level.txt");
            if (saved_fl.empty() && values->HasKey(L"d3d11-feature-level")) {
                try {
                    auto fl_str = dynamic_cast<Platform::String^>(values->Lookup(L"d3d11-feature-level"));
                    if (fl_str && fl_str->Length() > 0) saved_fl = fl_str->Data();
                } catch (...) {}
            }
            apply_d3d11_feature_level_env(saved_fl.empty() ? L"auto" : saved_fl);
            const std::wstring shared_rend = load_shared_setting_text(L"game-renderer.txt");
            if (!shared_rend.empty()) {
                try {
                    const unsigned r = static_cast<unsigned>(std::stoul(shared_rend));
                    if (r < kRendererCount) {
                        selected_renderer.store(r, std::memory_order_release);
                        values->Insert(L"game-renderer", PropertyValue::CreateUInt32(r));
                    }
                } catch (...) {}
            }
        }
        if (values->HasKey(L"update-check-enabled")) {
            try { update_checks_enabled.store(safe_cast<IPropertyValue^>(values->Lookup(L"update-check-enabled"))->GetBoolean(), std::memory_order_release); }
            catch (Platform::Exception^) { update_checks_enabled.store(true, std::memory_order_release); }
        }
#ifndef HORIZON_UWP_SHELL_PROBE
        if (values->HasKey(L"controller-navigation-sounds")) {
            try { controller_navigation_sounds = safe_cast<IPropertyValue^>(values->Lookup(L"controller-navigation-sounds"))->GetBoolean(); }
            catch (Platform::Exception^) {}
        }
        update_controller_sounds();
        // AcceleratorKeyActivated is available on the 15063 minimum; newer
        // XAML builds also expose tunnelling key events. Handle both key-down
        // and key-up so native XAML does not invoke the original button.
        window->Dispatcher->AcceleratorKeyActivated += ref new TypedEventHandler<CoreDispatcher^, AcceleratorKeyEventArgs^>(
            [](CoreDispatcher^, AcceleratorKeyEventArgs^ event) {
                const auto kind = event->EventType;
                const bool down = kind == CoreAcceleratorKeyEventType::KeyDown || kind == CoreAcceleratorKeyEventType::SystemKeyDown;
                const bool up = kind == CoreAcceleratorKeyEventType::KeyUp || kind == CoreAcceleratorKeyEventType::SystemKeyUp;
                if ((down || up) && handle_swapped_gamepad_key(event->VirtualKey, down, up, event->KeyStatus.WasKeyDown))
                    event->Handled = true;
            });
        if (Windows::Foundation::Metadata::ApiInformation::IsEventPresent(L"Windows.UI.Xaml.UIElement", L"PreviewKeyDown")) {
            page->PreviewKeyDown += ref new KeyEventHandler([](Platform::Object^, KeyRoutedEventArgs^ event) {
                if (handle_swapped_gamepad_key(event->Key, true, false, event->KeyStatus.WasKeyDown)) event->Handled = true;
            });
            page->PreviewKeyUp += ref new KeyEventHandler([](Platform::Object^, KeyRoutedEventArgs^ event) {
                if (handle_swapped_gamepad_key(event->Key, false, true, false)) event->Handled = true;
            });
        }
        page->AddHandler(UIElement::KeyDownEvent, ref new KeyEventHandler([](Platform::Object^, KeyRoutedEventArgs^ event) {
            const auto key = static_cast<int>(event->Key);
            set_controller_last_input(key >= static_cast<int>(Windows::System::VirtualKey::GamepadA)
                && key <= static_cast<int>(Windows::System::VirtualKey::GamepadRightThumbstickLeft));
            if (event->Key == Windows::System::VirtualKey::GamepadB && !event->Handled
                && (!launcher_content || launcher_content->Visibility == Visibility::Visible)) {
                controller_cancel_focused();
                event->Handled = true;
            }
            if (!event->Handled && (event->Key == Windows::System::VirtualKey::GamepadRightThumbstickUp
                || event->Key == Windows::System::VirtualKey::GamepadRightThumbstickDown)) {
                scroll_controller_page(event->Key == Windows::System::VirtualKey::GamepadRightThumbstickUp ? -80.0 : 80.0);
                event->Handled = true;
            }
        }), true);
        page->AddHandler(UIElement::PointerPressedEvent, ref new PointerEventHandler([](Platform::Object^, PointerRoutedEventArgs^) {
            set_controller_last_input(false);
        }), true);
#endif
        int saved_exit_behavior = 0;
        if (values->HasKey(L"game-quit-behavior")) {
            try { saved_exit_behavior = safe_cast<IPropertyValue^>(values->Lookup(L"game-quit-behavior"))->GetInt32(); }
            catch (Platform::Exception^) {}
        }
        if (saved_exit_behavior < 0 || saved_exit_behavior > 1) saved_exit_behavior = 0;
        game_exit_behavior.store(saved_exit_behavior, std::memory_order_release);
#ifdef HORIZON_UWP_TOUCH_MOD
        bool saved_gyro_enabled = false;
        double saved_gyro_sensitivity = 1.0;
        double saved_touch_sensitivity = 1.0;
        double saved_touch_control_size = 1.0;
        const bool supports_gyro = horizon_uwp_gyro_available() != 0;
        if (values->HasKey(L"touch-gyro-enabled")) {
            try { saved_gyro_enabled = safe_cast<IPropertyValue^>(values->Lookup(L"touch-gyro-enabled"))->GetBoolean(); }
            catch (Platform::Exception^) {}
        }
        if (values->HasKey(L"touch-gyro-sensitivity")) {
            try { saved_gyro_sensitivity = safe_cast<IPropertyValue^>(values->Lookup(L"touch-gyro-sensitivity"))->GetDouble(); }
            catch (Platform::Exception^) {}
        }
        if (values->HasKey(L"touch-look-sensitivity")) {
            try { saved_touch_sensitivity = safe_cast<IPropertyValue^>(values->Lookup(L"touch-look-sensitivity"))->GetDouble(); }
            catch (Platform::Exception^) {}
        }
        if (values->HasKey(L"touch-control-size")) {
            try { saved_touch_control_size = safe_cast<IPropertyValue^>(values->Lookup(L"touch-control-size"))->GetDouble(); }
            catch (Platform::Exception^) {}
        }
        if (!std::isfinite(saved_gyro_sensitivity)) saved_gyro_sensitivity = 1.0;
        if (!std::isfinite(saved_touch_sensitivity)) saved_touch_sensitivity = 1.0;
        if (!std::isfinite(saved_touch_control_size)) saved_touch_control_size = 1.0;
        {
            std::lock_guard<std::mutex> guard(gyro_settings_mutex);
            gyro_supported = supports_gyro;
            gyro_enabled = saved_gyro_enabled && supports_gyro;
            gyro_sensitivity = std::clamp(saved_gyro_sensitivity, 0.25, 3.0);
            touch_sensitivity = std::clamp(saved_touch_sensitivity, 0.25, 3.0);
            touch_control_scale = std::clamp(saved_touch_control_size, 0.6, 1.5);
        }
#endif
        auto saved = values->HasKey(L"pregame-theme") ? values->Lookup(L"pregame-theme") : nullptr;
        int stored = 0;
        if (saved) { try { stored = safe_cast<IPropertyValue^>(saved)->GetInt32(); } catch (Platform::Exception^) {} }
        if (stored < 0 || stored > 3) stored = 0;
        selected_appearance = static_cast<AppAppearance>(stored);
        startup_appearance = selected_appearance;
        unsigned saved_renderer = default_renderer();
        if (values->HasKey(L"game-renderer")) {
            try { saved_renderer = safe_cast<IPropertyValue^>(values->Lookup(L"game-renderer"))->GetUInt32(); }
            catch (Platform::Exception^) {}
        }
        if (saved_renderer >= kRendererCount || !renderer_packaged(saved_renderer)) {
            saved_renderer = 0;
            while (saved_renderer < kRendererCount && !renderer_packaged(saved_renderer)) ++saved_renderer;
        }
        selected_renderer.store(saved_renderer < kRendererCount ? saved_renderer : 0, std::memory_order_release);
        if (values->HasKey(L"live-tile-options")) {
            try { live_tile_options = safe_cast<IPropertyValue^>(values->Lookup(L"live-tile-options"))->GetUInt32() & 7; }
            catch (Platform::Exception^) { live_tile_options = 7; }
        } else if (values->HasKey(L"live-tile-mode")) {
            int saved_tile_mode = 0;
            try { saved_tile_mode = safe_cast<IPropertyValue^>(values->Lookup(L"live-tile-mode"))->GetInt32(); }
            catch (Platform::Exception^) {}
            // Migrate the older combined-mode setting, preserving an explicit opt-out.
            live_tile_options = saved_tile_mode >= 0 && saved_tile_mode <= 3
                ? static_cast<unsigned>(saved_tile_mode) : 7;
        } else {
            live_tile_options = 7;
        }
#ifndef HORIZON_UWP_SHELL_PROBE
        // Reuse the user's installed Minecraft texture; do not redistribute it.
        if (horizon_uwp_cache_vanilla_icon()) vanilla_unknown_icon = L"ms-appdata:///local/horizon-default-icon.png";
#endif
        load_server_entries();
        PROBE_STAGE(L"Before WinUI");
        try {
#ifdef HORIZON_UWP_SHELL_PLAIN_PROBE
            throw ref new Platform::FailureException();
#endif
            // Activate the provider only after the UWP XAML Application has
            // reached OnLaunched; activating it from ShellApp's constructor
            // runs before the framework's package activation context is ready.
            PROBE_STAGE(L"Before WinUI metadata provider");
            metadata_ = ref new Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider();
            PROBE_STAGE(L"WinUI metadata provider created");
            horizon_uwp_trace_shell_event("WinUI metadata provider initialized");
            auto control_resources = ref new muxc::XamlControlsResources();
            control_resources->ControlsResourcesVersion = resolved_appearance(selected_appearance) == AppAppearance::Windows11SunValley
                ? muxc::ControlsResourcesVersion::Version2 : muxc::ControlsResourcesVersion::Version1;
            Resources->MergedDictionaries->Append(control_resources);
            navigation = ref new muxc::NavigationView();
            navigation->PaneDisplayMode = muxc::NavigationViewPaneDisplayMode::LeftCompact;
            navigation->IsBackButtonVisible = muxc::NavigationViewBackButtonVisible::Collapsed;
            navigation->IsBackEnabled = false;
            // The host creates a separate 32-DIP titlebar row and applies the
            // system overlay insets there. NavigationView must not add a
            // second titlebar inset of its own.
            navigation->IsTitleBarAutoPaddingEnabled = false;
            navigation->Loaded += ref new RoutedEventHandler([](Platform::Object^, RoutedEventArgs^) { apply_theme(); });
            home_navigation = ref new muxc::NavigationViewItem();
            home_navigation->Content = L"Home"; home_navigation->Tag = L"home"; home_navigation->Icon = ref new SymbolIcon(Symbol::Home);
            navigation->MenuItems->Append(home_navigation);
            servers_navigation = ref new muxc::NavigationViewItem();
            servers_navigation->Content = L"Servers"; servers_navigation->Tag = L"servers";
            servers_navigation->Icon = ref new SymbolIcon(Symbol::Globe);
            navigation->MenuItems->Append(servers_navigation);
            saves_navigation = ref new muxc::NavigationViewItem();
            saves_navigation->Content = L"Worlds"; saves_navigation->Tag = L"saves";
            saves_navigation->Icon = ref new SymbolIcon(Symbol::Folder);
            navigation->MenuItems->Append(saves_navigation);
            mods_navigation = ref new muxc::NavigationViewItem();
            mods_navigation->Content = L"Mods"; mods_navigation->Tag = L"mods";
            mods_navigation->Icon = ref new SymbolIcon(Symbol::Library);
            navigation->MenuItems->Append(mods_navigation);
            auto logs = ref new muxc::NavigationViewItem();
            logs->Content = L"Logs"; logs->Tag = L"logs"; logs->Icon = ref new SymbolIcon(Symbol::Document);
            navigation->MenuItems->Append(logs);
            auto news = ref new muxc::NavigationViewItem();
            news->Content = L"What's new"; news->Tag = L"news";
            auto news_icon = ref new FontIcon(); news_icon->FontFamily = ref new FontFamily(L"Segoe MDL2 Assets"); news_icon->Glyph = L"\uE789";
            news->Icon = news_icon;
            navigation->MenuItems->Append(news);
            profile_navigation = ref new muxc::NavigationViewItem();
            profile_navigation->Tag = L"profile";
            profile_navigation->SelectsOnInvoked = false;
            update_profile_navigation();
            profile_flyout = ref new Flyout();
            profile_flyout->Opened += ref new EventHandler<Platform::Object^>([](Platform::Object^, Platform::Object^) {
                profile_flyout_open = true;
#ifndef HORIZON_UWP_SHELL_PROBE
                if (controller_is_last_input && dispatcher) {
                    dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([]() {
                        if (!profile_flyout_open || !profile_flyout) return;
                        auto root = dynamic_cast<DependencyObject^>(profile_flyout->Content);
                        auto first = root ? dynamic_cast<Control^>(FocusManager::FindFirstFocusableElement(root)) : nullptr;
                        if (first) first->Focus(FocusState::Programmatic);
                    })));
                }
#endif
            });
            profile_flyout->Closed += ref new EventHandler<Platform::Object^>([](Platform::Object^, Platform::Object^) { profile_flyout_open = false; });
            profile_flyout->Content = profile_card();
            FlyoutBase::SetAttachedFlyout(profile_navigation, profile_flyout);
            navigation->FooterMenuItems->Append(profile_navigation);
            navigation->Content = content;
            navigation->ItemInvoked += ref new Windows::Foundation::TypedEventHandler<
                muxc::NavigationView^, muxc::NavigationViewItemInvokedEventArgs^>(
                [](muxc::NavigationView^, muxc::NavigationViewItemInvokedEventArgs^ args) {
                    auto invoked = args->InvokedItemContainer;
                    auto tag = invoked ? dynamic_cast<Platform::String^>(invoked->Tag) : nullptr;
                    if (!tag || tag != L"profile" || !profile_flyout) return;
                    profile_flyout->Content = profile_card();
                    profile_flyout->ShowAt(invoked);
                    horizon_uwp_trace_shell_event("profile navigation flyout opened");
                });
            navigation->SelectionChanged += ref new Windows::Foundation::TypedEventHandler<muxc::NavigationView^, muxc::NavigationViewSelectionChangedEventArgs^>(
                [](muxc::NavigationView^, muxc::NavigationViewSelectionChangedEventArgs^ args) {
                    if (prompt_kind != 0) return;
                    show_settings = args->IsSettingsSelected;
                    show_logs = false; show_news = false; show_servers = false; show_saves = false; show_mods = false;
                    if (!show_settings) {
                        auto item = dynamic_cast<muxc::NavigationViewItem^>(args->SelectedItem);
                        auto tag = item ? dynamic_cast<Platform::String^>(item->Tag) : nullptr;
                        show_logs = tag && tag == L"logs";
                        show_news = tag && tag == L"news";
                        show_servers = tag && tag == L"servers";
                        show_saves = tag && tag == L"saves";
                        show_mods = tag && tag == L"mods";
                    }
                    refresh();
#ifndef HORIZON_UWP_SHELL_PROBE
                    focus_new_controller_page();
#endif
                });
            navigation->SelectedItem = home_navigation;
            page->Content = navigation;
            has_winui = true;
            PROBE_STAGE(L"WinUI ready");
        } catch (Platform::Exception^ error) {
            trace_platform_error("WinUI initialization failed", error);
            throw;
        }
        auto page_content = safe_cast<FrameworkElement^>(page->Content);
        launcher_content = page_content;
        // A XAML element can only have one visual-tree parent. Move the
        // NavigationView from the page into the shared titlebar/page layout.
        page->Content = nullptr;
        auto page_layout = ref new Grid();
        const bool desktop_window = Windows::System::Profile::AnalyticsInfo::VersionInfo->DeviceFamily == L"Windows.Desktop";
        if (desktop_window) {
            auto title_bar_row = ref new RowDefinition();
            title_bar_row->Height = GridLength(custom_title_bar_height);
            page_layout->RowDefinitions->Append(title_bar_row);
            auto page_row = ref new RowDefinition();
            page_row->Height = GridLength(1, GridUnitType::Star);
            page_layout->RowDefinitions->Append(page_row);
            app_title_bar = ref new Grid();
            app_title_bar->Height = custom_title_bar_height;
            app_title_bar->Background = ref new SolidColorBrush(Colors::Transparent);
            app_title_bar->ColumnDefinitions->Append(title_bar_left_padding = ref new ColumnDefinition());
            app_title_bar->ColumnDefinitions->Append(ref new ColumnDefinition());
            app_title_bar->ColumnDefinitions->Append(title_bar_right_padding = ref new ColumnDefinition());
            auto title = ref new StackPanel();
            title->Orientation = Orientation::Horizontal;
            title->VerticalAlignment = VerticalAlignment::Center;
            title->Margin = Thickness(12, 0, 0, 0);
            auto app_icon = ref new Image();
            auto app_icon_bitmap = ref new BitmapImage();
            app_icon_bitmap->UriSource = ref new Uri(L"ms-appx:///Assets/Square44x44Logo.png");
            app_icon->Source = app_icon_bitmap;
            app_icon->Width = 18;
            app_icon->Height = 18;
            app_icon->Margin = Thickness(0, 0, 8, 0);
            title->Children->Append(app_icon);
            auto app_name = text(L"MCHorizonUWP", 14);
            app_name->Margin = Thickness(0);
            app_name->VerticalAlignment = VerticalAlignment::Center;
            title->Children->Append(app_name);
            app_title_bar->Children->Append(title);
            Grid::SetColumn(title, 1);
            page_layout->Children->Append(app_title_bar);
            Grid::SetRow(page_content, 1);
            CoreApplicationViewTitleBar^ title_bar = CoreApplication::GetCurrentView()->TitleBar;
            title_bar->ExtendViewIntoTitleBar = true;
            title_bar->LayoutMetricsChanged += ref new TypedEventHandler<CoreApplicationViewTitleBar^, Platform::Object^>(
                [](CoreApplicationViewTitleBar^ current, Platform::Object^) {
                    if (title_bar_left_padding) title_bar_left_padding->Width = GridLength(current->SystemOverlayLeftInset);
                    if (title_bar_right_padding) title_bar_right_padding->Width = GridLength(current->SystemOverlayRightInset);
                });
            title_bar_left_padding->Width = GridLength(title_bar->SystemOverlayLeftInset);
            title_bar_right_padding->Width = GridLength(title_bar->SystemOverlayRightInset);
            auto app_view_title_bar = ApplicationView::GetForCurrentView()->TitleBar;
            app_view_title_bar->ButtonBackgroundColor = Colors::Transparent;
            app_view_title_bar->ButtonInactiveBackgroundColor = Colors::Transparent;
            Window::Current->SetTitleBar(app_title_bar);
        } else {
            auto page_row = ref new RowDefinition();
            page_row->Height = GridLength(1, GridUnitType::Star);
            page_layout->RowDefinitions->Append(page_row);
            Grid::SetRow(page_content, 0);
        }
        page_layout->Children->Append(page_content);
        page->Content = page_layout;
        apply_theme();
        PROBE_STAGE(L"Theme ready");
#ifdef HORIZON_UWP_HAS_SWAPCHAIN_PANEL
        shell_root = ref new Grid();
        shell_root->Children->Append(page);
        game_surface = ref new SwapChainPanel();
        game_surface->HorizontalAlignment = HorizontalAlignment::Stretch;
        game_surface->VerticalAlignment = VerticalAlignment::Stretch;
        game_surface->Margin = Thickness(0.0, desktop_window ? custom_title_bar_height : 0.0, 0.0, 0.0);
        // Keep the panel laid out at the window's real XAML size while the
        // launcher is shown. The game later reveals it without replacing the
        // Window content or opening another view.
        game_surface->Opacity = 0.0;
        game_surface->IsHitTestVisible = false;
        game_surface->SizeChanged += ref new SizeChangedEventHandler(
            [](Platform::Object^, SizeChangedEventArgs^) { update_game_surface_metrics(); });
        game_surface->CompositionScaleChanged += ref new TypedEventHandler<SwapChainPanel^, Platform::Object^>(
            [](SwapChainPanel^, Platform::Object^) { update_game_surface_metrics(); });
        game_surface->Loaded += ref new RoutedEventHandler(
            [](Platform::Object^, RoutedEventArgs^) { update_game_surface_metrics(); });
        try {
            auto app_view = ApplicationView::GetForCurrentView();
            if (Windows::Foundation::Metadata::ApiInformation::IsApiContractPresent(
                    L"Windows.Phone.PhoneContract", 1)) {
                app_view->SetDesiredBoundsMode(ApplicationViewBoundsMode::UseCoreWindow);
            }
            app_view->VisibleBoundsChanged += ref new TypedEventHandler<ApplicationView^, Platform::Object^>(
                [](ApplicationView^, Platform::Object^) {
                    if (shell_root) shell_root->UpdateLayout();
                    update_game_surface_metrics();
                });
        } catch (...) {}
        try {
            if (auto cw = CoreWindow::GetForCurrentThread()) {
                cw->SizeChanged += ref new TypedEventHandler<CoreWindow^, WindowSizeChangedEventArgs^>(
                    [](CoreWindow^, WindowSizeChangedEventArgs^) {
                        if (shell_root) shell_root->UpdateLayout();
                        update_game_surface_metrics();
                    });
            }
        } catch (...) {}
        horizon_uwp_register_game_surface(reinterpret_cast<void*>(reinterpret_cast<IUnknown*>(game_surface)));
        shell_root->Children->Append(game_surface);
        game_loading_overlay = ref new Grid();
        game_loading_overlay->Margin = game_surface->Margin;
        game_loading_overlay->Background = ref new SolidColorBrush(Colors::Black);
        game_loading_overlay->Visibility = Visibility::Collapsed;
        game_loading_overlay->IsHitTestVisible = false;
        game_loading_spinner = ref new ProgressRing();
        game_loading_spinner->Width = 48;
        game_loading_spinner->Height = 48;
        game_loading_spinner->HorizontalAlignment = HorizontalAlignment::Center;
        game_loading_spinner->VerticalAlignment = VerticalAlignment::Center;
        game_loading_overlay->Children->Append(game_loading_spinner);
        shell_root->Children->Append(game_loading_overlay);
        window->Content = shell_root;
#else
        shell_root = ref new Grid();
        shell_root->Children->Append(page);
        window->Content = shell_root;
#endif
        window->Activate();
        watch_view_color(window);
#ifdef HORIZON_UWP_TOUCH_MOD
        try {
            auto display = DisplayInformation::GetForCurrentView();
            horizon_uwp_gyro_set_orientation(static_cast<int>(display->CurrentOrientation));
            display->OrientationChanged += ref new TypedEventHandler<DisplayInformation^, Platform::Object^>(
                [](DisplayInformation^ sender, Platform::Object^) {
                    horizon_uwp_gyro_set_orientation(static_cast<int>(sender->CurrentOrientation));
                });
        } catch (Platform::Exception^) { /* The sensor still works without an orientation transform. */ }
#endif
#ifndef HORIZON_UWP_SHELL_PROBE
        start_controller_navigation();
#endif
        update_live_tile();
        ui_settings->ColorValuesChanged += ref new TypedEventHandler<UISettings^, Platform::Object^>(
            [](UISettings^, Platform::Object^) {
                try { dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([]() { apply_theme(); if (prompt_kind == 0) refresh(); }))); }
                catch (...) {}
            });
        accessibility->HighContrastChanged += ref new TypedEventHandler<AccessibilitySettings^, Platform::Object^>(
            [](AccessibilitySettings^, Platform::Object^) {
                try { dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([]() { apply_theme(); if (prompt_kind == 0) refresh(); }))); }
                catch (...) {}
            });
        PROBE_STAGE(L"Window activated");
        auto coreWindow = CoreWindow::GetForCurrentThread();
        auto bounds = coreWindow->Bounds;
        const double scale = DisplayInformation::GetForCurrentView()->RawPixelsPerViewPixel;
        auto width = static_cast<unsigned>(std::max<double>(1.0, std::ceil(bounds.Width * scale)));
        auto height = static_cast<unsigned>(std::max<double>(1.0, std::ceil(bounds.Height * scale)));
#ifdef HORIZON_UWP_HAS_SWAPCHAIN_PANEL
        shell_root->UpdateLayout();
        update_game_surface_metrics();
        if (game_surface && game_surface->ActualWidth > 0.0 && game_surface->ActualHeight > 0.0) {
            const double panel_width = game_surface->ActualWidth * game_surface->CompositionScaleX;
            const double panel_height = game_surface->ActualHeight * game_surface->CompositionScaleY;
            if (std::isfinite(panel_width) && std::isfinite(panel_height) && panel_width >= 1.0 && panel_height >= 1.0) {
                width = static_cast<unsigned>(std::ceil(panel_width));
                height = static_cast<unsigned>(std::ceil(panel_height));
            }
        }
#endif
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
        if (!horizon_uwp::bridge::has_local_bridge() || pending_protocol_action == L"play") {
            horizon_uwp_trace_shell_event(!horizon_uwp::bridge::has_local_bridge()
                ? "ShellOnly launcher mode: skipping bridge renderer probes (engines run in Optional Engine Packages)"
                : "Protocol Play mode: skipping redundant startup renderer probe");
            renderer_availability[0] = true;
            renderer_availability[3] = true;
#ifdef HORIZON_UWP_DX12
            renderer_availability[2] = true;
#endif
            renderer_known = true;
            renderer_available = true;
            renderer_failure = nullptr;
        } else {
#endif
#ifdef HORIZON_UWP_NATIVE_D3D11
        horizon_uwp_trace_shell_event("D3D11 renderer probe starting");
        const auto d3d11_probe = probe_native_renderer();
        renderer_availability[0] = SUCCEEDED(d3d11_probe.result);
        horizon_uwp_trace_shell_event(renderer_availability[0]
            ? "D3D11 renderer probe succeeded" : "D3D11 renderer probe failed");
        trace_hardware_feature_level();
#endif
#ifdef HORIZON_UWP_ANGLE
        horizon_uwp_trace_shell_event("ANGLE renderer probe starting");
        const bool angle_probe_succeeded = horizon_uwp_probe_renderer(
            reinterpret_cast<void*>(reinterpret_cast<IUnknown*>(game_surface)), 1, width, height) != 0;
        const HRESULT angle_detach_result = detach_game_swapchain();
        renderer_availability[1] = angle_probe_succeeded && SUCCEEDED(angle_detach_result);
        horizon_uwp_trace_shell_event(renderer_availability[1]
            ? "ANGLE renderer probe succeeded" : "ANGLE renderer probe failed");
        if (FAILED(angle_detach_result)) {
            char detach_event[128];
            sprintf_s(detach_event, "ANGLE renderer probe could not release its temporary swap chain (0x%08X)",
                static_cast<unsigned>(angle_detach_result));
            horizon_uwp_trace_shell_event(detach_event);
        }
#endif
#ifdef HORIZON_UWP_DX12
        horizon_uwp_trace_shell_event("DX12 renderer probe starting");
        auto dx12_panel = horizon_uwp_acquire_game_swapchain_panel();
        if (dx12_panel) {
            const bool dx12_probe_succeeded =
                horizon_uwp_probe_renderer(dx12_panel, 2, width, height) != 0;
            const HRESULT detach_result = detach_game_swapchain();
            renderer_availability[2] = dx12_probe_succeeded && SUCCEEDED(detach_result);
            horizon_uwp_trace_shell_event(renderer_availability[2]
                ? "DX12 renderer probe succeeded" : "DX12 renderer probe failed");
            if (FAILED(detach_result)) {
                char detach_event[128];
                sprintf_s(detach_event, "DX12 renderer probe could not release its temporary swap chain (0x%08X)",
                    static_cast<unsigned>(detach_result));
                horizon_uwp_trace_shell_event(detach_event);
            }
            horizon_uwp_release_game_swapchain_panel(dx12_panel);
        } else horizon_uwp_trace_shell_event("DX12 renderer probe could not acquire the XAML panel");
#endif
#ifdef HORIZON_UWP_WGPU_D3D11
        horizon_uwp_trace_shell_event("wgpu D3D11 renderer probe starting");
        auto wgpu_d3d11_panel = horizon_uwp_acquire_game_swapchain_panel();
        if (wgpu_d3d11_panel) {
            const bool wgpu_d3d11_probe_succeeded =
                horizon_uwp_probe_renderer(wgpu_d3d11_panel, 3, width, height) != 0;
            const HRESULT detach_result = detach_game_swapchain();
            renderer_availability[3] = wgpu_d3d11_probe_succeeded && SUCCEEDED(detach_result);
            horizon_uwp_trace_shell_event(renderer_availability[3]
                ? "wgpu D3D11 renderer probe succeeded" : "wgpu D3D11 renderer probe failed");
            if (FAILED(detach_result)) {
                char detach_event[128];
                sprintf_s(detach_event, "wgpu D3D11 renderer probe could not release its temporary swap chain (0x%08X)",
                    static_cast<unsigned>(detach_result));
                horizon_uwp_trace_shell_event(detach_event);
            }
            horizon_uwp_release_game_swapchain_panel(wgpu_d3d11_panel);
        } else horizon_uwp_trace_shell_event("wgpu D3D11 renderer probe could not acquire the XAML panel");
#endif
        char probe_event[160];
        sprintf_s(probe_event, "renderer probes D3D11=%d ANGLE=%d DX12=%d WGPU_D3D11=%d",
            renderer_availability[0] ? 1 : 0,
            renderer_availability[1] ? 1 : 0,
            renderer_availability[2] ? 1 : 0,
            renderer_availability[3] ? 1 : 0);
        horizon_uwp_trace_shell_event(probe_event);
        renderer_known = true;
        unsigned chosen = selected_renderer.load(std::memory_order_acquire);
        if (chosen >= kRendererCount || !renderer_availability[chosen]) {
            chosen = 0;
            while (chosen < kRendererCount && !renderer_availability[chosen]) ++chosen;
            if (chosen >= kRendererCount) {
                renderer_failure = L"No compatible packaged graphics backend could create a device and presentation surface.";
                renderer_available = false;
                selected_renderer.store(0, std::memory_order_release);
            } else {
                selected_renderer.store(chosen, std::memory_order_release);
                values->Insert(L"game-renderer", PropertyValue::CreateUInt32(chosen));
                renderer_available = true;
            }
        } else {
            renderer_available = true;
        }
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
        } // end has_local_bridge()
#endif
        if (prompt_kind == 0) refresh();
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
        if (!horizon_uwp::bridge::has_local_bridge()) {
            horizon_uwp_trace_shell_event("ShellOnly launcher ready; waiting for user Play or Sign-In action");
        } else
#endif
        ThreadPool::RunAsync(ref new WorkItemHandler(horizon_mcp_preparation::work<IAsyncAction^>([](IAsyncAction^) {
            PROBE_STAGE(L"Worker started");
            horizon_uwp_trace_shell_event("initial game-session preparation started");
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
            const std::wstring shared_base = horizon_uwp::bridge::shared_data_root();
            auto local = !shared_base.empty()
                ? ref new Platform::String(shared_base.c_str())
                : ApplicationData::Current->LocalFolder->Path;
#else
            auto local = ApplicationData::Current->LocalFolder->Path;
#endif
            auto game = Platform::String::Concat(local, L"\\game");
            CreateDirectoryW(game->Data(), nullptr);
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
            // Auto-pack portable horizon-data.bin once if assets were prepared without it
            try {
                const std::wstring ver_id = horizon_uwp::bridge::selected_engine_id();
                if (!ver_id.empty()) {
                    const std::wstring res_dir = std::wstring(local->Data(), local->Length()) + L"\\resources\\" + ver_id;
                    const std::wstring reg_p = res_dir + L"\\registries.json";
                    const std::wstring bin_p = res_dir + L"\\horizon-data.bin";
                    WIN32_FILE_ATTRIBUTE_DATA st_reg{}, st_bin{};
                    if (GetFileAttributesExW(reg_p.c_str(), GetFileExInfoStandard, &st_reg) &&
                        !GetFileAttributesExW(bin_p.c_str(), GetFileExInfoStandard, &st_bin)) {
                        horizon_uwp_trace_shell_event("packing portable horizon-data.bin before game launch");
                        const bool packed = horizon_uwp::minizip::build_portable_horizon_data_bin(res_dir);
                        horizon_uwp_trace_shell_event(packed ? "packed portable horizon-data.bin OK" : "packed portable horizon-data.bin FAILED");
                    }
                }
            } catch (...) {}
#endif
            const int result = horizon_uwp_prepare(reinterpret_cast<const uint16_t*>(game->Data()), game->Length());
            char event[96];
            sprintf_s(event, "initial game-session preparation returned %d", result);
            horizon_uwp_trace_shell_event(event);
            if (result == 1) {
#ifdef HORIZON_UWP_MCP
                if(horizon_uwp_mcp_play_handoff_enabled()) {
                    const auto preparation=horizon_mcp_preparation::capture();
                    const void* owned=nullptr;
                    const auto handoff=horizon_uwp_mcp_prepared_play_owner(preparation.get(),&owned);
                    const auto play=horizon_mcp_preparation::compound::adopt(owned);
                    if((handoff!=0 && handoff!=1) || (handoff==1 && !play) || (handoff==0 && play)) {
                        horizon_uwp_mcp_preparation_fail();return;
                    }
                    if(handoff==1) {
                        horizon_mcp_preparation::compound::Scope play_scope(play);
                        horizon_mcp_preparation::compound::PreparedRegistration registration(preparation,play);
                        if(!horizon_mcp_preparation::compound::allowed(play))return;
                        const auto owners=horizon_mcp_preparation::compound::reserve_operation();
                        auto dispatched=ref new DispatchedHandler([preparation,owner=owners.callback]() {
                                horizon_mcp_preparation::Scope flow(preparation);
                                horizon_mcp_preparation::compound::Scope scope(owner);
                                if(!horizon_mcp_preparation::compound::allowed(owner,true)) {
                                    // This actual callback has issued no game
                                    // startup; retire only its exact selection.
                                    (void)horizon_uwp_mcp_prepared_play_discard(preparation.get(),owner.get());
                                    horizon_uwp_mcp_preparation_fail();return;
                                }
                                horizon_uwp_open_game_view();
                            });
                        registration.issuing();
                        auto operation=dispatcher->RunAsync(CoreDispatcherPriority::Normal,dispatched);
                        horizon_mcp_preparation::compound::observe(create_task(operation),owners.completion);
                        registration.committed();return;
                    }
                }
#endif
                dispatcher->RunAsync(CoreDispatcherPriority::Normal,
                    ref new DispatchedHandler(horizon_mcp_preparation::ui([]() { horizon_uwp_open_game_view(); })));
            }
        })));
        } catch (Platform::Exception^ error) {
            trace_platform_error("startup exception", error);
            try {
                wchar_t message[1024];
                const wchar_t* detail = error->Message ? error->Message->Data() : L"No additional error detail was provided.";
                swprintf_s(message, sizeof(message) / sizeof(message[0]),
                    L"Horizon could not finish starting during %hs.\n\nError 0x%08X: %s\n\nA diagnostic was saved in app storage.",
                    last_shell_stage, static_cast<unsigned>(error->HResult), detail);
                auto panel = ref new StackPanel();
                panel->Margin = Thickness(24);
                auto title = ref new TextBlock();
                title->Text = L"Horizon startup error";
                title->FontSize = 28;
                title->Margin = Thickness(0, 0, 0, 16);
                auto body = ref new TextBlock();
                body->Text = ref new Platform::String(message);
                body->TextWrapping = TextWrapping::Wrap;
                body->IsTextSelectionEnabled = true;
                panel->Children->Append(title);
                panel->Children->Append(body);
                auto scroll = ref new ScrollViewer();
                scroll->Content = panel;
                auto window = Window::Current;
                window->Content = scroll;
                window->Activate();
            } catch (...) {
                horizon_uwp_trace_shell_event("could not render startup error page");
            }
        } catch (...) {
            char event[256];
            sprintf_s(event, "unknown startup exception at %s", last_shell_stage);
            horizon_uwp_trace_shell_event(event);
            try {
                auto panel = ref new StackPanel();
                panel->Margin = Thickness(24);
                auto title = ref new TextBlock();
                title->Text = L"Horizon startup error";
                title->FontSize = 28;
                auto body = ref new TextBlock();
                body->Text = L"Horizon hit an unexpected error during startup. A diagnostic was saved in app storage.";
                body->TextWrapping = TextWrapping::Wrap;
                panel->Children->Append(title);
                panel->Children->Append(body);
                auto scroll = ref new ScrollViewer();
                scroll->Content = panel;
                auto window = Window::Current;
                window->Content = scroll;
                window->Activate();
            } catch (...) {
                horizon_uwp_trace_shell_event("could not render unknown startup error page");
            }
        }
    }
};
}

#ifdef HORIZON_UWP_TOUCH_MOD
extern "C" int __cdecl horizon_uwp_touch_settings(
    int* enabled, float* gyro, float* touch, float* control_scale) {
    if (enabled == nullptr || gyro == nullptr || touch == nullptr || control_scale == nullptr) return 0;
    try {
        std::lock_guard<std::mutex> guard(gyro_settings_mutex);
        *enabled = gyro_enabled && gyro_supported ? 1 : 0;
        *gyro = static_cast<float>(std::clamp(gyro_sensitivity, 0.25, 3.0));
        *touch = static_cast<float>(std::clamp(touch_sensitivity, 0.25, 3.0));
        *control_scale = static_cast<float>(std::clamp(touch_control_scale, 0.6, 1.5));
        return 1;
    } catch (...) { return 0; }
}
#endif

extern "C" int __cdecl horizon_uwp_dialog_show(const unsigned char* bytes, size_t length, unsigned kind) {
    try {
        auto value = decode(bytes, length);
        if (!dispatcher || !value || kind > 9) return -1;
        auto accounts = kind == 5 ? account_labels : nullptr;
        unsigned generation;
#ifdef HORIZON_UWP_MCP
        const bool play_handoff=horizon_uwp_mcp_play_handoff_enabled()!=0;
        const auto play_preparation=play_handoff && kind==0 ? horizon_mcp_preparation::capture() : horizon_mcp_preparation::Flow{};
#endif
        auto reset=[&] {
            std::lock_guard<std::mutex> guard(prompt_choice_mutex);generation=++prompt_generation;choice.store(0);
#ifdef HORIZON_UWP_MCP
            if(play_handoff)return mcp_play_handoff.reset(play_preparation,generation,kind==0);
#endif
            return McpPlayHandoff::Mutation{1};
        }();
        if(!reset.status){
#ifdef HORIZON_UWP_MCP
            horizon_uwp_mcp_preparation_fail();
#endif
            return -1;
        }
        dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([value, accounts, kind, generation]() {
            if (generation != prompt_generation.load()) return;
            try {
                displayed_generation = generation; prompt_text = value; prompt_kind = kind;
                if (!pending_protocol_action.empty()) {
                    if (pending_protocol_action == L"play") {
#ifdef HORIZON_UWP_HAS_SWAPCHAIN_PANEL
                        if (launcher_content) launcher_content->Visibility = Visibility::Collapsed;
                        if (game_loading_overlay) game_loading_overlay->Visibility = Visibility::Visible;
                        if (game_loading_spinner) game_loading_spinner->IsActive = true;
#endif
                        if (kind == 9) {
                            choose(2, generation);
                        } else if (kind == 6) {
                            choose(1, generation);
                        } else if (kind == 0) {
                            pending_protocol_action.clear();
                            choose(1, generation);
                        } else {
                            show_prompt_dialog(value, accounts, kind, generation);
                        }
                    } else if (pending_protocol_action == L"signin" && kind == 0) {
                        pending_protocol_action.clear();
                        refresh();
                        choose(2, generation);
                    } else {
                        if (kind == 0) { refresh(); try_pending_tile_launch(generation); }
                        else show_prompt_dialog(value, accounts, kind, generation);
                    }
                } else {
                    if (kind == 0) { refresh(); try_pending_tile_launch(generation); }
                    else show_prompt_dialog(value, accounts, kind, generation);
                }
#ifdef HORIZON_UWP_MCP
                if(horizon_uwp_mcp_play_handoff_enabled()){std::unique_lock<std::mutex> guard(prompt_choice_mutex,std::try_to_lock);if(guard.owns_lock())mcp_play_handoff.shown(generation);}
#endif
                PROBE_STAGE(L"Prompt ready");
            }
            catch (...) { std::lock_guard<std::mutex> guard(prompt_choice_mutex); if (generation == prompt_generation.load()) choice.store(-2); }
        })));
        return 0;
    } catch (...) { return -1; }
}
extern "C" int __cdecl horizon_uwp_telemetry_prompt(uint32_t mask) {
    telemetry_dialog_mask = mask & ((1u << 10) - 1);
    static const unsigned char message[] = "Choose optional data collection settings.";
    return horizon_uwp_dialog_show(message, sizeof(message) - 1, 9);
}
extern "C" uint32_t __cdecl horizon_uwp_page_selected_telemetry_mask() {
    return telemetry_dialog_mask & ((1u << 10) - 1);
}
extern "C" int __cdecl horizon_uwp_page_update_enabled() {
    return update_checks_enabled.load(std::memory_order_acquire) ? 1 : 0;
}
extern "C" size_t __cdecl horizon_uwp_release_metadata(unsigned char* buffer, size_t capacity) {
#ifdef HORIZON_UWP_SHELL_PROBE
    (void)buffer; (void)capacity; return 0;
#else
    if (!buffer || !capacity) return 0;
    try {
        auto installed = Windows::ApplicationModel::Package::Current->InstalledLocation->Path;
        std::wstring path(installed->Data(), installed->Length());
        path += L"\\HorizonRelease.json";
        CREATEFILE2_EXTENDED_PARAMETERS parameters = {};
        parameters.dwSize = sizeof(parameters);
        parameters.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
        parameters.dwFileFlags = FILE_FLAG_SEQUENTIAL_SCAN;
        HANDLE file = CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, &parameters);
        if (file == INVALID_HANDLE_VALUE) return 0;
        LARGE_INTEGER size = {};
        if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
            static_cast<unsigned long long>(size.QuadPart) > capacity || size.QuadPart > 8192) {
            CloseHandle(file); return 0;
        }
        DWORD read = 0;
        const bool ok = ReadFile(file, buffer, static_cast<DWORD>(size.QuadPart), &read, nullptr) != FALSE
            && read == static_cast<DWORD>(size.QuadPart);
        CloseHandle(file);
        return ok ? read : 0;
    } catch (...) { return 0; }
#endif
}
extern "C" int __cdecl horizon_uwp_dialog_poll() { return choice.load(); }
extern "C" void __cdecl horizon_uwp_dialog_cancel() {
    try {
        const auto generation = prompt_generation.load();
        if (!dispatcher) { choice.store(-1); return; }
        dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([generation]() {
            if (generation != prompt_generation.load()) return;
#ifdef HORIZON_UWP_MCP
            auto retired=[] {
                if(horizon_uwp_mcp_play_handoff_enabled()){std::lock_guard<std::mutex> guard(prompt_choice_mutex);return mcp_play_handoff.clear();}
                return McpPlayHandoff::Retired{};
            }();
#endif
            if (active_dialog) { dialog_result = -1; active_dialog->Hide(); }
            else choose(-1, generation);
        })));
    } catch (...) { choice.store(-1); }
}
extern "C" void __cdecl horizon_uwp_page_profile(const unsigned char* bytes, size_t length, unsigned kind) {
    try {
        auto value = length ? decode(bytes, length) : ref new Platform::String(L"Profile");
        const unsigned current_kind = length && kind <= 3 ? kind : 0;
        if (value && dispatcher) dispatcher->RunAsync(CoreDispatcherPriority::Normal,
            ref new DispatchedHandler(horizon_mcp_preparation::ui([value, current_kind]() {
                profile = value; profile_kind = current_kind; update_profile_navigation();
                if (current_kind != 1 && current_kind != 3) { profile_skin = nullptr; clear_tile_skin(); }
                else { tile_skin_available = false; update_live_tile(); }
                if (prompt_kind == 0) refresh();
            })));
    } catch (...) {}
}
extern "C" void __cdecl horizon_uwp_page_update_notice(const unsigned char* bytes, size_t length) {
    try {
        auto value = decode(bytes, length);
        if (!value || !dispatcher) return;
        dispatcher->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler(horizon_mcp_preparation::ui([value]() {
            update_notice_text = value;
            if (prompt_kind == 0) refresh();
        })));
    } catch (...) {}
}
extern "C" void __cdecl horizon_uwp_page_skin(const unsigned char* bytes, size_t length) {
    try {
        const auto generation = ++skin_generation;
        auto value = length ? decode(bytes, length) : nullptr;
        if (dispatcher) dispatcher->RunAsync(CoreDispatcherPriority::Normal,
            ref new DispatchedHandler(horizon_mcp_preparation::ui([value, generation]() {
                if (generation != skin_generation.load()) return;
                profile_skin = nullptr;
                tile_skin_available = false;
                update_profile_navigation();
                if (prompt_kind == 0) refresh();
                if (value) load_profile_skin(value, generation); else clear_tile_skin();
                update_live_tile();
            })));
    } catch (...) {}
}
extern "C" void __cdecl horizon_uwp_page_accounts(const unsigned char* bytes, size_t length) {
    try { account_labels = decode(bytes, length); } catch (...) { account_labels = nullptr; }
}
extern "C" void __cdecl horizon_uwp_page_refresh_tile() {
    try {
        if (dispatcher) dispatcher->RunAsync(CoreDispatcherPriority::Normal,
            ref new DispatchedHandler(horizon_mcp_preparation::ui([]() { update_live_tile(); })));
    } catch (...) {}
}
extern "C" size_t __cdecl horizon_uwp_page_switch_error(unsigned char* buffer, size_t capacity) {
    const size_t length = strlen(page_switch_error);
    if (buffer && capacity) {
        const size_t copied = (std::min)(length, capacity - 1);
        memcpy(buffer, page_switch_error, copied);
        buffer[copied] = 0;
    }
    return length;
}
extern "C" int __cdecl horizon_uwp_page_exit_after_game() {
    return !supports_game_restart() || game_exit_behavior.load(std::memory_order_acquire) == 1 ? 1 : 0;
}
extern "C" int __cdecl horizon_uwp_page_selected_renderer() {
    return static_cast<int>(selected_renderer.load(std::memory_order_acquire));
}
extern "C" size_t __cdecl horizon_uwp_page_selected_server(unsigned char* buffer, size_t capacity) {
    const auto length = quick_connect_address.size();
    if (length == 0 || !buffer || capacity < length) {
        quick_connect_address.clear();
        return 0;
    }
    for (size_t i = 0; i < length; ++i) {
        if (quick_connect_address[i] > 0x7f) {
            quick_connect_address.clear();
            return 0;
        }
        buffer[i] = static_cast<unsigned char>(quick_connect_address[i]);
    }
    quick_connect_address.clear();
    return length;
}
extern "C" size_t __cdecl horizon_uwp_page_selected_world(unsigned char* buffer, size_t capacity) {
    const auto name = encode_utf8(quick_play_world); quick_play_world.clear();
    if (!buffer || name.empty() || name.size() > capacity) return 0;
    memcpy(buffer, name.data(), name.size());
    return name.size();
}
extern "C" int __cdecl horizon_uwp_page_selected_benchmark() {
    const bool run = quick_benchmark; quick_benchmark = false; return run ? 1 : 0;
}
// -1 unavailable, 0 SDR, 1 wide gamut SDR, 2 HDR. All luminances are in nits.
extern "C" int32_t __cdecl horizon_uwp_get_advanced_color(float* white, float* peak, float* minimum) {
    std::lock_guard<std::mutex> lock(view_color_mutex);
    if (white) *white = view_color.white;
    if (peak) *peak = view_color.peak;
    if (minimum) *minimum = view_color.minimum;
    return view_color.kind;
}

// DXGI has no color-space getter. The caller supplies the HRESULT from the
// SetColorSpace1 it just attempted, including after ResizeBuffers.
extern "C" void __cdecl horizon_uwp_record_swapchain_color(void* raw, int32_t space, int32_t set_hr) {
    if (!raw) return;
    Microsoft::WRL::ComPtr<IDXGISwapChain3> chain;
    const HRESULT query = reinterpret_cast<IUnknown*>(raw)->QueryInterface(IID_PPV_ARGS(&chain));
    if (FAILED(query)) return;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    const HRESULT desc_hr = chain->GetDesc1(&desc);
    UINT flags = 0;
    const HRESULT check_hr = chain->CheckColorSpaceSupport(static_cast<DXGI_COLOR_SPACE_TYPE>(space), &flags);
    float white, peak, minimum;
    const auto kind = horizon_uwp_get_advanced_color(&white, &peak, &minimum);
    char detail[364];
    sprintf_s(detail, "DXGI color configure: desc_hr=0x%08X format=%u alpha=%u width=%u height=%u "
        "space=%d set_hr=0x%08X check_hr=0x%08X support=0x%X view_kind=%d "
        "white_nits=%.2f peak_nits=%.2f min_nits=%.4f",
        static_cast<unsigned>(desc_hr), static_cast<unsigned>(desc.Format), static_cast<unsigned>(desc.AlphaMode),
        desc.Width, desc.Height, space, static_cast<unsigned>(set_hr), static_cast<unsigned>(check_hr),
        flags, kind, white, peak, minimum);
    horizon_uwp_trace_shell_event(detail);
}

#ifdef HORIZON_UWP_HAS_SWAPCHAIN_PANEL
extern "C" void* __cdecl horizon_uwp_acquire_game_swapchain_panel() {
    if (!game_surface) return nullptr;
    Microsoft::WRL::ComPtr<ISwapChainPanelNative> panel;
    const HRESULT result = reinterpret_cast<IUnknown*>(game_surface)->QueryInterface(IID_PPV_ARGS(&panel));
    if (FAILED(result)) return nullptr;
    return panel.Detach();
}

extern "C" void __cdecl horizon_uwp_release_game_swapchain_panel(void* panel) {
    if (panel) reinterpret_cast<IUnknown*>(panel)->Release();
}

struct AttachGameSwapchainContext {
    void* swap_chain;
    int32_t result;
};

static void __cdecl attach_game_swapchain_on_ui(void* raw_context) {
    horizon_uwp_trace_shell_event("game swap chain attachment entered the XAML dispatcher");
    auto context = static_cast<AttachGameSwapchainContext*>(raw_context);
    if (!dispatcher || !dispatcher->HasThreadAccess) {
        context->result = RPC_E_WRONG_THREAD;
        return;
    }
    if (!game_surface || !context->swap_chain) {
        context->result = E_POINTER;
        return;
    }
    Microsoft::WRL::ComPtr<ISwapChainPanelNative> panel;
    const HRESULT query = reinterpret_cast<IUnknown*>(game_surface)->QueryInterface(IID_PPV_ARGS(&panel));
    if (FAILED(query)) {
        context->result = query;
        return;
    }
    update_game_surface_metrics();
#ifdef HORIZON_UWP_DISPLAY_DIAGNOSTICS
    DXGI_SWAP_CHAIN_DESC1 description = {};
    const HRESULT description_result = reinterpret_cast<IDXGISwapChain1*>(context->swap_chain)->GetDesc1(&description);
    if (SUCCEEDED(description_result))
        horizon_uwp_trace_game_swapchain(description.Width, description.Height);
#endif
    horizon_uwp_trace_shell_event("game SwapChainPanel SetSwapChain starting");
    context->result = panel->SetSwapChain(reinterpret_cast<IDXGISwapChain*>(context->swap_chain));
    horizon_uwp_trace_shell_event(SUCCEEDED(context->result)
        ? "game SwapChainPanel SetSwapChain completed" : "game SwapChainPanel SetSwapChain failed");
}

struct DetachGameSwapchainContext {
    HRESULT result;
};

static void __cdecl detach_game_swapchain_on_ui(void* raw_context) {
    auto context = static_cast<DetachGameSwapchainContext*>(raw_context);
    if (!dispatcher || !dispatcher->HasThreadAccess) {
        context->result = RPC_E_WRONG_THREAD;
        return;
    }
    context->result = detach_game_swapchain();
}

extern "C" int32_t __cdecl horizon_uwp_detach_game_swapchain() {
    DetachGameSwapchainContext context{ E_FAIL };
    const int32_t dispatch = horizon_uwp_dispatch_ui_sync(detach_game_swapchain_on_ui, &context);
    return FAILED(dispatch) ? dispatch : context.result;
}

extern "C" int32_t __cdecl horizon_uwp_attach_game_swapchain(void* swap_chain) {
    if (!swap_chain) return E_POINTER;
    AttachGameSwapchainContext context{ swap_chain, E_FAIL };
    horizon_uwp_trace_shell_event("game swap chain attachment requested");
    const int32_t dispatch = horizon_uwp_dispatch_ui_sync(attach_game_swapchain_on_ui, &context);
    if (FAILED(dispatch)) horizon_uwp_trace_shell_event("game swap chain attachment dispatch failed");
    return FAILED(dispatch) ? dispatch : context.result;
}

#endif
static void __cdecl game_menu_shown_on_ui(void*) {
    if (!game_view_active) return;
    game_frame_visible = true;
    horizon_uwp_trace_shell_event("first Horizon frame revealed; loading overlay dismissed");
    if (game_loading_spinner) game_loading_spinner->IsActive = false;
    if (game_loading_overlay) game_loading_overlay->Visibility = Visibility::Collapsed;
}

extern "C" void __cdecl horizon_uwp_page_game_menu_shown() {
    horizon_uwp_dispatch_ui_sync(game_menu_shown_on_ui, nullptr);
}

extern "C" void __cdecl horizon_uwp_ensure_panorama_pack(const uint16_t* ver_dir, size_t len) {
#ifdef HORIZON_UWP_DYNAMIC_BRIDGE
    if (!ver_dir || len == 0) return;
    std::wstring path(reinterpret_cast<const wchar_t*>(ver_dir), len);
    horizon_uwp::hub::ensure_panorama_pack_upgraded(path);
#else
    (void)ver_dir;
    (void)len;
#endif
}

extern "C" int32_t __cdecl horizon_uwp_page_show_game(int show) {
    page_switch_error[0] = 0;
    if (!dispatcher) {
        strcpy_s(page_switch_error, "The XAML dispatcher is unavailable.");
        return E_POINTER;
    }
    if (!dispatcher->HasThreadAccess) {
        strcpy_s(page_switch_error, "The page switch was called outside the XAML dispatcher thread.");
        return RPC_E_WRONG_THREAD;
    }
    if (!page) {
        strcpy_s(page_switch_error, "The pre-game page was not initialized.");
        return E_POINTER;
    }
    auto window = Window::Current;
    if (!window) {
        strcpy_s(page_switch_error, "The current XAML window is unavailable.");
        return E_HANDLE;
    }
    try {
        const unsigned renderer = selected_renderer.load(std::memory_order_acquire);
#ifdef HORIZON_UWP_HAS_SWAPCHAIN_PANEL
        if (!game_surface || !shell_root) {
            strcpy_s(page_switch_error, "The shared Horizon game surface was not initialized.");
            return E_POINTER;
        }
        if (window->Content == nullptr) window->Content = shell_root;
        if (window->Content != shell_root) {
            strcpy_s(page_switch_error, "The current window content is not the Horizon shell.");
            return E_UNEXPECTED;
        }
        if (show > 0) {
            if (!game_view_active) game_frame_visible = false;
            game_view_active = true;
            horizon_uwp_set_game_surface_active(1);
            // All four renderers present through the same XAML composition
            // panel, keeping the game viewport below the desktop title bar.
            const bool panel_renderer = renderer < kRendererCount;
            game_surface->Opacity = panel_renderer ? 1.0 : 0.0;
            game_surface->IsHitTestVisible = panel_renderer;
            try {
                auto app_view = ApplicationView::GetForCurrentView();
                if (Windows::Foundation::Metadata::ApiInformation::IsApiContractPresent(
                        L"Windows.Phone.PhoneContract", 1)) {
                    app_view->SetDesiredBoundsMode(ApplicationViewBoundsMode::UseCoreWindow);
                }
            } catch (...) {}
            if (shell_root) shell_root->UpdateLayout();
            update_game_surface_metrics();
            // On Windows 10 Mobile, TryEnterFullScreenMode() hides the soft nav bar asynchronously.
            // Schedule a post-fullscreen layout & surface-metrics refresh so initial launch is uncropped.
            try {
                auto settle_timer = ref new DispatcherTimer();
                TimeSpan delay{};
                delay.Duration = 2500000; // 250 ms
                settle_timer->Interval = delay;
                settle_timer->Tick += ref new EventHandler<Platform::Object^>(
                    [settle_timer](Platform::Object^, Platform::Object^) {
                        settle_timer->Stop();
                        if (game_view_active) {
                            if (shell_root) shell_root->UpdateLayout();
                            update_game_surface_metrics();
                        }
                    });
                settle_timer->Start();
            } catch (...) {}
            if (launcher_content) launcher_content->Visibility = Visibility::Collapsed;
            page->Visibility = Visibility::Visible;
            if (game_loading_overlay) game_loading_overlay->Visibility =
                game_frame_visible ? Visibility::Collapsed : Visibility::Visible;
            if (game_loading_spinner) game_loading_spinner->IsActive = !game_frame_visible;
        } else {
            game_view_active = false;
            game_frame_visible = false;
            if (renderer < kRendererCount) {
                const HRESULT detach = detach_game_swapchain();
                if (FAILED(detach)) {
                    sprintf_s(page_switch_error, "Releasing the UWP game surface failed (0x%08X).",
                        static_cast<unsigned>(detach));
                    return detach;
                }
            }
            game_surface->Opacity = 0.0;
            game_surface->IsHitTestVisible = false;
            horizon_uwp_set_game_surface_active(0);
            if (game_loading_spinner) game_loading_spinner->IsActive = false;
            if (game_loading_overlay) game_loading_overlay->Visibility = Visibility::Collapsed;
            if (launcher_content) launcher_content->Visibility = Visibility::Visible;
            page->Visibility = show == 0 ? Visibility::Visible : Visibility::Collapsed;
            if (show == 0 && prompt_kind == 0) {
                if (navigation && home_navigation && navigation->SelectedItem != home_navigation)
                    navigation->SelectedItem = home_navigation;
                else {
                    show_settings = show_logs = show_news = show_servers = show_saves = false;
                    refresh();
                }
            }
            apply_theme();
        }
#else
        strcpy_s(page_switch_error, "The shared UWP game surface is not in this package.");
        return E_NOTIMPL;
#endif
        return S_OK;
    } catch (Platform::Exception^ error) {
        const auto detail = error->Message;
        if (detail && detail->Length() > 0)
            WideCharToMultiByte(CP_UTF8, 0, detail->Data(), -1, page_switch_error,
                                static_cast<int>(sizeof(page_switch_error)), nullptr, nullptr);
        if (!page_switch_error[0]) strcpy_s(page_switch_error, "XAML threw an exception while switching page content.");
        return error->HResult;
    } catch (...) {
        strcpy_s(page_switch_error, "An unknown exception occurred while switching page content.");
        return E_FAIL;
    }
}
extern "C" size_t __cdecl horizon_uwp_dialog_text(unsigned char* buffer, size_t capacity) {
    const size_t length = offline_input.size();
    if (buffer && length <= capacity) memcpy(buffer, offline_input.data(), length);
    return length;
}
extern "C" void __cdecl horizon_uwp_page_tick() {}
extern "C" void __cdecl horizon_uwp_page_event(const void*) {}
extern "C" void __cdecl horizon_uwp_page_shutdown() {}
extern "C" int __cdecl horizon_uwp_xaml_start() {
    Application::Start(ref new ApplicationInitializationCallback([](ApplicationInitializationCallbackParams^) { ref new HorizonUWP::App(); }));
    return 0;
}
