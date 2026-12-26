#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <utility>
#include <windows.h>
#include <objbase.h>

namespace ippview {

struct WorkerStatus {
    std::uint64_t exceptions{};
    std::uint64_t allocationFailures{};
    std::uint64_t notificationFailures{};
    bool completed{};
};

template<class Request, class Result>
class LatestWorker {
public:
    template<class Work>
    LatestWorker(HWND window, UINT ready, Work work)
        : window_(window), ready_(ready), thread_([this, work = std::move(work)](std::stop_token stop) mutable {
            struct Apartment {
                HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
            } apartment;
            auto run = std::move(work);
            while (auto request = next(stop)) {
                // Keep the original empty-result fallback. Cancellation is distinct
                // from a task throwing, even if that task has since been superseded.
                Result result;
                Failure failure = Failure::None;
                try {
                    result = run(*request, generation_);
                } catch (const std::bad_alloc&) {
                    result = {};
                    failure = Failure::Allocation;
                } catch (...) {
                    result = {};
                    failure = Failure::Other;
                }
                publish(stop, std::move(*request), std::move(result), failure);
            }
        }) {}

    ~LatestWorker() {
        thread_.request_stop();
        cancel();
    }

    // Binding and publication share the lock. Exactly the later one posts.
    void bindWindow(HWND window) {
        std::scoped_lock lock(mutex_);
        if (window_) return;
        window_ = window;
        if (completed_) notifyLocked();
    }

    void submit(Request request) {
        {
            std::scoped_lock lock(mutex_);
            request.generation = ++generation_;
            pending_ = std::move(request);
            completed_.reset();
        }
        changed_.notify_one();
    }

    void cancel() {
        std::scoped_lock lock(mutex_);
        ++generation_;
        pending_.reset();
        completed_.reset();
    }

    std::uint64_t generation() const { return generation_.load(std::memory_order_relaxed); }
    unsigned pendingDepth() {
        std::scoped_lock lock(mutex_);
        return pending_.has_value();
    }
    std::uint64_t discardedResults() const { return discarded_.load(std::memory_order_relaxed); }

    [[nodiscard]] WorkerStatus status() {
        std::scoped_lock lock(mutex_);
        return {exceptions_, allocationFailures_, notificationFailures_, completed_.has_value()};
    }

    [[nodiscard]] bool missedNotification() {
        std::scoped_lock lock(mutex_);
        return completed_.has_value() && notificationMissed_;
    }

    std::optional<std::pair<Request, Result>> take() {
        std::scoped_lock lock(mutex_);
        return std::exchange(completed_, std::nullopt);
    }

private:
    enum class Failure { None, Allocation, Other };

    std::optional<Request> next(const std::stop_token& stop) {
        std::unique_lock lock(mutex_);
        changed_.wait(lock, stop, [this] { return pending_.has_value(); });
        if (stop.stop_requested()) return {};
        return std::exchange(pending_, std::nullopt);
    }

    void publish(const std::stop_token& stop, Request&& request, Result&& result, Failure failure) {
        std::scoped_lock lock(mutex_);
        if (failure != Failure::None) ++exceptions_;
        if (failure == Failure::Allocation) ++allocationFailures_;
        if (stop.stop_requested() || generation_.load() != request.generation) {
            ++discarded_;
            return;
        }
        completed_.emplace(std::move(request), std::move(result));
        notifyLocked();
    }

    void notifyLocked() {
        // Keep the completion available to take() if the message queue is unavailable.
        notificationMissed_ = window_ && !PostMessageW(window_, ready_, 0, 0);
        if (notificationMissed_) ++notificationFailures_;
    }

    std::atomic<std::uint64_t> generation_{};
    std::atomic<std::uint64_t> discarded_{};
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::optional<Request> pending_;
    std::optional<std::pair<Request, Result>> completed_;
    std::uint64_t exceptions_{}, allocationFailures_{}, notificationFailures_{};
    bool notificationMissed_{};
    HWND window_{};
    UINT ready_{};
    // Last member: joins before the queue, counters and mutex are destroyed.
    std::jthread thread_;
};

} // namespace ippview
