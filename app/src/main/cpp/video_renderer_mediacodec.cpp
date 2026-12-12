// FirePlay video renderer: AVC/HEVC access units → AMediaCodec → Surface.
// Keep parameters and the latest IDR across Surface recreation.

#include "video_renderer_mediacodec.h"
#include "stats.h"
#include "playout.h"
#include "video_idr_replay.h"
#include "video_parameter_sets.h"
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <android/log.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <cstring>
#include <unistd.h>

#define TAG "FirePlay-video"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN,  TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

#include <jni.h>
extern JavaVM *g_jvm;
extern jclass  g_main_class;

void notify_main(const char *method) {
    if (!g_jvm || !g_main_class) return;
    JNIEnv *env = nullptr;
    bool attached = false;
    if (g_jvm->GetEnv((void **)&env, JNI_VERSION_1_6) != JNI_OK) {
        if (g_jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    }
    jmethodID m = env->GetStaticMethodID(g_main_class, method, "()V");
    if (m) env->CallStaticVoidMethod(g_main_class, m);
    if (attached) g_jvm->DetachCurrentThread();
}

namespace {

namespace stats = fireplay_stats;
namespace playout = fireplay::playout;
using stats::Counter;

std::mutex g_lock;
std::mutex g_drain_wait_lock;
std::condition_variable g_drain_wake;
ANativeWindow *g_window = nullptr;
AMediaCodec   *g_codec  = nullptr;
bool           g_is_h265 = false;
bool           g_started = false;
std::thread    g_drain_thread;
std::atomic<bool> g_drain_run{false};
fireplay::VideoParameterSets g_parameter_sets;
fireplay::VideoIdrReplay g_idr_replay;
int64_t g_pts_counter = 0;
int64_t g_idr_target_ns = 0;
bool g_processing_idr = false;
int g_source_width = 1920;
int g_source_height = 1080;
constexpr int64_t kCodecRetryDelayNs = 500000000;
int64_t g_codec_retry_at_ns = 0;

struct DecodedFrame {
    size_t index;
    int32_t size;
    bool media;
    int64_t target;
};

std::optional<DecodedFrame> get_frame(int64_t timeout_us) {
    AMediaCodecBufferInfo info{};
    const auto index = AMediaCodec_dequeueOutputBuffer(g_codec, &info, timeout_us);
    if (index >= 0) {
        const bool media = !(info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG);
        const auto due = media ? stats::video_output(info.presentationTimeUs, stats::monotonic_ns()) : 0;
        return DecodedFrame{static_cast<size_t>(index), info.size, media, due};
    }
    if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
        if (auto *format = AMediaCodec_getOutputFormat(g_codec)) {
            LOGI("format: %s", AMediaFormat_toString(format));
            AMediaFormat_delete(format);
        }
    }
    return std::nullopt;
}

void drain_loop() {
    int rendered = 0;
    std::optional<DecodedFrame> next;
    while (g_drain_run.load()) {
        auto current = next ? next : get_frame(10 * 1000);
        next.reset();
        if (!current) continue;

        if (current->target) {
            std::unique_lock<std::mutex> wait(g_drain_wait_lock);
            while (g_drain_run.load() && playout::video_active()) {
                const auto early = current->target - stats::monotonic_ns() - playout::display_lead_ns();
                if (early <= 0) break;
                g_drain_wake.wait_for(wait, std::chrono::nanoseconds(std::min<int64_t>(early, fireplay::kMs * 10)));
            }
        }
        const auto now = stats::monotonic_ns();
        if (!g_drain_run.load() || !playout::video_active()) {
            AMediaCodec_releaseOutputBuffer(g_codec, current->index, false);
            break;
        }

        if (current->target && current->target <= now) {
            next = get_frame(0);
            if (next && next->target > current->target && next->target <= stats::monotonic_ns()) {
                AMediaCodec_releaseOutputBuffer(g_codec, current->index, false);
                playout::output(current->target, now, true);
                continue;
            }
        }
        const auto status = current->target > now
            ? AMediaCodec_releaseOutputBufferAtTime(g_codec, current->index, current->target)
            : AMediaCodec_releaseOutputBuffer(g_codec, current->index, true);
        playout::output(current->target, now, false);
        if (current->media) {
            stats::increment(status == AMEDIA_OK ? Counter::VideoPresented : Counter::VideoRenderError);
        }
        if (status == AMEDIA_OK) {
            ++rendered;
            if (rendered == 1) notify_main("onFirstFrame");
            if (rendered <= 3 || rendered % 60 == 0) LOGI("out#%d size=%d", rendered, current->size);
        }
    }
    if (next) AMediaCodec_releaseOutputBuffer(g_codec, next->index, false);
}

void teardown_codec_locked() {
    g_codec_retry_at_ns = 0;
    g_drain_run = false;
    g_drain_wake.notify_all();
    if (g_drain_thread.joinable()) g_drain_thread.join();
    stats::video_codec_stopped();
    if (g_codec) {
        if (g_started) AMediaCodec_stop(g_codec);
        AMediaCodec_delete(g_codec);
        g_codec = nullptr;
        g_started = false;
    }
}

bool codec_start_failed_locked() {
    if (g_codec) AMediaCodec_delete(g_codec);
    g_codec = nullptr;
    g_codec_retry_at_ns = stats::monotonic_ns() + kCodecRetryDelayNs;
    return false;
}

bool start_codec_locked(int width, int height) {
    if (!g_window || stats::monotonic_ns() < g_codec_retry_at_ns) return false;
    const char *mime = g_is_h265 ? "video/hevc" : "video/avc";
    g_codec = AMediaCodec_createDecoderByType(mime);
    if (!g_codec) {
        LOGE("createDecoder failed");
        return codec_start_failed_locked();
    }

    AMediaFormat *fmt = AMediaFormat_new();
    if (!fmt) return codec_start_failed_locked();
    AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, width);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, height);

    const auto &csd = g_parameter_sets.csd();
    if (!csd.empty()) {
        AMediaFormat_setBuffer(fmt, "csd-0", csd.data(), csd.size());
        LOGI("codec configured with CSD-0 (%zu bytes)", csd.size());
    }

    media_status_t s = AMediaCodec_configure(g_codec, fmt, g_window, NULL, 0);
    AMediaFormat_delete(fmt);
    if (s != AMEDIA_OK) {
        LOGE("configure %d", s);
        return codec_start_failed_locked();
    }
    s = AMediaCodec_start(g_codec);
    if (s != AMEDIA_OK) {
        LOGE("start %d", s);
        return codec_start_failed_locked();
    }
    g_started = true;
    g_codec_retry_at_ns = 0;
    g_idr_replay.codec_started();
    char *name = nullptr;
    const auto name_status = AMediaCodec_getName(g_codec, &name);
    stats::video_codec_started(name_status == AMEDIA_OK ? name : nullptr, width, height);
    if (name) AMediaCodec_releaseName(g_codec, name);
    g_drain_run = true;
    g_drain_thread = std::thread(drain_loop);
    LOGI("codec started %dx%d %s csd=%d", width, height, mime, !csd.empty());
    return true;
}

