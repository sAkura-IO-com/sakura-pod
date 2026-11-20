#!/usr/bin/env python3
"""Compile real mixer/SRC C with host heap/DSP stubs; no service/route concurrency claim."""

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
STUBS = {
    "esp_err.h": """#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
""",
    "esp_heap_caps.h": """#pragma once
#include <stddef.h>
#define MALLOC_CAP_SPIRAM 1u
#define MALLOC_CAP_8BIT 2u
void *heap_caps_malloc(size_t n, unsigned caps);
void *heap_caps_calloc(size_t n, size_t size, unsigned caps);
void heap_caps_free(void *p);
""",
    "dsps_dotprod.h": """#pragma once
#include "esp_err.h"
esp_err_t dsps_dotprod_f32(const float *a, const float *b, float *out, int n);
""",
}

HARNESS = r'''
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "core/audio/audio_mixer.h"
#include "core/audio/audio_resampler.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)
#define PI 3.14159265358979323846
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
static bool hot;
static size_t allocations, fail_at, live_blocks, live_bytes, peak_bytes, dots;
static struct { void *ptr; size_t size; } blocks[128];

void *heap_caps_malloc(size_t n, unsigned caps) {
    CHECK(!hot && caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (++allocations == fail_at) return NULL;
    void *p = malloc(n); CHECK(p);
    for (unsigned i = 0; i < ARRAY_SIZE(blocks); ++i) if (!blocks[i].ptr) {
        blocks[i].ptr = p; blocks[i].size = n; ++live_blocks; live_bytes += n;
        if (live_bytes > peak_bytes) peak_bytes = live_bytes;
        return p;
    }
    abort();
}
void *heap_caps_calloc(size_t n, size_t size, unsigned caps) {
    void *p = heap_caps_malloc(n * size, caps); if (p) memset(p, 0, n * size); return p;
}
void heap_caps_free(void *p) {
    CHECK(!hot); if (!p) return;
    for (unsigned i = 0; i < ARRAY_SIZE(blocks); ++i) if (blocks[i].ptr == p) {
        live_bytes -= blocks[i].size; --live_blocks; blocks[i].ptr = NULL; free(p); return;
    }
    CHECK(!"untracked/double free");
}
esp_err_t dsps_dotprod_f32(const float *a, const float *b, float *out, int n) {
    CHECK(n == AUDIO_RESAMPLER_TAPS); ++dots;
    float sum = 0; for (int i = 0; i < n; ++i) sum += a[i] * b[i];
    *out = sum; return ESP_OK;
}

static audio_mixer_t *create(void) { audio_mixer_t *m = audio_mixer_create(); CHECK(m); return m; }
static void open_stream(audio_mixer_t *m, unsigned slot, unsigned rate, unsigned ch,
                        audio_usage_t usage, bool paused) {
    audio_stream_config_t c = {.sample_rate = rate, .channels = ch, .usage = usage, .paused = paused};
    CHECK(audio_mixer_open(m, slot, &c) == ESP_OK);
}
static size_t write_pcm(audio_mixer_t *m, unsigned slot, const int16_t *pcm, size_t n) {
    hot = true; size_t accepted = audio_mixer_write(m, slot, pcm, n); hot = false; return accepted;
}
static bool render(audio_mixer_t *m, int16_t *out, size_t n, uint64_t *totals) {
    int16_t guarded[2 * AUDIO_RENDER_FRAMES + 2];
    for (unsigned i = 0; i < ARRAY_SIZE(guarded); ++i) guarded[i] = 12345;
    hot = true; bool active = audio_mixer_render(m, guarded + 1, n, totals); hot = false;
    CHECK(guarded[0] == 12345 && guarded[2 * n + 1] == 12345);
    if (out) memcpy(out, guarded + 1, n * 2 * sizeof(*out));
    return active;
}
static audio_mixer_stream_state_t state(audio_mixer_t *m, unsigned slot) {
    audio_mixer_stream_state_t s; memset(&s, 0xA5, sizeof(s)); audio_mixer_state(m, slot, &s); return s;
}
static void constant(int16_t *p, size_t n, int l, int r) {
    for (size_t i = 0; i < n; ++i) { p[2 * i] = l; p[2 * i + 1] = r; }
}
static void expect_constant(const int16_t *p, size_t n, int l, int r) {
    for (size_t i = 0; i < n; ++i) CHECK(p[2 * i] == l && p[2 * i + 1] == r);
}
static int16_t pattern(size_t i, unsigned seed) {
    return (int16_t)((i * 7759u + seed * 4231u) % 20001 - 10000);
}
static int16_t sat(float x) { return x >= 32767 ? 32767 : x <= -32768 ? -32768 : (int16_t)lrintf(x); }

static void test_arguments_and_idle(void) {
    audio_mixer_t *m = create(); int16_t out[1024]; uint64_t t[4];
    CHECK(!audio_mixer_has_work(m) && audio_mixer_rate(m) == 48000);
    CHECK(!render(m, out, 512, t)); expect_constant(out, 512, 0, 0);
    for (unsigned i = 0; i < 4; ++i) CHECK(t[i] == 0);
    CHECK(!render(NULL, out, 7, t)); expect_constant(out, 7, 0, 0);
    CHECK(!audio_mixer_render(m, out, 513, t));
    CHECK(!render(m, out, 0, t));
    audio_stream_config_t c = {.sample_rate = 48000, .channels = 2};
    CHECK(audio_mixer_open(NULL, 0, &c) == ESP_ERR_INVALID_ARG);
    CHECK(audio_mixer_open(m, 4, &c) == ESP_ERR_INVALID_ARG);
    CHECK(audio_mixer_open(m, 0, NULL) == ESP_ERR_INVALID_ARG);
    c.channels = 3; CHECK(audio_mixer_open(m, 0, &c) == ESP_ERR_INVALID_ARG);
    c.channels = 1; c.sample_rate = 96000; CHECK(audio_mixer_open(m, 0, &c) == ESP_ERR_INVALID_ARG);
    c.sample_rate = 48000; c.usage = 123; CHECK(audio_mixer_open(m, 0, &c) == ESP_ERR_INVALID_ARG);
    CHECK(audio_mixer_set_rate(m, 0) == ESP_ERR_INVALID_ARG);
    open_stream(m, 0, 48000, 1, AUDIO_USAGE_MEDIA, false);
    CHECK(!audio_mixer_has_work(m));
    CHECK(audio_mixer_open(m, 0, &(audio_stream_config_t){.sample_rate=48000, .channels=1}) == ESP_ERR_INVALID_STATE);
    CHECK(write_pcm(m, 0, NULL, 1) == 0 && write_pcm(m, 8, out, 1) == 0);
    audio_mixer_eof(m, 0); CHECK(state(m, 0).drained && !audio_mixer_has_work(m));
    audio_mixer_close(m, 0); CHECK(!state(m, 0).active);
    audio_mixer_close(m, 0); audio_mixer_flush(m, 99); audio_mixer_pause(m, 99, true);
    audio_mixer_destroy(m);
}

static void test_four_stream_isolation(void) {
    audio_mixer_t *m = create(); int16_t pcm[2048], out[1024]; uint64_t t[4];
    for (unsigned i = 0; i < 4; ++i) {
        open_stream(m, i, 48000, 2, i == 3 ? AUDIO_USAGE_SYSTEM : AUDIO_USAGE_MEDIA, false);
        constant(pcm, 1024, (i + 1) * 1000, -(int)(i + 1) * 300);
        CHECK(write_pcm(m, i, pcm, 1024) == 1024);
    }
    CHECK(render(m, out, 100, t)); expect_constant(out, 100, 10000, -3000);
    for (unsigned i = 0; i < 4; ++i) CHECK(t[i] == 100);
    audio_mixer_pause(m, 1, true);
    CHECK(render(m, out, 100, t)); expect_constant(out, 100, 8000, -2400);
    CHECK(t[0] == 200 && t[1] == 100 && t[2] == 200 && t[3] == 200);
    audio_mixer_flush(m, 2); audio_mixer_close(m, 3);
    CHECK(render(m, out, 100, t)); expect_constant(out, 100, 1000, -300);
    CHECK(t[0] == 300 && t[1] == 100 && t[2] == 0 && t[3] == 0);
    CHECK(state(m, 2).accepted_frames == 0 && state(m, 1).buffered_frames == 924);
    audio_mixer_pause(m, 1, false); audio_mixer_close(m, 0);
    CHECK(render(m, out, 100, t)); expect_constant(out, 100, 2000, -600);
    CHECK(t[0] == 0 && t[1] == 200);
    audio_mixer_destroy(m);
}

static void test_same_rate_exact_and_mono(void) {
    audio_mixer_t *m = create(); int16_t pcm[1024], out[1024];
    const unsigned rates[] = {8000,16000,22050,24000,32000,44100,48000};
    for (unsigned r = 0; r < ARRAY_SIZE(rates); ++r) for (unsigned ch = 1; ch <= 2; ++ch) {
        CHECK(audio_mixer_set_rate(m, rates[r]) == ESP_OK);
        open_stream(m, 0, rates[r], ch, AUDIO_USAGE_MEDIA, false);
        size_t before_dots = dots;
        for (unsigned base = 0; base < 65536; base += 512) {
            for (unsigned i = 0; i < 512; ++i) {
                pcm[ch * i] = (int16_t)((int)(base + i) - 32768);
                if (ch == 2) pcm[ch * i + 1] = (int16_t)(32767 - (int)(base + i));
            }
            CHECK(write_pcm(m, 0, pcm, 512) == 512 && render(m, out, 512, NULL));
            for (unsigned i = 0; i < 512; ++i) {
                CHECK(out[2 * i] == pcm[ch * i]);
                CHECK(out[2 * i + 1] == pcm[ch * i + ch - 1]);
            }
        }
        CHECK(dots == before_dots);
        audio_mixer_eof(m, 0); CHECK(state(m, 0).drained);
        CHECK(state(m, 0).rendered_frames == 65536); audio_mixer_close(m, 0);
    }
    audio_mixer_destroy(m);
}

static void test_backpressure_and_wrap(void) {
    audio_mixer_t *m = create(); int16_t pcm[10000], out[1024];
    for (unsigned i = 0; i < ARRAY_SIZE(pcm); ++i) pcm[i] = pattern(i, 1);
    open_stream(m, 0, 48000, 2, AUDIO_USAGE_MEDIA, true);
    CHECK(write_pcm(m, 0, pcm, 5000) == 4096);
    CHECK(write_pcm(m, 0, pcm + 8192, 904) == 0 && !audio_mixer_has_work(m));
    CHECK(!render(m, out, 512, NULL)); expect_constant(out, 512, 0, 0);
    CHECK(state(m, 0).accepted_frames == 4096 && state(m, 0).rendered_frames == 0);
    audio_mixer_pause(m, 0, false);
    CHECK(render(m, out, 173, NULL)); CHECK(!memcmp(out, pcm, 346 * sizeof(*out)));
    CHECK(write_pcm(m, 0, pcm + 8192, 904) == 173);
    CHECK(state(m, 0).buffered_frames == 4096 && state(m, 0).accepted_frames == 4269);
    audio_mixer_eof(m, 0); CHECK(write_pcm(m, 0, pcm, 10) == 0);
    size_t offset = 173;
    while (offset < 4269) {
        size_t n = 4269 - offset; if (n > 311) n = 311;
        CHECK(render(m, out, n, NULL));
        CHECK(!memcmp(out, pcm + offset * 2, n * 2 * sizeof(*out))); offset += n;
    }
    CHECK(state(m, 0).drained && state(m, 0).rendered_frames == 4269);
    CHECK(!audio_mixer_has_work(m));
    audio_mixer_flush(m, 0); CHECK(!state(m, 0).eof && state(m, 0).rendered_frames == 0);
    CHECK(write_pcm(m, 0, pcm, 5000) == 4096); audio_mixer_destroy(m);
}

static void test_starvation_freezes_source(void) {
    audio_mixer_t *a = create(), *b = create(); int16_t input[] = {16000, -7000};
    int16_t out[1024], continuous[24], joined[24]; uint64_t t[4];
    open_stream(a, 0, 8000, 1, AUDIO_USAGE_MEDIA, false);
    open_stream(b, 0, 8000, 1, AUDIO_USAGE_MEDIA, false);
    CHECK(write_pcm(b, 0, input, 2) == 2 && render(b, continuous, 12, NULL));
    CHECK(write_pcm(a, 0, input, 1) == 1 && render(a, out, 512, t));
    memcpy(joined, out, 12 * sizeof(*out)); expect_constant(out + 12, 506, 0, 0);
    CHECK(t[0] == 1 && !audio_mixer_has_work(a));
    for (unsigned i = 0; i < 20; ++i) {
        CHECK(!render(a, out, 512, t)); expect_constant(out, 512, 0, 0); CHECK(t[0] == 1);
    }
    CHECK(write_pcm(a, 0, input + 1, 1) == 1 && render(a, out, 512, t));
    memcpy(joined + 12, out, 12 * sizeof(*out));
    CHECK(t[0] == 2 && !memcmp(joined, continuous, sizeof(joined)));
    audio_mixer_destroy(a); audio_mixer_destroy(b);
}

static void test_eof_tail_pause_and_independent_drain(void) {
    audio_mixer_t *m = create(); int16_t impulse = 20000, out[1024], pcm[1024]; uint64_t t[4];
    open_stream(m, 0, 8000, 1, AUDIO_USAGE_MEDIA, false);
    CHECK(write_pcm(m, 0, &impulse, 1) == 1 && render(m, out, 6, t));
    CHECK(t[0] == 1 && !audio_mixer_has_work(m) && !state(m, 0).drained);
    audio_mixer_eof(m, 0); CHECK(audio_mixer_has_work(m) && !state(m, 0).drained);
    audio_mixer_pause(m, 0, true); CHECK(!audio_mixer_has_work(m));
    CHECK(!render(m, out, 512, t) && t[0] == 1); expect_constant(out, 512, 0, 0);
    audio_mixer_pause(m, 0, false);
    CHECK(render(m, out, 185, t) && t[0] == 1 && !state(m, 0).drained);
    int max = 0; for (unsigned i = 0; i < 370; ++i) if (abs(out[i]) > max) max = abs(out[i]);
    CHECK(max > 10000); /* impulse appears in delayed FIR output, not just padding */
    open_stream(m, 1, 48000, 2, AUDIO_USAGE_MEDIA, false);
    constant(pcm, 512, 500, -500); CHECK(write_pcm(m, 1, pcm, 512) == 512);
    CHECK(render(m, out, 1, t)); CHECK(state(m, 0).drained && !state(m, 1).drained);
    CHECK(t[0] == 1 && t[1] == 1 && audio_mixer_has_work(m));
    CHECK(render(m, out, 511, t)); expect_constant(out, 511, 500, -500);
    CHECK(t[0] == 1 && t[1] == 512);
    audio_mixer_destroy(m);
}

static void test_partial_phase_pause_flush_close(void) {
    audio_mixer_t *a = create(), *b = create(); int16_t pcm[256], x[1024], y[1024];
    for (unsigned i = 0; i < 256; ++i) pcm[i] = pattern(i, 8);
    open_stream(a, 0, 22050, 1, AUDIO_USAGE_MEDIA, false);
    open_stream(b, 0, 22050, 1, AUDIO_USAGE_MEDIA, false);
    CHECK(write_pcm(a, 0, pcm, 256) == 256 && write_pcm(b, 0, pcm, 256) == 256);
    CHECK(render(a, x, 7, NULL) && render(b, y, 7, NULL) && !memcmp(x,y,28));
    audio_mixer_pause(a, 0, true); audio_mixer_stream_state_t before = state(a, 0);
    CHECK(!render(a, x, 512, NULL)); CHECK(state(a, 0).buffered_frames == before.buffered_frames);
    CHECK(state(a, 0).rendered_frames == before.rendered_frames);
    audio_mixer_pause(a, 0, false);
    CHECK(render(a,x,512,NULL) && render(b,y,512,NULL) && !memcmp(x,y,sizeof(x)));
    CHECK(audio_mixer_set_rate(a, 44100) == ESP_OK); /* nonzero fractional bank offset */
    audio_mixer_eof(a, 0); audio_mixer_pause(a, 0, true); audio_mixer_flush(a, 0);
    CHECK(state(a, 0).paused && !state(a, 0).eof && !state(a, 0).drained);
    CHECK(state(a, 0).accepted_frames == 0 && state(a, 0).rendered_frames == 0);
    audio_mixer_close(b, 0); CHECK(audio_mixer_set_rate(b, 44100) == ESP_OK);
    open_stream(b, 0, 22050, 1, AUDIO_USAGE_MEDIA, false);
    CHECK(write_pcm(a,0,pcm,256) == 256 && write_pcm(b,0,pcm,256) == 256);
    audio_mixer_pause(a, 0, false);
    CHECK(render(a,x,512,NULL) && render(b,y,512,NULL) && !memcmp(x,y,sizeof(x)));
    audio_mixer_close(a, 0); CHECK(!audio_mixer_has_work(a));
    open_stream(a,0,48000,1,AUDIO_USAGE_SYSTEM,false);
    CHECK(state(a,0).sample_rate == 48000 && state(a,0).accepted_frames == 0);
    audio_mixer_destroy(a); audio_mixer_destroy(b);
}

static void test_gain_fade_and_wide_clamp(void) {
    audio_mixer_t *m = create(); int16_t pcm[8192], out[1024];
    open_stream(m, 0, 48000, 2, AUDIO_USAGE_MEDIA, false);
    constant(pcm,4096,20000,-20000); CHECK(write_pcm(m,0,pcm,4096) == 4096);
    audio_mixer_gain(m,0,0); CHECK(render(m,out,240,NULL));
    CHECK(out[0] < 20000 && out[0] > 19900 && out[478] == 0);
    for (unsigned i=1;i<240;++i) CHECK(out[2*i] <= out[2*i-2] && out[2*i-2]-out[2*i] <= 85);
    audio_mixer_gain(m,0,65535); CHECK(render(m,out,240,NULL));
    CHECK(out[0] > 0 && out[0] < 100 && out[478] == 20000);
    audio_mixer_gain(m,0,16384); CHECK(render(m,out,512,NULL)); expect_constant(out+480,272,10000,-10000);
    audio_mixer_set_fade(m,16384); CHECK(render(m,out,1,NULL)); expect_constant(out,1,5000,-5000);
    audio_mixer_beep(m,1000,100,false); audio_mixer_set_fade(m,0);
    CHECK(render(m,out,512,NULL)); expect_constant(out,512,0,0);
    audio_mixer_cancel_beep(m); audio_mixer_set_fade(m,65535);
    CHECK(render(m,out,1,NULL)); expect_constant(out,1,10000,-10000);
    audio_mixer_close(m,0);
    for(unsigned i=0;i<4;++i) {
        open_stream(m,i,48000,2,AUDIO_USAGE_MEDIA,false);
        constant(pcm,512,30000,-30000); CHECK(write_pcm(m,i,pcm,512)==512);
    }
    CHECK(render(m,out,512,NULL)); expect_constant(out,512,32767,-32768);
    for(unsigned i=0;i<4;++i) {
        constant(pcm,512,i<2?30000:-30000,i<2?-30000:30000);
        CHECK(write_pcm(m,i,pcm,512)==512);
    }
    CHECK(render(m,out,512,NULL)); expect_constant(out,512,0,0); /* no per-stream clamp */
    audio_mixer_destroy(m);
}

static void test_beep_duck_system_and_replacement(void) {
    audio_mixer_t *m=create(), *alone=create(); int16_t pcm[8192],out[1024],tone[1024];
    open_stream(m,0,48000,2,AUDIO_USAGE_MEDIA,false);
    open_stream(m,1,48000,2,AUDIO_USAGE_SYSTEM,false);
    constant(pcm,4096,6000,0); CHECK(write_pcm(m,0,pcm,4096)==4096);
    constant(pcm,4096,0,4000); CHECK(write_pcm(m,1,pcm,4096)==4096);
    audio_mixer_beep(m,1000,40,false); audio_mixer_beep(alone,1000,40,false);
    for(unsigned block=0;block<4;++block) {
        CHECK(render(m,out,512,NULL)); CHECK(render(alone,tone,512,NULL));
        for(unsigned j=0;j<512;++j) {
            unsigned pos=block*512+j;
            CHECK(abs((out[2*j+1]-tone[2*j+1])-4000)<=1); /* SYSTEM not ducked */
            CHECK(tone[2*j]==tone[2*j+1]);
            if(pos>=240 && pos<1680) CHECK(abs((out[2*j]-out[2*j+1])+1000)<=1);
            if(pos>=1920) CHECK(out[2*j]-out[2*j+1]==2000);
        }
    }
    CHECK(!audio_mixer_has_work(alone));
    audio_mixer_pause(m,0,true); audio_mixer_pause(m,1,true);
    CHECK(!audio_mixer_has_work(m));
    audio_mixer_beep(m,300,300,false); CHECK(render(m,out,311,NULL));
    audio_mixer_beep(m,1700,20,true); audio_mixer_beep(alone,1700,20,true);
    CHECK(render(m,out,512,NULL) && render(alone,tone,512,NULL)); CHECK(!memcmp(out,tone,sizeof(out)));
    audio_mixer_cancel_beep(m); CHECK(!audio_mixer_has_work(m));
    CHECK(!render(m,out,512,NULL)); expect_constant(out,512,0,0);
    audio_mixer_beep(m,0,100,false); CHECK(!audio_mixer_has_work(m));
    audio_mixer_beep(m,1000,0,false); CHECK(!audio_mixer_has_work(m));
    audio_mixer_destroy(m); audio_mixer_destroy(alone);
}

static void test_beep_rate_duration_and_decay(void) {
    audio_mixer_t *a=create(), *b=create(); int16_t x[1024],y[1024];
    audio_mixer_beep(a,1000,100,false); audio_mixer_beep(b,1000,100,true);
    double early=0, late=0;
    for(unsigned block=0;block<8;++block) {
        CHECK(render(a,x,512,NULL) && render(b,y,512,NULL));
        if(block==1 || block==7) {
            double sx=0,sy=0; for(unsigned i=0;i<1024;++i) { sx+=(double)x[i]*x[i]; sy+=(double)y[i]*y[i]; }
            if(block==1) early=sqrt(sy/sx); else late=sqrt(sy/sx);
        }
    }
    CHECK(early>0.3 && early<0.8 && late<0.07 && late<early/5);
    audio_mixer_beep(a,1000,100,false); CHECK(render(a,x,480,NULL));
    CHECK(audio_mixer_set_rate(a,32000)==ESP_OK);
    for(unsigned i=0;i<5;++i) CHECK(render(a,x,512,NULL));
    CHECK(render(a,x,320,NULL) && !audio_mixer_has_work(a)); /* 10ms+90ms */
    audio_mixer_destroy(a); audio_mixer_destroy(b);
}

static void test_preferred_rate_and_clock_stability(void) {
    audio_mixer_t *m=create(); int16_t pcm[1024]={0};
    open_stream(m,0,32000,1,AUDIO_USAGE_MEDIA,true);
    open_stream(m,1,44100,1,AUDIO_USAGE_MEDIA,false);
    open_stream(m,2,8000,1,AUDIO_USAGE_MEDIA,false);
    CHECK(audio_mixer_preferred_rate(m)==48000);
    CHECK(write_pcm(m,0,pcm,512)==512 && audio_mixer_preferred_rate(m)==48000);
    CHECK(write_pcm(m,1,pcm,512)==512 && audio_mixer_preferred_rate(m)==44100);
    CHECK(audio_mixer_set_rate(m,44100)==ESP_OK);
    CHECK(write_pcm(m,2,pcm,512)==512 && audio_mixer_rate(m)==44100);
    audio_mixer_pause(m,0,false); CHECK(audio_mixer_preferred_rate(m)==32000 && audio_mixer_rate(m)==44100);
    audio_mixer_close(m,0); audio_mixer_close(m,1); CHECK(audio_mixer_preferred_rate(m)==48000);
    audio_mixer_pause(m,2,true); CHECK(!audio_mixer_has_work(m));
    audio_mixer_beep(m,1000,10,false); CHECK(audio_mixer_has_work(m) && audio_mixer_preferred_rate(m)==48000);
    audio_mixer_destroy(m);
}

static size_t resample_all(unsigned in_rate,unsigned out_rate,unsigned ch,const int16_t *pcm,
                           size_t frames,float *output,size_t capacity,size_t cap,size_t chunk) {
    audio_resampler_t rs={0}; CHECK(audio_resampler_init(&rs,in_rate,out_rate,ch)==ESP_OK);
    audio_resampler_eof(&rs,frames); size_t consumed=0,produced=0,loops=0;
    while(!audio_resampler_drained(&rs)) {
        CHECK(++loops<100000 && produced+cap<=capacity);
        size_t n=frames-consumed; if(n>chunk)n=chunk;
        hot=true; audio_resampler_result_t r=audio_resampler_process(&rs,pcm+consumed*ch,n,output+2*produced,cap); hot=false;
        CHECK(r.consumed<=n && r.produced<=cap && (r.consumed || r.produced));
        consumed+=r.consumed; produced+=r.produced;
    }
    CHECK(consumed==frames && rs.consumed==frames && !audio_resampler_pending(&rs));
    size_t expected=frames ? ((frames+(in_rate!=out_rate?31:0))*out_rate+in_rate-1)/in_rate : 0;
    CHECK(produced==expected);
    audio_resampler_deinit(&rs); return produced;
}

static void test_resampler_out_cap_all_rates(void) {
    const unsigned rates[]={8000,16000,22050,24000,32000,44100,48000};
    static int16_t pcm[997*2]; static float a[7000*2],b[7000*2];
    for(unsigned i=0;i<ARRAY_SIZE(pcm);++i)pcm[i]=pattern(i,2);
    for(unsigned ir=0;ir<ARRAY_SIZE(rates);++ir) for(unsigned or=0;or<ARRAY_SIZE(rates);++or) {
        for(unsigned ch=1;ch<=2;++ch) {
            size_t n=resample_all(rates[ir],rates[or],ch,pcm,997,a,7000,512,997);
            size_t k=resample_all(rates[ir],rates[or],ch,pcm,997,b,7000,1,7);
            CHECK(n==k && !memcmp(a,b,n*2*sizeof(float)));
            k=resample_all(rates[ir],rates[or],ch,pcm,997,b,7000,113,1);
            CHECK(n==k && !memcmp(a,b,n*2*sizeof(float)));
        }
    }
    audio_resampler_t rs={0}; CHECK(audio_resampler_init(&rs,8000,48000,1)==ESP_OK);
    hot=true; audio_resampler_result_t r=audio_resampler_process(&rs,pcm,512,a,0); hot=false;
    CHECK(!r.consumed && !r.produced && rs.consumed==0);
    hot=true; r=audio_resampler_process(&rs,pcm,512,a,1); hot=false;
    CHECK(r.consumed==1 && r.produced==1); /* not 512 input -> 3072-frame staging */
    for(unsigned i=0;i<5;++i) {
        hot=true; r=audio_resampler_process(&rs,NULL,0,a,1); hot=false;
        CHECK(!r.consumed && r.produced==1);
    }
    hot=true; r=audio_resampler_process(&rs,NULL,0,a,1); hot=false;
    CHECK(!r.consumed && !r.produced); audio_resampler_deinit(&rs);
    CHECK(dots>10000);
}

/* Independent analytic convolution, not a copy of the recurrence or ring code. */
static double oracle(const int16_t *pcm,size_t frames,unsigned ch,unsigned channel,
                     unsigned in_rate,unsigned out_rate,uint64_t pos,uint32_t frac) {
    if(in_rate==out_rate && pos<frames) return pcm[pos*ch+channel];
    double fc=0.9*fmin(1.0,(double)out_rate/in_rate),sum=0,y=0;
    for(unsigned k=0;k<32;++k) {
        double d=k+(double)frac/AUDIO_RESAMPLER_CLOCK;
        if(d>31)continue;
        double theta=PI*fc*(d-15.5);
        double sinc=fabs(theta)<1e-10?1:sin(theta)/theta;
        double w=0.42-0.5*cos(2*PI*d/31)+0.08*cos(4*PI*d/31);
        double h=sinc*w; sum+=h;
        if(pos>=k && pos-k<frames)y+=h*pcm[(pos-k)*ch+channel];
    }
    return y/sum;
}

static void test_fir_impulse_oracle_and_tail(void) {
    int16_t pcm[17]={0}; pcm[16]=20000; float out[512*2];
    size_t n=resample_all(22050,48000,1,pcm,17,out,512,7,1);
    double tail_energy=0; uint64_t pos=0; uint32_t frac=0;
    for(size_t i=0;i<n;++i) {
        CHECK(fabs(out[2*i]-oracle(pcm,17,1,0,22050,48000,pos,frac))<0.25);
        CHECK(out[2*i]==out[2*i+1]);
        if(pos>=17)tail_energy+=(double)out[2*i]*out[2*i];
        uint32_t step=frac+22050*(AUDIO_RESAMPLER_CLOCK/48000);
        pos+=step/AUDIO_RESAMPLER_CLOCK; frac=step%AUDIO_RESAMPLER_CLOCK;
    }
    CHECK(tail_energy>1e8);
}

static double tone_rms(unsigned in_rate,unsigned out_rate,double freq,double *measured) {
    size_t frames=in_rate/2,capacity=(frames+32)*out_rate/in_rate+1024;
    int16_t *pcm=malloc(frames*sizeof(*pcm)); float *out=malloc(capacity*2*sizeof(*out)); CHECK(pcm&&out);
    for(size_t i=0;i<frames;++i)pcm[i]=(int16_t)lrint(12000*sin(2*PI*freq*i/in_rate));
    size_t n=resample_all(in_rate,out_rate,1,pcm,frames,out,capacity,257,113);
    size_t start=out_rate/20,end=n-out_rate/20,cross=0; double energy=0;
    for(size_t i=start;i<end;++i) {
        energy+=(double)out[2*i]*out[2*i];
        if(out[2*i]<=0 && out[2*i+2]>0)++cross;
    }
    *measured=(double)cross*out_rate/(end-start);
    double rms=sqrt(energy/(end-start)); free(pcm);free(out);return rms;
}

static void test_fir_frequency_and_antialias(void) {
    const unsigned pairs[][2]={{8000,48000},{16000,44100},{22050,48000},{24000,44100},{44100,48000},{48000,32000},{48000,16000}};
    double frequency;
    for(unsigned i=0;i<ARRAY_SIZE(pairs);++i) {
        double rms=tone_rms(pairs[i][0],pairs[i][1],1000,&frequency);
        CHECK(fabs(rms-12000/sqrt(2))<180 && fabs(frequency-1000)<4);
    }
    double low=tone_rms(48000,16000,1000,&frequency);
    double stop=tone_rms(48000,16000,12000,&frequency);
    CHECK(stop/low<0.005); /* >46dB suppression of 12kHz alias at 4kHz */
    low=tone_rms(48000,32000,1000,&frequency);
    stop=tone_rms(48000,32000,23000,&frequency); CHECK(stop/low<0.005);
}

static void test_rate_switch_history_phase_and_fifo(void) {
    const unsigned inputs[]={8000,22050,44100};
    const unsigned outputs[]={48000,44100,32000,16000,48000,8000,44100};
    int16_t pcm[4096],mixed[34]; float out[34];
    for(unsigned i=0;i<ARRAY_SIZE(pcm);++i)pcm[i]=pattern(i,11);
    for(unsigned ir=0;ir<ARRAY_SIZE(inputs);++ir) {
        unsigned rate=inputs[ir]; audio_resampler_t rs={0};
        CHECK(audio_resampler_init(&rs,rate,48000,2)==ESP_OK);
        audio_mixer_t *m=create();open_stream(m,0,rate,2,AUDIO_USAGE_MEDIA,false);
        CHECK(write_pcm(m,0,pcm,2048)==2048);
        uint64_t pos=0;uint32_t frac=0;size_t consumed=0;
        for(unsigned stage=0;stage<ARRAY_SIZE(outputs);++stage) {
            float history[2][64];memcpy(history,rs.history,sizeof(history));
            uint64_t old_pos=rs.position,old_consumed=rs.consumed;uint32_t old_frac=rs.fraction;
            audio_mixer_stream_state_t old=state(m,0);size_t allocs=allocations;
            CHECK(audio_resampler_set_rate(&rs,outputs[stage])==ESP_OK);
            CHECK(audio_mixer_set_rate(m,outputs[stage])==ESP_OK && allocations==allocs);
            CHECK(!memcmp(history,rs.history,sizeof(history)) && rs.position==old_pos && rs.fraction==old_frac && rs.consumed==old_consumed);
            CHECK(state(m,0).accepted_frames==old.accepted_frames && state(m,0).rendered_frames==old.rendered_frames && state(m,0).buffered_frames==old.buffered_frames);
            for(unsigned b=0;b<3;++b) {
                hot=true;audio_resampler_result_t r=audio_resampler_process(&rs,pcm+consumed*2,2048-consumed,out,17);hot=false;
                CHECK(r.produced==17);consumed+=r.consumed;
                CHECK(render(m,mixed,17,NULL));
                for(unsigned j=0;j<17;++j) {
                    for(unsigned ch=0;ch<2;++ch) {
                        double expected=oracle(pcm,2048,2,ch,rate,outputs[stage],pos,frac);
                        CHECK(fabs(out[2*j+ch]-expected)<0.3);
                        CHECK(abs(mixed[2*j+ch]-sat((float)expected))<=1);
                    }
                    uint32_t step=frac+rate*(AUDIO_RESAMPLER_CLOCK/outputs[stage]);
                    pos+=step/AUDIO_RESAMPLER_CLOCK;frac=step%AUDIO_RESAMPLER_CLOCK;
                }
                CHECK(rs.position==pos && rs.fraction==frac && state(m,0).rendered_frames==consumed);
                CHECK(state(m,0).buffered_frames==2048-consumed);
            }
        }
        audio_resampler_deinit(&rs);audio_mixer_destroy(m);
    }
}

static void test_mixed_rate_block_invariance(void) {
    const unsigned rates[]={8000,16000,22050,44100};const unsigned channels[]={1,2,1,2};
    const unsigned lengths[]={301,977,1219,1501};
    static int16_t pcm[4][3200],reference[12000],varied[12000];
    static float expected[12000],one[12000];
    for(unsigned slot=0;slot<4;++slot) for(unsigned i=0;i<lengths[slot]*channels[slot];++i)pcm[slot][i]=pattern(i,slot+20)/8;
    memset(expected,0,sizeof(expected));size_t max_frames=0;
    for(unsigned slot=0;slot<4;++slot) {
        size_t n=resample_all(rates[slot],48000,channels[slot],pcm[slot],lengths[slot],one,6000,97,47);
        if(n>max_frames)max_frames=n;
        for(size_t i=0;i<n*2;++i)expected[i]+=one[i];
    }
    for(unsigned pass=0;pass<2;++pass) {
        audio_mixer_t *m=create();
        for(unsigned s=0;s<4;++s) {
            open_stream(m,s,rates[s],channels[s],AUDIO_USAGE_MEDIA,false);
            CHECK(write_pcm(m,s,pcm[s],lengths[s])==lengths[s]);audio_mixer_eof(m,s);
        }
        size_t total=0,iteration=0;
        const unsigned chunks[]={1,7,511,13,93,512,3};
        int16_t *dest=pass?varied:reference;
        while(total<max_frames) {
            size_t n=pass?chunks[iteration++%ARRAY_SIZE(chunks)]:512;
            if(n>max_frames-total)n=max_frames-total;
            uint64_t t[4]; CHECK(render(m,dest+2*total,n,t)); total+=n;
            for(unsigned s=0;s<4;++s)CHECK(t[s]==state(m,s).rendered_frames && t[s]<=lengths[s]);
        }
        CHECK(!audio_mixer_has_work(m));
        for(unsigned s=0;s<4;++s)CHECK(state(m,s).drained && state(m,s).rendered_frames==lengths[s]);
        CHECK(!render(m,dest+2*total,512,NULL));expect_constant(dest+2*total,512,0,0);
        audio_mixer_destroy(m);
    }
    CHECK(!memcmp(reference,varied,max_frames*2*sizeof(*reference)));
    for(size_t i=0;i<max_frames*2;++i)CHECK(reference[i]==sat(expected[i]));
    CHECK(peak_bytes<600000); /* 4 FIFOs, coefficient banks and bounded workspaces */
}

static void test_short_eof_and_drained_clock_changes(void) {
    const unsigned rates[]={8000,16000,22050,24000,32000,44100,48000};
    const unsigned lengths[]={0,1,2,31,32};
    int16_t pcm[64],out[1024];float a[1024],b[1024];
    for(unsigned i=0;i<64;++i)pcm[i]=pattern(i,71);
    for(unsigned ir=0;ir<ARRAY_SIZE(rates);++ir)for(unsigned or=0;or<ARRAY_SIZE(rates);++or) {
        for(unsigned len=0;len<ARRAY_SIZE(lengths);++len) {
            size_t n=resample_all(rates[ir],rates[or],1,pcm,lengths[len],a,512,113,32);
            size_t k=resample_all(rates[ir],rates[or],1,pcm,lengths[len],b,512,1,1);
            CHECK(n==k && !memcmp(a,b,n*2*sizeof(*a)));
        }
    }
    audio_mixer_t *m=create();
    for(unsigned late=0;late<2;++late) {
        CHECK(audio_mixer_set_rate(m,48000)==ESP_OK);
        open_stream(m,0,48000,1,AUDIO_USAGE_MEDIA,false);
        CHECK(write_pcm(m,0,pcm,1)==1);
        if(!late)audio_mixer_eof(m,0);
        CHECK(render(m,out,1,NULL));
        CHECK(audio_mixer_set_rate(m,32000)==ESP_OK);
        if(late)audio_mixer_eof(m,0);
        CHECK(state(m,0).drained && !audio_mixer_has_work(m));
        for(unsigned r=0;r<ARRAY_SIZE(rates);++r) {
            CHECK(audio_mixer_set_rate(m,rates[r])==ESP_OK);
            CHECK(state(m,0).drained && !render(m,out,512,NULL));expect_constant(out,512,0,0);
            CHECK(state(m,0).rendered_frames==1);
        }
        audio_mixer_close(m,0);
    }
    /* In-progress FIR tail survives switching to native rate, with its fractional
     * position intact. Completion then stays latched across further clocks. */
    CHECK(audio_mixer_set_rate(m,48000)==ESP_OK);
    open_stream(m,0,8000,1,AUDIO_USAGE_MEDIA,false);CHECK(write_pcm(m,0,pcm,1)==1);
    audio_mixer_eof(m,0);CHECK(render(m,out,1,NULL));
    CHECK(audio_mixer_set_rate(m,8000)==ESP_OK);
    CHECK(render(m,out,31,NULL) && !state(m,0).drained);
    CHECK(render(m,out,1,NULL) && state(m,0).drained);
    CHECK(audio_mixer_set_rate(m,44100)==ESP_OK && !audio_mixer_has_work(m));
    audio_mixer_destroy(m);
}

static void test_allocation_failure_and_lifecycle(void) {
    fail_at=allocations+1;CHECK(audio_mixer_create()==NULL && live_blocks==0);fail_at=0;
    audio_mixer_t *m=create();size_t baseline=live_blocks;
    audio_stream_config_t config={.sample_rate=22050,.channels=2};
    for(unsigned delta=1;delta<=2;++delta) {
        fail_at=allocations+delta;CHECK(audio_mixer_open(m,0,&config)==ESP_ERR_NO_MEM);
        CHECK(!state(m,0).active && live_blocks==baseline);fail_at=0;
    }
    for(unsigned i=0;i<50;++i) {
        for(unsigned s=0;s<4;++s)open_stream(m,s,22050,2,AUDIO_USAGE_MEDIA,false);
        for(unsigned s=0;s<4;++s)audio_mixer_close(m,s);
        CHECK(live_blocks==baseline);
    }
    audio_mixer_destroy(m);audio_mixer_destroy(NULL);
}
'''

