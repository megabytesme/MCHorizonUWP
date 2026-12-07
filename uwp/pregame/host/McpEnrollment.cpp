// One-shot encrypted provisioning through the app's private LocalState.
// The private enrollment key never leaves this process and is rotated after
// every accepted or rejected committed envelope.
#include <windows.h>
#include <windows.storage.h>
#include <windows.storage.streams.h>
#include <windows.data.json.h>
#include <windows.security.cryptography.h>
#include <windows.security.cryptography.core.h>
#include <cstring>
#include <string>
#include <vector>

using namespace Windows::Storage;
using namespace Windows::Storage::Streams;
using namespace Windows::Data::Json;
using namespace Windows::Security::Cryptography;
using namespace Windows::Security::Cryptography::Core;
using namespace Windows::Foundation;

extern "C" int __cdecl horizon_vault_set(const unsigned char*, size_t, const unsigned char*, size_t);
extern "C" int __cdecl horizon_vault_remove(const unsigned char*, size_t);

namespace {
CryptographicKey^ enrollment_key;
std::wstring path(const wchar_t* name) {
    auto local = ApplicationData::Current->LocalFolder->Path;
    return std::wstring(local->Data(), local->Length()) + L"\\" + name;
}
bool exists(const std::wstring& name) {
    WIN32_FIND_DATAW info{};
    HANDLE h = FindFirstFileW(name.c_str(), &info);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    return !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}
std::string utf8(Platform::String^ value) {
    if (!value || !value->Length()) return {};
    auto n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value->Data(), value->Length(), nullptr, 0, nullptr, nullptr);
    if (n <= 0 || n > 65536) return {};
    std::string result(n, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value->Data(), value->Length(), &result[0], n, nullptr, nullptr)) return {};
    return result;
}
bool write_file(const std::wstring& name, const std::string& text) {
    HANDLE h = CreateFile2(name.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size();
    CloseHandle(h);
    return ok;
}
bool read_file(const std::wstring& name, std::string& result) {
    HANDLE h = CreateFile2(name.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart <= 65536;
    if (ok) {
        result.resize(static_cast<size_t>(size.QuadPart)); DWORD n = 0;
        ok = ReadFile(h, &result[0], static_cast<DWORD>(result.size()), &n, nullptr) && n == result.size();
    }
    CloseHandle(h); return ok;
}
Platform::String^ as_platform(const std::string& value) {
    auto n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (n <= 0) throw ref new Platform::InvalidArgumentException();
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), &w[0], n);
    auto result = ref new Platform::String(w.data(), static_cast<unsigned>(w.size()));
    SecureZeroMemory(&w[0], w.size() * sizeof(wchar_t)); return result;
}
IBuffer^ b64(JsonObject^ value, const wchar_t* name) {
    return CryptographicBuffer::DecodeFromBase64String(value->GetNamedString(ref new Platform::String(name)));
}
IBuffer^ concat(IBuffer^ a, IBuffer^ b) {
    auto writer = ref new DataWriter(); writer->WriteBuffer(a); writer->WriteBuffer(b); return writer->DetachBuffer();
}
bool set_secret(const char* key, const std::string& value) {
    return !value.empty() && horizon_vault_set(reinterpret_cast<const unsigned char*>(key), strlen(key),
        reinterpret_cast<const unsigned char*>(value.data()), value.size()) == 0;
}
bool remove_bearer() {
    const char* key = "mcp.pc.bearer.v1";
    int result = horizon_vault_remove(reinterpret_cast<const unsigned char*>(key), strlen(key));
    return result == 0 || result == 1;
}
bool valid_base64(const std::string& value) {
    if (value.empty() || value.size() > 22000 || value.size() % 4) return false;
    bool padding = false; unsigned pad_count = 0;
    for (auto c : value) {
        if (c == '=') { padding = true; if (++pad_count > 2) return false; continue; }
        if (padding || !((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '+' || c == '/')) return false;
    }
    return true;
}
bool publish_key() {
    auto algorithm = AsymmetricKeyAlgorithmProvider::OpenAlgorithm(AsymmetricAlgorithmNames::RsaOaepSha256);
    auto key = algorithm->CreateKeyPair(2048);
    auto pub = key->ExportPublicKey(CryptographicPublicKeyBlobType::X509SubjectPublicKeyInfo);
    auto encoded = utf8(CryptographicBuffer::EncodeToBase64String(pub));
    if (!write_file(path(L"mcp-enrollment-public.json"), "{\"version\":1,\"public_key\":\"" + encoded + "\"}")) return false;
    enrollment_key = key; return true;
}
}