enum class QueueResult { Queued, NoBuffer, TooLarge, Error };

QueueResult queue_access_unit_locked(const uint8_t *data, size_t size, int64_t pts_us, int64_t target_ns = 0) {
    const auto dequeue_start_ns = stats::monotonic_ns();
    const auto idx = AMediaCodec_dequeueInputBuffer(g_codec, 10 * 1000);
    stats::video_input_wait(stats::monotonic_ns() - dequeue_start_ns);
    if (idx < 0) {
        stats::increment(Counter::VideoNoBuffer);
        return QueueResult::NoBuffer;
    }

    size_t capacity = 0;
    uint8_t *buffer = AMediaCodec_getInputBuffer(g_codec, idx, &capacity);
    if (!buffer || capacity < size) {
        AMediaCodec_queueInputBuffer(g_codec, idx, 0, 0, 0, 0);
        stats::increment(Counter::VideoTooLarge);
        return QueueResult::TooLarge;
    }
    memcpy(buffer, data, size);
    stats::video_submitted(pts_us, stats::monotonic_ns(), target_ns);
    if (AMediaCodec_queueInputBuffer(g_codec, idx, 0, size, pts_us, 0) != AMEDIA_OK) {
        stats::video_queue_failed(pts_us);
        stats::increment(Counter::VideoQueueError);
        return QueueResult::Error;
    }
    stats::increment(Counter::VideoQueued);
    return QueueResult::Queued;
}

