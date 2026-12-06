#include "core/audio/audio_mixer.h"
#include "core/audio/audio_resampler.h"

#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"

#define FIFO_FRAMES 4096u
#define GAIN_ONE 32768u
#define GAIN_RAMP_MS 5u
#define BEEP_AMP_Q15 26214
#define BEEP_DUCK_Q15 16384
#define BEEP_EDGE_MS 5u
#define BEEP_DECAY_STEPS 32u
#define MIX_PI 3.14159265358979323846f

typedef struct {
    bool active, paused, eof;
    audio_usage_t usage;
    float *fifo;
    size_t head, count;
    uint64_t accepted, rendered;
    audio_resampler_t resampler;
    float gain, target, gain_step;
    uint32_t ramp_left;
} mixer_stream_t;

typedef struct {
    uint32_t phase, increment;
    uint16_t hz;
    bool decay;
    uint64_t elapsed, duration; /* common-clock ticks, preserved on route changes */
} mixer_beep_t;

struct audio_mixer {
    mixer_stream_t streams[AUDIO_STREAM_LIMIT];
    uint32_t rate;
    uint16_t fade;
    mixer_beep_t beep;
    int16_t sine[256];
    uint16_t decay[BEEP_DECAY_STEPS];
    /* All workspaces live with the mixer in PSRAM, not on the renderer stack. */
    float media[AUDIO_RENDER_FRAMES * 2];
    float system[AUDIO_RENDER_FRAMES * 2];
    float scratch[AUDIO_RENDER_FRAMES * 2];
};

static mixer_stream_t *stream_at(audio_mixer_t *m, unsigned slot)
{
    return m && slot < AUDIO_STREAM_LIMIT && m->streams[slot].active ?
           &m->streams[slot] : NULL;
}

static bool stream_has_work(const mixer_stream_t *s)
{
    return s->active && !s->paused &&
           (s->count != 0 || audio_resampler_pending(&s->resampler));
}

static bool beep_active(const audio_mixer_t *m)
{
    return m->beep.elapsed < m->beep.duration;
}

audio_mixer_t *audio_mixer_create(void)
{
    audio_mixer_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!m) return NULL;
    m->rate = 48000;
    m->fade = GAIN_ONE;
    for (unsigned i = 0; i < 256; ++i) {
        m->sine[i] = (int16_t)(sinf(2.0f * MIX_PI * i / 256.0f) * 32767.0f);
    }
    for (unsigned i = 0; i < BEEP_DECAY_STEPS; ++i) {
        m->decay[i] = (uint16_t)(expf(-4.0f * i / (BEEP_DECAY_STEPS - 1)) * 32767.0f);
    }
    return m;
}

void audio_mixer_destroy(audio_mixer_t *m)
{
    if (!m) return;
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) audio_mixer_close(m, i);
    heap_caps_free(m);
}

esp_err_t audio_mixer_open(audio_mixer_t *m, unsigned slot, const audio_stream_config_t *config)
{
    if (!m || slot >= AUDIO_STREAM_LIMIT || !config ||
        !audio_resampler_valid_rate(config->sample_rate) ||
        (config->channels != 1 && config->channels != 2) ||
        (config->usage != AUDIO_USAGE_MEDIA && config->usage != AUDIO_USAGE_SYSTEM)) {
        return ESP_ERR_INVALID_ARG;
    }
    mixer_stream_t *s = &m->streams[slot];
    if (s->active) return ESP_ERR_INVALID_STATE;
    s->fifo = heap_caps_malloc(FIFO_FRAMES * config->channels * sizeof(float),
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s->fifo) return ESP_ERR_NO_MEM;
    esp_err_t err = audio_resampler_init(&s->resampler, config->sample_rate,
                                        m->rate, config->channels);
    if (err != ESP_OK) {
        heap_caps_free(s->fifo);
        memset(s, 0, sizeof(*s));
        return err;
    }
    s->active = true;
    s->paused = config->paused;
    s->usage = config->usage;
    s->gain = s->target = GAIN_ONE;
    return ESP_OK;
}

void audio_mixer_close(audio_mixer_t *m, unsigned slot)
{
    mixer_stream_t *s = stream_at(m, slot);
    if (!s) return;
    audio_resampler_deinit(&s->resampler);
    heap_caps_free(s->fifo);
    memset(s, 0, sizeof(*s));
}

