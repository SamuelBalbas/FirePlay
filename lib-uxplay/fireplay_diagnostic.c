#include "fireplay_diagnostic.h"

#include <stddef.h>
#include <string.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif

const char *fireplay_diagnostic_method(const char *method) {
    static const char *const methods[] = {"GET", "POST", "PUT", "SETUP", "OPTIONS",
        "RECORD", "GET_PARAMETER", "SET_PARAMETER", "FLUSH", "TEARDOWN"};
    for (size_t i = 0; method && i < sizeof(methods) / sizeof(*methods); ++i) {
        if (!strcmp(method, methods[i])) return methods[i];
    }
    return "otro";
}

const char *fireplay_diagnostic_path(const char *path) {
    static const char *const paths[] = {"/", "/info", "/server-info", "/play", "/playback-info",
        "/feedback", "/reverse", "/stop", "/scrub", "/rate", "/action", "/setProperty",
        "/getProperty", "/pair-setup", "/pair-verify", "/pair-pin-start", "/pair-setup-pin",
        "/fp-setup", "/fp-setup2", "/audioMode"};
    const size_t length = path ? strcspn(path, "?#") : 0;
    for (size_t i = 0; i < sizeof(paths) / sizeof(*paths); ++i) {
        if (length == strlen(paths[i]) && !strncmp(path, paths[i], length)) return paths[i];
    }
    return "otra";
}

void fireplay_diagnostic_request(const char *method, const char *path, int status) {
#ifdef __ANDROID__
    const char *route = fireplay_diagnostic_path(path);
    if (!strcmp(route, "/feedback")) return;
    __android_log_print(ANDROID_LOG_INFO, "FirePlay-stats", "kind=request method=%s path=%s code=%d",
                        fireplay_diagnostic_method(method), route, status);
#else
    (void)method; (void)path; (void)status;
#endif
}

void fireplay_diagnostic_event(const char *event) {
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "FirePlay-stats", "kind=event event=%s", event);
#else
    (void)event;
#endif
}
