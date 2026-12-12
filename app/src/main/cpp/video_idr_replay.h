#pragma once

#include "mirror_packet_limits.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace fireplay {

class VideoIdrReplay {
public:
    void remember(const uint8_t *data, size_t size, int64_t pts_us) {
        if (!data || size == 0 || size > MIRROR_MAX_ACCESS_UNIT) {
            clear();
            return;
        }
        unit_.assign(data, data + size);
        pts_us_ = pts_us;
        pending_ = true;
    }

    void codec_started() { pending_ = !unit_.empty(); }
    void idr_submitted() { pending_ = false; }

    template <class Enqueue>
    bool before_frame(bool current_is_idr, Enqueue enqueue) {
        if (!pending_ || current_is_idr) return true;
        if (!enqueue(unit_.data(), unit_.size(), pts_us_)) return false;
        pending_ = false;
        return true;
    }

    void clear() {
        std::vector<uint8_t>().swap(unit_);
        pending_ = false;
    }

private:
    std::vector<uint8_t> unit_;
    int64_t pts_us_ = 0;
    bool pending_ = false;
};

} // namespace fireplay
