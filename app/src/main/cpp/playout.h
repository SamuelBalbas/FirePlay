#pragma once

#include "playout_clock.h"

namespace fireplay::playout {

void start_audio(bool screen_audio);
void start_video();
void cancel(bool audio, bool video);
void join(bool audio, bool video);
bool enqueue_audio(const uint8_t *data, size_t size, int codec, MediaTime time);
void enqueue_video(const uint8_t *data, size_t size, MediaTime time);
bool video_active();
bool audio_active();
bool wait_audio(int64_t deadline_ns);
void audio_codec_wait();
void set_audio_startup_lead(int milliseconds);
int64_t audio_startup_lead_ns();
void audio_startup_observed(int milliseconds);
void audio_sample(int64_t audible_error_ns, int64_t predicted_lead_ns);
void output(int64_t target_ns, int64_t now_ns, bool omitted);
void video_paused();
int64_t display_lead_ns();
char mode();
void report(bool final);
void display_information(float refresh_rate, const char *modes);

} // namespace fireplay::playout
