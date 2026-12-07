#pragma once
#include <memory>
#include <stdexcept>
#ifdef HORIZON_UWP_MCP
#include <ppltasks.h>
#endif
namespace Concurrency {template<class T>class task;}
#ifdef HORIZON_UWP_MCP
extern "C" int __cdecl horizon_uwp_mcp_scoped_mode();
extern "C" const void* __cdecl horizon_uwp_mcp_preparation_acquire();
extern "C" void __cdecl horizon_uwp_mcp_preparation_release(const void*);
extern "C" int __cdecl horizon_uwp_mcp_preparation_current(const void*);
extern "C" int __cdecl horizon_uwp_mcp_preparation_closed();
extern "C" void __cdecl horizon_uwp_mcp_preparation_fail();
extern "C" const void* __cdecl horizon_uwp_mcp_continuation_capture();
extern "C" const void* __cdecl horizon_uwp_mcp_continuation_retain(const void*);
extern "C" int __cdecl horizon_uwp_mcp_continuation_current(const void*);
extern "C" int __cdecl horizon_uwp_mcp_continuation_current_on_ui(const void*);
extern "C" int __cdecl horizon_uwp_mcp_continuation_preparation_matches(const void*,const void*);
extern "C" void __cdecl horizon_uwp_mcp_continuation_release(const void*);
extern "C" int __cdecl horizon_uwp_mcp_play_handoff_enabled();
extern "C" int __cdecl horizon_uwp_mcp_prepared_play_owner(const void*,const void**);
extern "C" int __cdecl horizon_uwp_mcp_prepared_play_current(const void*,const void*);
extern "C" int __cdecl horizon_uwp_mcp_prepared_play_discard(const void*,const void*);
#endif
namespace horizon_mcp_preparation {
using Flow = std::shared_ptr<const void>;
// One context per process thread, shared by App.cpp and XamlShell.cpp. Root's
// worker push/pop and dispatcher captures propagate retained ownership.
// POD TLS: scopes own the shared handles, avoiding a process/thread TLS
// destructor calling back into the Rust module during loader teardown.
inline thread_local Flow* current=nullptr;
#ifdef HORIZON_UWP_MCP
inline int push(const void* owned,void** previous) noexcept {
    try {
        Flow incoming(owned,horizon_uwp_mcp_preparation_release);
        if (!owned || !previous) return -1;
        auto slot=std::unique_ptr<Flow>(new Flow(std::move(incoming)));
        *previous=current;current=slot.release();return 1;
    } catch (...) {return -1;}
}
// previous is the borrowed context returned by the matching successful push.
// The current heap node belongs to that push, never a stack Scope node.
inline void pop(void* previous) noexcept {
    auto owned=current;current=static_cast<Flow*>(previous);delete owned;
}
#endif
inline Flow capture() noexcept {
    try {
#ifdef HORIZON_UWP_MCP
    if (!horizon_uwp_mcp_scoped_mode()) return {};
    if (current) return *current;
    const auto owned = horizon_uwp_mcp_preparation_acquire();
    return owned ? Flow(owned, horizon_uwp_mcp_preparation_release) : Flow{};
#else
    return {};
#endif
    } catch (...) { return {}; }
}
inline bool allowed(const Flow& flow) {
#ifdef HORIZON_UWP_MCP
    return !horizon_uwp_mcp_scoped_mode() || (flow && horizon_uwp_mcp_preparation_current(flow.get()) == 1);
#else
    (void)flow; return true;
#endif
}
class Scope {
public:
    explicit Scope(Flow flow) : held_(std::move(flow)) {
#ifdef HORIZON_UWP_MCP
        if (horizon_uwp_mcp_scoped_mode()) {previous_=current;current=&held_;active_=true;}
#endif
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    ~Scope() {if(active_)current=previous_;}
private:
    Flow held_;
    Flow* previous_=nullptr;
    bool active_=false;
};
namespace compound {
class Owner {
public:
    Owner() = default;
    const void* get() const noexcept {return held_.get();}
    explicit operator bool() const noexcept {return !!held_;}
private:
    explicit Owner(std::shared_ptr<const void> held) : held_(std::move(held)) {}
    std::shared_ptr<const void> held_;
    friend Owner capture() noexcept;
    friend Owner adopt(const void*) noexcept;
    friend int push(const void*,void**) noexcept;
};
// Only stack/heap scopes own contexts; TLS has no loader-time destructor.
inline thread_local Owner* current=nullptr;
inline const void* borrow() noexcept {return current ? current->get() : nullptr;}
// Consume one owned ABI allocation on every outcome, including allocation
// failure. This does not authorize an effect; callers still check allowed().
inline Owner adopt(const void* owned) noexcept {
#ifdef HORIZON_UWP_MCP
    try {return owned ? Owner(std::shared_ptr<const void>(owned,horizon_uwp_mcp_continuation_release)) : Owner{};}
    catch (...) {return {};}
#else
    (void)owned;return {};
#endif
}
inline bool allowed(const Owner& owner,bool require_ui=false) noexcept {
#ifdef HORIZON_UWP_MCP
    return owner && (require_ui ? horizon_uwp_mcp_continuation_current_on_ui(owner.get()) :
        horizon_uwp_mcp_continuation_current(owner.get())) == 1;
#else
    (void)owner;(void)require_ui;return false;
#endif
}
inline Owner capture() noexcept {
#ifdef HORIZON_UWP_MCP
    try {
        // Rust retains the borrowed exact owner. There is deliberately no
        // preparation acquisition, principal lookup, or ambient grant fallback.
        const auto owned=horizon_uwp_mcp_continuation_capture();
        return adopt(owned);
    } catch (...) {return {};}
#else
    return {};
#endif
}
#ifdef HORIZON_UWP_MCP
inline int push(const void* owned,void** previous) noexcept {
    try {
        Owner incoming(std::shared_ptr<const void>(owned,horizon_uwp_mcp_continuation_release));
        if (!previous || !allowed(incoming)) return -1;
        auto slot=std::unique_ptr<Owner>(new Owner(std::move(incoming)));
        *previous=current;current=slot.release();return 1;
    } catch (...) {return -1;}
}
// Same-thread LIFO pair with the successful push; consumes only its heap node.
inline void pop(void* previous) noexcept {
    auto owned=current;current=static_cast<Owner*>(previous);delete owned;
}
#endif
class Scope {
public:
    explicit Scope(Owner owner,bool active=true) : held_(std::move(owner)),previous_(current),active_(active) {if(active_)current=&held_;}
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
    ~Scope() {if(active_)current=previous_;}
private:
    Owner held_;
    Owner* previous_;
    bool active_;
};
struct OptionalOwner {
    Owner owner;
    bool required=false;
};
[[noreturn]] inline void cancelled() {
#ifdef HORIZON_UWP_MCP
    // PPL cancellation stays cancellation through typed task chains; ordinary
    // exceptions in an ignored final task would trigger its unobserved handler.
    Concurrency::cancel_current_task();
#else
    throw std::runtime_error("Play continuation was cancelled");
#endif
}
inline OptionalOwner optional_owner() {
#ifdef HORIZON_UWP_MCP
    if(horizon_uwp_mcp_play_handoff_enabled() && borrow()) {
        auto owner=capture();
        if(!allowed(owner))cancelled();
        return {owner,true};
    }
#endif
    return {};
}
template<class T> struct Antecedent {static void drain(T&) {}};
template<class T> struct Antecedent<Concurrency::task<T>> {
    static void drain(Concurrency::task<T>& task) {try{task.get();}catch(...) {}}
};
}

template<class Arg,class Action> auto work(Action action) {
    const auto flow=capture();
    const auto exact=compound::optional_owner();
    return [flow,exact,action](Arg argument) { Scope scope(flow);compound::Scope authority(exact.owner,exact.required);
        if (allowed(flow) && (!exact.required || compound::allowed(exact.owner))) action(argument); };
}
template<class Action> auto ui(Action action) {
    const auto flow=capture();
    const auto exact=compound::optional_owner();
    return [flow,exact,action]() { Scope scope(flow);compound::Scope authority(exact.owner,exact.required);
        if (allowed(flow) && (!exact.required || compound::allowed(exact.owner,true))) action(); };
}
// These continue already-admitted asynchronous work, retaining its actual
// owner through completion. Unlike new worker/UI admission, close does not
// skip antecedent get()/cleanup or break a task chain's return type.
// An explicit dormant Play context additionally blocks continuation effects
// after revocation, observing task antecedents before propagating cancellation.
template<class Arg,class Action> auto continuation(Action action) {
    const auto flow=capture();
    const auto exact=compound::optional_owner();
    return [flow,exact,action](Arg argument)->decltype(action(argument)) {
        Scope scope(flow);
        compound::Scope authority(exact.owner,exact.required);
        if(exact.required && !compound::allowed(exact.owner)) {
            compound::Antecedent<Arg>::drain(argument);
            compound::cancelled();
        }
        return action(argument);
    };
}
template<class Action> auto continuation_void(Action action) {
    const auto flow=capture();
    const auto exact=compound::optional_owner();
    return [flow,exact,action]()->decltype(action()) {
        Scope scope(flow);
        compound::Scope authority(exact.owner,exact.required);
        if(exact.required && !compound::allowed(exact.owner))compound::cancelled();
        return action();
    };
}
class AsyncSetup {
public:
    explicit AsyncSetup(bool active=true) noexcept : active_(active) {}
    void committed() noexcept {committed_=true;}
    ~AsyncSetup() noexcept {
#ifdef HORIZON_UWP_MCP
        // If an operation was issued but continuation registration failed, its
        // lifetime is uncertain. Do not ever acknowledge destructive quiescence.
        if (active_ && !committed_ && horizon_uwp_mcp_scoped_mode()) horizon_uwp_mcp_preparation_fail();
#endif
    }
private:
    bool committed_=false;
    bool active_=true;
};
template<class T> Concurrency::task<T> retain_task(Concurrency::task<T> task,Flow flow) {
    const auto exact=compound::optional_owner();
    return task.then([flow,exact](Concurrency::task<T> completed)->T {
        Scope scope(flow);compound::Scope authority(exact.owner,exact.required);return completed.get();
    });
}
template<class Action> auto setup(Action action)->decltype(action()) {
#ifdef HORIZON_UWP_MCP
    if (horizon_uwp_mcp_scoped_mode()) {
        const auto flow=capture();
        if (!flow) throw std::runtime_error("Preparation is closed");
        Scope scope(flow); AsyncSetup registration;
        auto result=retain_task(action(),flow);
        registration.committed(); return result;
    }
#endif
    return action();
}

// Dormant exact-client bridge. Existing preparation-only helpers above never
// confer this authority, and no production action uses these helpers yet.
namespace compound {
// This guard must die before the original compound Scope. A failed allocation
// or reservation is known not issued; after issuing(), even a throwing external
// registration may already have escaped. Only the first case can retire the
// exact prepared selection. Every failure remains closed, including a refused
// or contended discard; no destructor result acknowledges quiescence.
class PreparedRegistration {
public:
    PreparedRegistration(Flow preparation,Owner owner,bool active=true) noexcept
        : preparation_(std::move(preparation)),owner_(std::move(owner)),failure_(active),active_(active) {}
    PreparedRegistration(const PreparedRegistration&)=delete;
    PreparedRegistration& operator=(const PreparedRegistration&)=delete;
    ~PreparedRegistration() noexcept {
#ifdef HORIZON_UWP_MCP
        if(active_ && !committed_ && !possibly_issued_)
            (void)horizon_uwp_mcp_prepared_play_discard(preparation_.get(),owner_.get());
#endif
    }
    void issuing() noexcept {possibly_issued_=true;}
    void committed() noexcept {committed_=true;failure_.committed();}
private:
    Flow preparation_;
    Owner owner_;
    AsyncSetup failure_;
    bool active_,possibly_issued_=false,committed_=false;
};
inline Owner require_owner() {
    auto owner=capture();
    if (!allowed(owner)) throw std::runtime_error("Compound continuation is unavailable");
    return owner;
}
template<class Arg,class Action> auto work(Action action) {
    auto owner=require_owner();
    // Copies made by PPL/dispatch share this ONE bounded registration owner.
    // Its lifetime ends only when the final actual callback copy is destroyed.
    return [owner,action](Arg argument) {Scope scope(owner);if(allowed(owner))action(argument);};
}
template<class Action> auto ui(Action action) {
    auto owner=require_owner();
    return [owner,action]() {Scope scope(owner);if(allowed(owner,true))action();};
}
// Cleanup must run even after cancellation (notably antecedent get()). Any new
// effect inside cleanup requires allowed(capture()) or a guarded helper/setup.
template<class Arg,class Action> auto cleanup(Action action) {
    auto owner=require_owner();
    return [owner,action](Arg argument)->decltype(action(argument)) {Scope scope(owner);return action(argument);};
}
template<class T> Concurrency::task<T> retain_task(Concurrency::task<T> task,Owner owner) {
    return task.then([owner](Concurrency::task<T> completed)->T {Scope scope(owner);return completed.get();});
}
template<class Action> auto setup(Action action)->decltype(action()) {
    auto owner=require_owner();
    Scope scope(owner);AsyncSetup registration;
    // action may issue asynchronous work before registration throws. Preserve
    // the fail-closed barrier; never report quiescence from that uncertain path.
    auto result=retain_task(action(),owner);
    registration.committed();return result;
}
// Reserve both actual callback and completion-observer ownership before issue.
// Teardown may use these existing owners after revocation, without trying to
// admit a new effect or obtain fresh authority during cancellation.
struct OperationOwners {Owner callback,completion;};
inline OperationOwners reserve_operation() {return {require_owner(),require_owner()};}
template<class T> auto observe(Concurrency::task<T> task,Owner owner) {
    return task.then([owner](Concurrency::task<T> completed) {
        Scope scope(owner);
        try {completed.get();}
        catch (...) {
#ifdef HORIZON_UWP_MCP
            horizon_uwp_mcp_preparation_fail();
#endif
        }
    });
}
}
}
