#include <ppltasks.h>
#include "McpScopedPlayJobs.h"
#include <atomic>
#include <cassert>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <thread>
#include <vector>
using Jobs=McpScopedPlayJobs;
// Only the calling test thread can fault an allocation, and only around pure
// queue creation. PPL and dispatcher registration do not run in these windows.
static thread_local int fail_allocation_after=-1;
void* operator new(size_t bytes) {
    if(fail_allocation_after>=0 && fail_allocation_after--==0){fail_allocation_after=-1;throw std::bad_alloc();}
    if(auto pointer=std::malloc(bytes ? bytes : 1))return pointer;throw std::bad_alloc();
}
void operator delete(void* pointer) noexcept {std::free(pointer);}
void operator delete(void* pointer,size_t) noexcept {std::free(pointer);}
struct Counts {std::atomic<int> visits{0},released{0};bool allow=true;std::function<void()> release_hook;};
struct Context {Counts* counts;};
int32_t __cdecl visit(void* raw,const void* preparation,uint64_t generation) {
    auto& counts=*static_cast<Context*>(raw)->counts;assert(preparation && generation);++counts.visits;return counts.allow ? 1 : 0;
}
void __cdecl release(void* raw) {auto context=static_cast<Context*>(raw);auto& counts=*context->counts;if(counts.release_hook)counts.release_hook();++counts.released;delete context;}
Jobs::Permit permit(Counts& counts,Jobs::Visit callback=visit) {return {new Context{&counts},callback,release};}
static int passed=0;
template<class Test> void check(const char* name,Test test){test();++passed;std::cout<<"PASS "<<name<<"\n";}
template<class Predicate> void eventually(Predicate predicate) {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!predicate() && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();assert(predicate());
}
bool execute(const std::shared_ptr<Jobs::Job>& job,uint64_t now,bool allowed=true) {
    static const int preparation=1;
    return Jobs::execute(job,[](void* context,Jobs::Visit callback){return callback(context,&preparation,41);},
        [=]{return allowed;},[=]{return now;},[]() noexcept {assert(false && "Unexpected poison");});
}
struct Dispatch {
    int throw_at=0;
    std::shared_ptr<Jobs::Job> posted,observer;
    Concurrency::task_completion_event<void> completion;
    Concurrency::task_completion_event<void> issue(const std::shared_ptr<Jobs::Job>& job) {
        if(throw_at==1)throw std::bad_alloc();posted=job;
        if(throw_at==2)throw std::runtime_error("Escaped dispatch");return completion;
    }
    void observe(Concurrency::task_completion_event<void> event,const std::shared_ptr<Jobs::Job>& job,std::atomic<int>& poisoned) {
        if(throw_at==3)throw std::runtime_error("Observer registration failure");observer=job;
        Concurrency::create_task(event).then([job,&poisoned](Concurrency::task<void> completed) {
            bool ok=true;try{completed.get();}catch(...){ok=false;}
            Jobs::completed(job,ok,[&]() noexcept {++poisoned;});
        });
    }
};
int main() {
    check("invalid metadata and preflight reject consume each valid context exactly once",[] {
        Jobs jobs;Counts counts;
        assert(!jobs.create(permit(counts,nullptr),1,100));
        for(uint32_t timeout:{0u,99u,10001u})assert(!jobs.create(permit(counts),1,timeout));
        assert(!jobs.create(permit(counts),UINT64_MAX-50,100));
        const auto id=jobs.submit(permit(counts),100,[]{return false;},[](auto){return 1;},[](auto,auto){assert(false);},[]{return uint64_t(1);},[]() noexcept {assert(false);});
        assert(!id && counts.released==6 && !counts.visits && !jobs.outstanding());
    });
    check("monotonic IDs reject exhaustion without wrapping",[] {
        Jobs jobs(UINT64_MAX-1);Counts counts;auto last=jobs.create(permit(counts),0,100);assert(last && last->id==UINT64_MAX);
        assert(jobs.cancel(last->id,1)==0);last.reset();assert(!jobs.create(permit(counts),2,100));assert(counts.released==2);
    });
    check("job and map allocation failures release outside mutex without leaking capacity",[] {
        for(int allocation=0;allocation<2;++allocation) {
            Jobs jobs;Counts counts;auto owned=permit(counts);
            counts.release_hook=[&]{assert(jobs.poll(0,1)==-1);assert(jobs.outstanding()==static_cast<size_t>(allocation));};
            fail_allocation_after=allocation;
            const auto id=jobs.submit(std::move(owned),100,[]{return true;},[](auto){assert(false);return 1;},[](auto,auto){assert(false);},
                []{return uint64_t(1);},[]() noexcept {assert(false);});
            fail_allocation_after=-1;
            assert(!id && counts.released==1 && !jobs.outstanding() && !counts.visits);counts.release_hook={};
            auto retry=jobs.create(permit(counts),2,100);assert(retry);jobs.cancel(retry->id,3);retry.reset();assert(counts.released==2);
        }
    });
    check("terminal poll consumes once and final callback copy owns actual context",[] {
        Jobs jobs;Counts counts;auto job=jobs.create(permit(counts),1,100);auto copied=job;assert(jobs.poll(job->id,2)==0);
        assert(execute(job,2));assert(!execute(copied,2));assert(jobs.poll(job->id,3)==1 && jobs.poll(job->id,3)==-1);
        job.reset();assert(!counts.released && jobs.outstanding()==1);copied.reset();assert(counts.released==1 && !jobs.outstanding());
    });
    check("pending cancellation and expiry prevent all later visits",[] {
        Jobs jobs;Counts counts;auto pending=jobs.create(permit(counts),10,100);auto expired=jobs.create(permit(counts),10,100);
        assert(jobs.cancel(pending->id,11)==0 && jobs.poll(pending->id,11)==-1);assert(!execute(pending,12));
        assert(jobs.poll(expired->id,110)==-4 && !execute(expired,110));assert(!counts.visits);
        pending.reset();expired.reset();assert(counts.released==2);
    });
    check("wrong UI or policy guard denies before visitor",[] {
        Jobs jobs;Counts counts;auto job=jobs.create(permit(counts),1,100);assert(!execute(job,2,false));assert(jobs.poll(job->id,3)==-3);
        job.reset();assert(!counts.visits && counts.released==1);
    });
    check("denied visit never becomes publication",[] {
        Jobs jobs;Counts counts;counts.allow=false;auto job=jobs.create(permit(counts),1,100);assert(!execute(job,2));
        assert(jobs.poll(job->id,3)==-3);job.reset();assert(counts.visits==1 && counts.released==1);
    });
    check("all sixteen cancelled actual captures still consume capacity",[] {
        Jobs jobs;Counts counts;std::vector<std::shared_ptr<Jobs::Job>> retained;
        for(int i=0;i<16;++i){auto job=jobs.create(permit(counts),1,100);assert(job);retained.push_back(job);assert(jobs.cancel(job->id,2)==0);}
        for(int i=0;i<64;++i)assert(!jobs.create(permit(counts),100000+i,100));assert(counts.released==64 && jobs.outstanding()==16);
        retained.pop_back();auto admitted=jobs.create(permit(counts),100100,100);assert(admitted && jobs.outstanding()==16);
        jobs.cancel(admitted->id,100101);admitted.reset();retained.clear();assert(counts.released==81 && !jobs.outstanding());
    });
    check("retained callbacks stay valid after manager destruction",[] {
        Counts counts;std::shared_ptr<Jobs::Job> job;{Jobs temporary;job=temporary.create(permit(counts),1,100);}
        assert(!counts.released && execute(job,2));job.reset();assert(counts.released==1 && counts.visits==1);
    });
    check("cancel detaches visiting tracking without releasing its callback",[] {
        Jobs jobs;Counts counts;auto job=jobs.create(permit(counts),1,100);std::atomic<bool> entered{false},resume{false};
        std::thread ui([job,&entered,&resume] {
            Jobs::execute(job,[&](void* raw,Jobs::Visit callback){entered=true;while(!resume.load())std::this_thread::yield();return callback(raw,&resume,41);},
                []{return true;},[]{return uint64_t(2);},[]() noexcept {assert(false);});
        });
        eventually([&]{return entered.load();});assert(jobs.cancel(job->id,3)==2 && jobs.poll(job->id,4)==-1);
        assert(!counts.released);resume=true;ui.join();assert(job->state==Jobs::State::Published);job.reset();assert(counts.released==1);
    });
    check("pending CAS and UI CAS have exactly one winner under race",[] {
        for(int i=0;i<128;++i) {
            Jobs jobs;Counts counts;auto job=jobs.create(permit(counts),1,100);std::atomic<int> ready{0};std::atomic<bool> start{false};
            int result=-99;bool published=false;
            std::thread ui([&]{++ready;while(!start.load())std::this_thread::yield();published=execute(job,2);});
            std::thread worker([&]{++ready;while(!start.load())std::this_thread::yield();result=jobs.cancel(job->id,2);});
            eventually([&]{return ready==2;});start=true;ui.join();worker.join();
            assert(counts.visits<=1 && ((result==0 && !published && !counts.visits) || ((result==1 || result==2) && published && counts.visits==1)));
            job.reset();assert(counts.released==1);
        }
    });
    check("a duplicate callback exception cannot finish another actual visitor",[] {
        Jobs jobs;Counts counts;auto job=jobs.create(permit(counts),1,100);std::atomic<bool> entered{false},resume{false};std::atomic<int> poisoned{0};
        std::thread ui([job,&entered,&resume] {
            Jobs::execute(job,[&](void* raw,Jobs::Visit callback){entered=true;while(!resume.load())std::this_thread::yield();return callback(raw,&resume,41);},
                []{return true;},[]{return uint64_t(2);},[]() noexcept {assert(false);});
        });
        eventually([&]{return entered.load();});
        assert(!Jobs::execute(job,[](void*,Jobs::Visit){assert(false);return 0;},[]()->bool {throw std::runtime_error("Duplicate guard failed");},
            []{return uint64_t(2);},[&]() noexcept {++poisoned;}));
        assert(poisoned==1 && jobs.poll(job->id,3)==2 && !counts.visits);resume=true;ui.join();
        assert(jobs.poll(job->id,4)==1);job.reset();assert(counts.released==1);
    });
    check("release on poll and prune occurs outside the worker map lock",[] {
        Jobs jobs;Counts counts;counts.release_hook=[&]{assert(jobs.poll(0,1000000)==-1);};
        auto published=jobs.create(permit(counts),1,100);assert(execute(published,2));auto id=published->id;published.reset();
        assert(jobs.poll(id,3)==1 && counts.released==1);
        auto stale=jobs.create(permit(counts),10,100);id=stale->id;assert(execute(stale,11));stale.reset();
        assert(jobs.poll(0,12)==-1);assert(jobs.poll(0,60012)==-1);assert(counts.released==2);
    });
    check("counter capacity stays held through the actual release callback",[] {
        Jobs jobs;Counts counts;std::vector<std::shared_ptr<Jobs::Job>> retained;
        for(int i=0;i<16;++i){auto job=jobs.create(permit(counts),1,100);jobs.cancel(job->id,2);retained.push_back(job);}
        Counts rejected;counts.release_hook=[&]{assert(jobs.outstanding()>=1);if(jobs.outstanding()==16)assert(!jobs.create(permit(rejected),3,100));};
        retained.pop_back();assert(rejected.released==1 && jobs.outstanding()==15);counts.release_hook={};retained.clear();
    });
    for(int failure=1;failure<=3;++failure)check(failure==1 ? "external dispatch throw conservatively cancels pending" : failure==2 ? "escaped dispatcher owns context after map abandonment" : "observer registration throw keeps actual escaped delegate",[=] {
        Jobs jobs;Counts counts;Dispatch native;native.throw_at=failure;std::atomic<int> poisoned{0};
        const auto id=jobs.submit(permit(counts),100,[]{return true;},[&](auto job){return native.issue(job);},
            [&](auto operation,auto job){native.observe(operation,job,poisoned);},[]{return uint64_t(1);},[&]() noexcept {++poisoned;});
        assert(!id && poisoned==1 && !counts.visits);
        if(native.posted){assert(!counts.released && !execute(native.posted,2));native.posted.reset();}
        assert(counts.released==1 && !jobs.outstanding());
    });
    check("uncertain registration preserves a visiting ID and actual visit",[] {
        Jobs jobs;Counts counts;std::atomic<int> poisoned{0};std::shared_ptr<Jobs::Job> captured;
        std::atomic<bool> entered{false},resume{false};std::thread ui;
        const auto id=jobs.submit(permit(counts),100,[]{return true;},[&](auto job)->int {
            captured=job;ui=std::thread([job,&entered,&resume] {
                Jobs::execute(job,[&](void* raw,Jobs::Visit visitor){entered=true;while(!resume.load())std::this_thread::yield();return visitor(raw,&resume,41);},
                    []{return true;},[]{return uint64_t(2);},[]() noexcept {assert(false);});
            });
            eventually([&]{return entered.load();});throw std::runtime_error("Visiting already won");
        },[](auto,auto){assert(false);},[]{return uint64_t(1);},[&]() noexcept {++poisoned;});
        assert(id && poisoned==1 && jobs.poll(id,3)==2);resume=true;ui.join();assert(jobs.poll(id,4)==1 && !counts.released);
        captured.reset();assert(counts.released==1);
    });
    check("uncertain observer setup preserves an already published ID",[] {
        Jobs jobs;Counts counts;std::atomic<int> poisoned{0};std::shared_ptr<Jobs::Job> captured;
        const auto id=jobs.submit(permit(counts),100,[]{return true;},[&](auto job){captured=job;assert(execute(job,2));return 1;},
            [](auto,auto){throw std::runtime_error("Published before observer failure");},[]{return uint64_t(1);},[&]() noexcept {++poisoned;});
        assert(id && poisoned==1 && jobs.poll(id,3)==1 && !counts.released);captured.reset();assert(counts.released==1);
    });
    check("real PPL completion observes cancellation while callback copies stay live",[] {
        Jobs jobs;Counts counts;Dispatch native;std::atomic<int> poisoned{0};
        const auto id=jobs.submit(permit(counts),100,[]{return true;},[&](auto job){return native.issue(job);},
            [&](auto operation,auto job){native.observe(operation,job,poisoned);},[]{return uint64_t(1);},[&]() noexcept {++poisoned;});
        assert(id);native.completion.set_exception(Concurrency::task_canceled());eventually([&]{return poisoned==1;});
        assert(jobs.poll(id,2)==-3 && !counts.released);native.posted.reset();native.observer.reset();eventually([&]{return counts.released==1;});
    });
    check("successful OS completion without invocation denies and visiting never becomes fake terminal",[] {
        Jobs jobs;Counts counts;std::atomic<int> poisoned{0};auto pending=jobs.create(permit(counts),1,100);
        Jobs::completed(pending,true,[&]() noexcept {++poisoned;});assert(jobs.poll(pending->id,2)==-3 && !poisoned);pending.reset();
        auto visiting=jobs.create(permit(counts),3,100);visiting->state=Jobs::State::Visiting;
        Jobs::completed(visiting,true,[&]() noexcept {++poisoned;});assert(jobs.poll(visiting->id,4)==2 && poisoned==1);
        assert(jobs.cancel(visiting->id,4)==2);visiting.reset();assert(counts.released==2);
    });
    std::cout<<"PASS "<<passed<<" bounded native Play queue scenarios\n";
}
