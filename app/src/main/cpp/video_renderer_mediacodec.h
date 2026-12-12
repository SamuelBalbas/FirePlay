#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void fireplay_video_set_surface(void *anativewindow);
void fireplay_video_set_codec(int is_h265);
void fireplay_video_set_source_size(int width, int height);
void fireplay_video_push_nal(const uint8_t *data, int data_len, uint64_t pts_ntp,
                            int64_t target_ns, int64_t arrival_ns, int64_t arrival_realtime_ns);
void fireplay_video_shutdown();

#ifdef __cplusplus
}
#endif
