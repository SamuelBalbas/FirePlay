// FirePlay audio renderer.
//   - Music app (ct=2 ALAC): decoded by Apple ALAC, pushed to AAudio.
//   - Photos/Video (ct=8 AAC-ELD): decoded by Android MediaCodec, pushed to AAudio.

#include "audio_renderer_aaudio.h"
#include "audio_startup_lead.h"
#include "buffered_audio_io.h"
#include "stats.h"
#include "playout.h"
#include <ALACDecoder.h>
#include <ALACBitUtilities.h>
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <atomic>
#include <array>
#include <mutex>
#include <thread>
#include <vector>
#include <cstring>

#define TAG "FirePlay-audio"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN,  TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

namespace {

namespace stats = fireplay_stats;
namespace playout = fireplay::playout;
using stats::Counter;

constexpr int kSampleRate = 44100;
constexpr int kChannels   = 2;
constexpr int kBitDepth   = 16;
constexpr int kAlacFrameSize = 352;

ALACDecoder *g_alac = nullptr;
AAudioStream *g_stream = nullptr;
std::mutex g_lock;
std::vector<uint8_t> g_pcm_buf;

/* AAC ELD MediaCodec decoder. */
AMediaCodec *g_aac = nullptr;
bool g_aac_started = false;
std::thread g_aac_drain;
std::atomic<bool> g_aac_drain_run{false};
std::atomic<int64_t> g_previous_pcm_target{0};
std::mutex g_audio_startup_lock;
fireplay::AudioStartupLead g_audio_startup;
std::mutex g_audio_pts_lock;
struct AacDeadline { int64_t pts = 0, target = 0; };
std::array<AacDeadline, 256> g_aac_deadlines{};
size_t g_aac_deadline_slot = 0;

void remember_aac_target(int64_t pts, int64_t target) {
    std::lock_guard<std::mutex> lock(g_audio_pts_lock);
    g_aac_deadlines[g_aac_deadline_slot] = {pts, target};
    g_aac_deadline_slot = (g_aac_deadline_slot + 1) % g_aac_deadlines.size();
}

int64_t take_aac_target(int64_t pts) {
    std::lock_guard<std::mutex> lock(g_audio_pts_lock);
    for (auto &entry : g_aac_deadlines) {
        if (entry.pts == pts) {
            const auto target = entry.target;
            entry = {};
            return target;
        }
    }
    return 0;
}

bool audio_presentation(int64_t next_frame, int64_t &audible_ns, bool require_played = false) {
    int64_t played = 0, timestamp = 0;
    if (AAudioStream_getTimestamp(g_stream, CLOCK_MONOTONIC, &played, &timestamp) != AAUDIO_OK) {
        return false;
    }
    const int32_t rate = AAudioStream_getSampleRate(g_stream);
    const auto now = stats::monotonic_ns();
    if (rate <= 0 || timestamp <= 0 || std::abs(now - timestamp) > fireplay::kSecond ||
        (require_played && played < next_frame)) return false;
    const auto samples = next_frame - played;
    if (std::abs(samples) > static_cast<int64_t>(rate) * 2) return false;
    audible_ns = timestamp + samples * fireplay::kSecond / rate;
    return true;
}

void measure_startup_lead(int64_t before_frame, int64_t write_ns) {
    std::optional<int> measured;
    {
        std::lock_guard<std::mutex> lock(g_audio_startup_lock);
        g_audio_startup.first_write(before_frame, write_ns);
        const auto first_frame = g_audio_startup.frame_to_measure(stats::monotonic_ns());
        int64_t first_audible = 0;
        if (first_frame && audio_presentation(*first_frame, first_audible, true)) {
            measured = g_audio_startup.measure_ms(first_audible);
        }
    }
    if (measured) playout::audio_startup_observed(*measured);
}

const uint8_t kAlacCookie[] = {
    0x00, 0x00, 0x01, 0x60, 0x00, 0x10, 0x28, 0x0a,
    0x0e, 0x02, 0x00, 0xff, 0x00, 0x00, 0x10, 0x00,
    0x00, 0x02, 0x80, 0x00, 0x00, 0x00, 0xac, 0x44,
};

bool open_aaudio() {
    AAudioStreamBuilder *b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSampleRate(b, kSampleRate);
    AAudioStreamBuilder_setChannelCount(b, kChannels);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_NONE);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_MEDIA);
    AAudioStreamBuilder_setBufferCapacityInFrames(b, kSampleRate);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &g_stream);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) { LOGE("openStream %d", r); return false; }
    AAudioStream_setBufferSizeInFrames(g_stream, kSampleRate / 4);
    if (AAudioStream_requestStart(g_stream) != AAUDIO_OK) { LOGE("requestStart"); return false; }
    LOGI("AAudio opened: %d Hz, %d ch", kSampleRate, kChannels);
    return true;
}

