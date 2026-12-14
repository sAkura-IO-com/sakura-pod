#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Blocking game session. Must be called from a task, never from the LVGL task. */
bool th08_session_run(void);

/* Ask the running session to stop at the next frame boundary. */
void th08_session_request_stop(void);

bool th08_session_is_active(void);

/* Returns true when the app key handler should consume the event. */
bool th08_session_button_event(int event);

/* Preflight: data archive is present and readable. Fills reason on failure. */
bool th08_data_available(char* reason, unsigned reason_size);

/* Last session error (human readable, static storage). */
const char* th08_last_error(void);

#ifdef __cplusplus
}
#endif
