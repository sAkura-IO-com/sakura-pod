#include "core/audio/audio_resampler.h"

#include <math.h>
#include <string.h>
#include "dsps_dotprod.h"
#include "esp_heap_caps.h"

#define RS_PI 3.14159265358979323846f

static const uint32_t rates[] = {8000, 16000, 22050, 24000, 32000, 44100, 48000, 88200, 96000};

bool audio_resampler_valid_rate(uint32_t rate)
{
    for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i) {
        if (rates[i] == rate) return true;
    }
    return false;
}

static uint32_t gcd(uint32_t a, uint32_t b)
{
    while (b) {
        uint32_t next = a % b;
        a = b;
        b = next;
    }
    return a;
}

/* The coefficient bank includes the fractional phase retained across output-clock changes. */
static void build_coefficients(audio_resampler_t *rs)
{
    const unsigned taps = AUDIO_RESAMPLER_TAPS;
    const float center = (taps - 1) * 0.5f;
    const float ratio = (float)rs->output_rate / rs->input_rate;
    const float fc = 0.9f * (ratio < 1.0f ? ratio : 1.0f);
    const float ds = RS_PI * fc;
    const float dw = 2.0f * RS_PI / (taps - 1);
    const float cs = cosf(ds), ss = sinf(ds);
    const float cw = cosf(dw), sw = sinf(dw);

    for (unsigned ph = 0; ph < rs->phases; ++ph) {
        const float frac = (float)(ph * rs->phase_ticks + rs->phase_offset) /
                           AUDIO_RESAMPLER_CLOCK;
        const float d0 = frac + taps - 1;
        const float th0 = RS_PI * fc * (d0 - center);
        const float phi0 = dw * d0;
        float s = sinf(th0), c = cosf(th0);
        float cp = cosf(phi0), sp = sinf(phi0);
        float sum = 0.0f;
        float *coef = rs->coefficients + ph * taps;
        for (unsigned j = 0; j < taps; ++j) {
            const float theta = th0 - j * ds;
            const float sinc = fabsf(theta) < 1e-6f ? 1.0f : s / theta;
            const float w = 0.42f - 0.5f * cp + 0.08f * (1.0f - 2.0f * sp * sp);
            /* Truncate fractional Blackman windows outside their support. */
            coef[j] = d0 - j > taps - 1 ? 0.0f : sinc * w;
            sum += coef[j];
            const float sn = s * cs - c * ss;
            c = c * cs + s * ss;
            s = sn;
            const float cpn = cp * cw + sp * sw;
            sp = sp * cw - cp * sw;
            cp = cpn;
        }
        if (fabsf(sum) > 1e-9f) {
            for (unsigned j = 0; j < taps; ++j) coef[j] /= sum;
        }
    }
}

esp_err_t audio_resampler_init(audio_resampler_t *rs, uint32_t input_rate,
                               uint32_t output_rate, unsigned channels)
{
    if (!rs || rs->coefficients || !audio_resampler_valid_rate(input_rate) ||
        !audio_resampler_valid_rate(output_rate) || (channels != 1 && channels != 2)) {
        return ESP_ERR_INVALID_ARG;
    }
    unsigned max_phases = 1;
    for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i) {
        unsigned n = rates[i] / gcd(input_rate, rates[i]);
        if (n > max_phases) max_phases = n;
    }
    float *coef = heap_caps_malloc(max_phases * AUDIO_RESAMPLER_TAPS * sizeof(float),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!coef) return ESP_ERR_NO_MEM;
    memset(rs, 0, sizeof(*rs));
    rs->coefficients = coef;
    rs->input_rate = input_rate;
    rs->channels = channels;
    return audio_resampler_set_rate(rs, output_rate);
}

void audio_resampler_deinit(audio_resampler_t *rs)
{
    if (!rs) return;
    heap_caps_free(rs->coefficients);
    memset(rs, 0, sizeof(*rs));
}

