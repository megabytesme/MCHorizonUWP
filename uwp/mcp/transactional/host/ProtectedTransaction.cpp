// Protected transaction backend. Compile /ZW for the Windows 10 15063 UWP contract.
#if defined(_MSC_VER) && _MSC_VER >= 1940 && defined(WINAPI_FAMILY)
extern "C" __declspec(dllimport) char* __cdecl getenv(const char*);
extern "C" __declspec(dllimport) int __cdecl system(const char*);
#endif
#include "ProtectedTransaction.h"
#include "ProtectedLease.h"
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <ppltasks.h>
#include <roapi.h>
#include <windows.h>
#include <windows.storage.h>
#include <windows.storage.streams.h>
#include <windows.security.cryptography.h>
#include <windows.security.cryptography.dataprotection.h>

using concurrency::create_task;
using namespace Windows::Storage;
using namespace Windows::Storage::Streams;
using namespace Windows::Security::Cryptography;
using namespace Windows::Security::Cryptography::DataProtection;

namespace {
constexpr size_t max_record = 320 * 1024;
constexpr unsigned max_cipher = 512 * 1024;
std::mutex record_mutex;
// Held until process exit. Sharing is denied so a second package process cannot
// operate on authority.v2 using a separate in-process mutex or journal owner.
HANDLE authority_lease = INVALID_HANDLE_VALUE;
struct Apartment {
    HRESULT result = RoInitialize(RO_INIT_MULTITHREADED);
    ~Apartment() { if (SUCCEEDED(result)) RoUninitialize(); }
    // Async operations are synchronously waited only on an MTA worker.
    bool ready() const { return SUCCEEDED(result); }
};
struct PlainArray {
    Platform::Array<unsigned char>^ value = nullptr;
    ~PlainArray() { if (value && value->Length) SecureZeroMemory(value->Data, value->Length); }
};
StorageFolder^ directory() {
    return create_task(ApplicationData::Current->LocalFolder->CreateFolderAsync(
        L"mcp-security", CreationCollisionOption::OpenIfExists)).get();
}
StorageFile^ existing() { return create_task(directory()->GetFileAsync(L"authority.v2")).get(); }
bool acquire_lease() {
    if (authority_lease != INVALID_HANDLE_VALUE) return true;
    auto folder = directory();
    auto value = folder->Path;
    std::wstring lease(value->Data(), value->Length());
    lease += L"\\authority.lease";
    auto handle = horizon_open_authority_lease(lease.c_str());
    if (handle == INVALID_HANDLE_VALUE) return false;
    authority_lease = handle;
    return true;
}
}

extern "C" int __cdecl horizon_auth_state_read(unsigned char** data, size_t* length) {
    if (!data || !length) return -1;
    *data = nullptr; *length = 0;
    Apartment apartment;
    if (!apartment.ready()) return -1;
    std::lock_guard<std::mutex> lock(record_mutex);
    try {
        if (!acquire_lease()) return -1;
        StorageFile^ file;
        try { file = existing(); }
        catch (Platform::Exception^ error) {
            if (error->HResult == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) return 1;
            throw;
        }
        auto stream = create_task(file->OpenReadAsync()).get();
        const auto size = stream->Size;
        if (!size || size > max_cipher) { delete stream; return -1; }
        auto reader = ref new DataReader(stream);
        const auto loaded = create_task(reader->LoadAsync(static_cast<unsigned>(size))).get();
        if (loaded != size) { delete reader; delete stream; return -1; }
        auto cipher = reader->ReadBuffer(loaded);
        delete reader; delete stream;
        auto provider = ref new DataProtectionProvider();
        auto plaintext = create_task(provider->UnprotectAsync(cipher)).get();
        if (!plaintext->Length || plaintext->Length > max_record) return -1;
        PlainArray bytes;
        CryptographicBuffer::CopyToByteArray(plaintext, &bytes.value);
        auto output = static_cast<unsigned char*>(std::malloc(bytes.value->Length));
        if (!output) return -1;
        std::memcpy(output, bytes.value->Data, bytes.value->Length);
        *length = bytes.value->Length; *data = output;
        return 0;
    } catch (...) { return -1; }
}

extern "C" int __cdecl horizon_auth_state_replace(const unsigned char* data, size_t length) {
    if (!data || !length || length > max_record) return -1;
    Apartment apartment;
    if (!apartment.ready()) return -1;
    std::lock_guard<std::mutex> lock(record_mutex);
    try {
        if (!acquire_lease()) return -1;
        PlainArray bytes;
        bytes.value = ref new Platform::Array<unsigned char>(static_cast<unsigned>(length));
        std::memcpy(bytes.value->Data, data, length);
        auto input = CryptographicBuffer::CreateFromByteArray(bytes.value);
        auto provider = ref new DataProtectionProvider(L"LOCAL=user");
        auto cipher = create_task(provider->ProtectAsync(input)).get();
        if (!cipher->Length || cipher->Length > max_cipher) return -1;
        auto file = create_task(directory()->CreateFileAsync(
            L"authority.v2", CreationCollisionOption::OpenIfExists)).get();
        auto transaction = create_task(file->OpenTransactedWriteAsync()).get();
        try {
            auto writer = ref new DataWriter(transaction->Stream);
            writer->WriteBuffer(cipher);
            const auto stored = create_task(writer->StoreAsync()).get();
            if (stored != cipher->Length) { delete writer; delete transaction; return -1; }
            transaction->Stream->Size = stored;
            create_task(transaction->CommitAsync()).get();
            delete writer; delete transaction;
        } catch (...) { delete transaction; throw; }
        return 0;
    } catch (...) { return -1; }
}

extern "C" void __cdecl horizon_auth_state_free(void* data, size_t length) {
    if (data) { if (length <= max_record) SecureZeroMemory(data, length); std::free(data); }
}
extern "C" int __cdecl horizon_auth_state_lease_held() {
    std::lock_guard<std::mutex> lock(record_mutex);
    return authority_lease != INVALID_HANDLE_VALUE;
}
