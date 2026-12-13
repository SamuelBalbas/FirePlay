#pragma once

const char *fireplay_diagnostic_method(const char *method);
const char *fireplay_diagnostic_path(const char *path);
void fireplay_diagnostic_request(const char *method, const char *path, int status);
void fireplay_diagnostic_event(const char *event);