bool replay_idr_locked(bool current_is_idr) {
    return g_idr_replay.before_frame(current_is_idr, [](const uint8_t *data, size_t size, int64_t pts_us) {
        if (queue_access_unit_locked(data, size, pts_us, g_idr_target_ns) != QueueResult::Queued) return false;
        stats::increment(Counter::VideoIdrReplay);
        return true;
    });
}

} // namespace

void fireplay_video_set_surface(void *anw) {
    std::lock_guard<std::mutex> g(g_lock);
    if (g_window != anw) teardown_codec_locked();
    if (g_window) { ANativeWindow_release(g_window); g_window = nullptr; }
    if (anw) {
        g_window = (ANativeWindow *)anw;
        ANativeWindow_acquire(g_window);
        LOGI("surface set %dx%d", ANativeWindow_getWidth(g_window),
             ANativeWindow_getHeight(g_window));
        // If we have buffered SPS+PPS but no codec yet, start now.
        if (playout::video_active() && !g_codec && !g_parameter_sets.csd().empty() &&
            start_codec_locked(g_source_width, g_source_height)) {
            if (!g_processing_idr) replay_idr_locked(false);
        }
    }
}

void fireplay_video_set_source_size(int width, int height) {
    std::lock_guard<std::mutex> g(g_lock);
    if (width > 0 && height > 0) {
        g_source_width = width;
        g_source_height = height;
        LOGI("source size set %dx%d", width, height);
    }
}

void fireplay_video_set_codec(int is_h265) {
    std::lock_guard<std::mutex> g(g_lock);
    if (g_started && g_is_h265 == (bool)is_h265) return;
    teardown_codec_locked();
    g_is_h265 = (bool)is_h265;
    g_parameter_sets.clear();
    g_idr_replay.clear();
    LOGI("codec=%s", g_is_h265 ? "h265" : "h264");
}

void fireplay_video_push_nal(const uint8_t *data, int len, uint64_t pts_ntp,
                            int64_t target_ns, int64_t arrival_ns, int64_t arrival_realtime_ns) {
    if (len <= 0) return;

    std::unique_lock<std::mutex> g(g_lock);
    stats::increment(Counter::VideoReceived);
    stats::increment(Counter::VideoBytes, len);
    // UxPlay prepends updated parameters to the access unit. A running codec
    // gets them in-band. The separate cache is for the next codec start.
    const bool idr = g_parameter_sets.observe(data, len, g_is_h265);
    stats::video_arrived(arrival_ns, arrival_realtime_ns, pts_ntp, idr);
    const int64_t idr_pts_us = idr ? g_pts_counter++ * 33333LL : 0;
    if (idr) {
        g_idr_replay.remember(data, len, idr_pts_us);
        g_idr_target_ns = target_ns;
        g_processing_idr = true;
    }

    const int64_t pts_us = idr ? idr_pts_us : g_pts_counter++ * 33333LL;
    while (playout::video_active()) {
        if (g_window && (g_codec || start_codec_locked(g_source_width, g_source_height)) &&
            replay_idr_locked(idr)) {
            const auto result = queue_access_unit_locked(data, len, pts_us, target_ns);
            if (result != QueueResult::NoBuffer) {
                if (result == QueueResult::Queued && idr) g_idr_replay.idr_submitted();
                break;
            }
        }
        // The compressed-queue producer waits independently. Keep the
        // renderer mutex available to the UI while retaining this unit.
        g.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        g.lock();
    }
    g_processing_idr = false;
}

void fireplay_video_shutdown() {
    std::lock_guard<std::mutex> g(g_lock);
    teardown_codec_locked();
    g_parameter_sets.clear();
    g_idr_replay.clear();
    g_source_width = 1920;
    g_source_height = 1080;
    LOGI("shutdown (codec torn down, surface retained)");
}
