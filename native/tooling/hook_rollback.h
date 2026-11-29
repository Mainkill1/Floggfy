#pragma once

#include <atomic>

namespace hooks {
enum class OptionalPreparation { Ready,Unavailable,UnsafeRollback };
template<class Create,class Queue,class Remove>
OptionalPreparation PrepareOptional(Create create,Queue queue,Remove remove) {
    if(!create())return OptionalPreparation::Unavailable;
    if(queue())return OptionalPreparation::Ready;
    return remove()?OptionalPreparation::Unavailable:OptionalPreparation::UnsafeRollback;
}

struct RollbackStatus {
    bool disabled = true;
    bool removed = true;
    bool quiescent = true;

    void ObserveDisable(bool safe) noexcept { disabled = disabled && safe; }
    void ObserveRemove(bool safe) noexcept { removed = removed && safe; }
    void ObserveQuiescence(bool safe) noexcept { quiescent = quiescent && safe; }
    bool CanRelease() const noexcept { return disabled && removed && quiescent; }
};

template<class Disable,class Quiesce,class Remove>
bool RollbackPair(Disable disable,Quiesce quiesce,Remove remove) {
    RollbackStatus result;
    result.ObserveDisable(disable(0));
    result.ObserveDisable(disable(1));
    result.ObserveQuiescence(quiesce());
    if(result.disabled&&result.quiescent) {
        result.ObserveRemove(remove(0));
        result.ObserveRemove(remove(1));
    } else result.ObserveRemove(false);
    return result.CanRelease();
}

class CallbackCounter {
public:
    class Guard {
    public:
        explicit Guard(CallbackCounter& owner) noexcept : owner_(owner) {
            owner_.active_.fetch_add(1, std::memory_order_acq_rel);
        }
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        ~Guard() { owner_.active_.fetch_sub(1, std::memory_order_acq_rel); }
    private:
        CallbackCounter& owner_;
    };

    Guard Enter() noexcept { return Guard(*this); }
    unsigned Active() const noexcept { return active_.load(std::memory_order_acquire); }

private:
    std::atomic<unsigned> active_{0};
};

} // namespace hooks