CASES = [
    "arguments_and_idle", "four_stream_isolation", "same_rate_exact_and_mono",
    "backpressure_and_wrap", "starvation_freezes_source",
    "eof_tail_pause_and_independent_drain", "partial_phase_pause_flush_close",
    "gain_fade_and_wide_clamp", "beep_duck_system_and_replacement",
    "beep_rate_duration_and_decay", "preferred_rate_and_clock_stability",
    "resampler_out_cap_all_rates", "fir_impulse_oracle_and_tail",
    "fir_frequency_and_antialias", "rate_switch_history_phase_and_fifo",
    "mixed_rate_block_invariance", "short_eof_and_drained_clock_changes",
    "allocation_failure_and_lifecycle",
]


def build_harness(directory, sanitize):
    for name, text in STUBS.items():
        (directory / name).write_text(text)
    dispatch = "\n".join(
        f'    if (!strcmp(argv[1], "{name}")) {{ test_{name}(); CHECK(live_blocks == 0 && live_bytes == 0); return 0; }}'
        for name in CASES
    )
    harness = directory / "harness.c"
    harness.write_text(HARNESS + '\nint main(int argc, char **argv) { CHECK(argc == 2);\n'
                       + dispatch + '\n    return 2;\n}\n')
    executable = directory / "test_audio_pipeline"
    command = shlex.split(os.environ.get("CC", "cc")) + [
        "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer",
        "-I", str(directory), "-I", str(ROOT / "main"), str(harness),
        str(ROOT / "main/core/audio/audio_mixer.c"),
        str(ROOT / "main/core/audio/audio_resampler.c"), "-lm", "-o", str(executable),
    ]
    if sanitize:
        command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-pie", "-no-pie"]
    subprocess.run(command, check=True, capture_output=True, text=True)
    return executable


