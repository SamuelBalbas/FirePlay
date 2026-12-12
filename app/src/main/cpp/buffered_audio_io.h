#pragma once

#include <cstdint>
#include <optional>

namespace fireplay {

template <class Dequeue, class Active, class RecordWait>
std::optional<int64_t> buffered_audio_input(int64_t try_again, Dequeue dequeue, Active active,
                                             RecordWait record_wait) {
    while (active()) {
        const auto result = dequeue();
        if (result != try_again) return result;
        record_wait();
    }
    return std::nullopt;
}

template <class Write, class Active, class WaitForProgress>
int write_buffered_pcm(int frames, Write write, Active active, WaitForProgress wait) {
    int total = 0;
    while (total < frames && active()) {
        const auto written = write(total, frames - total);
        if (written < 0 || (written == 0 && !wait())) break;
        total += written;
    }
    return total;
}

} // namespace fireplay
