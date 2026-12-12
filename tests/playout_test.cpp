#include "buffered_audio_io.h"
#include "compressed_queue.h"
#include "playout_clock.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <future>

namespace {

using namespace fireplay;
constexpr int64_t kWall = 900000 * kSecond;
constexpr int64_t kRemote = 2000 * kSecond;
constexpr int64_t kDelay = kSecond;
constexpr int64_t kFilmPeriod = 41708333;

MediaTime sample(int64_t at, int64_t arrival_jitter = 0, int64_t wall_step = 0, int64_t ntp_step = 0) {
    return {at + arrival_jitter, kWall + at + arrival_jitter + wall_step,
            kWall + at + wall_step + ntp_step, kRemote + at};
}

void check_clock() {
    PlayoutClock clock;
    auto first = clock.map({900 * kMs, kWall, 0, 0}, kDelay, kFilmPeriod);
    auto second = clock.map(sample(950 * kMs), kDelay, kFilmPeriod);
    assert(first.at == 1900 * kMs && second.at == 1950 * kMs);
    auto isolated = clock.map({980 * kMs, kWall, 0, 0}, kDelay, kFilmPeriod);
    assert(isolated.at == second.at + kFilmPeriod);
    auto continued = clock.map(sample(1020 * kMs, 45 * kMs), kDelay, kFilmPeriod);
    assert(continued.at == 2020 * kMs);
    puts("Clock: startup and isolated zero stamps preserve a monotonic timeline; jitter is not replayed");

    auto small = clock.map(sample(1060 * kMs, 0, 0, 70 * kMs), kDelay, kFilmPeriod);
    assert(!small.reanchored && small.at == 2060 * kMs + kClockStep);
    auto stepped_wall = sample(1100 * kMs, 0, 3 * kSecond, -3 * kSecond);
    auto wall = clock.map(stepped_wall, kDelay, kFilmPeriod);
    assert(wall.reanchored && wall.at > small.at && wall.at < 2110 * kMs);
    auto resync = clock.map(sample(1140 * kMs, 0, 3 * kSecond), kDelay, kFilmPeriod);
    assert(resync.reanchored && resync.at >= wall.at && resync.at < 2150 * kMs);
    auto big = clock.map(sample(1180 * kMs, 0, 3 * kSecond, 800 * kMs), kDelay, kFilmPeriod);
    assert(big.reanchored && big.at == 2180 * kMs);
    auto unordered = clock.map(sample(1160 * kMs, 100 * kMs, 3 * kSecond), kDelay, kFilmPeriod);
    assert(unordered.unordered && unordered.at > big.at);
    puts("Clock: gradual NTP correction, realtime step, large offset reanchor and reordered stamp");

    AudioFollower follow;
    int64_t previous = 0;
    for (int frame = 0; frame < 100; ++frame) {
        const auto correction = follow.step(true, 20 * kMs + frame * 10000);
        assert(correction >= previous && correction - previous <= kClockStep);
        previous = correction;
    }
    assert(previous == 20990000);
    assert(follow.step(false, 0) == previous - kClockStep);
    puts("Audio: monotonic follower catches gradual DAC drift without a step above 0.5 ms");
}

void check_cadence(int hz) {
    VideoCadence cadence;
    const int64_t tick = kSecond / hz;
    int64_t marked_error = 0, regularized_error = 0;
    int64_t previous_marked = 0, previous_target = 0;
    int64_t phase_minimum = 0, phase_maximum = 0;
    for (int frame = 0; frame < 960; ++frame) {
        const int64_t stamp = ((kSecond + frame * kFilmPeriod) / tick) * tick;
        const int64_t marked = stamp + kDelay;
        // Equivalent to changing presentation mode at the end of 20 s.
        const bool regularized = frame >= 480;
        const int64_t target = cadence.target(stamp, marked, regularized);
        if (!regularized) assert(target == marked);
        if (frame == 480) assert(std::abs(target - marked) <= 25 * kMs && target > previous_target);
        if (frame > 500) {
            marked_error += std::abs(marked - previous_marked - kFilmPeriod);
            regularized_error += std::abs(target - previous_target - kFilmPeriod);
            phase_minimum = std::min(phase_minimum, target - marked);
            phase_maximum = std::max(phase_maximum, target - marked);
        }
        previous_marked = marked;
        previous_target = target;
    }
    assert(regularized_error < marked_error / 4);
    assert(phase_minimum >= -25 * kMs && phase_maximum <= 25 * kMs);
    const auto vfr = previous_marked + 150 * kMs;
    assert(cadence.target(vfr - kDelay, vfr, true) == vfr);
    std::printf("Cadence: 23.976 fps captured at %d Hz, interval error %lld -> %lld us, bounded phase; VFR fallback\n",
                hz, static_cast<long long>(marked_error / 459 / 1000),
                static_cast<long long>(regularized_error / 459 / 1000));
}

void check_queues() {
    using namespace std::chrono_literals;
    const uint8_t bytes[] = {1, 2, 3};
    CompressedQueue queue(4000 * kMs, 3, true);
    queue.start();
    assert(queue.push(bytes, 3, sample(kSecond), kSecond, 0).accepted);
    std::promise<void> entered;
    std::promise<CompressedQueue::PushResult> result;
    std::thread producer([&] {
        entered.set_value();
        result.set_value(queue.push(bytes, 3, sample(2 * kSecond), 2 * kSecond, 0));
    });
    entered.get_future().wait();
    auto pending = result.get_future();
    assert(pending.wait_for(30ms) == std::future_status::timeout);
    const auto began = std::chrono::steady_clock::now();
    assert(queue.stop() == 1);
    assert(pending.wait_for(250ms) == std::future_status::ready);
    producer.join();
    const auto stopped = pending.get();
    assert(stopped.waited && !stopped.accepted && std::chrono::steady_clock::now() - began < 250ms);
    assert(!queue.push(bytes, 3, sample(3 * kSecond), 3 * kSecond, 0).accepted);
    queue.start();
    const uint8_t larger[] = {4, 5, 6, 7};
    assert(queue.push(larger, 4, sample(4 * kSecond), 4 * kSecond, 0).accepted);
    CompressedUnit pulled;
    assert(queue.take(pulled, [] { return 3750 * kMs; }, [] { return 250 * kMs; }));
    assert(pulled.bytes.size() == 4 && queue.depth().bytes == 0);
    puts("Video queue: backpressure, one oversized unit when empty, timed intake, cancellation and join <250 ms");

    CompressedQueue audio(4 * kSecond, 100, false);
    audio.start();
    assert(audio.push(bytes, 3, sample(kSecond), kSecond, 8).accepted);
    const auto overflow = audio.push(bytes, 3, sample(6 * kSecond), 6 * kSecond, 8);
    assert(overflow.accepted && !overflow.waited && overflow.discarded == 1);
    assert(audio.take(pulled, [] { return 6 * kSecond; }, [] { return int64_t{0}; }));
    assert(pulled.time.arrival == 6 * kSecond);
    puts("Audio queue: never blocks UDP and discards the oldest unit on overflow");
}

void check_buffered_audio() {
    constexpr int64_t try_again = -1;
    unsigned dequeues = 0, waits = 0;
    bool active = true;
    const auto available = buffered_audio_input(try_again, [&] {
        return ++dequeues <= 2 ? try_again : int64_t{3};
    }, [&] { return active; }, [&] { ++waits; });
    assert(available == 3 && waits == 2 && dequeues == 3);
    const auto error = buffered_audio_input(try_again, [&] { ++dequeues; return -7; },
                                            [&] { return active; }, [&] { ++waits; });
    assert(error == -7 && waits == 2 && dequeues == 4);
    const auto cancelled = buffered_audio_input(try_again, [&] { ++dequeues; return try_again; },
        [&] { return active; }, [&] { ++waits; active = false; });
    assert(!cancelled && waits == 3 && dequeues == 5);
    puts("Buffered AAC: input timeout retries the same unit, other errors exit, cancellation stops waiting");

    active = true;
    int calls = 0, empty_writes = 0;
    const int written = write_buffered_pcm(10, [&](int offset, int remaining) {
        ++calls;
        if (calls == 1) { assert(offset == 0 && remaining == 10); return 4; }
        assert(offset == 4 && remaining == 6);
        return calls == 2 ? 0 : remaining;
    }, [&] { return active; }, [&] { ++empty_writes; return active; });
    assert(written == 10 && calls == 3 && empty_writes == 1);
    const auto stopped = write_buffered_pcm(10, [](int offset, int remaining) {
        assert(offset == 0 && remaining == 10);
        return 0;
    }, [&] { return active; }, [&] {
        if (++empty_writes == 4) active = false;
        return active;
    });
    assert(stopped == 0 && empty_writes == 4);
    const auto failure = write_buffered_pcm(10, [](int offset, int) {
        return offset == 0 ? 2 : -1;
    }, [] { return true; }, [] { assert(false); return false; });
    assert(failure == 2);
    puts("Buffered PCM: partial writes advance the frame offset; repeated zero writes and errors exit cleanly");
}

} // namespace

int main() {
    check_clock();
    check_cadence(30);
    check_cadence(60);
    check_queues();
    check_buffered_audio();
}