class AudioPipelineTests(unittest.TestCase):
    executable = None


def make_test(name):
    def test(self):
        env = os.environ.copy()
        env["ASAN_OPTIONS"] = "detect_leaks=1:halt_on_error=1:abort_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
        result = subprocess.run([str(self.executable), name], capture_output=True, text=True,
                                timeout=60, env=env)
        self.assertEqual(result.returncode, 0, f"{name}\n{result.stdout}{result.stderr}")
    return test


for case in CASES:
    setattr(AudioPipelineTests, "test_" + case, make_test(case))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--no-sanitize", action="store_true")
    parser.add_argument("--sanitize", action="store_true", help=argparse.SUPPRESS)
    args, remaining = parser.parse_known_args()
    with tempfile.TemporaryDirectory(prefix="audio-pipeline-test-") as tmp:
        try:
            AudioPipelineTests.executable = build_harness(Path(tmp), not args.no_sanitize)
        except subprocess.CalledProcessError as exc:
            print(exc.stdout or "", file=sys.stderr)
            print(exc.stderr or "", file=sys.stderr)
            return 1
        result = unittest.main(argv=[sys.argv[0]] + remaining, exit=False).result
        print(f"Real mixer/SRC C cases: {result.testsRun}; sanitizers: "
              f"{'off' if args.no_sanitize else 'ASan+UBSan+LSan'}. "
              "Single-owner host DSP/heap fixtures only; no service, route, concurrency or hardware validation.")
        return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
