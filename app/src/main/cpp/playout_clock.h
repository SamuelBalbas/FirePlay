#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iterator>

namespace fireplay {

constexpr int64_t kMs = 1000000;
constexpr int64_t kSecond = 1000 * kMs;
constexpr int64_t kClockStep = 500000;
constexpr int64_t kClockJump = 500 * kMs;

struct MediaTime {
    int64_t arrival;
    int64_t realtime;
    int64_t local;
    int64_t remote;
};

struct Deadline {
    int64_t at;
    bool reanchored;
    bool unordered;
};

// Each stream measures the same remote-to-monotonic mapping. Keep its own
// continuity state so that the UDP and TCP arrival orders cannot fight.
class PlayoutClock {
public:
    Deadline map(MediaTime t, int64_t delay, int64_t nominal_step) {
        const bool valid = t.remote > 0 && t.local > 0;
        const bool unordered = valid && last_remote_ && t.remote <= last_remote_;
        bool jump = false;
        int64_t at = t.arrival + delay;
        if (valid && !unordered) {
            const auto realtime_offset = t.realtime - t.arrival;
            const auto observed = t.local - t.remote - realtime_offset;
            if (!anchored_) {
                offset_ = observed;
                if (std::llabs(t.local - t.realtime) > kClockJump) {
                    offset_ = t.arrival - t.remote;
                    wall_bias_ = offset_ - observed;
                    jump = true;
                }
                anchored_ = true;
            } else if (std::llabs(observed - observed_) > kClockJump) {
                // On an NTP correction use the newly converted mark. On a
                // wall-clock step keep the preceding monotonic mapping until
                // the sender conversion is coherent with the new wall time.
                jump = true;
                if (std::llabs(realtime_offset - realtime_offset_) > kClockJump) {
                    wall_bias_ += observed_ - observed;
                } else if (wall_bias_ && std::llabs(observed - offset_) < kClockJump) {
                    wall_bias_ = 0;
                } else {
                    offset_ = observed + wall_bias_;
                }
            }
            const auto desired = observed + wall_bias_;
            offset_ += std::clamp(desired - offset_, -kClockStep, kClockStep);
            at = t.remote + offset_ + delay;
            if (jump && std::llabs(at - t.arrival - delay) > kClockJump) {
                offset_ = t.arrival - t.remote;
                wall_bias_ = offset_ - observed;
                at = t.arrival + delay;
            }
            observed_ = observed;
            realtime_offset_ = realtime_offset;
            last_remote_ = t.remote;
        } else if (last_at_) {
            const auto elapsed = t.arrival - last_arrival_;
            at = last_at_ + (elapsed > kClockJump ? elapsed : nominal_step);
        }
        if (last_at_) at = std::max(last_at_ + kMs, at);
        last_at_ = at;
        last_arrival_ = t.arrival;
        return {at, jump, unordered};
    }

    void reset() { *this = {}; }

private:
    int64_t offset_ = 0;
    int64_t observed_ = 0;
    int64_t realtime_offset_ = 0;
    int64_t wall_bias_ = 0;
    int64_t last_remote_ = 0;
    int64_t last_at_ = 0;
    int64_t last_arrival_ = 0;
    bool anchored_ = false;
};

// The fit is relative to timestamps, so dropped/repeated source images or
// sustained VFR cannot push video farther and farther away from audio.
class VideoCadence {
public:
    int64_t target(int64_t source, int64_t marked, bool regularized) {
        if (source <= 0 || (last_source_ && (source <= last_source_ || source - last_source_ > 90 * kMs))) {
            reset();
        }
        last_source_ = source;
        if (source <= 0) return marked;
        history_[cursor_] = source;
        cursor_ = (cursor_ + 1) % history_.size();
        count_ = std::min(count_ + 1, history_.size());
        int64_t period = count_ == history_.size() ? fit_period() : 0;
        if (!regularized || !period) {
            last_target_ = marked;
            phase_error_ = 0;
            return marked;
        }
        // The fit is bounded to one capture tick and gently nudged towards
        // the source clock, which limits long-run drift across A/B switches.
        const auto predicted = last_target_ ? last_target_ + period : marked;
        const auto target = std::clamp(predicted - std::clamp(phase_error_ / 16, -kClockStep, kClockStep),
                                       marked - 25 * kMs, marked + 25 * kMs);
        phase_error_ = (phase_error_ * 15 + target - marked) / 16;
        last_target_ = target;
        return target;
    }

    void reset() { *this = {}; }

private:
    int64_t fit_period() const {
        const auto first = history_[cursor_];
        const auto last = history_[(cursor_ + history_.size() - 1) % history_.size()];
        const auto mean = (last - first) / static_cast<int64_t>(history_.size() - 1);
        // Use the nearest common playback rate. 23.976 is preferred for the
        // 24 fps family, whose exact rate cannot be resolved over this window.
        constexpr int64_t periods[] = {41708333, 40000000, 33366667, 20000000, 16683333};
        const int64_t *period = std::min_element(std::begin(periods), std::end(periods),
            [mean](int64_t a, int64_t b) { return std::llabs(a - mean) < std::llabs(b - mean); });
        if (std::llabs(*period - mean) > 1600000) return 0;
        int64_t min_residual = 0, max_residual = 0;
        for (size_t i = 1; i < history_.size(); ++i) {
            const auto residual = history_[(cursor_ + i) % history_.size()] - first -
                                  static_cast<int64_t>(i) * *period;
            min_residual = std::min(min_residual, residual);
            max_residual = std::max(max_residual, residual);
        }
        return max_residual - min_residual <= 38 * kMs ? *period : 0;
    }

    std::array<int64_t, 49> history_{};
    size_t cursor_ = 0;
    size_t count_ = 0;
    int64_t last_source_ = 0;
    int64_t last_target_ = 0;
    int64_t phase_error_ = 0;
};

class AudioFollower {
public:
    int64_t step(bool valid, int64_t audible_error) {
        const int64_t wanted = valid ? std::clamp(audible_error, -kClockJump, kClockJump) : 0;
        correction_ += std::clamp(wanted - correction_, -kClockStep, kClockStep);
        return correction_;
    }

private:
    int64_t correction_ = 0;
};

} // namespace fireplay
