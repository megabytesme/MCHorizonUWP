// Headless ABI shim around the exact frozen production queue. No WinRT/XAML,
// public route or production feature flag is used by this fixture.
#include "McpScopedPlayJobs.h"
#include <atomic>
#include <cassert>
#include <mutex>
#include <new>
#include <stdexcept>
#include <thread>
#include <vector>
using Jobs=McpScopedPlayJobs;
extern "C" void horizon_uwp_mcp_preparation_fail();
static std::unique_ptr<Jobs> jobs;
static std::mutex captures_mutex;
static std::vector<std::shared_ptr<Jobs::Job>> callbacks,observers;
static std::thread::id ui;
static std::atomic<int> mode{0},poisoned{0},submitted{0},cancel_result{-99};
static std::atomic<bool> observer_continue{false};
static std::atomic<uint64_t> ticks{1};
static std::atomic<uint64_t> last_poll{0},last_cancel{0};
static std::atomic<uint32_t> last_timeout{0};
static void poison() noexcept {++poisoned;horizon_uwp_mcp_preparation_fail();}
static std::shared_ptr<Jobs::Job> callback() {
    std::lock_guard<std::mutex> lock(captures_mutex);return callbacks.empty() ? nullptr : callbacks.back();
}
extern "C" void fixture_drop_captures() {
    std::vector<std::shared_ptr<Jobs::Job>> retired_callbacks,retired_observers;
    {std::lock_guard<std::mutex> lock(captures_mutex);retired_callbacks.swap(callbacks);retired_observers.swap(observers);}
}
extern "C" void fixture_reset(int behavior) {
    fixture_drop_captures();assert(!jobs || !jobs->outstanding());jobs=std::make_unique<Jobs>();ui=std::this_thread::get_id();
    mode=behavior;poisoned=0;submitted=0;cancel_result=-99;observer_continue=false;ticks=1;last_timeout=0;last_poll=0;last_cancel=0;
}
extern "C" int fixture_submitted(){return submitted.load();}
extern "C" int fixture_poisoned(){return poisoned.load();}
extern "C" int fixture_cancel_result(){return cancel_result.load();}
extern "C" uint32_t fixture_last_timeout(){return last_timeout.load();}
extern "C" uint64_t fixture_last_poll(){return last_poll.load();}
extern "C" uint64_t fixture_last_cancel(){return last_cancel.load();}
extern "C" size_t fixture_outstanding(){return jobs->outstanding();}
extern "C" void fixture_ticks(uint64_t now){ticks=now;}
extern "C" int fixture_execute(const void* preparation,uint64_t generation) {
    auto job=callback();if(!job)return 0;
    const bool result=Jobs::execute(job,[&](void* context,Jobs::Visit visitor){return visitor(context,preparation,generation);},
        []{return std::this_thread::get_id()==ui && !poisoned.load();},[]{return ticks.load();},poison);
    observer_continue=true;return result ? 1 : 0;
}
extern "C" void fixture_complete(int success) {
    std::vector<std::shared_ptr<Jobs::Job>> retained;
    {std::lock_guard<std::mutex> lock(captures_mutex);retained=observers;}
    for(auto& job:retained)Jobs::completed(job,success!=0,poison);
}
extern "C" uint64_t horizon_uwp_mcp_play_submit(void* context,Jobs::Visit visit,Jobs::Release release,uint32_t timeout) {
    Jobs::Permit owned(context,visit,release);last_timeout=timeout;
    const auto result=jobs->submit(std::move(owned),timeout,[]{return mode!=1 && std::this_thread::get_id()!=ui;},
        [](std::shared_ptr<Jobs::Job> job) {
            if(mode==2)throw std::bad_alloc();
            {std::lock_guard<std::mutex> lock(captures_mutex);callbacks.push_back(job);}submitted=1;
            if(mode==3)throw std::runtime_error("Dispatcher escaped before throw");return 1;
        },
        [](int,std::shared_ptr<Jobs::Job> job) {
            if(mode==5){while(!observer_continue.load())std::this_thread::yield();throw std::runtime_error("Published before observer throw");}
            if(mode==4)throw std::runtime_error("Observer setup rejected");
            std::lock_guard<std::mutex> lock(captures_mutex);observers.push_back(job);
        },[]{return ticks.load();},poison);
    submitted=1;return result;
}
extern "C" int32_t horizon_uwp_mcp_play_poll(uint64_t id){last_poll=id;return jobs->poll(id,ticks.load());}
extern "C" int32_t horizon_uwp_mcp_play_cancel(uint64_t id){last_cancel=id;const auto result=jobs->cancel(id,ticks.load());cancel_result=result;return result;}