void open_alac() {
    g_alac = new ALACDecoder();
    if (g_alac->Init((void *)kAlacCookie, sizeof(kAlacCookie)) != 0) {
        LOGE("ALAC init failed"); delete g_alac; g_alac = nullptr;
    } else {
        LOGI("ALAC ready");
    }
}

void write_pcm(const void *pcm, int frames, int64_t target_ns) {
    const auto before_frame = AAudioStream_getFramesWritten(g_stream);
    if (target_ns) {
        const auto previous = g_previous_pcm_target.exchange(target_ns);
        const auto now = stats::monotonic_ns();
        int64_t audible = now;
        const bool timestamp_valid = audio_presentation(before_frame, audible);
        const auto hardware_lead = timestamp_valid ? std::max<int64_t>(0, audible - now) : 0;
        const auto lead = (!previous || !timestamp_valid)
            ? std::max(hardware_lead, playout::audio_startup_lead_ns()) : hardware_lead;
        // Establish the requested phase once, then let the device consume
        // continuous PCM. Re-establish it after a genuine media gap.
        if ((!previous || target_ns - previous > 80 * fireplay::kMs) &&
            !playout::wait_audio(target_ns - lead)) return;
        if (!playout::audio_active()) return;
    }
    const auto write = [pcm](int offset, int remaining) {
        const auto *data = static_cast<const uint8_t *>(pcm) + offset * kChannels * sizeof(int16_t);
        const auto written = AAudioStream_write(g_stream, data, remaining, 100 * 1000 * 1000LL);
        if (written < 0) stats::increment(Counter::AudioWriteError);
        else if (written < remaining) stats::increment(Counter::AudioShortWrite);
        return written;
    };
    const auto write_ns = target_ns ? stats::monotonic_ns() : 0;
    const auto written = target_ns
        ? fireplay::write_buffered_pcm(frames, write, playout::audio_active, [] {
            return playout::wait_audio(stats::monotonic_ns() + 2 * fireplay::kMs);
        })
        : write(0, frames);
    const auto total_written = AAudioStream_getFramesWritten(g_stream);
    const auto total_read = AAudioStream_getFramesRead(g_stream);
    stats::audio_level(total_written - total_read, AAudioStream_getXRunCount(g_stream));
    if (target_ns && written > 0) {
        measure_startup_lead(before_frame, write_ns);
        int64_t first_audible = 0, next_audible = 0;
        if (audio_presentation(before_frame, first_audible) && audio_presentation(total_written, next_audible)) {
            playout::audio_sample(first_audible - target_ns,
                                  std::max<int64_t>(0, next_audible - stats::monotonic_ns()));
        }
    }
}

void aac_drain() {
    int rendered = 0;
    while (g_aac_drain_run.load()) {
        AMediaCodecBufferInfo info;
        ssize_t idx = AMediaCodec_dequeueOutputBuffer(g_aac, &info, 10 * 1000);
        if (idx >= 0) {
            size_t cap = 0;
            uint8_t *out = AMediaCodec_getOutputBuffer(g_aac, idx, &cap);
            if (out && info.size > 0 && g_stream) {
                int frames = info.size / (kChannels * sizeof(int16_t));
                write_pcm(out + info.offset, frames, take_aac_target(info.presentationTimeUs));
                rendered++;
                if (rendered <= 3 || rendered % 200 == 0)
                    LOGI("aac out#%d size=%d frames=%d", rendered, info.size, frames);
            }
            AMediaCodec_releaseOutputBuffer(g_aac, idx, false);
        } else if (idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat *f = AMediaCodec_getOutputFormat(g_aac);
            LOGI("aac out format: %s", AMediaFormat_toString(f));
            AMediaFormat_delete(f);
        }
    }
}

bool open_aac_eld() {
    g_aac = AMediaCodec_createDecoderByType("audio/mp4a-latm");
    if (!g_aac) { LOGE("create aac decoder failed"); return false; }
    AMediaFormat *fmt = AMediaFormat_new();
    AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, "audio/mp4a-latm");
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_SAMPLE_RATE, kSampleRate);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_CHANNEL_COUNT, kChannels);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_AAC_PROFILE, 39);  // AAC_OBJECT_ELD
    /* AudioSpecificConfig for AAC ELD 44.1kHz stereo:
       AOT escape(11111) + (39-32)=7 (000111) + SRI 4 (0100) + ChCfg 2 (0010)
       = 1111 1000 1110 1000 0100 0010 = 0xF8 0xE8 0x42 */
    /* From UxPlay GStreamer caps: codec_data=f8e85000 for AAC-ELD 44.1kHz/2ch. */
    static const uint8_t csd[] = { 0xF8, 0xE8, 0x50, 0x00 };
    AMediaFormat_setBuffer(fmt, "csd-0", (void *)csd, sizeof(csd));
    media_status_t s = AMediaCodec_configure(g_aac, fmt, nullptr, nullptr, 0);
    AMediaFormat_delete(fmt);
    if (s != AMEDIA_OK) { LOGE("aac configure %d", s); return false; }
    if (AMediaCodec_start(g_aac) != AMEDIA_OK) { LOGE("aac start"); return false; }
    g_aac_started = true;
    g_aac_drain_run = true;
    g_aac_drain = std::thread(aac_drain);
    LOGI("AAC-ELD decoder started");
    return true;
}

