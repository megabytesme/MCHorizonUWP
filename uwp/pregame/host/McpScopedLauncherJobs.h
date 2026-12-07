#pragma once
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

// Scoped queue, separate from legacy action serialization. All map and
// polling work is worker-side. UI execution uses atomics and retained permit
// callbacks only; it never waits for an authority/jobs mutex or a worker.
class McpScopedLauncherJobs {
    struct Capacity { std::atomic<size_t> outstanding{0}; };
public:
    using Start = int (__cdecl *)(void*);
    using Callback = void (__cdecl *)(void*);
    // Renderer selection is the only supported scoped action. Its argument is
    // one ASCII digit; availability is checked on the UI thread.
    static bool valid_action(uint32_t command, const uint8_t* argument, size_t length) noexcept {
        return command == 3 && argument && length == 1 && argument[0] >= '0' && argument[0] <= '9';
    }
    class Permit {
    public:
        Permit(void* context, Start start, Callback finish, Callback release) noexcept
            : context_(context), start_(start), finish_(finish), release_(release) {}
        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;
        Permit(Permit&& source) noexcept : context_(source.context_), start_(source.start_), finish_(source.finish_), release_(source.release_) {
            source.context_ = nullptr;
        }
        ~Permit() noexcept { if (context_ && release_) { try { release_(context_); } catch (...) {} } }
        bool valid() const noexcept { return context_ && start_ && finish_ && release_; }
        bool start() { return start_(context_) == 1; }
        void finish() { finish_(context_); }
    private:
        void* context_;
        Start start_;
        Callback finish_, release_;
    };
    enum class State { Pending, Running, Done, Cancelled };
    struct Job {
        const uint64_t id, deadline;
        uint64_t terminal = 0; // worker/map mutex only, zero means not observed
        std::atomic<State> state{State::Pending};
        std::string result; // UI write before Done(Release), worker Acquire read
        ~Job() { capacity_->outstanding.fetch_sub(1, std::memory_order_acq_rel); }
        Job(const Job&) = delete;
        Job& operator=(const Job&) = delete;
    private:
        friend class McpScopedLauncherJobs;
        Job(uint64_t id, uint64_t deadline, std::shared_ptr<Capacity> capacity,
            std::unique_ptr<Permit> permit) : id(id), deadline(deadline), capacity_(std::move(capacity)), permit_(std::move(permit)) {
            capacity_->outstanding.fetch_add(1, std::memory_order_relaxed);
        }
        std::shared_ptr<Capacity> capacity_;
        std::unique_ptr<Permit> permit_;
    };
    // Owns permit on every return/exception, including rejection. A live native
    // posted closure must retain the returned shared_ptr until it runs/dies.
    std::shared_ptr<Job> create(std::unique_ptr<Permit> permit, uint64_t now, uint32_t timeout) {
        if (!permit || !permit->valid() || timeout < 100 || timeout > 10000 || now > UINT64_MAX - timeout) return {};
        std::lock_guard<std::mutex> guard(mutex_); prune(now);
        if (capacity_->outstanding.load(std::memory_order_acquire) >= 16 || next_ == UINT64_MAX) return {};
        auto job = std::shared_ptr<Job>(new Job(++next_, now + timeout, capacity_, std::move(permit)));
        jobs_.emplace(job->id, job); return job;
    }
    // Does not access the manager. Safe even if it was destroyed while the UI
    // callback was posted. Effects must be strictly synchronous.
    template<class Action, class Clock>
    static bool execute(const std::shared_ptr<Job>& job, Action action, Clock clock) noexcept {
        auto pending = State::Pending;
        if (clock() >= job->deadline) {
            job->state.compare_exchange_strong(pending, State::Cancelled, std::memory_order_acq_rel); return false;
        }
        if (!job->state.compare_exchange_strong(pending, State::Running, std::memory_order_acq_rel)) return false;
        bool started = false;
        try { started = job->permit_->start(); } catch (...) {}
        if (!started) { job->state.store(State::Cancelled, std::memory_order_release); return false; }
        // Every successful start gets one finish, including an action exception.
        // finish transfers running ownership; it does not mark it quiescent.
        try { job->result = action(); }
        catch (...) { try { job->result = "{\"status\":\"failed\",\"detail\":\"Launcher operation failed; state may have changed.\"}"; } catch (...) {} }
        try { job->permit_->finish(); }
        catch (...) { job->state.store(State::Cancelled, std::memory_order_release); return false; }
        job->state.store(State::Done, std::memory_order_release); return true;
    }
    // Same polling states as legacy jobs, but IDs are private to this queue.
    int poll(uint64_t id, uint64_t now, unsigned char* out, size_t capacity, size_t* written) {
        if (!written) return -1;
        *written = 0; std::lock_guard<std::mutex> guard(mutex_); prune(now);
        auto it = jobs_.find(id); if (it == jobs_.end()) return -1;
        const auto job = it->second; const auto state = job->state.load(std::memory_order_acquire);
        if (state == State::Pending) return 0;
        if (state == State::Running) return 2;
        if (state == State::Cancelled) { jobs_.erase(it); return -3; }
        *written = job->result.size(); if (!out || capacity < *written) return -2;
        std::copy(job->result.begin(), job->result.end(), out); jobs_.erase(it); return 1;
    }
    int cancel(uint64_t id, uint64_t now) {
        std::lock_guard<std::mutex> guard(mutex_); prune(now);
        auto it = jobs_.find(id); if (it == jobs_.end()) return -1;
        auto pending = State::Pending;
        if (it->second->state.compare_exchange_strong(pending, State::Cancelled, std::memory_order_acq_rel)) {
            it->second->terminal = now ? now : 1; return 0;
        }
        return pending == State::Running ? 2 : pending == State::Done ? 1 : 0;
    }
private:
    void prune(uint64_t now) {
        for (auto it = jobs_.begin(); it != jobs_.end();) {
            auto& job = *it->second; auto state = job.state.load(std::memory_order_acquire);
            if (state == State::Pending && now >= job.deadline) {
                job.state.compare_exchange_strong(state, State::Cancelled, std::memory_order_acq_rel);
                state = job.state.load(std::memory_order_acquire);
            }
            if (state == State::Cancelled || state == State::Done) {
                if (!job.terminal) job.terminal = now ? now : 1;
                if (now >= job.terminal && now - job.terminal >= 60000) { it = jobs_.erase(it); continue; }
            }
            ++it;
        }
    }
    std::shared_ptr<Capacity> capacity_ = std::make_shared<Capacity>();
    std::mutex mutex_;
    std::map<uint64_t, std::shared_ptr<Job>> jobs_;
    uint64_t next_ = 0;
};

// Worker-only private ABI. submit consumes a nonnull context with a valid
// release callback on EVERY outcome, including exception/rejection. Callbacks
// are nonthrowing; start/finish run at most once on UI, release runs exactly once
// on whichever thread drops the last Job/capture. No callback waits for UI or an
// authority lock. Actions must be synchronous and return a redacted result.
extern "C" uint64_t __cdecl horizon_uwp_mcp_launcher_scoped_snapshot(void*,
    McpScopedLauncherJobs::Start, McpScopedLauncherJobs::Callback,
    McpScopedLauncherJobs::Callback, uint32_t);
extern "C" uint64_t __cdecl horizon_uwp_mcp_launcher_scoped_action(uint32_t, const uint8_t*, size_t, void*,
    McpScopedLauncherJobs::Start, McpScopedLauncherJobs::Callback,
    McpScopedLauncherJobs::Callback, uint32_t);
extern "C" int32_t __cdecl horizon_uwp_mcp_launcher_scoped_poll(uint64_t, uint8_t*, size_t, size_t*);
extern "C" int32_t __cdecl horizon_uwp_mcp_launcher_scoped_cancel(uint64_t);