size_t audio_mixer_write(audio_mixer_t *m, unsigned slot, const float *pcm, size_t frames)
{
    mixer_stream_t *s = stream_at(m, slot);
    if (!s || !pcm || s->eof) return 0;
    if (frames > FIFO_FRAMES - s->count) frames = FIFO_FRAMES - s->count;
    size_t tail = (s->head + s->count) % FIFO_FRAMES;
    size_t first = FIFO_FRAMES - tail;
    if (first > frames) first = frames;
    unsigned channels = s->resampler.channels;
    memcpy(s->fifo + tail * channels, pcm, first * channels * sizeof(float));
    if (frames > first) {
        memcpy(s->fifo, pcm + first * channels, (frames - first) * channels * sizeof(float));
    }
    s->count += frames;
    s->accepted += frames;
    return frames;
}

void audio_mixer_pause(audio_mixer_t *m, unsigned slot, bool paused)
{
    mixer_stream_t *s = stream_at(m, slot);
    if (s) s->paused = paused;
}

void audio_mixer_flush(audio_mixer_t *m, unsigned slot)
{
    mixer_stream_t *s = stream_at(m, slot);
    if (!s) return;
    s->head = s->count = 0;
    s->accepted = s->rendered = 0;
    s->eof = false;
    audio_resampler_reset(&s->resampler);
}

void audio_mixer_eof(audio_mixer_t *m, unsigned slot)
{
    mixer_stream_t *s = stream_at(m, slot);
    if (!s || s->eof) return;
    s->eof = true;
    audio_resampler_eof(&s->resampler, s->accepted);
}

void audio_mixer_gain(audio_mixer_t *m, unsigned slot, uint16_t gain_q15)
{
    mixer_stream_t *s = stream_at(m, slot);
    if (!s) return;
    if (gain_q15 > GAIN_ONE) gain_q15 = GAIN_ONE;
    if (s->target == gain_q15) return;
    s->target = gain_q15;
    s->ramp_left = m->rate * GAIN_RAMP_MS / 1000;
    if (!s->ramp_left) s->ramp_left = 1;
    s->gain_step = (s->target - s->gain) / s->ramp_left;
}

void audio_mixer_state(const audio_mixer_t *m, unsigned slot, audio_mixer_stream_state_t *state)
{
    if (!state) return;
    memset(state, 0, sizeof(*state));
    if (!m || slot >= AUDIO_STREAM_LIMIT || !m->streams[slot].active) return;
    const mixer_stream_t *s = &m->streams[slot];
    state->active = true;
    state->paused = s->paused;
    state->eof = s->eof;
    state->drained = s->eof && s->count == 0 && audio_resampler_drained(&s->resampler);
    state->sample_rate = s->resampler.input_rate;
    state->usage = s->usage;
    state->buffered_frames = s->count;
    state->accepted_frames = s->accepted;
    state->rendered_frames = s->rendered;
}

esp_err_t audio_mixer_set_rate(audio_mixer_t *m, uint32_t sample_rate)
{
    if (!m || !audio_resampler_valid_rate(sample_rate)) return ESP_ERR_INVALID_ARG;
    if (m->rate == sample_rate) return ESP_OK;
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
        mixer_stream_t *s = &m->streams[i];
        if (!s->active) continue;
        /* Preallocated banks: validation above makes the whole update infallible. */
        audio_resampler_set_rate(&s->resampler, sample_rate);
        if (s->ramp_left) {
            s->ramp_left = ((uint64_t)s->ramp_left * sample_rate + m->rate - 1) / m->rate;
            s->gain_step = (s->target - s->gain) / s->ramp_left;
        }
    }
    m->rate = sample_rate;
    m->beep.increment = (uint32_t)(((uint64_t)m->beep.hz << 32) / sample_rate);
    return ESP_OK;
}

uint32_t audio_mixer_rate(const audio_mixer_t *m)
{
    return m ? m->rate : 48000;
}

uint32_t audio_mixer_preferred_rate(const audio_mixer_t *m)
{
    if (m) {
        for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
            const mixer_stream_t *s = &m->streams[i];
            if (!s->active) continue;
            uint32_t rate = s->resampler.input_rate;
            return (rate == 32000 || rate == 44100 || rate == 48000 ||
                    rate == 88200 || rate == 96000) ? rate : 48000;
        }
    }
    return 48000;
}

bool audio_mixer_has_work(const audio_mixer_t *m)
{
    if (!m) return false;
    if (beep_active(m)) return true;
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
        if (stream_has_work(&m->streams[i])) return true;
    }
    return false;
}

void audio_mixer_beep(audio_mixer_t *m, uint16_t hz, uint16_t ms, bool decay)
{
    if (!m) return;
    mixer_beep_t *b = &m->beep;
    memset(b, 0, sizeof(*b)); /* newest request replaces, never queues an old tone */
    if (!hz || !ms) return;
    b->hz = hz;
    b->increment = (uint32_t)(((uint64_t)hz << 32) / m->rate);
    b->duration = (uint64_t)ms * (AUDIO_RESAMPLER_CLOCK / 1000);
    b->decay = decay;
}

