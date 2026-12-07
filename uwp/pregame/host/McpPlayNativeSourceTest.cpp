// Compiled by tools/mcp/test_scoped_play_native_lifetime.py. Actual callback
// bodies are extracted from App.cpp/XamlShell.cpp; WinRT scheduling is modeled,
// while callback capture/destruction and all task completion use real PPL.
#include "McpPreparationFlowBaseline.inc"
#include "McpScopedPlayJobs.h"
#include <deque>
#include <iostream>
#include <utility>
namespace flow=horizon_mcp_preparation;
namespace compound=flow::compound;
struct ScopedPlayLifetime;
struct FakePlatformException {};
static const void* expected_preparation=nullptr;
static std::shared_ptr<CompoundState> expected_owner;
static std::atomic<int> exits{0},restart_requests{0},errors{0},cleanup_calls{0},input_resumes{0},opens{0};
static int page_result=0,exit_after_game=1;
static bool fail_delegate=false;
static const auto fixture_ui=std::this_thread::get_id();
static std::mutex prompt_choice_mutex;
static McpPlayHandoff mcp_play_handoff;
static std::atomic<int> choice{0};
static std::atomic<uint64_t> ticks{1};
static uint64_t GetTickCount64(){return ticks.load();}
extern "C" int __cdecl horizon_uwp_mcp_scoped_active(){return mode && !closed ? 1 : 0;}
static void assert_exact() {
    auto actual=compound::borrow();assert(actual && expected_owner);
    assert(static_cast<const CompoundHandle*>(actual)->state==expected_owner);
}
template<class Predicate> static void eventually(Predicate predicate) {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!predicate() && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
    assert(predicate());
}
namespace Windows {namespace UI {namespace Core {
enum class CoreDispatcherPriority {Normal};
struct DispatchedHandler {
    std::function<void()> action;
    template<class Action> explicit DispatchedHandler(Action callback) : action(callback) {
        if(fail_delegate)throw std::bad_alloc();
    }
};
}}}
using Windows::UI::Core::CoreDispatcherPriority;
using Windows::UI::Core::DispatchedHandler;
using Concurrency::create_task;
using Concurrency::task;
struct DispatchOperation {
    std::shared_ptr<DispatchedHandler> callback;
    Concurrency::task_completion_event<void> completion;
    void run() {
        auto actual=callback;assert(actual);
        try{actual->action();completion.set();}catch(...){completion.set_exception(std::current_exception());}
        callback.reset();
    }
    void cancel() {callback.reset();completion.set_exception(Concurrency::task_canceled());}
};
enum class Registration {Normal,ThrowBefore,ThrowAfter};
struct FakeDispatcher {
    struct Access {operator bool() const noexcept{return std::this_thread::get_id()==fixture_ui;}} HasThreadAccess;
    Registration registration=Registration::Normal;
    std::deque<std::shared_ptr<DispatchOperation>> operations;
    Concurrency::task_completion_event<void> RunAsync(CoreDispatcherPriority,DispatchedHandler* raw) {
        auto callback=std::shared_ptr<DispatchedHandler>(raw);
        if(registration==Registration::ThrowBefore)throw std::runtime_error("Rejected external dispatch");
        auto operation=std::make_shared<DispatchOperation>();operation->callback=std::move(callback);
        operations.push_back(operation);
        if(registration==Registration::ThrowAfter)throw std::runtime_error("Dispatch escaped before registration threw");
        return operation->completion;
    }
    std::shared_ptr<DispatchOperation> take() {assert(!operations.empty());auto value=operations.front();operations.pop_front();return value;}
};
static FakeDispatcher* primary_dispatcher=nullptr;
static FakeDispatcher* dispatcher=nullptr;
static const auto primary_window_thread=fixture_ui;
static std::thread::id GetCurrentThreadId() {return std::this_thread::get_id();}
struct FakeEvents {~FakeEvents(){++cleanup_calls;}};
struct FakeApplicationView {void ExitFullScreenMode(){assert_exact();}};
static FakeEvents* active_game_events=nullptr;
static FakeApplicationView* game_application_view=nullptr;
static bool game_phone=false,game_was_full_screen=false,game_page_hidden=false;
static std::atomic<bool> account_window_closed{false},game_running{true};
static int horizon_uwp_page_exit_after_game(){return exit_after_game;}
static void horizon_uwp_trace_shell_event(const char*){}
static void horizon_uwp_resume_pregame_input(){assert_exact();assert(flow::current && flow::current->get()==expected_preparation);++input_resumes;}
static int32_t horizon_uwp_page_show_game(int){assert_exact();return page_result;}
static void horizon_uwp_report_error(const uint8_t*,size_t){assert_exact();++errors;}
static void report_native_failure(const char*){assert(false && "Scoped failure escaped into legacy fatal UI");}
static const void* engine_token=nullptr;
static void horizon_uwp_open_game_view() {
    assert_exact();++opens;
    // Simulated actual engine consumption; the native prepared callback must
    // not retire this moved owner when its response/callback is destroyed.
    engine_token=prepared_token;prepared_token=nullptr;
}
enum class AppRestartFailureReason {RestartPending,Denied};
struct CoreApplication {
    static Registration registration;
    static Concurrency::task_completion_event<AppRestartFailureReason> completion;
    static auto RequestRestartAsync(const wchar_t*) {
        assert_exact();++restart_requests;
        if(registration==Registration::ThrowBefore)throw std::runtime_error("Restart rejected");
        auto result=completion;
        if(registration==Registration::ThrowAfter)throw std::runtime_error("Restart escaped before registration threw");
        return result;
    }
    static void Exit(){assert_exact();++exits;}
};
Registration CoreApplication::registration=Registration::Normal;
Concurrency::task_completion_event<AppRestartFailureReason> CoreApplication::completion;
#include "AppScopedPlaySource.inc"
static std::function<int(const void*,uint64_t)> prompt_visitor;
static int __cdecl source_prompt_visitor(void*,const void* preparation,uint64_t generation){return prompt_visitor(preparation,generation);}
static void assert_prompt_unlocked_on_release(){assert(prompt_choice_mutex.try_lock());prompt_choice_mutex.unlock();}
static void clear_prompt(){auto retired=[]{std::lock_guard<std::mutex> lock(prompt_choice_mutex);return mcp_play_handoff.clear();}();}
struct NativeRequestCounts {std::atomic<int> visited{0},released{0};};
struct NativeRequest {NativeRequestCounts* counts;compound::Owner authority;};
static int32_t __cdecl source_native_visit(void* raw,const void* preparation,uint64_t generation) {
    auto request=static_cast<NativeRequest*>(raw);++request->counts->visited;
    if(!compound::allowed(request->authority))return 0;
    auto owned=horizon_uwp_mcp_continuation_retain(request->authority.get());
    return owned && horizon_uwp_mcp_play_choice_publish(generation,preparation,owned)==1 ? 1 : 0;
}
static void __cdecl source_native_release(void* raw){auto request=static_cast<NativeRequest*>(raw);auto counts=request->counts;delete request;++counts->released;}
template<class Action> static auto on_worker(Action action) {
    decltype(action()) result{};std::thread worker([&]{result=action();});worker.join();return result;
}
static uint64_t submit_request(NativeRequestCounts& counts,const compound::Owner& authority) {
    return on_worker([&]{return horizon_uwp_mcp_play_submit(new NativeRequest{&counts,authority},source_native_visit,source_native_release,8000);});
}

