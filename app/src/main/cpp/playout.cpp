#include "playout.h"

#include "audio_renderer_aaudio.h"
#include "audio_startup_lead.h"
#include "compressed_queue.h"
#include "phase_cadence.h"
#include "stats.h"
#include "video_renderer_mediacodec.h"

#include <android/log.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cinttypes>
#include <cstdio>
#include <limits>
#include <mutex>
#include <thread>

void persist_audio_startup_lead(int milliseconds);

namespace fireplay::playout {
namespace {

constexpr int64_t kDelay = FIREPLAY_BUFFER_MS * kMs;
constexpr int64_t kVideoLead = 250 * kMs;
constexpr int64_t kAudioDecodeLead = 35 * kMs;
constexpr size_t kAudioBytes = 4 * 1024 * 1024;
constexpr const char *kTag = "FirePlay-stats";

CompressedQueue video_queue(FIREPLAY_QUEUE_MS * kMs, FIREPLAY_QUEUE_MIB * 1024u * 1024u, true);
CompressedQueue audio_queue(4 * kSecond, kAudioBytes, false);
std::atomic<bool> video_running{false};
std::atomic<bool> audio_running{false};
std::atomic<bool> screen_audio{false};
std::atomic<int64_t> audio_lead_ns{0};
std::atomic<int> startup_config_ms{kDefaultStartupLeadMs};
std::atomic<int> startup_used_ms{kDefaultStartupLeadMs};
std::atomic<int> startup_observed_ms{-1};
std::atomic<int64_t> audio_error_ns{0};
std::atomic<int64_t> video_follow_ns{0};
std::atomic<int64_t> audio_sample_ns{0};
std::atomic<int64_t> display_lead{33333333};
std::mutex audio_wait_mutex;
std::condition_variable audio_wait;

struct AudioMapper {
    std::mutex mutex;
    PlayoutClock clock;
} audio_mapping;
struct VideoMapper {
    std::mutex mutex;
    PlayoutClock clock;
    PhaseCadence cadence;
    AudioFollower follower;
    int64_t last_target = 0;
} video_mapping;

struct Threads {
    std::thread audio;
    std::thread video;
    ~Threads() { cancel(true, true); join(true, true); }
};

struct Histogram {
    static constexpr int64_t default_bounds[] = {25 * kMs, 41500000, 58500000, 75 * kMs, 91500000};
    std::array<unsigned, 6> buckets{};
    int64_t last = 0;
    void add(int64_t time, const int64_t (&bounds)[5] = default_bounds) {
        if (time <= 0) return;
        if (last > 0 && time > last) {
            const auto idx = std::upper_bound(std::begin(bounds), std::end(bounds), time - last) -
                             std::begin(bounds);
            ++buckets[idx];
        }
        last = time;
    }
};

struct Measurements {
    Histogram source, arrival, target, slot_first;
    uint64_t waits = 0, wait_us = 0, audio_dropped = 0, audio_codec_waits = 0;
    uint64_t video_flushed = 0, audio_flushed = 0, late = 0, omitted = 0;
    uint64_t reanchored = 0, unordered = 0, arrival_late = 0;
    uint64_t captures_extra = 0, slots_empty = 0, grid_changes = 0;
    int64_t grid_period_ns = 0;
    int64_t arrival_late_max_us = 0;
    uint64_t margin_count = 0;
    int64_t margin_sum_us = 0, margin_min_us = 0;
};

std::mutex metrics_mutex;
Measurements metrics;
bool display_recorded = false;
Threads threads;

void audio_loop() {
    CompressedUnit unit;
    while (audio_queue.take(unit, fireplay_stats::monotonic_ns,
                            [] { return std::clamp(audio_lead_ns.load(), 5 * kMs, 400 * kMs) + kAudioDecodeLead; })) {
        if (unit.codec == 2) fireplay_audio_push_alac(unit.bytes.data(), unit.bytes.size(), unit.deadline);
        else fireplay_audio_push_aac_eld(unit.bytes.data(), unit.bytes.size(), unit.deadline);
    }
}

void video_loop() {
    CompressedUnit unit;
    while (video_queue.take(unit, fireplay_stats::monotonic_ns, [] { return kVideoLead; })) {
        fireplay_video_push_nal(unit.bytes.data(), unit.bytes.size(), unit.time.local,
                                unit.deadline, unit.time.arrival, unit.time.realtime);
    }
}

} // namespace

void start_audio(bool using_screen) {
    {
        std::lock_guard<std::mutex> lock(audio_mapping.mutex);
        audio_mapping.clock.reset();
    }
    audio_sample_ns = 0;
    audio_error_ns = 0;
    startup_used_ms = startup_config_ms.load();
    startup_observed_ms = -1;
    audio_lead_ns = audio_startup_lead_ns();
    screen_audio = using_screen;
    audio_queue.start();
    audio_running = true;
    threads.audio = std::thread(audio_loop);
}

void start_video() {
    {
        std::lock_guard<std::mutex> lock(video_mapping.mutex);
        video_mapping.clock.reset();
        video_mapping.cadence.reset();
        video_mapping.follower = {};
        video_mapping.last_target = 0;
    }
    {
        std::lock_guard<std::mutex> lock(metrics_mutex);
        display_recorded = false;
        metrics.source = metrics.arrival = metrics.target = metrics.slot_first = {};
        metrics.grid_period_ns = 0;
    }
    video_follow_ns = 0;
    video_queue.start();
    video_running = true;
    threads.video = std::thread(video_loop);
}

void cancel(bool audio, bool video) {
    size_t audio_flushed = 0, video_flushed = 0;
    if (audio) {
        {
            std::lock_guard<std::mutex> lock(audio_wait_mutex);
            audio_running = false;
        }
        audio_wait.notify_all();
        audio_flushed = audio_queue.stop();
    }
    if (video) {
        video_running = false;
        video_flushed = video_queue.stop();
    }
    if (audio_flushed || video_flushed) {
        std::lock_guard<std::mutex> lock(metrics_mutex);
        metrics.audio_flushed += audio_flushed;
        metrics.video_flushed += video_flushed;
    }
}

void join(bool audio, bool video) {
    if (audio && threads.audio.joinable()) threads.audio.join();
    if (video && threads.video.joinable()) threads.video.join();
}

bool video_active() { return video_running.load(); }
bool audio_active() { return audio_running.load(); }

bool enqueue_audio(const uint8_t *data, size_t size, int codec, MediaTime time) {
    // Audio without mirroring keeps the original playback path.
    if (!screen_audio.load() && !video_active()) return !audio_active();
    Deadline deadline;
    {
        std::lock_guard<std::mutex> lock(audio_mapping.mutex);
        deadline = audio_mapping.clock.map(time, kDelay, codec == 2 ? 8 * kMs : 10900000);
    }
    const auto result = audio_queue.push(data, size, time, deadline.at, codec);
    if (result.discarded || deadline.reanchored || deadline.unordered) {
        std::lock_guard<std::mutex> lock(metrics_mutex);
        metrics.audio_dropped += result.discarded;
        metrics.reanchored += deadline.reanchored;
        metrics.unordered += deadline.unordered;
    }
    if (result.discarded || !result.accepted) {
        fireplay_stats::increment(fireplay_stats::Counter::AudioDropped,
                                  result.discarded + !result.accepted);
    }
    return true;
}

void enqueue_video(const uint8_t *data, size_t size, MediaTime time) {
    Deadline deadline;
    CadenceSample cadence{};
    {
        std::lock_guard<std::mutex> lock(video_mapping.mutex);
        deadline = video_mapping.clock.map(time, kDelay, 33333333);
        const auto audio_ns = audio_sample_ns.load();
        const bool valid_audio = audio_active() && audio_ns && time.arrival - audio_ns < kSecond;
        const auto drift_ns = video_mapping.follower.step(valid_audio, audio_error_ns.load());
        video_follow_ns = drift_ns;
        if (deadline.reanchored) video_mapping.cadence.reset();
        cadence = video_mapping.cadence.target(deadline.unordered ? 0 : time.remote, deadline.at);
        deadline.at = cadence.target + drift_ns;
        if (video_mapping.last_target) deadline.at = std::max(deadline.at, video_mapping.last_target + kMs);
        video_mapping.last_target = deadline.at;
    }
    const auto wait_start = fireplay_stats::monotonic_ns();
    const auto result = video_queue.push(data, size, time, deadline.at, 0);
    const auto wait_ns = fireplay_stats::monotonic_ns() - wait_start;
    std::lock_guard<std::mutex> lock(metrics_mutex);
    if (result.waited) {
        ++metrics.waits;
        metrics.wait_us += wait_ns / 1000;
    }
    if (!result.accepted) return;
    metrics.reanchored += deadline.reanchored;
    metrics.unordered += deadline.unordered;
    if (time.arrival > deadline.at) {
        ++metrics.arrival_late;
        metrics.arrival_late_max_us = std::max(metrics.arrival_late_max_us, (time.arrival - deadline.at) / 1000);
    }
    metrics.source.add(time.remote);
    metrics.arrival.add(time.arrival);
    metrics.target.add(deadline.at);
    if (cadence.changed || cadence.period != metrics.grid_period_ns) {
        ++metrics.grid_changes;
        metrics.slot_first.last = 0;
    }
    metrics.grid_period_ns = cadence.period;
    metrics.captures_extra += cadence.extra;
    metrics.slots_empty += cadence.empty_slots;
    static constexpr int64_t slot_bounds[] = {38 * kMs, 45 * kMs + 1, 55 * kMs, 70 * kMs, 90 * kMs};
    if (cadence.first) metrics.slot_first.add(deadline.at, slot_bounds);
}

bool wait_audio(int64_t deadline_ns) {
    std::unique_lock<std::mutex> lock(audio_wait_mutex);
    while (audio_active()) {
        const auto wait_ns = deadline_ns - fireplay_stats::monotonic_ns();
        if (wait_ns <= 0) return true;
        audio_wait.wait_for(lock, std::chrono::nanoseconds(wait_ns));
    }
    return false;
}

void audio_codec_wait() {
    std::lock_guard<std::mutex> lock(metrics_mutex);
    ++metrics.audio_codec_waits;
}

void set_audio_startup_lead(int milliseconds) {
    startup_config_ms = std::clamp(milliseconds, 0, kMaxStartupLeadMs);
}

int64_t audio_startup_lead_ns() { return startup_used_ms.load() * kMs; }

void audio_startup_observed(int milliseconds) {
    startup_observed_ms = milliseconds;
    set_audio_startup_lead(milliseconds);
    persist_audio_startup_lead(milliseconds);
}

void audio_sample(int64_t error_ns, int64_t lead_ns) {
    audio_lead_ns = lead_ns;
    audio_error_ns = error_ns;
    audio_sample_ns = fireplay_stats::monotonic_ns();
}

void output(int64_t target_ns, int64_t now_ns, bool omitted) {
    if (!target_ns) return;
    std::lock_guard<std::mutex> lock(metrics_mutex);
    if (now_ns > target_ns) ++metrics.late;
    if (omitted) ++metrics.omitted;
    const auto margin_us = (target_ns - now_ns) / 1000;
    metrics.margin_sum_us += margin_us;
    metrics.margin_min_us = metrics.margin_count ? std::min(metrics.margin_min_us, margin_us) : margin_us;
    ++metrics.margin_count;
}

void video_paused() {
    // Screen suspension is explicit in the mirror protocol. Audio can keep
    // playing; the reference clock does not change just because video pauses.
    std::lock_guard<std::mutex> lock(video_mapping.mutex);
    video_mapping.cadence.reset();
}

char mode() { return 'B'; }
int64_t display_lead_ns() { return display_lead.load(); }

void display_information(float refresh_rate, const char *modes) {
    std::lock_guard<std::mutex> lock(metrics_mutex);
    if (!video_active() || display_recorded) return;
    display_recorded = true;
    if (refresh_rate >= 20 && refresh_rate <= 240) {
        display_lead = static_cast<int64_t>(2.0 * kSecond / refresh_rate);
    }
    char line[1536];
    const int size = std::snprintf(line, sizeof(line), "mode=%c kind=display hz=%.3f modes=%s",
                                   mode(), refresh_rate, modes);
    const char *fallback = "mode=B kind=display truncated=1";
    __android_log_write(ANDROID_LOG_INFO, kTag, size >= 0 && static_cast<size_t>(size) < sizeof(line)
                                              ? line : fallback);
}

void report(bool final) {
    Measurements current;
    {
        std::lock_guard<std::mutex> lock(metrics_mutex);
        current = metrics;
        metrics = {};
        metrics.source.last = current.source.last;
        metrics.arrival.last = current.arrival.last;
        metrics.target.last = current.target.last;
        metrics.slot_first.last = current.slot_first.last;
        metrics.grid_period_ns = current.grid_period_ns;
    }
    const auto video = video_queue.depth();
    const auto audio = audio_queue.depth();
    const auto now = fireplay_stats::monotonic_ns();
    const auto source = current.source.buckets;
    const auto arrival = current.arrival.buckets;
    const auto target = current.target.buckets;
    const auto slot = current.slot_first.buckets;
    char line[1536];
    const auto size = std::snprintf(line, sizeof(line),
        "mode=B kind=playout max_fps=%d delay_ms=%d"
        " stamp_hist=%u,%u,%u,%u,%u,%u arrival_hist=%u,%u,%u,%u,%u,%u target_hist=%u,%u,%u,%u,%u,%u"
        " grid_period_us=%" PRId64 " captures_extra=%" PRIu64 " slots_empty=%" PRIu64
        " grid_changes=%" PRIu64 " slot_first_hist=%u,%u,%u,%u,%u,%u"
        " vb_ms=%" PRId64 " vb_bytes=%zu ab_ms=%" PRId64 " ab_bytes=%zu"
        " waits=%" PRIu64 " wait_us=%" PRIu64 " v_flush=%" PRIu64 " a_flush=%" PRIu64
        " a_overflow=%" PRIu64 " a_codec_wait=%" PRIu64 " late=%" PRIu64 " omitted=%" PRIu64
        " arrival_late=%" PRIu64 " arrival_late_max_us=%" PRId64
        " margin_mean_us=%" PRId64 " margin_min_us=%" PRId64 " reanchors=%" PRIu64 " unordered=%" PRIu64
        " audio_error_us=%" PRId64 " video_follow_us=%" PRId64 " av_estimate_us=%" PRId64
        " audio_timestamp=%d a_start_lead_ms=%d a_start_measured_ms=%d%s",
        FIREPLAY_MAX_FPS, FIREPLAY_BUFFER_MS,
        source[0], source[1], source[2], source[3], source[4], source[5],
        arrival[0], arrival[1], arrival[2], arrival[3], arrival[4], arrival[5],
        target[0], target[1], target[2], target[3], target[4], target[5],
        current.grid_period_ns / 1000, current.captures_extra, current.slots_empty, current.grid_changes,
        slot[0], slot[1], slot[2], slot[3], slot[4], slot[5],
        video.span_ns / kMs, video.bytes, audio.span_ns / kMs, audio.bytes,
        current.waits, current.wait_us, current.video_flushed, current.audio_flushed,
        current.audio_dropped, current.audio_codec_waits, current.late, current.omitted,
        current.arrival_late, current.arrival_late_max_us,
        current.margin_count ? current.margin_sum_us / static_cast<int64_t>(current.margin_count) : 0,
        current.margin_min_us, current.reanchored, current.unordered, audio_error_ns.load() / 1000,
        video_follow_ns.load() / 1000, (audio_error_ns.load() - video_follow_ns.load()) / 1000,
        static_cast<int>(audio_active() && audio_sample_ns.load() && now - audio_sample_ns.load() < kSecond),
        startup_used_ms.load(), startup_observed_ms.load(),
        final ? " final=1" : "");
    const char *fallback = "mode=B kind=playout truncated=1";
    __android_log_write(ANDROID_LOG_INFO, kTag, size >= 0 && static_cast<size_t>(size) < sizeof(line)
                                              ? line : fallback);
}

} // namespace fireplay::playout
