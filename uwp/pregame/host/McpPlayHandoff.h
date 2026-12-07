#pragma once
#include "McpPreparationFlow.h"
#include <atomic>
#include <cstdint>
#include <limits>
#include <utility>

// Caller serializes every method with the existing short prompt-choice mutex.
// No authority or jobs lock is held while invoking a Rust admission callback.
// One prompt, one choice, one owning transfer. No remote route enables it yet.
class McpPlayHandoff {
public:
    using Flow=horizon_mcp_preparation::Flow;
    // Construct before attempting a prompt lock. Never destroy an owned token
    // under that lock, including rejection and reset/cancel paths.
    class Owned {
    public:
        const void* value=nullptr;
        explicit Owned(const void* owned=nullptr) noexcept : value(owned) {}
        Owned(const Owned&)=delete;
        Owned& operator=(const Owned&)=delete;
        Owned(Owned&& source) noexcept : value(source.release()) {}
        Owned& operator=(Owned&&)=delete;
        ~Owned() {
#ifdef HORIZON_UWP_MCP
            if(value)horizon_uwp_mcp_continuation_release(value);
#endif
        }
        const void* release() noexcept {auto owned=value;value=nullptr;return owned;}
        void swap(Owned& other) noexcept {std::swap(value,other.value);}
    };
    struct Retired {
        Flow preparation;
        Owned owner;
        Retired()=default;
        Retired(Flow preparation,Owned owner) noexcept : preparation(std::move(preparation)),owner(std::move(owner)) {}
        Retired(Retired&&)=default;
        Retired& operator=(Retired&&)=delete;
    };
    struct Mutation {
        int status;
        Retired retired;
        Mutation(int status,Retired retired={}) noexcept : status(status),retired(std::move(retired)) {}
        Mutation(Mutation&&)=default;
        Mutation& operator=(Mutation&&)=delete;
        operator int() const noexcept {return status;}
    };
    struct Prompt {Flow preparation;uint64_t generation=0;};
    // Hold each returned retired owner OUTSIDE the caller's critical section.
    // Mutation is deliberately nonassignable, encouraging an enclosing lambda
    // to return it after its lock guard has gone away.
    [[nodiscard]] Mutation reset(Flow preparation,unsigned prompt,bool menu) noexcept {
        auto retired=clear();
        if(sequence_==(std::numeric_limits<uint64_t>::max)())return {0,std::move(retired)};
        ++sequence_;prompt_=prompt;
        if(menu && preparation){preparation_=std::move(preparation);active_=true;}
        return {1,std::move(retired)};
    }
    void shown(unsigned prompt) noexcept {if(active_ && prompt==prompt_)shown_=true;}
    [[nodiscard]] Retired clear() noexcept {
        active_=false;shown_=false;consumed_=false;
        return {std::move(preparation_),std::move(token_)};
    }
    uint64_t generation(const void* preparation) const noexcept {return matches(preparation,sequence_) ? sequence_ : 0;}
    Prompt prompt() const noexcept {return active_ && shown_ && !consumed_ ? Prompt{preparation_,sequence_} : Prompt{};}
    // Owns token on EVERY result. The Rust check binds all three authorities to
    // this exact preparation Arc; caller's supplied prep pointer is insufficient.
    [[nodiscard]] Mutation publish(uint64_t generation,const void* preparation,Owned incoming,std::atomic<int>& choice) noexcept {
#ifdef HORIZON_UWP_MCP
        if(!matches(preparation,generation) || !shown_ || token_.value || !incoming.value ||
            horizon_uwp_mcp_continuation_current_on_ui(incoming.value)!=1 ||
            horizon_uwp_mcp_continuation_preparation_matches(incoming.value,preparation)!=1)
            return {-1,Retired{Flow{},std::move(incoming)}};
        int pending=0;
        if(!choice.compare_exchange_strong(pending,1,std::memory_order_acq_rel))return {-1,Retired{Flow{},std::move(incoming)}};
        token_.swap(incoming);return {1};
#else
        (void)generation;(void)preparation;(void)choice;return {-1,Retired{Flow{},std::move(incoming)}};
#endif
    }
    [[nodiscard]] Mutation publish(uint64_t generation,const void* preparation,const void* owned,std::atomic<int>& choice) noexcept {
        return publish(generation,preparation,Owned(owned),choice);
    }
    // 0 pending, 1 confirmed local, 2 exact compound transfer, -1 stale.
    // Outputs always clear before validation. Consumed/mismatched prompts can
    // never be reinterpreted as ordinary local choices by a caller.
    [[nodiscard]] Mutation take(const void* preparation,uint64_t generation,const std::atomic<int>& choice,int* selected,const void** owned) noexcept {
        if(selected)*selected=0;if(owned)*owned=nullptr;
        if(!selected || !owned || !matches(preparation,generation))return {-1};
        const auto value=choice.load(std::memory_order_acquire);
        if(!value)return {0};
        consumed_=true;
        if(token_.value) {
#ifdef HORIZON_UWP_MCP
            if(value!=1 || horizon_uwp_mcp_continuation_current(token_.value)!=1 ||
                horizon_uwp_mcp_continuation_preparation_matches(token_.value,preparation)!=1)return {-1,clear()};
#else
            return {-1,clear()};
#endif
            *selected=value;*owned=token_.release();return {2,clear()};
        }
        *selected=value;return {1,clear()};
    }
private:
    bool matches(const void* preparation,uint64_t generation) const noexcept {
        return active_ && !consumed_ && preparation && preparation_.get()==preparation && generation && generation==sequence_;
    }
    Flow preparation_;
    Owned token_;
    uint64_t sequence_=0;
    unsigned prompt_=0;
    bool active_=false,shown_=false,consumed_=false;
};
