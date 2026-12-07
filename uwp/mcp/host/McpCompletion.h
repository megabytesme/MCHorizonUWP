#pragma once

// Single-worker ownership. The listener keeps this object outside Connection so
// cleanup runs only after TLS completion/error and the socket has been closed.
class HorizonMcpCompletion {
public:
    using Callback = void (__cdecl *)(void*);
    HorizonMcpCompletion() = default;
    HorizonMcpCompletion(const HorizonMcpCompletion&) = delete;
    HorizonMcpCompletion& operator=(const HorizonMcpCompletion&) = delete;
    bool attach(void* owned, Callback release) noexcept {
        if (!owned || !release || release_) return false;
        owned_ = owned; release_ = release; return true;
    }
    ~HorizonMcpCompletion() noexcept {
        auto release = release_; auto owned = owned_;
        release_ = nullptr; owned_ = nullptr;
        if (release) { try { release(owned); } catch (...) {} }
    }
private:
    void* owned_ = nullptr;
    Callback release_ = nullptr;
};
