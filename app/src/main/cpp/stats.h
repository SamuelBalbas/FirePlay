#pragma once

#include <cstdint>

namespace fireplay_stats {

enum class Counter {
    VideoReceived, VideoQueued, VideoPresented, VideoNoBuffer, VideoTooLarge,
    VideoNoSurface, VideoCodecStopped, VideoQueueError, VideoRenderError,
    VideoBytes, VideoIdr, VideoNoTimestamp, VideoUnmatched, VideoTrackingOverflow,
    AudioReceived, AudioDropped, AudioShortWrite, AudioWriteError,
    VideoIdrReplay, VideoWaitingForIdr, Count
};

int64_t monotonic_ns();
int64_t realtime_ns();
void increment(Counter counter, uint64_t amount = 1);
void start();
void stop();
void connection_opened();
void connection_closed();
void mirroring(bool running);

void video_arrived(int64_t arrival_ns, int64_t arrival_realtime_ns, uint64_t source_ns, bool idr);
void video_input_wait(int64_t elapsed_ns);
void video_submitted(int64_t pts_us, int64_t submitted_ns, int64_t target_ns = 0);
void video_queue_failed(int64_t pts_us);
int64_t video_output(int64_t pts_us, int64_t output_ns);
void video_codec_started(const char *name, int width, int height);
void video_codec_stopped();
void audio_level(int64_t pending_frames, int32_t xruns);

} // namespace fireplay_stats
