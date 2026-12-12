#include "video_idr_replay.h"

#include <cassert>
#include <cstdio>

int main() {
    fireplay::VideoIdrReplay replay;
    const uint8_t first[] = {0, 0, 0, 1, 0x65, 1};
    const uint8_t latest[] = {0, 0, 0, 1, 0x65, 2};
    int calls = 0;
    bool available = false;
    int64_t expected_pts = 33333;
    const auto enqueue = [&](const uint8_t *data, size_t size, int64_t pts) {
        ++calls;
        assert(size == sizeof(first) && pts == expected_pts);
        assert(data[5] == (expected_pts == 33333 ? 1 : 2));
        return available;
    };

    // The first IDR arrives while the Activity is still creating its Surface.
    replay.remember(first, sizeof(first), 33333);
    replay.codec_started();
    assert(!replay.before_frame(false, enqueue) && calls == 1);
    available = true;
    assert(replay.before_frame(false, enqueue) && calls == 2);
    assert(replay.before_frame(false, enqueue) && calls == 2);
    puts("Late Surface: cached IDR retains its PTS and is retried ahead of the next P-frame");

    replay.remember(latest, sizeof(latest), 99999);
    replay.codec_started();
    assert(replay.before_frame(true, enqueue) && calls == 2);
    replay.idr_submitted();
    assert(replay.before_frame(false, enqueue) && calls == 2);
    puts("Current IDR primes the decoder without a duplicate submission");

    expected_pts = 99999;
    replay.codec_started();
    assert(replay.before_frame(false, enqueue) && calls == 3);
    puts("Replacement Surface replays only the most recent IDR");

    replay.clear();
    replay.codec_started();
    assert(replay.before_frame(false, enqueue) && calls == 3);
    puts("Video end clears cached frames");

    replay.remember(latest, sizeof(latest), 99999);
    replay.clear();
    replay.codec_started();
    assert(replay.before_frame(false, enqueue) && calls == 3);
    puts("Codec change clears cached frames");
}
