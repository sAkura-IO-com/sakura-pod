/**
 * @file dm_audio.h
 * @brief BGM streaming + SFX mixing for the danmaku engine.
 *
 * The engine only bumps per-effect counters; this module owns the audio task,
 * decodes nothing (the pack stores ready 44.1 kHz stereo s16 PCM) and streams
 * the stage track straight out of the user's thbgm.dat.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace dm_audio {

bool start(const uint8_t *pack, size_t pack_size);
void stop();
void trigger(int effect);
/** Music keeps playing when false is only used for hard pauses. */
void set_music(bool on);
void set_volumes(int bgm_percent, int sfx_percent);

}  // namespace dm_audio
