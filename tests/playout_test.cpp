#include "audio_startup_lead.h"
#include "buffered_audio_io.h"
#include "compressed_queue.h"
#include "phase_cadence.h"
#include "playout_clock.h"
#ifdef FIREPLAY_COMPARE_BASELINE
#include "baseline_playout_clock.h"
#endif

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

void check_cadence() {
    const auto run_film = [](bool bursts) {
        PhaseCadence cadence;
        constexpr int64_t tick = 33333333;
        constexpr int n = 1200;
        std::array<bool, n> captured{};
        for (int frame = 0; frame * kFilmPeriod / tick < n - 2; ++frame) {
            captured[(frame * kFilmPeriod + tick - 1) / tick] = true;
        }
#ifdef FIREPLAY_COMPARE_BASELINE
        const auto first_content = captured;
        fireplay_baseline::VideoCadence baseline;
        int content_intervals = 0, baseline_in_range = 0, beta_in_range = 0;
        int64_t last_baseline_content = 0, last_beta_content = 0;
        int64_t baseline_max_shift = 0, beta_max_shift = 0;
#endif
        uint32_t random = 51543;
        for (int chosen = 35; chosen < n;) {
            while (chosen < n && captured[chosen]) ++chosen;
            if (chosen < n) captured[chosen] = true;
            random = random * 1664525u + 1013904223u;
            chosen += 31 + random % 28;
        }
        if (bursts) {
            for (int i = 250; i < 310; ++i) captured[i] = true;
            for (int i = 430; i < 520; ++i) captured[i] = true;
            for (int i = 675; i < 820; ++i) captured[i] = i % 17 != 0;
        }
        int first_count = 0, on_target = 0, extras = 0, faster = 0, holes = 0, input = 0;
        int64_t last_first = 0, last_target = 0;
        bool recovered = false, stable_after_short_burst = false;
        for (int i = 0; i < n; ++i) {
            if (!captured[i]) continue;
            ++input;
            const auto time = kSecond + i * tick + ((i % 5) - 2) * 110000;
            const auto marked = time + kDelay;
            const auto value = cadence.target(time, marked);
#ifdef FIREPLAY_COMPARE_BASELINE
            const auto stable_target = baseline.target(time, marked, true);
            baseline_max_shift = std::max(baseline_max_shift, std::abs(stable_target - marked));
            beta_max_shift = std::max(beta_max_shift, std::abs(value.target - marked));
            if (i >= 100 && first_content[i]) {
                if (last_beta_content) {
                    ++content_intervals;
                    const auto baseline_gap = stable_target - last_baseline_content;
                    const auto beta_gap = value.target - last_beta_content;
                    baseline_in_range += baseline_gap >= 38 * kMs && baseline_gap <= 45 * kMs;
                    beta_in_range += beta_gap >= 38 * kMs && beta_gap <= 45 * kMs;
                }
                last_baseline_content = stable_target;
                last_beta_content = value.target;
            }
#endif
            assert(value.target > last_target && std::abs(value.target - marked) < 40 * kMs);
            last_target = value.target;
            extras += value.extra;
            holes += value.empty_slots;
            faster += value.period && value.period < 35000000;
            if (value.period >= 41500000 && i > 920) recovered = true;
            if (i == 306) stable_after_short_burst = value.period >= 41500000;
            if (i < 100) continue;
            if (value.changed) last_first = 0;
            if (!value.first) continue;
            if (last_first) {
                ++first_count;
                const auto interval = value.target - last_first;
                on_target += interval >= 38 * kMs && interval <= 45 * kMs;
            }
            last_first = value.target;
        }
        const double percent = 100.0 * on_target / first_count;
        std::printf("Film at 23.976 over 30 Hz (%s): %d/%d first-slot intervals 38-45 ms (%.2f%%), %d extras, %d gaps, %d faster, %d captures\n",
                    bursts ? "extras and bursts" : "isolated random extras", on_target, first_count, percent, extras, holes, faster, input);
        assert(recovered && extras > 0 && first_count > 100);
#ifdef FIREPLAY_COMPARE_BASELINE
        std::printf("Same known first content captures: stable %d/%d (%.2f%%), beta %d/%d (%.2f%%). "
                    "Max absolute stamp shift %.3f / %.3f ms (stable / beta)\n",
                    baseline_in_range, content_intervals, 100.0 * baseline_in_range / content_intervals,
                    beta_in_range, content_intervals, 100.0 * beta_in_range / content_intervals,
                    static_cast<double>(baseline_max_shift) / kMs, static_cast<double>(beta_max_shift) / kMs);
#endif
        if (!bursts) assert(percent >= 95.0);
        if (bursts) assert(faster > 0 && stable_after_short_burst);
    };
    run_film(false);
    run_film(true);

    for (const int64_t period : {40000000LL, 33366667LL}) {
        PhaseCadence cadence;
        CadenceSample output{};
        for (int frame = 0; frame < 170; ++frame) {
            const auto time = kSecond + frame * period;
            output = cadence.target(time, time + kDelay);
        }
        assert(std::abs(output.period - period) < 100000 && output.first);
        const auto repeated = kSecond + 169 * period;
        const auto extra = cadence.target(repeated, repeated + kDelay + kMs);
        assert(extra.extra && !extra.changed && extra.target > output.target);
        const auto gap = kSecond + 173 * period;
        output = cadence.target(gap, gap + kDelay);
        assert(output.period == 0 && output.changed);
    }
    PhaseCadence vfr;
    int64_t time = kSecond;
    int locked = 0;
    for (int i = 0; i < 300; ++i) {
        time += (26 + (i * 13 + i * i) % 35) * kMs;
        locked += vfr.target(time, time + kDelay).period != 0;
    }
    assert(!locked);
    puts("Grid: clean 25 and 29.97 Hz, large gaps and irregular timestamps");
}