struct Scenario {
    FakeDispatcher queue;
    flow::Flow preparation;
    std::shared_ptr<CompoundState> state;
    compound::Owner exact;
    std::unique_ptr<flow::Scope> read;
    std::unique_ptr<compound::Scope> context;
    std::shared_ptr<ScopedPlayLifetime> play;
    explicit Scenario(bool reserve_play=true) {
        assert(!prepared_token && !engine_token);mode=true;closed=false;failed=false;play_mode=false;
        exits=0;restart_requests=0;errors=0;cleanup_calls=0;input_resumes=0;opens=0;
        page_result=0;exit_after_game=1;fail_delegate=false;
        ticks=1;
        game_phone=false;game_was_full_screen=false;game_page_hidden=true;game_running=true;account_window_closed=false;
        delete active_game_events;active_game_events=new FakeEvents();cleanup_calls=0;
        primary_dispatcher=dispatcher=&queue;
        CoreApplication::registration=Registration::Normal;
        CoreApplication::completion=Concurrency::task_completion_event<AppRestartFailureReason>();
        preparation=flow::capture();read=std::make_unique<flow::Scope>(preparation);
        state=std::make_shared<CompoundState>(100);state->preparation=preparation.get();
        exact=compound::adopt(compound_root(state));context=std::make_unique<compound::Scope>(exact);
        expected_owner=state;expected_preparation=preparation.get();
        if(reserve_play)play=std::make_shared<ScopedPlayLifetime>();
    }
    void prepared(){assert(!prepared_token);prepared_token=horizon_uwp_mcp_continuation_retain(exact.get());assert(prepared_token);discard_attempts=0;discarded=0;}
    void release(){play.reset();context.reset();exact={};read.reset();preparation={};}
    void drained(){release();eventually([&]{return state->owners==0;});balanced();}
    ~Scenario(){assert(queue.operations.empty());assert(!prepared_token && !engine_token);release();delete active_game_events;active_game_events=nullptr;expected_owner={};}
};
static int passed=0;
template<class Test> static void check(const char* name,Test test){test();++passed;std::cout<<"PASS "<<name<<"\n";}
int main() {
    preparation_flow_regression_main();
    check("actual finish callback cleans up after exact grant revocation",[] {
        Scenario root;root.state->cancelled=true;
        std::thread worker([&]{finish_scoped_game(false,root.preparation,root.play);});worker.join();
        auto operation=root.queue.take();root.release();assert(root.state->owners>=1);
        operation->run();root.drained();assert(cleanup_calls==1 && input_resumes==1 && exits==1 && !failed);
    });
    check("last actual delegate copy pins ownership after callback completion",[] {
        Scenario root;finish_scoped_game(false,root.preparation,root.play);auto operation=root.queue.take();
        auto copied=operation->callback;root.release();operation->run();
        assert(root.state->owners>=6 && cleanup_calls==1);copied.reset();root.drained();
    });
    check("destroyed uninvoked callback cancels actual PPL observer and fails closed",[] {
        Scenario root;finish_scoped_game(false,root.preparation,root.play);auto operation=root.queue.take();root.release();
        operation->cancel();eventually([]{return failed.load();});root.drained();assert(!cleanup_calls && !exits && closed);
    });
    check("cancelled operation retains a surviving callback copy until destruction",[] {
        Scenario root;finish_scoped_game(false,root.preparation,root.play);auto operation=root.queue.take();auto copy=operation->callback;
        root.release();operation->cancel();eventually([]{return failed.load();});assert(root.state->owners>=6);
        copy.reset();root.drained();assert(!cleanup_calls);
    });
    check("actual terminal UI thread check rejects a wrong-thread dispatcher",[] {
        Scenario root;finish_scoped_game(false,root.preparation,root.play);auto operation=root.queue.take();root.release();
        std::thread wrong([&]{operation->run();});wrong.join();root.drained();assert(failed && !input_resumes && !exits);
    });
    check("terminal dispatch rejection before external issue fails closed",[] {
        Scenario root;root.queue.registration=Registration::ThrowBefore;finish_scoped_game(false,root.preparation,root.play);
        assert(root.queue.operations.empty() && failed && closed);root.drained();
    });
    check("throw after terminal dispatch escaped retains actual pending delegate",[] {
        Scenario root;root.queue.registration=Registration::ThrowAfter;finish_scoped_game(false,root.preparation,root.play);
        auto operation=root.queue.take();root.release();assert(failed && root.state->owners>=6);
        operation->run();root.drained();assert(cleanup_calls==1 && !exits);
    });
    check("missing terminal dispatcher poisons uncertain cleanup",[] {
        Scenario root;primary_dispatcher=nullptr;finish_scoped_game(false,root.preparation,root.play);
        root.drained();assert(failed && closed && !cleanup_calls);
    });
    check("actual cleanup failure records diagnostic without legacy fatal UI",[] {
        Scenario root;page_result=-1;finish_scoped_game(false,root.preparation,root.play);auto operation=root.queue.take();root.release();operation->run();
        root.drained();assert(errors==1 && failed && !exits && cleanup_calls==1);
    });
    check("closed preparation cleanup leaves process exit to exclusive writer",[] {
        Scenario root;finish_scoped_game(true,root.preparation,root.play);auto operation=root.queue.take();closed=true;root.release();operation->run();
        root.drained();assert(!game_running && !restart_requests && !exits && cleanup_calls==1);
    });
    for(int outcome=0;outcome<3;++outcome)check(outcome==0 ? "actual restart pending completion releases exact owner" : outcome==1 ? "actual denied restart completion exits under exact owner" : "actual cancelled restart completion executes cleanup",[=] {
        Scenario root;exit_after_game=0;root.state->cancelled=true;finish_scoped_game(true,root.preparation,root.play);
        auto operation=root.queue.take();root.release();operation->run();assert(restart_requests==1 && !exits && root.state->owners>=6);
        if(outcome==2)CoreApplication::completion.set_exception(Concurrency::task_canceled());
        else CoreApplication::completion.set(outcome==0 ? AppRestartFailureReason::RestartPending : AppRestartFailureReason::Denied);
        root.drained();assert(exits==(outcome==0 ? 0 : 1) && !failed);
    });
    for(auto kind:{Registration::ThrowBefore,Registration::ThrowAfter})check(kind==Registration::ThrowBefore ? "restart issue rejection fails closed" : "restart issue uncertainty fails closed",[=] {
        Scenario root;exit_after_game=0;CoreApplication::registration=kind;finish_scoped_game(true,root.preparation,root.play);
        auto operation=root.queue.take();root.release();operation->run();root.drained();assert(failed && closed && !exits);
        CoreApplication::completion.set(AppRestartFailureReason::Denied);
    });
    check("actual Xaml owner reservation failure retires exact prepared slot",[] {
        Scenario root(false);root.prepared();std::vector<compound::Owner> capacity;
        for(int i=0;i<13;++i)capacity.push_back(compound::require_owner());
        try{source_dispatch_play(root.preparation,root.exact);assert(false);}catch(const std::runtime_error&){}
        assert(discarded==1 && !prepared_token && root.queue.operations.empty() && failed);capacity.clear();root.drained();
    });
    check("actual Xaml delegate construction failure is known preissue cleanup",[] {
        Scenario root(false);root.prepared();fail_delegate=true;
        try{source_dispatch_play(root.preparation,root.exact);assert(false);}catch(const std::bad_alloc&){}
        fail_delegate=false;assert(discarded==1 && !prepared_token && failed && root.queue.operations.empty());root.drained();
    });
    for(auto kind:{Registration::ThrowBefore,Registration::ThrowAfter})check(kind==Registration::ThrowBefore ? "external launch rejection remains conservatively issued" : "escaped launch is retained until cancelled actual callback",[=] {
        Scenario root(false);root.prepared();root.queue.registration=kind;
        try{source_dispatch_play(root.preparation,root.exact);assert(false);}catch(const std::runtime_error&){}
        assert(!discard_attempts && prepared_token && failed);root.state->cancelled=true;
        if(kind==Registration::ThrowAfter){auto operation=root.queue.take();root.release();operation->run();assert(discarded==1 && !opens);}
        else {assert(horizon_uwp_mcp_prepared_play_discard(root.preparation.get(),root.exact.get())==1);}
        root.drained();
    });
    check("revoked actual launch callback retires prepared owner without opening game",[] {
        Scenario root(false);root.prepared();source_dispatch_play(root.preparation,root.exact);auto operation=root.queue.take();
        root.state->cancelled=true;root.release();operation->run();root.drained();assert(discarded==1 && !opens && failed);
    });
    check("successful actual launch leaves engine owner pinned after callback destruction",[] {
        Scenario root(false);root.prepared();source_dispatch_play(root.preparation,root.exact);auto operation=root.queue.take();root.release();operation->run();
        eventually([&]{return root.state->owners==1;});assert(opens==1 && engine_token && !discarded && !failed);
        auto engine=engine_token;engine_token=nullptr;horizon_uwp_mcp_continuation_release(engine);root.drained();
    });
    check("actual ScopedPlayLifetime reservation failure leaves play null and retires preissue owner",[] {
        Scenario root(false);root.prepared();std::vector<compound::Owner> capacity;
        for(int i=0;i<13;++i)capacity.push_back(compound::require_owner());std::shared_ptr<ScopedPlayLifetime> play;
        try{compound::PreparedRegistration registration(root.preparation,root.exact);play=std::make_shared<ScopedPlayLifetime>();assert(false);}catch(const std::runtime_error&){}
        assert(!play && discarded==1 && !prepared_token && failed);capacity.clear();root.drained();
    });
    check("actual scoped prompt hooks deny contention before the holder releases its mutex",[] {
        Scenario root(false);play_mode=true;choice=0;assert(mcp_play_handoff.reset(root.preparation,1,true));mcp_play_handoff.shown(1);
        const auto generation=mcp_play_handoff.generation(root.preparation.get());
        std::atomic<bool> held{false},resume{false},watchdog{false};
        std::thread holder([&] {
            std::lock_guard<std::mutex> lock(prompt_choice_mutex);held=true;
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(!resume.load() && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
            if(!resume.load())watchdog=true;
        });
        eventually([&]{return held.load();});prompt_visitor=[](auto,auto){assert(false);return 1;};
        assert(horizon_uwp_mcp_play_prompt_visit(nullptr,source_prompt_visitor)==-1 && !watchdog);
        auto incoming=horizon_uwp_mcp_continuation_retain(root.exact.get());
        assert(horizon_uwp_mcp_play_choice_publish(generation,root.preparation.get(),incoming)==-1 && !watchdog);
        resume=true;holder.join();assert(!watchdog && root.state->owners==1 && !choice);clear_prompt();root.drained();
    });
    check("actual publisher rejects stale tokens only after prompt unlock and clear/reset detach owners",[] {
        Scenario root(false);play_mode=true;choice=0;continuation_release_hook=assert_prompt_unlocked_on_release;
        assert(mcp_play_handoff.reset(root.preparation,1,true));mcp_play_handoff.shown(1);
        const auto generation=mcp_play_handoff.generation(root.preparation.get());
        assert(horizon_uwp_mcp_play_choice_publish(generation,root.preparation.get(),horizon_uwp_mcp_continuation_retain(root.exact.get()))==1);
        assert(root.state->owners==2 && choice==1);
        assert(horizon_uwp_mcp_play_choice_publish(generation+1,root.preparation.get(),horizon_uwp_mcp_continuation_retain(root.exact.get()))==-1);
        assert(root.state->owners==2);
        {
            auto mutation=[&]{std::lock_guard<std::mutex> lock(prompt_choice_mutex);return mcp_play_handoff.reset(root.preparation,2,true);}();
            assert(mutation.status==1 && root.state->owners==2);
        }
        assert(root.state->owners==1);clear_prompt();root.drained();continuation_release_hook=nullptr;
    });
    check("actual prompt snapshot pins old preparation while reset makes publication stale",[] {
        Scenario root(false);play_mode=true;choice=0;continuation_release_hook=assert_prompt_unlocked_on_release;
        assert(mcp_play_handoff.reset(root.preparation,1,true));mcp_play_handoff.shown(1);
        auto expected=root.preparation.get();std::weak_ptr<const void> old=root.preparation;
        auto authority=root.exact;flow::Flow replacement(horizon_uwp_mcp_preparation_acquire(),horizon_uwp_mcp_preparation_release);
        prompt_visitor=[&](const void* preparation,uint64_t generation) {
            assert(preparation==expected && !old.expired());root.release();
            std::thread reset([&]{auto mutation=[&]{std::lock_guard<std::mutex> lock(prompt_choice_mutex);return mcp_play_handoff.reset(replacement,2,true);}();});reset.join();
            assert(!old.expired());
            return horizon_uwp_mcp_play_choice_publish(generation,preparation,horizon_uwp_mcp_continuation_retain(authority.get()));
        };
        assert(horizon_uwp_mcp_play_prompt_visit(nullptr,source_prompt_visitor)==-1);assert(old.expired() && !choice);
        authority={};clear_prompt();replacement={};root.drained();continuation_release_hook=nullptr;
    });
    check("actual submit ABI consumes disabled and wrong-thread contexts without dispatch",[] {
        Scenario root(false);NativeRequestCounts counts;
        assert(!submit_request(counts,root.exact) && counts.released==1 && root.queue.operations.empty());
        play_mode=true;
        assert(!horizon_uwp_mcp_play_submit(new NativeRequest{&counts,root.exact},source_native_visit,source_native_release,8000));
        assert(counts.released==2 && root.queue.operations.empty() && !counts.visited);root.drained();
    });
    check("actual submit and poll ABI publish once and retain mailbox beyond request context",[] {
        Scenario root(false);NativeRequestCounts counts;play_mode=true;choice=0;
        assert(mcp_play_handoff.reset(root.preparation,1,true));mcp_play_handoff.shown(1);
        const auto id=submit_request(counts,root.exact);assert(id);auto operation=root.queue.take();root.release();operation->run();
        assert(on_worker([&]{return horizon_uwp_mcp_play_poll(id);})==1);
        eventually([&]{return counts.released==1;});assert(counts.visited==1 && root.state->owners==1 && choice==1);
        assert(on_worker([&]{return horizon_uwp_mcp_play_poll(id);})==-1);clear_prompt();root.drained();
    });
    check("actual cancel ABI detaches pending map owner while actual callbacks stay retained",[] {
        Scenario root(false);NativeRequestCounts counts;play_mode=true;choice=0;
        assert(mcp_play_handoff.reset(root.preparation,1,true));mcp_play_handoff.shown(1);
        const auto id=submit_request(counts,root.exact);assert(id);auto operation=root.queue.take();
        assert(on_worker([&]{return horizon_uwp_mcp_play_cancel(id);})==0 && !counts.released);
        root.release();operation->run();eventually([&]{return counts.released==1;});assert(!counts.visited && !choice && !failed);
        clear_prompt();root.drained();
    });
    check("actual submit uncertainty retains escaped closure and suppresses its later visit",[] {
        Scenario root(false);NativeRequestCounts counts;play_mode=true;choice=0;root.queue.registration=Registration::ThrowAfter;
        assert(mcp_play_handoff.reset(root.preparation,1,true));mcp_play_handoff.shown(1);
        assert(!submit_request(counts,root.exact));auto operation=root.queue.take();root.release();assert(failed && !counts.released);
        operation->run();eventually([&]{return counts.released==1;});assert(!counts.visited && !choice);
        clear_prompt();root.drained();
    });
    check("actual submit observer consumes cancelled OS operation without a false publication",[] {
        Scenario root(false);NativeRequestCounts counts;play_mode=true;choice=0;
        assert(mcp_play_handoff.reset(root.preparation,1,true));mcp_play_handoff.shown(1);
        const auto id=submit_request(counts,root.exact);assert(id);auto operation=root.queue.take();root.release();operation->cancel();
        eventually([]{return failed.load();});assert(on_worker([&]{return horizon_uwp_mcp_play_poll(id);})==-3);
        eventually([&]{return counts.released==1;});assert(!counts.visited && !choice);clear_prompt();root.drained();
    });
    check("actual queue visitor observes exact grant revoke before publishing any choice",[] {
        Scenario root(false);NativeRequestCounts counts;play_mode=true;choice=0;
        assert(mcp_play_handoff.reset(root.preparation,1,true));mcp_play_handoff.shown(1);
        const auto id=submit_request(counts,root.exact);assert(id);auto operation=root.queue.take();root.state->cancelled=true;root.release();operation->run();
        assert(on_worker([&]{return horizon_uwp_mcp_play_poll(id);})==-3);eventually([&]{return counts.released==1;});
        assert(counts.visited==1 && !choice && !failed);clear_prompt();root.drained();
    });
    std::cout<<"PASS "<<passed<<" source-derived callback scenarios plus existing header contracts\n";
}
