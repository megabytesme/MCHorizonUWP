// Embedded TLS server: no external service, desktop SSPI, or TLS bypass.
#if defined(_MSC_VER) && _MSC_VER >= 1940 && defined(WINAPI_FAMILY)
extern "C" __declspec(dllimport) char* __cdecl getenv(const char*);
extern "C" __declspec(dllimport) int __cdecl system(const char*);
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <bearssl.h>
#include "McpListener.h"
#include "McpCompletion.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {
constexpr size_t kWorkers = 4;
constexpr ULONGLONG kReadMillis = 5000, kWriteMillis = 10000;
struct Service;
struct Connection {
    Service *service;
    SOCKET socket;
    ULONGLONG deadline;
    bool responding = false;
    HorizonMcpCompletion* completion = nullptr;
    br_ssl_server_context server{};
    br_sslio_context io{};
    std::array<unsigned char, BR_SSL_BUFSIZE_BIDI> buffer{};
    ~Connection() {
        SecureZeroMemory(&server, sizeof(server));
        SecureZeroMemory(&io, sizeof(io));
        SecureZeroMemory(buffer.data(), buffer.size());
    }
};
struct Service {
    SOCKET listener = INVALID_SOCKET;
    std::atomic<bool> stopping{false};
    std::mutex sockets_mutex;
    std::array<SOCKET, kWorkers> active;
    std::array<std::thread, kWorkers> workers;
    std::vector<unsigned char> certificate;
    br_skey_decoder_context key{};
    horizon_mcp_handler_fn handler = nullptr;
    void *application = nullptr;
    bool winsock = false;
    Service() { active.fill(INVALID_SOCKET); }
    void stop() {
        stopping.store(true);
        // select uses a 100 ms poll; shutdown interrupts any accepted sockets.
        { std::lock_guard<std::mutex> guard(sockets_mutex);
          for (auto socket : active) if (socket != INVALID_SOCKET) shutdown(socket, SD_BOTH); }
        for (auto &worker : workers) if (worker.joinable()) worker.join();
        if (listener != INVALID_SOCKET) { closesocket(listener); listener = INVALID_SOCKET; }
    }
    ~Service() {
        stop();
        SecureZeroMemory(&key, sizeof(key));
        if (winsock) WSACleanup();
    }
};
std::mutex lifecycle;
std::unique_ptr<Service> running;

bool private_address(const IN_ADDR &address) {
    auto n = ntohl(address.s_addr);
    return (n >> 24) == 10 || (n >> 24) == 127 || (n >> 20) == 0xac1 || (n >> 16) == 0xc0a8;
}
bool wait_socket(Connection &c, bool writing) {
    while (!c.service->stopping.load()) {
        auto now = GetTickCount64();
        if (now >= c.deadline) return false;
        auto millis = std::min<ULONGLONG>(100, c.deadline - now);
        timeval timeout{static_cast<long>(millis / 1000), static_cast<long>((millis % 1000) * 1000)};
        fd_set set;
        FD_ZERO(&set); FD_SET(c.socket, &set);
        auto count = select(0, writing ? nullptr : &set, writing ? &set : nullptr, nullptr, &timeout);
        if (count > 0) return true;
        if (count == SOCKET_ERROR) return false;
    }
    return false;
}
int low_read(void *context, unsigned char *data, size_t len) {
    auto &c = *static_cast<Connection *>(context);
    while (wait_socket(c, false)) {
        int n = recv(c.socket, reinterpret_cast<char *>(data), static_cast<int>(std::min<size_t>(len, 32768)), 0);
        if (n > 0) return n;
        if (n == 0 || WSAGetLastError() != WSAEWOULDBLOCK) return -1;
    }
    return -1;
}
int low_write(void *context, const unsigned char *data, size_t len) {
    auto &c = *static_cast<Connection *>(context);
    while (wait_socket(c, true)) {
        int n = send(c.socket, reinterpret_cast<const char *>(data), static_cast<int>(std::min<size_t>(len, 32768)), 0);
        if (n > 0) return n;
        if (n == 0 || WSAGetLastError() != WSAEWOULDBLOCK) return -1;
    }
    return -1;
}
int __cdecl tls_read(void *context, unsigned char *data, size_t len) {
    auto &c = *static_cast<Connection *>(context);
    if (c.service->stopping.load() || GetTickCount64() >= c.deadline) return -1;
    return br_sslio_read(&c.io, data, std::min<size_t>(len, 32768));
}
int __cdecl tls_write(void *context, const unsigned char *data, size_t len) {
    auto &c = *static_cast<Connection *>(context);
    if (!c.responding) { c.responding = true; c.deadline = GetTickCount64() + kWriteMillis; }
    if (c.service->stopping.load() || GetTickCount64() >= c.deadline) return -1;
    return br_sslio_write(&c.io, data, std::min<size_t>(len, 32768));
}
void serve(Service &service, SOCKET socket, HorizonMcpCompletion& completion) {
    auto c = std::unique_ptr<Connection>(new Connection());
    c->service = &service; c->socket = socket; c->deadline = GetTickCount64() + kReadMillis;
    c->completion = &completion;
    br_x509_certificate certificate{service.certificate.data(), service.certificate.size()};
    const uint16_t rsa_suites[] = {BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256, BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256};
    const uint16_t ec_suites[] = {BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256};
    if (br_skey_decoder_key_type(&service.key) == BR_KEYTYPE_RSA) {
        br_ssl_server_init_full_rsa(&c->server, &certificate, 1, br_skey_decoder_get_rsa(&service.key));
        br_ssl_engine_set_suites(&c->server.eng, rsa_suites, 2);
    } else {
        br_ssl_server_init_full_ec(&c->server, &certificate, 1, BR_KEYTYPE_EC, br_skey_decoder_get_ec(&service.key));
        br_ssl_engine_set_suites(&c->server.eng, ec_suites, 2);
    }
    br_ssl_engine_set_versions(&c->server.eng, BR_TLS12, BR_TLS12);
    unsigned char entropy[64];
    if (BCryptGenRandom(nullptr, entropy, sizeof(entropy), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        SecureZeroMemory(entropy, sizeof(entropy)); return;
    }
    br_ssl_engine_inject_entropy(&c->server.eng, entropy, sizeof(entropy));
    SecureZeroMemory(entropy, sizeof(entropy));
    br_ssl_engine_set_buffer(&c->server.eng, c->buffer.data(), c->buffer.size(), 1);
    if (!br_ssl_server_reset(&c->server)) return;
    br_sslio_init(&c->io, &c->server.eng, low_read, c.get(), low_write, c.get());
    // The first callback read performs the TLS handshake. Application bytes are
    // never returned until peer Finished validation succeeds.
    service.handler(service.application, c.get(), tls_read, tls_write);
    if (c->responding && !service.stopping.load()) {
        br_sslio_flush(&c->io);
        br_sslio_close(&c->io);
    }
}
void worker(Service &service, size_t index) {
    while (!service.stopping.load()) {
        timeval timeout{0, 100000};
        fd_set set; FD_ZERO(&set); FD_SET(service.listener, &set);
        auto ready = select(0, &set, nullptr, nullptr, &timeout);
        if (ready == SOCKET_ERROR) break;
        if (!ready) continue;
        sockaddr_in peer{}; int length = sizeof(peer);
        auto socket = accept(service.listener, reinterpret_cast<sockaddr *>(&peer), &length);
        if (socket == INVALID_SOCKET) continue;
        // A device's private interface must not become a gateway for public peers.
        if (!private_address(peer.sin_addr)) { closesocket(socket); continue; }
        u_long nonblocking = 1;
        if (ioctlsocket(socket, FIONBIO, &nonblocking) != 0) { closesocket(socket); continue; }
        { std::lock_guard<std::mutex> guard(service.sockets_mutex);
          service.active[index] = socket;
          if (service.stopping.load()) shutdown(socket, SD_BOTH); }
        HorizonMcpCompletion completion;
        try { serve(service, socket, completion); } catch (...) { /* never unwind out of a worker */ }
        { std::lock_guard<std::mutex> guard(service.sockets_mutex);
          service.active[index] = INVALID_SOCKET;
          closesocket(socket); }
        // completion is destroyed here, outside sockets_mutex, after close.
    }
}
}