// Called only under the host lifecycle mutex on a worker thread.
extern "C" int __cdecl horizon_mcp_enrollment_prepare() {
    try { enrollment_key = nullptr; return publish_key() ? 0 : -1; } catch (...) { return -1; }
}
extern "C" int __cdecl horizon_mcp_enrollment_pending() {
    try { return enrollment_key && exists(path(L"mcp-enrollment.commit")) && exists(path(L"mcp-enrollment.json")); }
    catch (...) { return 0; }
}
extern "C" int __cdecl horizon_mcp_enrollment_ready() { return enrollment_key != nullptr; }
extern "C" int __cdecl horizon_mcp_enrollment_process() {
    int result = -1;
    std::string request_id;
    try {
        std::string raw;
        if (!enrollment_key || !read_file(path(L"mcp-enrollment.json"), raw)) throw ref new Platform::FailureException();
        auto envelope = JsonObject::Parse(as_platform(raw));
        if (envelope->GetNamedNumber(L"version") != 1) throw ref new Platform::InvalidArgumentException();
        auto wrapped = b64(envelope, L"wrapped"); auto iv = b64(envelope, L"iv");
        auto ciphertext = b64(envelope, L"ciphertext"); auto mac = b64(envelope, L"mac");
        if (iv->Length != 16 || mac->Length != 32 || ciphertext->Length > 49152) throw ref new Platform::InvalidArgumentException();
        auto keys = CryptographicEngine::Decrypt(enrollment_key, wrapped, nullptr);
        if (keys->Length != 64) throw ref new Platform::InvalidArgumentException();
        auto reader = DataReader::FromBuffer(keys);
        auto aesbytes = ref new Platform::Array<unsigned char>(32); auto macbytes = ref new Platform::Array<unsigned char>(32);
        reader->ReadBytes(aesbytes); reader->ReadBytes(macbytes);
        auto aeskey = SymmetricKeyAlgorithmProvider::OpenAlgorithm(SymmetricAlgorithmNames::AesCbcPkcs7)->CreateSymmetricKey(CryptographicBuffer::CreateFromByteArray(aesbytes));
        auto mackey = MacAlgorithmProvider::OpenAlgorithm(MacAlgorithmNames::HmacSha256)->CreateKey(CryptographicBuffer::CreateFromByteArray(macbytes));
        SecureZeroMemory(aesbytes->Data, aesbytes->Length); SecureZeroMemory(macbytes->Data, macbytes->Length);
        if (!CryptographicEngine::VerifySignature(mackey, concat(iv, ciphertext), mac)) throw ref new Platform::AccessDeniedException();
        auto plain = CryptographicEngine::Decrypt(aeskey, ciphertext, iv);
        auto input = CryptographicBuffer::ConvertBinaryToString(BinaryStringEncoding::Utf8, plain);
        auto payload = JsonObject::Parse(input);
        request_id = utf8(payload->GetNamedString(L"id"));
        if (request_id.size() != 32) throw ref new Platform::InvalidArgumentException();
        for (auto c : request_id) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { request_id.clear(); throw ref new Platform::InvalidArgumentException(); }
        auto operation = payload->GetNamedString(L"operation");
        if (operation == L"revoke") { if (remove_bearer()) result = 2; }
        else if (operation == L"enroll") {
            std::string address = utf8(payload->GetNamedString(L"address"));
            std::string port = utf8(payload->GetNamedString(L"port"));
            std::string cert = utf8(payload->GetNamedString(L"certificate"));
            std::string key = utf8(payload->GetNamedString(L"private_key"));
            std::string bearer = utf8(payload->GetNamedString(L"bearer"));
            bool valid = !address.empty() && address.size() <= 15 && !port.empty() && port.size() <= 5 &&
                valid_base64(cert) && valid_base64(key) && bearer.size() == 64;
            for (auto c : address) if (!((c >= '0' && c <= '9') || c == '.')) valid = false;
            unsigned port_number = 0;
            for (auto c : port) {
                if (c < '0' || c > '9') valid = false;
                else port_number = port_number * 10 + c - '0';
            }
            if (!port_number || port_number > 65535) valid = false;
            for (auto c : bearer) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) valid = false;
            if (valid && remove_bearer() && set_secret("mcp.listen.address.v1", address) &&
                set_secret("mcp.listen.port.v1", port) && set_secret("mcp.tls.cert.v1", cert) &&
                set_secret("mcp.tls.key.v1", key) && set_secret("mcp.pc.bearer.v1", bearer)) result = 1;
            if (!key.empty()) SecureZeroMemory(&key[0], key.size());
            if (!bearer.empty()) SecureZeroMemory(&bearer[0], bearer.size());
        }
    } catch (...) {}
    if (request_id.size() == 32) {
        const char* status = result == 1 ? "enrolled" : result == 2 ? "revoked" : "failed";
        try { write_file(path(L"mcp-enrollment-result.json"), "{\"id\":\"" + request_id + "\",\"status\":\"" + status + "\"}"); } catch (...) {}
    }
    // The marker is consumed before publishing a fresh key; stale envelopes
    // cannot be replayed after rotation or a process restart.
    DeleteFileW(path(L"mcp-enrollment.commit").c_str());
    DeleteFileW(path(L"mcp-enrollment.json").c_str());
    enrollment_key = nullptr;
    try { publish_key(); } catch (...) {}
    return result;
}
