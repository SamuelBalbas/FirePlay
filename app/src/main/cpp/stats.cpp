#include "stats.h"
#include "playout.h"

#include <android/api-level.h>
#include <android/log.h>
#include <sys/system_properties.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <limits>
#include <mutex>
#include <thread>

namespace fireplay_stats {
namespace {

constexpr const char *kTag = "FirePlay-stats";
constexpr int64_t kNsPerUs = 1000;
constexpr int64_t kNsPerMs = 1000000;
constexpr size_t kCounterCount = static_cast<size_t>(Counter::Count);
constexpr const char *kCounterNames[] = {
    "v_recv", "v_queue", "v_present", "v_no_buffer", "v_too_large",
    "v_no_surface", "v_codec_stopped", "v_queue_error", "v_render_error",
    "v_bytes", "v_idr", "v_ts_zero", "v_unmatched", "v_tracking_overflow",
    "a_recv", "a_drop", "a_short_write", "a_write_error",
    "v_idr_replay", "v_wait_idr"
};
static_assert(sizeof(kCounterNames) / sizeof(*kCounterNames) == kCounterCount);

std::array<std::atomic<uint64_t>, kCounterCount> counters{};
std::atomic<int64_t> audio_pending_frames{0};
std::atomic<int32_t> audio_xruns{0};

struct Samples {
    int64_t count = 0;
    int64_t sum_us = 0;
    int64_t max_us = 0;

    void add(int64_t ns) {
        const int64_t us = ns / kNsPerUs;
        max_us = count ? std::max(max_us, us) : us;
        ++count;
        sum_us += us;
    }