extern "C" int __cdecl horizon_mcp_connection_attach_completion(void* connection,
    void* owned_context, horizon_mcp_completion_fn release) {
    if (!connection) return -1;
    auto& client = *static_cast<Connection*>(connection);
    return client.completion && client.completion->attach(owned_context, release) ? 0 : -1;
}

extern "C" int __cdecl horizon_mcp_listener_start(const char *address, uint16_t port,
    const unsigned char *cert, size_t cert_len, const unsigned char *key, size_t key_len,
    horizon_mcp_handler_fn handler, void *application) {
    std::lock_guard<std::mutex> guard(lifecycle);
    if (running) return -2;
    if (!address || !port || !cert || !cert_len || cert_len > 16384 || !key || !key_len || key_len > 16384 || !handler) return -1;
    sockaddr_in endpoint{}; endpoint.sin_family = AF_INET; endpoint.sin_port = htons(port);
    if (InetPtonA(AF_INET, address, &endpoint.sin_addr) != 1 || !private_address(endpoint.sin_addr)) return -1;
    try {
        auto service = std::unique_ptr<Service>(new Service());
        br_skey_decoder_init(&service->key);
        br_skey_decoder_push(&service->key, key, key_len);
        if (br_skey_decoder_last_error(&service->key) ||
            (br_skey_decoder_key_type(&service->key) != BR_KEYTYPE_RSA && br_skey_decoder_key_type(&service->key) != BR_KEYTYPE_EC)) return -3;
        service->certificate.assign(cert, cert + cert_len);
        service->handler = handler; service->application = application;
        unsigned char entropy[32];
        auto random_status = BCryptGenRandom(nullptr, entropy, sizeof(entropy), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        SecureZeroMemory(entropy, sizeof(entropy));
        if (random_status != 0) return -4;
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2,2), &data) != 0) return -5;
        service->winsock = true;
        service->listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (service->listener == INVALID_SOCKET) return -5;
        BOOL exclusive = TRUE; u_long nonblocking = 1;
        if (setsockopt(service->listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&exclusive), sizeof(exclusive)) != 0 ||
            ioctlsocket(service->listener, FIONBIO, &nonblocking) != 0 ||
            bind(service->listener, reinterpret_cast<sockaddr *>(&endpoint), sizeof(endpoint)) != 0 ||
            listen(service->listener, static_cast<int>(kWorkers)) != 0) return -5;
        for (size_t n = 0; n < kWorkers; ++n) service->workers[n] = std::thread(worker, std::ref(*service), n);
        running = std::move(service);
        return 0;
    } catch (...) { return -6; }
}
extern "C" void __cdecl horizon_mcp_listener_stop() {
    std::lock_guard<std::mutex> guard(lifecycle);
    running.reset();
}
