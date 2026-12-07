#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

// Separate asynchronous Play-publication queue. It never acknowledges engine
// startup, stopped work, or quiescence. UI callbacks use only their retained Job
// and small atomics; all map access and maintenance is worker-only.
class McpScopedPlayJobs {
    struct Capacity {std::atomic<size_t> outstanding{0};};
    struct ConstructionKey {};
public:
    using Visit=int32_t(__cdecl*)(void*,const void*,uint64_t);
    using Release=void(__cdecl*)(void*);
    class Permit {
    public:
        Permit(void* context,Visit visit,Release release) noexcept : context_(context),visit_(visit),release_(release) {}
        Permit(const Permit&)=delete;
        Permit& operator=(const Permit&)=delete;
        Permit(Permit&& source) noexcept : context_(source.context_),visit_(source.visit_),release_(source.release_) {source.context_=nullptr;}
        ~Permit() noexcept {if(context_ && release_){try{release_(context_);}catch(...){}}}
        bool valid() const noexcept {return context_ && visit_ && release_;}
        void* context() const noexcept {return context_;}
        Visit visitor() const noexcept {return visit_;}
    private:
        void* context_;
        Visit visit_;
        Release release_;
    };
    enum class State : unsigned char {Pending,Visiting,Published,Denied,Cancelled};
    struct Job {
        const uint64_t id,deadline;
        std::atomic<State> state{State::Pending};
        Job(const Job&)=delete;
        Job& operator=(const Job&)=delete;
        // The key is private to the manager; make_shared can use the public
        // constructor without a second allocation after ownership is consumed.
        Job(ConstructionKey,uint64_t id,uint64_t deadline,std::shared_ptr<Capacity> capacity,Permit owned) noexcept
            : id(id),deadline(deadline),capacity_(std::move(capacity)),permit_(std::move(owned)) {capacity_->outstanding.fetch_add(1,std::memory_order_acq_rel);}
        ~Job() noexcept {
            // Do not admit another opaque context until final release finished.
            // A qualified callback may run on the last capture's thread.
            release_permit();capacity_->outstanding.fetch_sub(1,std::memory_order_acq_rel);
        }
    private:
        friend class McpScopedPlayJobs;
        std::shared_ptr<Capacity> capacity_;
        Permit permit_;
        bool terminal_seen_=false;
        uint64_t terminal_=0; // worker/map mutex only, never a UI uint64 atomic
        void release_permit() noexcept {Permit retired(std::move(permit_));}
    };
    // A nonzero seed is useful for exhaustion qualification; IDs never wrap.
    explicit McpScopedPlayJobs(uint64_t last_id=0) : next_(last_id) {}
    ~McpScopedPlayJobs() {
        std::map<uint64_t,std::shared_ptr<Job>> retired;
        {std::lock_guard<std::mutex> lock(mutex_);retired.swap(jobs_);}
        // Every context destructor runs after the map lock is released.
    }
    std::shared_ptr<Job> create(Permit owned,uint64_t now,uint32_t timeout) {
        if(!owned.valid() || timeout<100 || timeout>10000 || now>UINT64_MAX-timeout)return {};
        Retired retired;
        std::shared_ptr<Job> job; // outlives the lock on allocation/insertion failure
        {
            std::lock_guard<std::mutex> lock(mutex_);prune_locked(now,retired);
            if(capacity_->outstanding.load(std::memory_order_acquire)>=16 || next_==UINT64_MAX)return {};
            job=std::make_shared<Job>(ConstructionKey{},++next_,now+timeout,capacity_,std::move(owned));
            jobs_.emplace(job->id,job);
        }
        return job;
    }
    // Guard checks actual UI access and the dormant policy flag. Prompt retains
    // the exact active Flow/generation while calling this one exclusive visitor.
    // None of these callbacks runs under the manager/map mutex.
    template<class Prompt,class Guard,class Clock,class Fail>
    static bool execute(const std::shared_ptr<Job>& job,Prompt prompt,Guard guard,Clock clock,Fail fail_closed) noexcept {
        if(!job)return false;
        auto pending=State::Pending;
        bool visiting=false;
        try {
            if(!guard()) {job->state.compare_exchange_strong(pending,State::Denied,std::memory_order_acq_rel);return false;}
            if(clock()>=job->deadline) {job->state.compare_exchange_strong(pending,State::Cancelled,std::memory_order_acq_rel);return false;}
            if(!job->state.compare_exchange_strong(pending,State::Visiting,std::memory_order_acq_rel))return false;
            visiting=true;
            const bool published=prompt(job->permit_.context(),job->permit_.visitor())==1;
            job->state.store(published ? State::Published : State::Denied,std::memory_order_release);return published;
        }catch(...) {
            poison(fail_closed);
            if(visiting)job->state.store(State::Denied,std::memory_order_release);
            else {pending=State::Pending;job->state.compare_exchange_strong(pending,State::Denied,std::memory_order_acq_rel);}
            return false;
        }
    }
    // Called only AFTER the actual dispatcher operation completed. A pending
    // operation which never invoked its callback denies; Visiting is never
    // fabricated as terminal. The observer retains its own shared Job capture.
    template<class Fail>
    static void completed(const std::shared_ptr<Job>& job,bool operation_succeeded,Fail fail_closed) noexcept {
        if(!job)return;
        auto pending=State::Pending;
        job->state.compare_exchange_strong(pending,State::Denied,std::memory_order_acq_rel);
        if(!operation_succeeded || pending==State::Visiting)poison(fail_closed);
    }
    // Dispatcher/observer registration is an external boundary. Each adapter
    // must capture Job BEFORE issuing; an exception cannot destroy escaped
    // captures or be treated as proof that the actual visit never started.
    template<class Guard,class Dispatch,class Observe,class Clock,class Fail>
    uint64_t submit(Permit owned,uint32_t timeout,Guard guard,Dispatch dispatch,Observe observe,Clock clock,Fail fail_closed) noexcept {
        std::shared_ptr<Job> job;
        bool possibly_issued=false;
        try {
            if(!guard())return 0;
            job=create(std::move(owned),clock(),timeout);
            if(!job)return 0;
            possibly_issued=true;
            auto operation=dispatch(job);
            observe(operation,job);
            return job->id;
        }catch(...) {
            if(!possibly_issued)return 0;
            poison(fail_closed);
            auto pending=State::Pending;
            if(job->state.compare_exchange_strong(pending,State::Cancelled,std::memory_order_acq_rel) ||
                pending==State::Cancelled || pending==State::Denied) {
                abandon(job->id);return 0;
            }
            // Visiting/Published owns a possibly issued effect. Preserve its ID
            // and actual captures; Rust returns unavailable after gate closure.
            return job->id;
        }
    }
    // 0 pending,2 visiting,1 published,-3 denied,-4 cancelled/expired,-1 unknown.
    // Terminal results consume only map tracking, never actual callback owners.
    int32_t poll(uint64_t id,uint64_t now) {
        Retired retired;int32_t result=-1;
        {
            std::lock_guard<std::mutex> lock(mutex_);prune_locked(now,retired);
            auto found=jobs_.find(id);if(found==jobs_.end())return -1;
            const auto state=found->second->state.load(std::memory_order_acquire);
            result=status(state);
            if(state!=State::Pending && state!=State::Visiting)detach_locked(found,retired);
        }
        return result;
    }
    // Cancellation is also abandonment of further polling. Even a Visiting or
    // Published Job loses only its map reference; actual callbacks remain live.
    int32_t cancel(uint64_t id,uint64_t now) {
        Retired retired;int32_t result=-1;
        {
            std::lock_guard<std::mutex> lock(mutex_);prune_locked(now,retired);
            auto found=jobs_.find(id);if(found==jobs_.end())return -1;
            auto pending=State::Pending;
            const bool prevented=found->second->state.compare_exchange_strong(pending,State::Cancelled,std::memory_order_acq_rel);
            result=prevented || pending==State::Cancelled ? 0 : status(pending);
            detach_locked(found,retired);
        }
        return result;
    }
    size_t outstanding() const noexcept {return capacity_->outstanding.load(std::memory_order_acquire);}
private:
    using Map=std::map<uint64_t,std::shared_ptr<Job>>;
    struct Retired {std::array<std::shared_ptr<Job>,16> jobs;size_t count=0;};
    template<class Fail> static void poison(Fail& fail_closed) noexcept {try{fail_closed();}catch(...){}}
    static int32_t status(State state) noexcept {
        switch(state){case State::Pending:return 0;case State::Visiting:return 2;case State::Published:return 1;case State::Denied:return -3;case State::Cancelled:return -4;}return -1;
    }
    Map::iterator detach_locked(Map::iterator found,Retired& retired) noexcept {
        retired.jobs[retired.count++]=std::move(found->second);return jobs_.erase(found);
    }
    void prune_locked(uint64_t now,Retired& retired) noexcept {
        for(auto found=jobs_.begin();found!=jobs_.end();) {
            auto& job=*found->second;auto state=job.state.load(std::memory_order_acquire);
            if(state==State::Pending && now>=job.deadline) {
                job.state.compare_exchange_strong(state,State::Cancelled,std::memory_order_acq_rel);
                state=job.state.load(std::memory_order_acquire);
            }
            if(state!=State::Pending && state!=State::Visiting) {
                if(!job.terminal_seen_){job.terminal_seen_=true;job.terminal_=now;}
                if(now>=job.terminal_ && now-job.terminal_>=60000){found=detach_locked(found,retired);continue;}
            }
            ++found;
        }
    }
    void abandon(uint64_t id) noexcept {
        Retired retired;
        try{std::lock_guard<std::mutex> lock(mutex_);auto found=jobs_.find(id);if(found!=jobs_.end())detach_locked(found,retired);}catch(...){}
    }
    std::mutex mutex_;
    std::shared_ptr<Capacity> capacity_=std::make_shared<Capacity>();
    Map jobs_;
    uint64_t next_=0;
};

// Private worker-only ABI. Context/release must be valid owned inputs; submit
// consumes on every outcome. Callbacks must be process-lifetime, nonthrowing,
// and qualified for bounded final destruction on the last capture's thread.
extern "C" uint64_t __cdecl horizon_uwp_mcp_play_submit(void*,McpScopedPlayJobs::Visit,McpScopedPlayJobs::Release,uint32_t);
extern "C" int32_t __cdecl horizon_uwp_mcp_play_poll(uint64_t);
extern "C" int32_t __cdecl horizon_uwp_mcp_play_cancel(uint64_t);