    int64_t mean() const { return count ? sum_us / count : 0; }
};

struct Window {
    Samples arrival, output, input_wait, decode, arrival_age;
};

struct Submission {
    int64_t pts_us = -1;
    int64_t at_ns = 0;
    int64_t target_ns = 0;
};

// Keep matching metadata bounded without retaining any media data. A linear
// search keeps the table independent of the renderer's PTS increment.
constexpr size_t kMaxTracked = 128;
std::array<Submission, kMaxTracked> submissions;
size_t pending = 0;
size_t next_slot = 0;
std::mutex sample_lock;
Window window;
int64_t last_arrival_ns = 0;
int64_t last_output_ns = 0;
int64_t last_idr_ns = 0;
int64_t window_started_ns = 0;
int width = 0;
int height = 0;
char codec_name[128] = "unknown";
uint64_t connections_opened = 0;
uint64_t connections_closed = 0;
uint64_t connections_closed_with_video = 0;
unsigned mirror_streams = 0;

std::mutex reporter_lock;
std::condition_variable reporter_wake;
bool running = false;
std::thread reporter;
struct ReporterCleanup {
    ~ReporterCleanup() { stop(); }
} reporter_cleanup;

int64_t clock_ns(clockid_t clock) {
    timespec ts{};
    clock_gettime(clock, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

void make_token(char *value) {
    for (; *value; ++value) {
        if (std::isspace(static_cast<unsigned char>(*value)) || *value == '=') *value = '_';
    }
}

void report(bool closing_connection = false) {
    uint64_t opened, closed, closed_with_video;
    int video_width, video_height;
    size_t video_pending;
    int64_t period_ms, idr_age_ms;
    bool final;
    char name[sizeof(codec_name)];
    Window samples;
    std::array<uint64_t, kCounterCount> counts{};
    {
        std::lock_guard<std::mutex> guard(sample_lock);
        opened = connections_opened;
        if (closing_connection) {
            if (opened == connections_closed) return;
            if (mirror_streams) ++connections_closed_with_video;
            ++connections_closed;
        }
        closed = connections_closed;
        closed_with_video = connections_closed_with_video;
        final = closing_connection && opened == closed;
        if (closing_connection ? !final : opened == closed) return;
        const auto now_ns = monotonic_ns();
        period_ms = (now_ns - window_started_ns) / kNsPerMs;
        window_started_ns = now_ns;
        video_width = width;
        video_height = height;
        video_pending = pending;
        idr_age_ms = last_idr_ns ? (now_ns - last_idr_ns) / kNsPerMs : -1;
        std::snprintf(name, sizeof(name), "%s", codec_name);
        samples = window;
        window = {};
        for (size_t i = 0; i < kCounterCount; ++i) {
            counts[i] = counters[i].exchange(0, std::memory_order_relaxed);
        }
        if (final) last_arrival_ns = last_output_ns = last_idr_ns = 0;
    }
    char model[PROP_VALUE_MAX] = "unknown";
    __system_property_get("ro.product.model", model);
    if (!model[0]) std::snprintf(model, sizeof(model), "%s", "unknown");
    make_token(model);
    const int api = android_get_device_api_level();
    const char mode = fireplay::playout::mode();
    const char *truncated = mode == 'A'
        ? (final ? "mode=A final=1 truncated=1" : "mode=A truncated=1")
        : (final ? "mode=B final=1 truncated=1" : "mode=B truncated=1");
    char counter_fields[1024]{};
    size_t used = 0;
    for (size_t i = 0; i < kCounterCount; ++i) {
        const size_t available = sizeof(counter_fields) - used;
        const int written = std::snprintf(counter_fields + used, available,
                                          " %s=%" PRIu64, kCounterNames[i], counts[i]);
        if (written < 0 || static_cast<size_t>(written) >= available) {
            __android_log_write(ANDROID_LOG_INFO, kTag, truncated);
            return;
        }
        used += static_cast<size_t>(written);
    }
    const auto video_bytes = counts[static_cast<size_t>(Counter::VideoBytes)];
    char line[2048];
    const int written = std::snprintf(line, sizeof(line),
        "mode=%c window_ms=%" PRId64 " codec=%s width=%d height=%d api=%d model=%s%s"
        " arrive_avg_us=%" PRId64 " arrive_max_us=%" PRId64
        " out_avg_us=%" PRId64 " out_max_us=%" PRId64
        " input_wait_avg_us=%" PRId64 " input_wait_max_us=%" PRId64
        " decode_avg_us=%" PRId64 " decode_max_us=%" PRId64
        " age_avg_us=%" PRId64 " age_max_us=%" PRId64
        " v_bytes_s=%.0f v_pending=%zu idr_age_ms=%" PRId64 " a_pending_frames=%" PRId64 " a_xruns=%d"
        " tcp_opened_total=%" PRIu64 " tcp_closed_total=%" PRIu64
        " tcp_closed_video_total=%" PRIu64 "%s",
        mode, period_ms, name, video_width, video_height, api, model, counter_fields,
        samples.arrival.mean(), samples.arrival.max_us, samples.output.mean(), samples.output.max_us,
        samples.input_wait.mean(), samples.input_wait.max_us, samples.decode.mean(), samples.decode.max_us,
        samples.arrival_age.mean(), samples.arrival_age.max_us,
        period_ms > 0 ? video_bytes * 1000.0 / period_ms : 0.0, video_pending, idr_age_ms,
        audio_pending_frames.load(std::memory_order_relaxed), audio_xruns.load(std::memory_order_relaxed),
        opened, closed, closed_with_video, final ? " final=1" : "");
    if (written < 0 || static_cast<size_t>(written) >= sizeof(line)) {
        __android_log_write(ANDROID_LOG_INFO, kTag, truncated);
        return;
    }
    __android_log_write(ANDROID_LOG_INFO, kTag, line);
    fireplay::playout::report(final);
}

void report_loop() {
    std::unique_lock<std::mutex> guard(reporter_lock);
    while (!reporter_wake.wait_for(guard, std::chrono::seconds(1), [] { return !running; })) {
        report();
    }
}

} // namespace

int64_t monotonic_ns() { return clock_ns(CLOCK_MONOTONIC); }
int64_t realtime_ns() { return clock_ns(CLOCK_REALTIME); }

void increment(Counter counter, uint64_t amount) {
    counters[static_cast<size_t>(counter)].fetch_add(amount, std::memory_order_relaxed);
}

void start() {
    std::lock_guard<std::mutex> guard(reporter_lock);
    if (running) return;
    try {
        reporter = std::thread(report_loop);
        running = true;
    } catch (const std::system_error &) {
        // A diagnostic thread failure must not prevent playback.
    }
}

void stop() {
    {
        std::lock_guard<std::mutex> guard(reporter_lock);
        running = false;
    }
    reporter_wake.notify_one();
    if (reporter.joinable()) reporter.join();
    std::lock_guard<std::mutex> guard(sample_lock);
    connections_opened = connections_closed = connections_closed_with_video = 0;
    mirror_streams = 0;
    last_arrival_ns = last_output_ns = last_idr_ns = 0;
    window = {};
    for (auto &counter : counters) counter.store(0, std::memory_order_relaxed);
}

void connection_opened() {
    std::lock_guard<std::mutex> guard(sample_lock);
    if (connections_opened == connections_closed) {
        window = {};
        last_arrival_ns = last_output_ns = last_idr_ns = 0;
        for (auto &counter : counters) counter.store(0, std::memory_order_relaxed);
        window_started_ns = monotonic_ns();
    }
    ++connections_opened;
}

void connection_closed() {
    // Keep the final window ordered with regular reports. No renderer lock is
    // acquired here, and the final snapshot precedes the renderer teardown.
    std::lock_guard<std::mutex> guard(reporter_lock);
    report(true);
}

void mirroring(bool active) {
    std::lock_guard<std::mutex> guard(sample_lock);
    if (active) ++mirror_streams;
    else if (mirror_streams) --mirror_streams;
}

void video_arrived(int64_t arrival_ns, int64_t arrival_realtime_ns, uint64_t source_ns, bool idr) {
    std::lock_guard<std::mutex> guard(sample_lock);
    if (last_arrival_ns && arrival_ns >= last_arrival_ns) window.arrival.add(arrival_ns - last_arrival_ns);
    last_arrival_ns = arrival_ns;
    if (!source_ns) {
        increment(Counter::VideoNoTimestamp);
    } else if (source_ns <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        window.arrival_age.add(arrival_realtime_ns - static_cast<int64_t>(source_ns));
    }
    if (idr) {
        increment(Counter::VideoIdr);
        last_idr_ns = arrival_ns;
    }
}

void video_input_wait(int64_t elapsed_ns) {
    std::lock_guard<std::mutex> guard(sample_lock);
    window.input_wait.add(elapsed_ns);
}

void video_submitted(int64_t pts_us, int64_t submitted_ns, int64_t target_ns) {
    std::lock_guard<std::mutex> guard(sample_lock);
    auto empty = std::find_if(submissions.begin(), submissions.end(),
                              [](const Submission &s) { return s.pts_us < 0; });
    if (empty == submissions.end()) {
        empty = submissions.begin() + next_slot;
        next_slot = (next_slot + 1) % submissions.size();
        increment(Counter::VideoTrackingOverflow);
    } else {
        ++pending;
    }
    *empty = {pts_us, submitted_ns, target_ns};
}

void video_queue_failed(int64_t pts_us) {
    std::lock_guard<std::mutex> guard(sample_lock);
    for (auto &submission : submissions) {
        if (submission.pts_us != pts_us) continue;
        submission = {};
        --pending;
        return;
    }
}

int64_t video_output(int64_t pts_us, int64_t output_ns) {
    std::lock_guard<std::mutex> guard(sample_lock);
    if (last_output_ns) window.output.add(output_ns - last_output_ns);
    last_output_ns = output_ns;
    for (auto &submission : submissions) {
        if (submission.pts_us != pts_us) continue;
        window.decode.add(output_ns - submission.at_ns);
        const auto target = submission.target_ns;
        submission = {};
        --pending;
        return target;
    }
    increment(Counter::VideoUnmatched);
    return 0;
}

void video_codec_started(const char *name, int w, int h) {
    std::lock_guard<std::mutex> guard(sample_lock);
    std::snprintf(codec_name, sizeof(codec_name), "%s", name ? name : "unknown");
    make_token(codec_name);
    width = w;
    height = h;
}

void video_codec_stopped() {
    std::lock_guard<std::mutex> guard(sample_lock);
    submissions.fill({});
    pending = next_slot = 0;
    last_output_ns = 0;
    width = height = 0;
    std::snprintf(codec_name, sizeof(codec_name), "%s", "unknown");
}

void audio_level(int64_t pending_frames, int32_t xruns) {
    audio_pending_frames.store(pending_frames, std::memory_order_relaxed);
    audio_xruns.store(xruns, std::memory_order_relaxed);
}

} // namespace fireplay_stats
