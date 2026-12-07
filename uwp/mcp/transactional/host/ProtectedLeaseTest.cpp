#include "ProtectedLease.h"
#include <cassert>
#include <string>

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) return 10;
    if (std::wstring(argv[1]) == L"child") {
        HANDLE h = horizon_open_authority_lease(argv[2]);
        if (h == INVALID_HANDLE_VALUE) return 0;
        CloseHandle(h); return 11;
    }
    if (std::wstring(argv[1]) != L"parent") return 12;
    HANDLE held = horizon_open_authority_lease(argv[2]);
    if (held == INVALID_HANDLE_VALUE) return 13;
    wchar_t module[32768]{};
    if (!GetModuleFileNameW(nullptr, module, 32768)) return 14;
    std::wstring cmd = L"\"" + std::wstring(module) + L"\" child \"" + argv[2] + L"\"";
    STARTUPINFOW startup{}; startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(module, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &process)) return 15;
    if (WaitForSingleObject(process.hProcess, 10000) != WAIT_OBJECT_0) return 16;
    DWORD result = 0;
    bool ok = GetExitCodeProcess(process.hProcess, &result) && result == 0;
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    CloseHandle(held);
    if (!ok) return 17;
    HANDLE reopened = horizon_open_authority_lease(argv[2]);
    if (reopened == INVALID_HANDLE_VALUE) return 18;
    DWORD written = 0;
    const char marker = 'x';
    if (!WriteFile(reopened, &marker, 1, &written, nullptr) || written != 1) return 19;
    CloseHandle(reopened);
    HANDLE invalid = horizon_open_authority_lease(argv[2]);
    if (invalid != INVALID_HANDLE_VALUE) { CloseHandle(invalid); return 20; }
    HANDLE inspect = CreateFile2(argv[2], GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
    if (inspect == INVALID_HANDLE_VALUE) return 21;
    char actual = 0; DWORD read = 0;
    bool preserved = ReadFile(inspect, &actual, 1, &read, nullptr) && read == 1 && actual == marker;
    CloseHandle(inspect);
    if (!preserved) return 22;
    return 0;
}
