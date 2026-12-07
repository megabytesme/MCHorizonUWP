#pragma once
#include <atomic>
#include <cstddef>
#include <stdexcept>
#include <string>

// Private worker plumbing only. These paths must never enter an MCP reply,
// log, public ABI, asynchronous capture or untrusted callback.
namespace horizon_uwp { namespace resource_capture {
struct Bounds final {
    static constexpr size_t path_units = 4096;
    static constexpr size_t identity_units = 512;
    static constexpr unsigned dependencies = 64;

    static void text(const wchar_t* value, size_t length, size_t maximum) {
        if (!value || !length || length > maximum)
            throw std::length_error("Resource capture bound");
        for (size_t i = 0; i < length; ++i)
            if (!value[i]) throw std::length_error("Resource capture embedded null");
    }
};

struct Roots final {
    std::wstring resources;
    std::wstring game;
};
enum class Result { Unavailable = 0, Captured = 1, Busy = -1 };

class Capture final {
    std::atomic<bool> busy_{false};
public:
    // A visit is synchronous and trusted: copy anything needed before return;
    // do not retain references/pointers, dispatch, prepare or mutate resources.
    // No native mutex is held. OS metadata/file-open and allocator latency is
    // not bounded in wall time; counts, strings and concurrent owners are.
    template<class Worker, class Resolve, class Visit>
    Result run(Worker worker, Resolve resolve, Visit visit) noexcept {
        try {
            if (!worker()) return Result::Unavailable;
            bool expected = false;
            if (!busy_.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
                return Result::Busy;
            struct Release final {
                std::atomic<bool>& busy;
                ~Release() { busy.store(false, std::memory_order_release); }
            } release{busy_};
            const auto roots = resolve();
            Bounds::text(roots.resources.data(), roots.resources.size(), Bounds::path_units);
            Bounds::text(roots.game.data(), roots.game.size(), Bounds::path_units);
            return visit(roots) ? Result::Captured : Result::Unavailable;
        } catch (...) { return Result::Unavailable; }
    }
};
}} // namespace horizon_uwp::resource_capture
