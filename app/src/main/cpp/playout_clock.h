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
        const bool unordered = valid && last_remote_ && t.remote < last_remote_;
        const bool repeated = valid && last_remote_ && t.remote == last_remote_;
        bool jump = false;
        int64_t at = t.arrival + delay;
        if (valid && !unordered && !repeated) {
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
        } else if (repeated) {
            at = last_at_;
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

class AudioFollower {
public:
    int64_t step(bool valid, int64_t audible_error) {
        const int64_t wanted = valid ? std::clamp(audible_error, -kClockJump, kClockJump) : 0;
        const auto difference = wanted - correction_;
        if (valid && !seen_audio_) {
            seen_audio_ = true;
            catching_up_ = std::abs(difference) > 40 * kMs;
        }
        if (valid && std::abs(difference) <= 40 * kMs) catching_up_ = false;
        const auto step = valid && catching_up_ ? 4 * kMs : kClockStep;
        correction_ += std::clamp(difference, -step, step);
        return correction_;
    }

private:
    int64_t correction_ = 0;
    bool seen_audio_ = false;
    bool catching_up_ = false;
};

} // namespace fireplay
