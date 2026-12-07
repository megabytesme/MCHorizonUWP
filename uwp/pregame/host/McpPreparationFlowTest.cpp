#define HORIZON_UWP_MCP
#include <ppltasks.h>
#include "McpPreparationFlow.h"
#include "McpPlayHandoff.h"
#include <atomic>
#include <cassert>
#include <functional>
#include <thread>
#include <vector>
static std::atomic<bool> mode{true},closed{false},failed{false};
static std::atomic<bool> play_mode{false};
static std::atomic<void(*)()> continuation_release_hook{nullptr};
static std::atomic<int> acquired{0},released{0};
const void* preparation_peer_current();
const void* continuation_peer_current();
extern "C" int __cdecl horizon_uwp_mcp_scoped_mode() {return mode ? 1:0;}
extern "C" const void* __cdecl horizon_uwp_mcp_preparation_acquire() {
    if(closed)return nullptr; ++acquired;return new int(1);
}
extern "C" void __cdecl horizon_uwp_mcp_preparation_release(const void* owned) {if(owned){++released;delete static_cast<const int*>(owned);}}
extern "C" int __cdecl horizon_uwp_mcp_preparation_current(const void* owned) {return owned&&!closed?1:0;}
extern "C" int __cdecl horizon_uwp_mcp_preparation_closed() {return closed?1:0;}
extern "C" void __cdecl horizon_uwp_mcp_preparation_fail() {failed=true;closed=true;}
struct CompoundState {
    const int client;
    const std::thread::id ui=std::this_thread::get_id();
    std::atomic<bool> cancelled{false};
    std::atomic<int> owners{1};
    const void* preparation=nullptr;
    explicit CompoundState(int id) : client(id) {}
};
struct CompoundHandle {std::shared_ptr<CompoundState> state;};
static const void* prepared_token=nullptr;
static int discard_attempts=0,discarded=0;
static bool discard_busy=false;
static const void* compound_root(const std::shared_ptr<CompoundState>& state) {return new CompoundHandle{state};}
extern "C" int __cdecl horizon_uwp_mcp_continuation_current(const void* borrowed) {
    return mode && borrowed && !static_cast<const CompoundHandle*>(borrowed)->state->cancelled;
}
extern "C" int __cdecl horizon_uwp_mcp_continuation_current_on_ui(const void* borrowed) {
    return horizon_uwp_mcp_continuation_current(borrowed) &&
        static_cast<const CompoundHandle*>(borrowed)->state->ui==std::this_thread::get_id();
}
extern "C" int __cdecl horizon_uwp_mcp_continuation_preparation_matches(const void* borrowed,const void* preparation) {
    return horizon_uwp_mcp_continuation_current(borrowed) && preparation &&
        static_cast<const CompoundHandle*>(borrowed)->state->preparation==preparation;
}
extern "C" int __cdecl horizon_uwp_mcp_play_handoff_enabled() {return play_mode?1:0;}
extern "C" const void* __cdecl horizon_uwp_mcp_continuation_retain(const void* borrowed) {
    if(!horizon_uwp_mcp_continuation_current(borrowed))return nullptr;
    auto state=static_cast<const CompoundHandle*>(borrowed)->state;
    auto owners=state->owners.load();
    while(owners<16) {
        if(state->owners.compare_exchange_weak(owners,owners+1))return new CompoundHandle{state};
    }
    return nullptr;
}
extern "C" const void* __cdecl horizon_uwp_mcp_continuation_capture() {
    return horizon_uwp_mcp_continuation_retain(horizon_mcp_preparation::compound::borrow());
}
extern "C" void __cdecl horizon_uwp_mcp_continuation_release(const void* owned) {
    if(owned){if(auto hook=continuation_release_hook.load())hook();auto handle=static_cast<const CompoundHandle*>(owned);--handle->state->owners;delete handle;}
}
extern "C" int __cdecl horizon_uwp_mcp_prepared_play_discard(const void* preparation,const void* borrowed) {
    ++discard_attempts;
    if(discard_busy)return -1;
    if(!prepared_token)return 0;
    auto actual=horizon_mcp_preparation::compound::borrow();
    if(!preparation || !borrowed || !actual)return -1;
    const auto expected=static_cast<const CompoundHandle*>(prepared_token)->state;
    if(expected->preparation!=preparation || static_cast<const CompoundHandle*>(borrowed)->state!=expected ||
        static_cast<const CompoundHandle*>(actual)->state!=expected)return -1;
    auto retired=prepared_token;prepared_token=nullptr;++discarded;
    horizon_uwp_mcp_continuation_release(retired);return 1;
}
static void compound_balanced(const std::shared_ptr<CompoundState>& state) {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while(state->owners && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
    assert(!state->owners);
}
static void compound_tests() {
    namespace compound=horizon_mcp_preparation::compound;
    // Preparation-only native TLS never substitutes for an exact client owner.
    {auto read=horizon_mcp_preparation::capture();horizon_mcp_preparation::Scope scope(read);
        assert(!compound::capture());
        bool issued=false;try{compound::setup([&] {issued=true;return Concurrency::task_from_result(1);});assert(false);}catch(const std::runtime_error&){}
        assert(!issued && !failed);
    }
    {
        auto alice=std::make_shared<CompoundState>(1),bob=std::make_shared<CompoundState>(2);
        void* prior=nullptr;auto root=compound_root(alice);assert(compound::push(root,&prior)==1);
        assert(continuation_peer_current()==root);
        {auto child=compound::capture();assert(child && static_cast<const CompoundHandle*>(child.get())->state->client==1);}
        void* nested=nullptr;auto other=compound_root(bob);assert(compound::push(other,&nested)==1);
        assert(continuation_peer_current()==other);compound::pop(nested);
        assert(compound::borrow()==root && continuation_peer_current()==root);
        assert(compound::push(horizon_uwp_mcp_continuation_retain(root),nullptr)==-1);
        auto unwound=std::make_shared<CompoundState>(9);
        try {
            void* previous=nullptr;assert(compound::push(compound_root(unwound),&previous)==1);
            // Mirrors Rust's private closure-local guard: exception unwinding
            // restores inner contexts before the enclosing owner can retire.
            struct Restore {void* previous;~Restore(){compound::pop(previous);}} restore{previous};
            assert(continuation_peer_current()!=root);throw std::runtime_error("nested unwind");
        }catch(const std::runtime_error&){}
        assert(compound::borrow()==root && continuation_peer_current()==root);
        compound_balanced(unwound);
        assert(alice->owners==1);compound::pop(prior);compound_balanced(alice);compound_balanced(bob);
    }
    {
        auto state=std::make_shared<CompoundState>(3);void* prior=nullptr;
        assert(compound::push(compound_root(state),&prior)==1);
        int effects=0;std::function<void()> posted=compound::ui([&]{
            auto child=compound::capture();assert(child);
            assert(static_cast<const CompoundHandle*>(child.get())->state==state);++effects;
        });
        auto copied=posted;compound::pop(prior);assert(state->owners==1);
        std::thread wrong([&]{posted();});wrong.join();assert(!effects);
        posted();assert(effects==1);state->cancelled=true;posted();assert(effects==1);
        posted={};assert(state->owners==1);copied={};compound_balanced(state);
    }
    {
        auto state=std::make_shared<CompoundState>(4);void* prior=nullptr;
        assert(compound::push(compound_root(state),&prior)==1);
        std::vector<std::function<void()>> callbacks;
        for(int i=0;i<15;++i)callbacks.emplace_back(compound::ui([]{}));
        assert(state->owners==16);
        try{compound::ui([]{});assert(false);}catch(const std::runtime_error&){}
        assert(state->owners==16);compound::pop(prior);assert(state->owners==15);
        // Destruction without callback invocation is the actual release path.
        callbacks.clear();compound_balanced(state);
    }
    {
        auto state=std::make_shared<CompoundState>(5);void* prior=nullptr;
        assert(compound::push(compound_root(state),&prior)==1);
        Concurrency::task_completion_event<int> operation;std::atomic<bool> consumed{false};
        auto task=compound::setup([&]{return Concurrency::create_task(operation).then(
            compound::cleanup<Concurrency::task<int>>([&](Concurrency::task<int> done){
                consumed=true;assert(!compound::capture());return done.get();
            }));});
        compound::pop(prior);state->cancelled=true;
        assert(state->owners>=1);std::thread producer([&]{operation.set(7);});producer.join();
        assert(task.get()==7 && consumed);compound_balanced(state);
    }
    {
        auto state=std::make_shared<CompoundState>(6);void* prior=nullptr;
        assert(compound::push(compound_root(state),&prior)==1);
        Concurrency::task_completion_event<int> operation;
        auto task=compound::setup([&]{return Concurrency::create_task(operation);});
        compound::pop(prior);state->cancelled=true;
        operation.set_exception(std::runtime_error("terminal failure"));
        try{task.get();assert(false);}catch(const std::runtime_error&){}
        compound_balanced(state);
    }
    {
        auto state=std::make_shared<CompoundState>(8);void* prior=nullptr;
        assert(compound::push(compound_root(state),&prior)==1);
        Concurrency::task_completion_event<void> operation;
        auto task=compound::setup([&]{return Concurrency::create_task(operation);});
        compound::pop(prior);state->cancelled=true;
        operation.set_exception(Concurrency::task_canceled());
        try{task.get();assert(false);}catch(const Concurrency::task_canceled&){}
        compound_balanced(state);
    }
    {
        auto state=std::make_shared<CompoundState>(7);void* prior=nullptr;
        assert(compound::push(compound_root(state),&prior)==1);
        Concurrency::task_completion_event<int> issued;Concurrency::task<int> running;
        try{compound::setup([&]()->Concurrency::task<int>{
            running=Concurrency::create_task(issued).then(compound::cleanup<Concurrency::task<int>>(
                [](Concurrency::task<int> done){return done.get();}));
            throw std::runtime_error("registration failure after issue");
        });assert(false);}catch(const std::runtime_error&){}
        assert(failed && closed);compound::pop(prior);assert(state->owners>=1);
        // The actual issued callback retains its owner despite setup failure.
        issued.set(1);assert(running.get()==1);compound_balanced(state);failed=false;closed=false;
    }
}
static void play_handoff_tests() {
    namespace flow=horizon_mcp_preparation;
    namespace compound=flow::compound;
    auto preparation=flow::capture();flow::Scope preparation_scope(preparation);
    auto state_for=[&](int client) {auto state=std::make_shared<CompoundState>(client);state->preparation=preparation.get();return state;};
    McpPlayHandoff mailbox;std::atomic<int> selected{0};
    assert(mailbox.reset(preparation,10,true));const auto generation=mailbox.generation(preparation.get());assert(generation);
    int result=99;const void* owned=reinterpret_cast<const void*>(1);
    assert(mailbox.take(preparation.get(),generation,selected,&result,&owned)==0 && result==0 && !owned);
    result=99;owned=reinterpret_cast<const void*>(1);
    assert(mailbox.take(preparation.get(),generation+1,selected,&result,&owned)==-1 && result==0 && !owned);
    auto not_shown=state_for(10);assert(mailbox.publish(generation,preparation.get(),compound_root(not_shown),selected)==-1);compound_balanced(not_shown);
    mailbox.shown(9);assert(!mailbox.prompt().preparation);mailbox.shown(10);assert(mailbox.prompt().generation==generation);
    auto foreign=state_for(11);foreign->preparation=&selected;
    assert(mailbox.publish(generation,preparation.get(),compound_root(foreign),selected)==-1);compound_balanced(foreign);
    auto wrong_thread=state_for(12);
    std::thread wrong([&]{assert(mailbox.publish(generation,preparation.get(),compound_root(wrong_thread),selected)==-1);});wrong.join();compound_balanced(wrong_thread);
    auto exact=state_for(13);assert(mailbox.publish(generation,preparation.get(),compound_root(exact),selected)==1);
    assert(exact->owners==1 && selected==1);
    assert(mailbox.take(preparation.get(),generation,selected,&result,&owned)==2 && result==1 && owned);
    {auto owner=compound::adopt(owned);assert(compound::allowed(owner));}
    compound_balanced(exact);result=99;owned=reinterpret_cast<const void*>(1);
    assert(mailbox.take(preparation.get(),generation,selected,&result,&owned)==-1 && result==0 && !owned);
    // Prompt invalidation destroys a pending token, without executing or
    // incorrectly downgrading the old choice to a later local choice.
    selected=0;assert(mailbox.reset(preparation,11,true));const auto second=mailbox.generation(preparation.get());assert(second>generation);mailbox.shown(11);
    auto invalidated=state_for(14);assert(mailbox.publish(second,preparation.get(),compound_root(invalidated),selected)==1);
    {auto retired=mailbox.clear();}compound_balanced(invalidated);
    assert(mailbox.take(preparation.get(),second,selected,&result,&owned)==-1);
    selected=0;assert(mailbox.reset(preparation,12,true));const auto third=mailbox.generation(preparation.get());mailbox.shown(12);
    auto cancelled=state_for(15);assert(mailbox.publish(third,preparation.get(),compound_root(cancelled),selected)==1);cancelled->cancelled=true;
    assert(mailbox.take(preparation.get(),third,selected,&result,&owned)==-1 && !owned);compound_balanced(cancelled);
    selected=0;assert(mailbox.reset(preparation,13,true));const auto local=mailbox.generation(preparation.get());selected=2;
    assert(mailbox.take(preparation.get(),local,selected,&result,&owned)==1 && result==2 && !owned);
    assert(mailbox.take(preparation.get(),local,selected,&result,&owned)==-1);
    {
        play_mode=true;auto state=state_for(16);void* previous=nullptr;
        assert(compound::push(compound_root(state),&previous)==1);
        int effects=0;std::function<void()> posted=flow::ui([&]{++effects;assert(compound::borrow());});
        auto continuation=flow::continuation<Concurrency::task<int>>([&](Concurrency::task<int> done){++effects;return done.get();});
        compound::pop(previous);assert(state->owners==2);state->cancelled=true;posted();assert(!effects);
        try{continuation(Concurrency::task_from_result(3));assert(false);}catch(const Concurrency::task_canceled&){}
        assert(!effects);posted={};play_mode=false;
    }
    {
        // The readiness gate is false in production. Ordinary preparation
        // callbacks keep their original behavior and acquire no exact owner.
        auto state=state_for(18);void* previous=nullptr;assert(compound::push(compound_root(state),&previous)==1);
        int effects=0;auto posted=flow::ui([&]{++effects;});compound::pop(previous);
        compound_balanced(state);posted();assert(effects==1);
    }
    {
        play_mode=true;auto state=state_for(19);void* previous=nullptr;assert(compound::push(compound_root(state),&previous)==1);
        int effects=0;Concurrency::task_completion_event<int> pending;
        auto task=flow::setup([&]{return Concurrency::create_task(pending).then(flow::continuation<Concurrency::task<int>>(
            [&](Concurrency::task<int> done){++effects;return done.get();}));});
        compound::pop(previous);state->cancelled=true;pending.set(4);
        try{task.get();assert(false);}catch(const Concurrency::task_canceled&){}
        assert(!effects);compound_balanced(state);play_mode=false;
    }
    {
        auto state=state_for(17);void* previous=nullptr;assert(compound::push(compound_root(state),&previous)==1);
        auto owners=compound::reserve_operation();compound::pop(previous);
        Concurrency::task_completion_event<void> pending;
        auto observed=compound::observe(Concurrency::create_task(pending),owners.completion);
        state->cancelled=true;pending.set_exception(Concurrency::task_canceled());observed.get();
        assert(failed && closed && state->owners>=1);
        owners={};compound_balanced(state);failed=false;closed=false;
    }
    {
        auto state=state_for(20);void* previous=nullptr;assert(compound::push(compound_root(state),&previous)==1);
        struct Lifetime {compound::OperationOwners worker,finish;};
        auto lifetime=std::make_shared<Lifetime>(Lifetime{compound::reserve_operation(),compound::reserve_operation()});
        Concurrency::task_completion_event<void> resume;
        std::function<void()> dispatched;int cleanups=0;
        auto worker=Concurrency::create_task([lifetime,&resume,&dispatched,&cleanups] {
            compound::Scope scope(lifetime->worker.callback);Concurrency::create_task(resume).get();
            // Cancellation cannot admit fresh owners. The actual cleanup
            // callback uses its pre-issued reservation and still restores TLS.
            assert(!compound::capture());
            dispatched=[lifetime,&cleanups] {
                compound::Scope scope(lifetime->finish.callback);
                assert(compound::borrow() && !compound::allowed(lifetime->finish.callback));++cleanups;
            };
        });
        auto completed=compound::observe(worker,lifetime->worker.completion);
        compound::pop(previous);state->cancelled=true;resume.set();completed.get();lifetime.reset();
        assert(state->owners>=1 && !cleanups);dispatched();assert(cleanups==1);
        dispatched={};compound_balanced(state);assert(!failed);
    }
}
static void prepared_registration_tests() {
    namespace flow=horizon_mcp_preparation;
    namespace compound=flow::compound;
    const auto preparation=flow::capture();flow::Scope read(preparation);
    for(int failure=0;failure<3;++failure) {
        auto state=std::make_shared<CompoundState>(30+failure);state->preparation=preparation.get();
        {
            auto exact=compound::adopt(compound_root(state));compound::Scope scope(exact);
            prepared_token=horizon_uwp_mcp_continuation_retain(exact.get());assert(prepared_token);
            discard_attempts=0;discarded=0;
            std::vector<compound::Owner> capacity;
            // A partial two-owner reservation fails at the bounded capacity,
            // matching allocation failure while ScopedPlayLifetime is unbuilt.
            if(failure==2)for(int i=0;i<13;++i)capacity.push_back(compound::require_owner());
            try {
                compound::PreparedRegistration registration(preparation,exact);
                if(failure==0) {
                    // Primary-window rejection: normal early return, no issue.
                    auto reject=[]{};reject();
                }else if(failure==1) {
                    std::shared_ptr<int> play;assert(!play);throw std::bad_alloc();
                }else {
                    auto owners=compound::reserve_operation();(void)owners;assert(false);
                }
            }catch(const std::bad_alloc&){}catch(const std::runtime_error&){}
            assert(discard_attempts==1 && discarded==1 && !prepared_token && failed && closed);
            capacity.clear();assert(state->owners==1);
        }
        compound_balanced(state);failed=false;closed=false;
    }
    {
        auto state=std::make_shared<CompoundState>(33);state->preparation=preparation.get();
        {
            auto exact=compound::adopt(compound_root(state));compound::Scope scope(exact);
            prepared_token=horizon_uwp_mcp_continuation_retain(exact.get());discard_attempts=0;discarded=0;
            Concurrency::task_completion_event<int> pending;Concurrency::task<int> issued;
            try {
                compound::PreparedRegistration registration(preparation,exact);
                auto callback=compound::require_owner();registration.issuing();
                issued=Concurrency::create_task(pending).then([callback](int value){compound::Scope scope(callback);return value;});
                throw std::runtime_error("external registration may have escaped");
            }catch(const std::runtime_error&){}
            assert(!discard_attempts && prepared_token && failed && closed);
            pending.set(5);assert(issued.get()==5);
            // Actual engine consumption moves the root out of the slot; it
            // remains pinned independently until the engine itself retires.
            auto engine=prepared_token;prepared_token=nullptr;
            assert(state->owners>=2);horizon_uwp_mcp_continuation_release(engine);
        }
        compound_balanced(state);failed=false;closed=false;
    }
    {
        auto state=std::make_shared<CompoundState>(34);state->preparation=preparation.get();
        {
            auto exact=compound::adopt(compound_root(state));compound::Scope scope(exact);
            prepared_token=horizon_uwp_mcp_continuation_retain(exact.get());discard_attempts=0;discarded=0;
            discard_busy=true;{compound::PreparedRegistration rejected(preparation,exact);}
            assert(discard_attempts==1 && !discarded && prepared_token && state->owners==2 && failed && closed);
            discard_busy=false;state->cancelled=true;
            // Exact identity cleanup remains possible after revoke, while the
            // original installed Scope still exists; denial never reopened it.
            assert(horizon_uwp_mcp_prepared_play_discard(preparation.get(),exact.get())==1);
        }
        compound_balanced(state);failed=false;closed=false;
    }
    {
        auto state=std::make_shared<CompoundState>(35);state->preparation=preparation.get();
        {
            auto exact=compound::adopt(compound_root(state));compound::Scope scope(exact);
            prepared_token=horizon_uwp_mcp_continuation_retain(exact.get());discard_attempts=0;
            {compound::PreparedRegistration registered(preparation,exact);registered.issuing();registered.committed();}
            assert(!discard_attempts && !failed && prepared_token);
            auto engine=prepared_token;prepared_token=nullptr;horizon_uwp_mcp_continuation_release(engine);
        }
        compound_balanced(state);
    }
    {
        auto state=std::make_shared<CompoundState>(36),foreign=std::make_shared<CompoundState>(37);
        state->preparation=preparation.get();foreign->preparation=preparation.get();const void* engine=nullptr;
        {
            auto exact=compound::adopt(compound_root(state));compound::Scope scope(exact);
            auto other=compound::adopt(compound_root(foreign));
            prepared_token=horizon_uwp_mcp_continuation_retain(exact.get());discard_attempts=0;discarded=0;
            {compound::PreparedRegistration disabled(preparation,exact,false);}
            assert(!discard_attempts && !failed && prepared_token);
            {compound::PreparedRegistration mismatched(preparation,other);}
            assert(discard_attempts==1 && !discarded && prepared_token && state->owners==2 && failed && closed);
            // Once engine entry consumes the slot, even a cleanup request can
            // only observe empty: it cannot release the engine's live owner.
            engine=prepared_token;prepared_token=nullptr;
            {compound::PreparedRegistration empty(preparation,exact);}
            assert(discard_attempts==2 && !discarded && state->owners==2);
        }
        compound_balanced(foreign);assert(state->owners==1);
        horizon_uwp_mcp_continuation_release(engine);compound_balanced(state);failed=false;closed=false;
    }
}
static void balanced() {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while(acquired!=released && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
    assert(acquired==released);
}
int main() {
    namespace flow=horizon_mcp_preparation;
    {
        auto first=flow::capture();flow::Scope scope(first);
        assert(preparation_peer_current()==first.get());
        assert(flow::capture().get()==first.get());
        void* previous=nullptr;const auto second=horizon_uwp_mcp_preparation_acquire();
        assert(flow::push(second,&previous)==1);assert(flow::capture().get()==second);
        assert(preparation_peer_current()==second);
        flow::pop(previous);assert(flow::capture().get()==first.get());
        assert(preparation_peer_current()==first.get());
        const auto before=released.load();assert(flow::push(horizon_uwp_mcp_preparation_acquire(),nullptr)==-1);
        assert(released==before+1);assert(flow::capture().get()==first.get());
    }
    balanced();
    {
        int effects=0;
        std::function<void()> posted;
        {auto read=flow::capture();flow::Scope scope(read);posted=flow::ui([&effects]{++effects;});}
        assert(acquired==released+1);closed=true;posted();assert(effects==0);
        assert(acquired==released+1);posted={};
    }
    balanced();closed=false;
    {
        auto task=flow::setup([] {return Concurrency::create_task(flow::continuation_void([] {return 5;}))
            .then(flow::continuation<int>([](int value){return value+1;}));});
        assert(task.get()==6);
    }
    balanced();
    {
        std::atomic<bool> entered{false},resume{false};
        auto task=flow::setup([&] {return Concurrency::create_task(flow::continuation_void([&] {
            entered=true;while(!resume.load())std::this_thread::yield();return 7;
        }));});
        while(!entered.load())std::this_thread::yield();closed=true;
        assert(acquired==released+1);resume=true;assert(task.get()==7);
    }
    balanced();closed=false;
    {
        auto task=flow::setup([] {return Concurrency::create_task(flow::continuation_void([]()->int {
            throw std::runtime_error("completed request failed");
        })).then(flow::continuation<Concurrency::task<int>>([](Concurrency::task<int> completed) {
            try {return completed.get();}catch (...) {return -1;}
        }));});
        assert(task.get()==-1);
    }
    balanced();assert(!failed && !closed);
    compound_tests();balanced();assert(!failed && !closed);
    play_handoff_tests();balanced();assert(!failed && !closed);
    prepared_registration_tests();balanced();assert(!failed && !closed);
    try {
        flow::setup([]()->Concurrency::task<int> {throw std::runtime_error("registration failure");});
        assert(false);
    } catch(const std::runtime_error&) {}
    assert(failed && closed);balanced();
    mode=false;
    {int result=0;auto action=flow::ui([&]{++result;});action();assert(result==1);}
    balanced();
}