void close_aac_eld() {
    g_aac_drain_run = false;
    if (g_aac_drain.joinable()) g_aac_drain.join();
    if (g_aac) {
        if (g_aac_started) AMediaCodec_stop(g_aac);
        AMediaCodec_delete(g_aac);
        g_aac = nullptr;
        g_aac_started = false;
    }
}

} // namespace

void fireplay_audio_init() {
    std::lock_guard<std::mutex> g(g_lock);
    if (!g_alac)   open_alac();
    if (!g_stream) open_aaudio();
    g_pcm_buf.assign(kAlacFrameSize * kChannels * sizeof(int16_t) * 4, 0);
}

void fireplay_audio_shutdown() {
    std::lock_guard<std::mutex> g(g_lock);
    close_aac_eld();
    {
        std::lock_guard<std::mutex> lock(g_audio_pts_lock);
        g_aac_deadlines.fill({});
        g_aac_deadline_slot = 0;
    }
    g_previous_pcm_target = 0;
    {
        std::lock_guard<std::mutex> lock(g_audio_startup_lock);
        g_audio_startup = {};
    }
    if (g_stream) {
        AAudioStream_requestStop(g_stream);
        AAudioStream_close(g_stream);
        g_stream = nullptr;
    }
    stats::audio_level(0, 0);
    if (g_alac) { delete g_alac; g_alac = nullptr; }
}

void fireplay_audio_push_alac(const uint8_t *encoded, int encoded_len, int64_t target_ns) {
    std::lock_guard<std::mutex> g(g_lock);
    if (!g_alac || !g_stream || encoded_len <= 0) {
        stats::increment(Counter::AudioDropped);
        return;
    }
    BitBuffer bits;
    BitBufferInit(&bits, const_cast<uint8_t *>(encoded), (uint32_t)encoded_len);
    uint32_t out_frames = 0;
    if (g_alac->Decode(&bits, g_pcm_buf.data(), kAlacFrameSize, kChannels, &out_frames) != 0) {
        stats::increment(Counter::AudioDropped);
        return;
    }
    if (out_frames) write_pcm(g_pcm_buf.data(), out_frames, target_ns);
}

void fireplay_audio_push_aac_eld(const uint8_t *encoded, int encoded_len, int64_t target_ns) {
    std::lock_guard<std::mutex> g(g_lock);
    if (!g_stream) open_aaudio();
    if ((!g_aac && !open_aac_eld()) || encoded_len <= 0) {
        stats::increment(Counter::AudioDropped);
        return;
    }
    const auto dequeue = [] { return AMediaCodec_dequeueInputBuffer(g_aac, 10 * 1000); };
    const auto input = target_ns
        ? fireplay::buffered_audio_input(AMEDIACODEC_INFO_TRY_AGAIN_LATER,
                                        dequeue, playout::audio_active, playout::audio_codec_wait)
        : std::optional<int64_t>{dequeue()};
    if (!input) return;  // Cancellation precedes both producer and feeder joins.
    const auto idx = *input;
    if (idx < 0) {
        stats::increment(Counter::AudioDropped);
        return;
    }
    size_t cap = 0;
    uint8_t *buf = AMediaCodec_getInputBuffer(g_aac, idx, &cap);
    if (!buf || (int)cap < encoded_len) {
        AMediaCodec_queueInputBuffer(g_aac, idx, 0, 0, 0, 0);
        stats::increment(Counter::AudioDropped);
        return;
    }
    memcpy(buf, encoded, encoded_len);
    static int n = 0;
    n++;
    int64_t pts = (int64_t)n * 10000LL;
    if (target_ns) remember_aac_target(pts, target_ns);
    if (AMediaCodec_queueInputBuffer(g_aac, idx, 0, encoded_len, pts, 0) != AMEDIA_OK) {
        if (target_ns) take_aac_target(pts);
        stats::increment(Counter::AudioDropped);
    }
}
