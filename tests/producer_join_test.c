/* Build once for each of TEST_AUDIO, TEST_MIRROR and TEST_NTP. */
#include <fcntl.h>

#if defined(TEST_AUDIO)
#include "../lib-uxplay/raop_rtp.c"
void raop_buffer_flush(raop_buffer_t *buffer, int seq) { (void) buffer; (void) seq; }
#elif defined(TEST_MIRROR)
#include "../lib-uxplay/raop_rtp_mirror.c"
#elif defined(TEST_NTP)
#include "../lib-uxplay/raop_ntp.c"
#else
#error Select a producer
#endif

void logger_log(logger_t *logger, int level, const char *format, ...) {
    (void) logger;
    (void) level;
    (void) format;
}

static void *finish(void *arg) {
    *(bool *) arg = true;
    return NULL;
}

int main(void) {
    int fds[2];
    bool finished = false;
    assert(pipe(fds) == 0);

#if defined(TEST_AUDIO)
    raop_rtp_t producer = {.running = 0, .joined = 0, .csock = fds[0], .dsock = -1};
    thread_handle_t *thread = &producer.thread;
    const char *name = "audio";
#define stop_producer() raop_rtp_stop(&producer)
#elif defined(TEST_MIRROR)
    raop_rtp_mirror_t producer = {.running = 0, .joined = 0, .mirror_data_sock = fds[0]};
    thread_handle_t *thread = &producer.thread_mirror;
    const char *name = "mirror";
#define stop_producer() raop_rtp_mirror_stop(&producer)
#else
    raop_ntp_t producer = {.running = 0, .joined = 0, .tsock = fds[0]};
    MUTEX_CREATE(producer.wait_mutex);
    COND_CREATE(producer.wait_cond);
    thread_handle_t *thread = &producer.thread;
    const char *name = "NTP";
#define stop_producer() raop_ntp_stop(&producer)
#endif

    MUTEX_CREATE(producer.run_mutex);
    assert(pthread_create(thread, NULL, finish, &finished) == 0);
    stop_producer();
    assert(producer.joined && finished);
    assert(fcntl(fds[0], F_GETFD) == -1 && errno == EBADF);

    /* A second stop must leave the same descriptor intact after reuse. */
    assert(dup2(fds[1], fds[0]) == fds[0]);
    stop_producer();
    assert(fcntl(fds[0], F_GETFD) >= 0);
    close(fds[0]);
    close(fds[1]);
    MUTEX_DESTROY(producer.run_mutex);
#if defined(TEST_NTP)
    COND_DESTROY(producer.wait_cond);
    MUTEX_DESTROY(producer.wait_mutex);
#endif
    printf("%s: stopped producer joined, descriptor closed once\n", name);
}
