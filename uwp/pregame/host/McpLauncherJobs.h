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

// Only pending jobs can be cancelled or expire. Once the UI begins an action,
// callers must observe its actual result rather than infer cancellation.
class McpLauncherJobs {
    struct Capacity {
        std::atomic<size_t> outstanding{0};
    };
public:
    enum class State { Pending, Running, Done, Cancelled };
    struct Job {
        uint64_t id = 0, deadline = 0, terminal = 0, generation = 0;
        uint32_t command = 0;
        std::string argument, result;
        State state = State::Pending;
        ~Job() {
            // A posted dispatcher capture can outlive both map erasure and the
            // manager. Releasing its capacity never takes the jobs mutex.
            capacity_->outstanding.fetch_sub(1, std::memory_order_acq_rel);
        }
        Job(const Job&) = delete;
        Job& operator=(const Job&) = delete;
    private:
        friend class McpLauncherJobs;
        explicit Job(std::shared_ptr<Capacity> capacity) : capacity_(std::move(capacity)) {
            capacity_->outstanding.fetch_add(1, std::memory_order_relaxed);
        }
        std::shared_ptr<Capacity> capacity_;
    };
    void activate() {
        std::lock_guard<std::mutex> authority(authority_mutex_);
        enabled_ = true;
    }
    void invalidate(uint64_t now) {
        // Serialized with the entire UI effect: when this returns, no old job
        // can subsequently begin or still be executing.
        std::lock_guard<std::mutex> authority(authority_mutex_);
        invalidate_locked(now);
    }
    // Worker-only scoped shutdown must not wait behind a hung legacy UI effect.
    // A failed try is unconfirmed quiescence, never permission to delete trust.
    bool try_invalidate(uint64_t now) {
        std::unique_lock<std::mutex> authority(authority_mutex_,std::try_to_lock);
        if (!authority.owns_lock()) return false;
        invalidate_locked(now); return true;
    }
private:
    void invalidate_locked(uint64_t now) {
        enabled_ = false; ++generation_;
        std::lock_guard<std::mutex> guard(mutex_);
        for (auto& entry : jobs_) {
            auto& job = *entry.second;
            if (job.state == State::Pending) { job.state = State::Cancelled; job.terminal = now; }
        }
    }
public:
    std::shared_ptr<Job> create(uint32_t command, std::string argument, uint64_t now, uint32_t timeout) {
        std::unique_lock<std::mutex> authority(authority_mutex_, std::try_to_lock);
        if (!authority.owns_lock() || !enabled_) return {};
        std::lock_guard<std::mutex> guard(mutex_); prune(now);
        // Bound all live jobs, including cancelled/pruned jobs still owned by
        // posted callbacks. Creation is serialized here; destruction only
        // decrements the shared counter and may happen on any thread.
        if (capacity_->outstanding.load(std::memory_order_acquire) >= 16 || next_ == UINT64_MAX) return {};
        auto job = std::shared_ptr<Job>(new Job(capacity_)); job->id = ++next_; job->command = command;
        job->argument = std::move(argument); job->deadline = now + timeout; job->generation = generation_;
        jobs_[job->id] = job; return job;
    }
    // Runs on the UI dispatcher. The authority lock spans validation and the
    // entire effect; revoke may wait on a worker but never on the UI thread.
    template<class Action, class Clock>
    bool execute(const std::shared_ptr<Job>& job, Action action, Clock clock) {
        std::lock_guard<std::mutex> authority(authority_mutex_);
        if (!begin_locked(job, clock())) return false;
        std::string result;
        try { result = action(); }
        catch (...) { result = "{\"status\":\"failed\",\"detail\":\"Launcher action raised an error.\"}"; }
        finish(job, std::move(result), clock());
        return true;
    }
private:
    bool begin_locked(const std::shared_ptr<Job>& job, uint64_t now) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (job->state != State::Pending) return false;
        if (!enabled_ || job->generation != generation_ || now >= job->deadline) {
            job->state = State::Cancelled; job->terminal = now; return false;
        }
        job->state = State::Running; return true;
    }
    void finish(const std::shared_ptr<Job>& job, std::string result, uint64_t now) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (job->state != State::Running) return;
        job->result = std::move(result); job->state = State::Done; job->terminal = now;
    }
public:
    // 0 pending, 1 complete, 2 running, -1 missing, -2 buffer too small,
    // -3 cancelled/expired. A successful complete poll consumes the result.
    int poll(uint64_t id, uint64_t now, unsigned char* buffer, size_t capacity, size_t* written) {
        if (!written) return -1;
        *written = 0;
        std::lock_guard<std::mutex> guard(mutex_); prune(now);
        auto it = jobs_.find(id); if (it == jobs_.end()) return -1;
        auto job = it->second;
        if (job->state == State::Pending) return 0;
        if (job->state == State::Running) return 2;
        if (job->state == State::Cancelled) { jobs_.erase(it); return -3; }
        *written = job->result.size();
        if (!buffer || capacity < job->result.size()) return -2;
        std::copy(job->result.begin(), job->result.end(), buffer); jobs_.erase(it); return 1;
    }
    // 0 cancelled while pending; 1 already complete; 2 executing; -1 missing.
    int cancel(uint64_t id, uint64_t now) {
        std::lock_guard<std::mutex> guard(mutex_); prune(now);
        auto it = jobs_.find(id); if (it == jobs_.end()) return -1;
        auto job = it->second;
        if (job->state == State::Running) return 2;
        if (job->state == State::Done) return 1;
        job->state = State::Cancelled; job->terminal = now; return 0;
    }
private:
    void prune(uint64_t now) {
        for (auto it = jobs_.begin(); it != jobs_.end();) {
            auto& job = *it->second;
            if (job.state == State::Pending && now >= job.deadline) { job.state = State::Cancelled; job.terminal = now; }
            if ((job.state == State::Done || job.state == State::Cancelled) && now - job.terminal >= 60000) it = jobs_.erase(it);
            else ++it;
        }
    }
    std::mutex authority_mutex_, mutex_;
    std::shared_ptr<Capacity> capacity_ = std::make_shared<Capacity>();
    bool enabled_ = false;
    uint64_t generation_ = 0;
    std::map<uint64_t, std::shared_ptr<Job>> jobs_;
    uint64_t next_ = 0;
};