void audio_mixer_cancel_beep(audio_mixer_t *m)
{
    if (m) memset(&m->beep, 0, sizeof(m->beep));
}

void audio_mixer_set_fade(audio_mixer_t *m, uint16_t gain_q15)
{
    /* Zero must silence system streams and beep as well as media. */
    if (m) m->fade = gain_q15 > GAIN_ONE ? GAIN_ONE : gain_q15;
}

static float beep_sample(audio_mixer_t *m, float *duck)
{
    *duck = 1.0f;
    if (!beep_active(m)) return 0.0f;
    mixer_beep_t *b = &m->beep;
    uint64_t remain = b->duration - b->elapsed;
    const uint32_t edge = BEEP_EDGE_MS * (AUDIO_RESAMPLER_CLOCK / 1000);
    uint32_t a = b->elapsed < edge ? b->elapsed * 32767 / edge : 32767;
    uint32_t r = remain < edge ? remain * 32767 / edge : 32767;
    uint32_t env = (a * r) >> 15;
    /* Duck follows attack/release, not the optional exponential tone decay. */
    *duck = 1.0f - (1.0f - (float)BEEP_DUCK_Q15 / GAIN_ONE) * ((float)env / GAIN_ONE);
    if (b->decay) {
        unsigned di = b->elapsed * BEEP_DECAY_STEPS / b->duration;
        if (di >= BEEP_DECAY_STEPS) di = BEEP_DECAY_STEPS - 1;
        env = (env * m->decay[di]) >> 15;
    }
    int32_t sample = m->sine[b->phase >> 24];
    b->phase += b->increment;
    b->elapsed += AUDIO_RESAMPLER_CLOCK / m->rate;
    return (float)((sample * BEEP_AMP_Q15 >> 15) * (int32_t)env >> 15) * (1.0f / 32768.0f);
}

static float clamp_f32(float sample)
{
    if (sample >= 1.0f) return 1.0f;
    if (sample <= -1.0f) return -1.0f;
    if (!(sample > -1.0f && sample < 1.0f)) return 0.0f; /* NaN 归零防污染 */
    return sample;
}

bool audio_mixer_render(audio_mixer_t *m, float *out, size_t frames,
                        uint64_t source_totals[AUDIO_STREAM_LIMIT])
{
    if (source_totals) {
        for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
            source_totals[i] = m ? m->streams[i].rendered : 0;
        }
    }
    if (!out || frames > AUDIO_RENDER_FRAMES) return false;
    memset(out, 0, frames * 2 * sizeof(float));
    if (!m || !frames) return false;
    memset(m->media, 0, frames * 2 * sizeof(float));
    memset(m->system, 0, frames * 2 * sizeof(float));
    bool active = beep_active(m);
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
        mixer_stream_t *s = &m->streams[i];
        if (!stream_has_work(s)) continue;
        float *mix = s->usage == AUDIO_USAGE_SYSTEM ? m->system : m->media;
        size_t offset = 0;
        while (offset < frames) {
            size_t span = FIFO_FRAMES - s->head;
            if (span > s->count) span = s->count;
            audio_resampler_result_t r = audio_resampler_process(&s->resampler,
                s->fifo + s->head * s->resampler.channels, span,
                m->scratch, frames - offset);
            s->head = (s->head + r.consumed) % FIFO_FRAMES;
            s->count -= r.consumed;
            s->rendered += r.consumed;
            if (!r.produced && !r.consumed) break;
            active = true;
            for (size_t j = 0; j < r.produced; ++j) {
                if (s->ramp_left) {
                    s->gain += s->gain_step;
                    if (--s->ramp_left == 0) s->gain = s->target;
                }
                float gain = s->gain / GAIN_ONE;
                mix[2 * (offset + j)] += m->scratch[2 * j] * gain;
                mix[2 * (offset + j) + 1] += m->scratch[2 * j + 1] * gain;
            }
            offset += r.produced;
        }
    }
    float fade = (float)m->fade / GAIN_ONE;
    for (size_t j = 0; j < frames; ++j) {
        float duck;
        float beep = beep_sample(m, &duck);
        for (unsigned ch = 0; ch < 2; ++ch) {
            size_t p = 2 * j + ch;
            out[p] = clamp_f32((m->media[p] * duck + m->system[p] + beep) * fade);
        }
    }
    if (source_totals) {
        for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) source_totals[i] = m->streams[i].rendered;
    }
    return active;
}
