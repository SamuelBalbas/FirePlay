#pragma once

#include "playout_clock.h"

#include <optional>

namespace fireplay {

constexpr int kDefaultStartupLeadMs = 190;
constexpr int kMaxStartupLeadMs = 400;

class AudioStartupLead {
public:
    void first_write(int64_t first_frame, int64_t at_ns) {
        if (write_ns_) return;
        frame_ = first_frame;
        write_ns_ = at_ns;
    }

    std::optional<int64_t> frame_to_measure(int64_t now_ns) const {
        return write_ns_ && !reported_ && now_ns - write_ns_ < 1800 * kMs
            ? std::optional<int64_t>{frame_} : std::nullopt;
    }

    std::optional<int> measure_ms(int64_t audible_ns) {
        reported_ = true;
        if (audible_ns < write_ns_) return std::nullopt;
        return static_cast<int>(std::clamp<int64_t>(
            (audible_ns - write_ns_ + kMs / 2) / kMs, 0, kMaxStartupLeadMs));
    }

private:
    int64_t frame_ = 0;
    int64_t write_ns_ = 0;
    bool reported_ = false;
};

} // namespace fireplay
