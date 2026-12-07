// Standalone design experiment; not linked into the UWP host.
#include <atomic>
#include <cassert>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
using namespace std::chrono_literals;

class PrincipalGate {
public:
    enum class Result { Completed, Inactive, Busy };
    explicit PrincipalGate(std::chrono::steady_clock::time_point expires) : expires_(expires) {}
    template<class F> Result try_execute(F action) {
        // UI must never wait behind a revocation or another action.
        std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
        if (!lock.owns_lock()) return Result::Busy;
        if (revoking_.load(std::memory_order_acquire) || !active_ || std::chrono::steady_clock::now() >= expires_) return Result::Inactive;
        action(); // gate stays held throughout the complete synchronous UI effect
        return Result::Completed;
    }
    void revoke() {
        // Call on a worker. Return only after prior executing action ends.
        revoking_.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = false;
    }
private:
    std::mutex mutex_;
    std::atomic<bool> revoking_{false};
    bool active_ = true;
    const std::chrono::steady_clock::time_point expires_;
};

int main() {
    using R = PrincipalGate::Result;
    const auto later = std::chrono::steady_clock::now() + 1h;
    PrincipalGate a(later), b(later);
    std::atomic<int> effects{0};
    a.revoke();
    assert(a.try_execute([&]{ ++effects; }) == R::Inactive);
    assert(b.try_execute([&]{ ++effects; }) == R::Completed && effects == 1);
    PrincipalGate expired(std::chrono::steady_clock::now()-1ms);
    assert(expired.try_execute([&]{ ++effects; }) == R::Inactive);

    PrincipalGate running(later);
    std::promise<void> entered, release, revoked;
    auto proceed = release.get_future().share();
    std::thread action([&]{ assert(running.try_execute([&]{ entered.set_value(); proceed.wait(); ++effects; }) == R::Completed); });
    entered.get_future().wait();
    assert(running.try_execute([&]{ ++effects; }) == R::Busy);
    std::thread revoke([&]{ running.revoke(); revoked.set_value(); });
    auto done = revoked.get_future();
    assert(done.wait_for(30ms) == std::future_status::timeout);
    release.set_value(); action.join();
    assert(done.wait_for(1s) == std::future_status::ready); revoke.join();
    assert(running.try_execute([&]{ ++effects; }) == R::Inactive);
    assert(effects == 2);

    // Reauthorization must allocate a fresh gate, never reactivate an old one.
    PrincipalGate renewed(later);
    assert(renewed.try_execute([&]{ ++effects; }) == R::Completed);
    assert(running.try_execute([&]{ ++effects; }) == R::Inactive);
    assert(effects == 3);
    std::cout << "PASS revoke-before-dispatch, in-flight serialization, nonblocking UI, independent client, expiry, fresh grant\n";
}
