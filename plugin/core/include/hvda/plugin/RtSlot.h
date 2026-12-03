#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace hvda::plugin
{
/// One immutable-ish object published to the audio thread and replaced by writers.
///
/// Readers (any thread, including the audio thread) bracket their use with acquire(): two atomic RMWs
/// on a reader count, no locks, no allocation. Writers publish() a replacement with one seq_cst pointer
/// exchange; the old object is parked on a retired list and destroyed by reclaim() only after a moment
/// at which the reader count was observed to be zero AFTER the exchange (the same argument as
/// RenderCache: every reader that could hold the old pointer incremented the count before the exchange
/// in the seq_cst total order, so a later zero means it has finished). The audio thread never frees.
///
/// reclaim() destroys retired objects outside the internal lock; call it from a non-audio thread.
template <class T>
class RtSlot
{
public:
    RtSlot() = default;
    ~RtSlot() { delete cur_.load(); } ///< the owner guarantees no reader is active
    RtSlot(const RtSlot&) = delete;
    RtSlot& operator=(const RtSlot&) = delete;

    class Guard
    {
    public:
        explicit Guard(const RtSlot& s) noexcept : slot_(&s)
        {
            slot_->readers_.fetch_add(1);
            ptr_ = slot_->cur_.load();
        }
        ~Guard()
        {
            if (slot_ != nullptr)
                slot_->readers_.fetch_sub(1);
        }
        Guard(Guard&& o) noexcept : slot_(o.slot_), ptr_(o.ptr_) { o.slot_ = nullptr; }
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        Guard& operator=(Guard&&) = delete;

        T* get() const noexcept { return ptr_; }
        T* operator->() const noexcept { return ptr_; }
        explicit operator bool() const noexcept { return ptr_ != nullptr; }

    private:
        const RtSlot* slot_;
        T* ptr_ = nullptr;
    };

    /// Pins the current object (possibly null) for the guard's lifetime.
    Guard acquire() const noexcept { return Guard(*this); }

    /// Replaces the current object (null allowed). Never call from the audio thread.
    void publish(std::unique_ptr<T> next)
    {
        std::lock_guard<std::mutex> lk(mu_);
        retired_.reserve(retired_.size() + 1);
        T* old = cur_.exchange(next.release());
        if (old != nullptr)
            retired_.emplace_back(old);
    }

    /// The current object for a writer that serialises all publish() calls itself: valid until its
    /// next publish (reclaim() never frees the current object).
    T* peek() const noexcept { return cur_.load(); }

    /// Destroys retired objects no reader can still hold (no-op while a read is in flight).
    void reclaim()
    {
        std::vector<std::unique_ptr<T>> doomed;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (readers_.load() == 0)
                doomed.swap(retired_);
        }
        // destroyed here, outside the lock
    }

    size_t retiredCount() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return retired_.size();
    }

private:
    mutable std::atomic<int> readers_{0};
    std::atomic<T*> cur_{nullptr};
    mutable std::mutex mu_;
    std::vector<std::unique_ptr<T>> retired_;
};
} // namespace hvda::plugin