esp_err_t audio_resampler_set_rate(audio_resampler_t *rs, uint32_t output_rate)
{
    if (!rs || !rs->coefficients || !audio_resampler_valid_rate(output_rate)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (rs->output_rate == output_rate) return ESP_OK;
    rs->output_rate = output_rate;
    rs->phases = output_rate / gcd(rs->input_rate, output_rate);
    rs->phase_ticks = AUDIO_RESAMPLER_CLOCK / rs->phases;
    rs->phase_offset = rs->fraction % rs->phase_ticks;
    rs->step = rs->input_rate * (AUDIO_RESAMPLER_CLOCK / output_rate);
    build_coefficients(rs);
    return ESP_OK;
}

void audio_resampler_reset(audio_resampler_t *rs)
{
    if (!rs || !rs->coefficients) return;
    memset(rs->history, 0, sizeof(rs->history));
    rs->head = 0;
    rs->position = rs->loaded = rs->consumed = rs->end = 0;
    rs->fraction = 0;
    rs->eof = rs->filtered = rs->finished = false;
    if (rs->phase_offset) {
        rs->phase_offset = 0;
        build_coefficients(rs);
    }
}

static bool output_complete(const audio_resampler_t *rs)
{
    if (!rs->eof) return false;
    if (!rs->end) return true;
    /* Returning to bypass must not discard an existing FIR tail. */
    unsigned tail = rs->filtered ? AUDIO_RESAMPLER_TAPS - 1 : 0;
    return rs->consumed == rs->end && rs->position >= rs->end + tail;
}

void audio_resampler_eof(audio_resampler_t *rs, uint64_t total_frames)
{
    if (!rs || !rs->coefficients || rs->eof || total_frames < rs->consumed) return;
    rs->eof = true;
    rs->end = total_frames;
    rs->finished = output_complete(rs);
}

bool audio_resampler_drained(const audio_resampler_t *rs)
{
    /* Latch completion so another stream's clock change cannot revive old history. */
    return rs && rs->coefficients && rs->finished;
}

bool audio_resampler_pending(const audio_resampler_t *rs)
{
    if (!rs || !rs->coefficients || audio_resampler_drained(rs)) return false;
    return rs->position < rs->loaded ||
           (rs->eof && rs->consumed == rs->end && rs->end != 0);
}

static void push_frame(audio_resampler_t *rs, float left, float right)
{
    unsigned h = rs->head;
    rs->history[0][h] = rs->history[0][h + AUDIO_RESAMPLER_TAPS] = left;
    rs->history[1][h] = rs->history[1][h + AUDIO_RESAMPLER_TAPS] = right;
    rs->head = (h + 1) % AUDIO_RESAMPLER_TAPS;
    ++rs->loaded;
}

audio_resampler_result_t audio_resampler_process(audio_resampler_t *rs,
    const float *input, size_t frames, float *output, size_t out_cap)
{
    audio_resampler_result_t result = {0};
    if (!rs || !rs->coefficients || (!input && frames) || !output) return result;
    while (result.produced < out_cap && !audio_resampler_drained(rs)) {
        while (rs->loaded <= rs->position) {
            if (rs->eof && rs->consumed == rs->end) {
                push_frame(rs, 0.0f, 0.0f);
            } else if (result.consumed < frames) {
                const float *p = input + result.consumed * rs->channels;
                push_frame(rs, p[0], p[rs->channels - 1]);
                ++rs->consumed;
                ++result.consumed;
            } else {
                return result; /* leave history and fractional cursor frozen */
            }
        }
        float *dst = output + 2 * result.produced;
        if (rs->input_rate == rs->output_rate && rs->position < rs->consumed) {
            unsigned newest = (rs->head + AUDIO_RESAMPLER_TAPS - 1) % AUDIO_RESAMPLER_TAPS;
            dst[0] = rs->history[0][newest];
            dst[1] = rs->history[1][newest];
        } else {
            unsigned phase = rs->fraction / rs->phase_ticks;
            const float *coef = rs->coefficients + phase * AUDIO_RESAMPLER_TAPS;
            dsps_dotprod_f32(rs->history[0] + rs->head, coef, &dst[0], AUDIO_RESAMPLER_TAPS);
            dsps_dotprod_f32(rs->history[1] + rs->head, coef, &dst[1], AUDIO_RESAMPLER_TAPS);
            rs->filtered = true;
        }
        ++result.produced;
        uint32_t next = rs->fraction + rs->step;
        rs->position += next / AUDIO_RESAMPLER_CLOCK;
        rs->fraction = next % AUDIO_RESAMPLER_CLOCK;
        rs->finished = output_complete(rs);
    }
    return result;
}
