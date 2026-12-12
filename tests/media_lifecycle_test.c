#include "../lib-uxplay/raop.c"
#include "../lib-uxplay/httpd.c"

static bool audio_stopped, video_stopped;
static bool audio_cancelled, video_cancelled;
static unsigned audio_ends, video_ends, both_ends, probes_closed;

void logger_log(logger_t *logger, int level, const char *format, ...) {
    (void) logger;
    (void) level;
    (void) format;
}

void http_request_destroy(http_request_t *request) { (void) request; }
void raop_rtp_stop(raop_rtp_t *stream) { assert(stream); audio_stopped = true; }
void raop_rtp_mirror_stop(raop_rtp_mirror_t *stream) { assert(stream); video_stopped = true; }
void raop_rtp_destroy(raop_rtp_t *stream) { assert(!stream || audio_stopped); }
void raop_rtp_mirror_destroy(raop_rtp_mirror_t *stream) { assert(!stream || video_stopped); }
void raop_ntp_destroy(raop_ntp_t *timing) { (void) timing; }

static void ended(void *opaque, bool audio, bool video) {
    (void) opaque;
    if (audio) { assert(audio_cancelled && audio_stopped); ++audio_ends; }
    if (video) { assert(video_cancelled && video_stopped); ++video_ends; }
    if (audio && video) ++both_ends;
}

static void stopping(void *opaque, bool audio, bool video) {
    (void) opaque;
    if (audio) { assert(!audio_stopped); audio_cancelled = true; }
    if (video) { assert(!video_stopped); video_cancelled = true; }
}

static void remove_media(void *opaque) {
    raop_conn_t *connection = opaque;
    if (!connection->audio_started && !connection->video_started) ++probes_closed;
    raop_destroy_media(connection);
}

int main(void) {
    raop_t receiver = {.callbacks = {.media_end = ended, .media_stopping = stopping}};
    raop_conn_t media = {.raop = &receiver, .audio_started = true, .video_started = true};
    media.raop_rtp = (raop_rtp_t *) &receiver;
    media.raop_rtp_mirror = (raop_rtp_mirror_t *) &receiver;
    raop_conn_t probe = {.raop = &receiver};
    remove_media(&probe);
    assert(probes_closed == 1 && audio_ends == 0 && video_ends == 0);
    assert(!audio_stopped && !video_stopped);
    puts("A connection without media leaves the render active");

    raop_stop_media(&media, true, false);
    assert(audio_ends == 1 && video_ends == 0 && !video_stopped);
    raop_destroy_media(&media);
    assert(audio_ends == 1 && video_ends == 1 && both_ends == 0);
    assert(!media.raop_rtp && !media.raop_rtp_mirror && !media.raop_ntp);
    puts("Partial audio teardown preserves video and each end is emitted after the stop");

    media = (raop_conn_t){.raop = &receiver, .audio_started = true, .video_started = true};
    media.raop_rtp = (raop_rtp_t *) &receiver;
    media.raop_rtp_mirror = (raop_rtp_mirror_t *) &receiver;
    audio_stopped = video_stopped = false;
    audio_cancelled = video_cancelled = false;
    raop_conn_t current = {.raop = &receiver};
    http_connection_t connections[] = {
        {.connected = 1, .socket_fd = -1, .user_data = &media, .type = CONNECTION_TYPE_RAOP},
        {.connected = 1, .socket_fd = -1, .user_data = &current, .type = CONNECTION_TYPE_UNKNOWN},
        {.connected = 1, .socket_fd = -1, .user_data = &probe, .type = CONNECTION_TYPE_UNKNOWN}
    };
    httpd_t http = {.callbacks.conn_destroy = remove_media, .connections = connections,
                    .max_connections = 3, .open_connections = 3};
    httpd_remove_known_connections_now(&http, &current);
    assert(audio_stopped && video_stopped && both_ends == 1);
    assert(!connections[0].connected && connections[1].connected && connections[2].connected);
    assert(http.open_connections == 2 && !media.raop_rtp && !media.raop_rtp_mirror);
    puts("Nohold removes and stops the previous media before returning to the new request");

    audio_stopped = video_stopped = false;
    current.raop_rtp = (raop_rtp_t *) &receiver;
    current.raop_rtp_mirror = (raop_rtp_mirror_t *) &receiver;
    raop_destroy_media(&current);
    assert(audio_ends == 2 && video_ends == 2 && both_ends == 1);
    puts("Unstarted objects can be discarded without a renderer end callback");
}
