#pragma once

#include "playout_clock.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <vector>

namespace fireplay {

struct CompressedUnit {
    std::vector<uint8_t> bytes;
    MediaTime time;
    int64_t deadline;
    int codec;
};

struct QueueDepth {
    size_t bytes;
    int64_t span_ns;
};

class CompressedQueue {
public:
    struct PushResult { bool accepted; unsigned discarded; bool waited; };

    CompressedQueue(int64_t max_span_ns, size_t max_bytes, bool backpressure)
        : max_span_ns_(max_span_ns), max_bytes_(max_bytes), backpressure_(backpressure) {}

    void start() {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = true;
    }

    size_t stop() {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto count = queue_.size();
        active_ = false;
        queue_.clear();
        bytes_ = 0;
        changed_.notify_all();
        return count;
    }

    PushResult push(const uint8_t *data, size_t size, MediaTime time, int64_t deadline, int codec) {
        std::unique_lock<std::mutex> lock(mutex_);
        PushResult result{};
        while (active_ && full(size, time.arrival)) {
            if (backpressure_) {
                result.waited = true;
                changed_.wait(lock);
            } else {
                pop_front();
                ++result.discarded;
            }
        }
        if (!active_) return result;
        queue_.push_back({std::vector<uint8_t>(data, data + size), time, deadline, codec});
        bytes_ += size;
        changed_.notify_all();
        result.accepted = true;
        return result;
    }

    template <class Now, class Lead>
    bool take(CompressedUnit &unit, Now now, Lead lead) {
        std::unique_lock<std::mutex> lock(mutex_);
        while (active_) {
            if (queue_.empty()) {
                changed_.wait(lock);
                continue;
            }
            const auto &front = queue_.front();
            const auto wait_ns = front.deadline - lead() - now();
            if (wait_ns > 0) {
                changed_.wait_for(lock, std::chrono::nanoseconds(wait_ns));
                continue;
            }
            const size_t size = front.bytes.size();
            unit = std::move(queue_.front());
            bytes_ -= size;
            queue_.pop_front();
            changed_.notify_all();
            return true;
        }
        return false;
    }

    QueueDepth depth() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return {bytes_, queue_.empty() ? 0 : queue_.back().time.arrival - queue_.front().time.arrival};
    }

private:
    bool full(size_t size, int64_t now) const {
        return !queue_.empty() &&
               (bytes_ >= max_bytes_ || size > max_bytes_ - bytes_ ||
                now - queue_.front().time.arrival > max_span_ns_);
    }

    void pop_front() {
        bytes_ -= queue_.front().bytes.size();
        queue_.pop_front();
    }

    const int64_t max_span_ns_;
    const size_t max_bytes_;
    const bool backpressure_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<CompressedUnit> queue_;
    size_t bytes_ = 0;
    bool active_ = false;
};

} // namespace fireplay
