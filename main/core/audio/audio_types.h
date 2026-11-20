#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AUDIO_STREAM_LIMIT 4
#define AUDIO_RENDER_FRAMES 512
#define AUDIO_STREAM_INVALID 0u

typedef uint32_t audio_stream_t;
typedef uint32_t audio_session_t;

typedef enum {
    AUDIO_USAGE_MEDIA = 0,
    AUDIO_USAGE_SYSTEM,
} audio_usage_t;

typedef enum {
    AUDIO_ROUTE_NONE = 0,
    AUDIO_ROUTE_WIRED,
    AUDIO_ROUTE_BLUETOOTH,
} audio_route_t;

typedef enum {
    AUDIO_COMMAND_PLAY = 0,
    AUDIO_COMMAND_PAUSE,
    AUDIO_COMMAND_TOGGLE,
    AUDIO_COMMAND_NEXT,
    AUDIO_COMMAND_PREVIOUS,
    AUDIO_COMMAND_STOP,
    AUDIO_COMMAND_INTERRUPTED,
} audio_command_t;

typedef struct {
    uint32_t sample_rate;
    uint8_t channels;
    audio_usage_t usage;
    audio_session_t session;
    bool paused;
} audio_stream_config_t;

typedef struct {
    bool paused;
    bool interrupted;
    bool draining;
    size_t buffered_frames;
    uint64_t accepted_frames;
    uint64_t rendered_frames;
    uint64_t submitted_frames;
    uint64_t canceled_frames;
} audio_stream_status_t;

typedef struct {
    audio_route_t route;
    uint32_t sample_rate;
    uint8_t volume;
    uint8_t streams;
    bool bluetooth_ready;
    bool media_blocked;
    bool boot_pending;
    bool shutting_down;
    uint32_t underruns; /* Live-source starvation episodes, not missing frames. */
} audio_system_status_t;

typedef struct {
    audio_command_t command;
    uint32_t epoch;
} audio_session_event_t;

/* Copy the event, including epoch, when handing work to another task. */
typedef void (*audio_session_cb_t)(const audio_session_event_t *event, void *context);