void check_audio_startup() {
    AudioStartupLead calibration;
    assert(!calibration.frame_to_measure(kSecond));
    calibration.first_write(0, kSecond);
    calibration.first_write(480, 2 * kSecond);
    assert(calibration.frame_to_measure(kSecond + 210 * kMs) == 0);
    assert(calibration.measure_ms(kSecond + 193 * kMs) == 193);
    assert(!calibration.frame_to_measure(kSecond + 220 * kMs));
    calibration = {};
    calibration.first_write(5, kSecond);
    assert(calibration.measure_ms(kSecond + 480 * kMs) == 400);
    calibration = {};
    calibration.first_write(5, kSecond);
    assert(!calibration.measure_ms(kSecond - kMs));

    const auto run = [](auto &follower, int64_t error_ms) {
        int frames_to_40 = -1, frames_to_5 = -1;
        for (int frame = 0; frame < 1000; ++frame) {
            const auto offset = frame == 0 ? 0 : follower.step(true, error_ms * kMs);
            const auto remaining = std::abs(error_ms * kMs - offset);
            if (frames_to_40 < 0 && remaining <= 40 * kMs) frames_to_40 = frame;
            if (remaining <= 5 * kMs) {
                frames_to_5 = frame;
                break;
            }
        }
        assert(frames_to_40 >= 0 && frames_to_5 >= 0);
        return std::array<int, 2>{frames_to_40, frames_to_5};
    };
    for (const int64_t hardware_ms : {193, 290}) {
        AudioFollower beta;
        const auto times = run(beta, hardware_ms - kDefaultStartupLeadMs);
        assert(hardware_ms != 193 || times[1] == 0);
        assert(hardware_ms != 290 || times[0] == 15);
        std::printf("Startup model at %lld ms output delay: beta reaches <=40 / <=5 ms in %.3f / %.3f s",
                    static_cast<long long>(hardware_ms), times[0] * kFilmPeriod / 1e9, times[1] * kFilmPeriod / 1e9);
#ifdef FIREPLAY_COMPARE_BASELINE
        fireplay_baseline::AudioFollower stable;
        const auto stable_times = run(stable, hardware_ms);
        std::printf(", stable %.3f / %.3f s", stable_times[0] * kFilmPeriod / 1e9,
                    stable_times[1] * kFilmPeriod / 1e9);
#endif
        std::puts(" (simulated, after first timestamp)");
    }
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
    check_cadence();
    check_audio_startup();

    check_queues();
    check_buffered_audio();
}
