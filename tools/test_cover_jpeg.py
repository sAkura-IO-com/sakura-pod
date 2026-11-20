#!/usr/bin/env python3
"""Real esp_jpeg/tjpgd host regression; requires Pillow and a C compiler with ASan/UBSan."""

import argparse
import io
import json
import os
from pathlib import Path
import shlex
import statistics
import subprocess
import tempfile

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[1]
JPEG = ROOT / "managed_components/espressif__esp_jpeg"
SOURCE = ROOT / "main/core/image/cover_jpeg.c"

STUBS = {
    "esp_err.h": r"""
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_SUPPORTED 0x106
static inline const char *esp_err_to_name(int r) { (void)r; return "host"; }
""",
    "lvgl.h": r"""
#pragma once
#include <stdint.h>
#define LV_IMAGE_HEADER_MAGIC 0x19
#define LV_COLOR_FORMAT_RGB565 0x12
typedef struct {
    struct { uint32_t magic, w, h, cf, flags, stride; } header;
    uint32_t data_size;
    const uint8_t *data;
} lv_image_dsc_t;
""",
    "esp_heap_caps.h": r"""
#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_DEFAULT 4
void *heap_caps_aligned_alloc(size_t, size_t, unsigned);
void *heap_caps_malloc(size_t, unsigned);
""",
    "esp_log.h": r"""
#pragma once
/* Keep arguments type checked, but do not include logging in timings. */
#include <stdio.h>
#define ESP_LOGE(tag, ...) do { (void)(tag); if (0) fprintf(stderr, __VA_ARGS__); } while (0)
#define ESP_LOGW ESP_LOGE
#define ESP_LOGI ESP_LOGE
#define ESP_LOGD ESP_LOGE
""",
    "esp_timer.h": r"""
#pragma once
#include <stdint.h>
int64_t esp_timer_get_time(void);
""",
    "core/utils/mem_trace.h": "#define mem_trace_ptr(tag, what, size, ptr) ((void)0)\n",
    "freertos/FreeRTOS.h": "#include <assert.h>\n#include <stdlib.h>\n",
    "esp_system.h": '#include "esp_heap_caps.h"\n',
    "esp_rom_caps.h": "#pragma once\n",
    "esp_check.h": r"""
#define ESP_GOTO_ON_FALSE(c, e, label, tag, ...) do { if (!(c)) { fprintf(stderr, __VA_ARGS__); ret = (e); goto label; } } while (0)
#define ESP_RETURN_ON_FALSE(c, e, tag, ...) do { if (!(c)) { fprintf(stderr, __VA_ARGS__); return (e); } } while (0)
""",
    "sdkconfig.h": r"""
#pragma once
#ifndef CONFIG_UI_COVER_HW_JPEG
#define CONFIG_UI_COVER_HW_JPEG 0
#endif
#define SOC_JPEG_DECODE_SUPPORTED 1
#define CONFIG_JD_USE_ROM 0
#define CONFIG_JD_SZBUF 512
#define CONFIG_JD_FORMAT 0
#define CONFIG_JD_USE_SCALE 1
#define CONFIG_JD_TBLCLIP 1
/* Basic bit decoder matches ROM's RGB888/scaling/3100-byte work-buffer setup. */
#define CONFIG_JD_FASTDECODE 0
""",
    "driver/jpeg_decode.h": r"""
#pragma once
#include "esp_err.h"
typedef void *jpeg_decoder_handle_t;
typedef enum { JPEG_DOWN_SAMPLING_YUV444, JPEG_DOWN_SAMPLING_YUV422,
               JPEG_DOWN_SAMPLING_YUV420 } jpeg_down_sampling_type_t;
typedef struct { uint32_t width, height; jpeg_down_sampling_type_t sample_method; } jpeg_decode_picture_info_t;
typedef struct { int intr_priority, timeout_ms; struct { int allow_pd; } flags; } jpeg_decode_engine_cfg_t;
typedef struct { int buffer_direction; } jpeg_decode_memory_alloc_cfg_t;
typedef struct { int output_format, rgb_order, conv_std; } jpeg_decode_cfg_t;
#define JPEG_DEC_ALLOC_OUTPUT_BUFFER 0
#define JPEG_DECODE_OUT_FORMAT_RGB565 1
#define JPEG_DEC_RGB_ELEMENT_ORDER_BGR 2
#define JPEG_YUV_RGB_CONV_STD_BT601 3
esp_err_t jpeg_new_decoder_engine(const jpeg_decode_engine_cfg_t *, jpeg_decoder_handle_t *);
esp_err_t jpeg_decoder_get_info(const uint8_t *, uint32_t, jpeg_decode_picture_info_t *);
void *jpeg_alloc_decoder_mem(size_t, const jpeg_decode_memory_alloc_cfg_t *, size_t *);
esp_err_t jpeg_decoder_process(jpeg_decoder_handle_t, const jpeg_decode_cfg_t *,
                               const uint8_t *, uint32_t, uint8_t *, uint32_t, uint32_t *);
""",
}

# esp_jpeg's callback uses unsigned int, but current external tjpgd uses size_t.
# On ESP both are 32 bits. Adapt the callback ABI on 64-bit Linux rather than
# suppressing an incompatible-function-pointer warning / invoking undefined C.
ADAPTER = r"""
#include "@TJPGD@"
static unsigned int (*host_input)(JDEC *, uint8_t *, unsigned int);
static size_t host_input_size_t(JDEC *jd, uint8_t *buf, size_t n) {
    return host_input(jd, buf, (unsigned int)n);
}
static JRESULT host_prepare(JDEC *jd,
        unsigned int (*input)(JDEC *, uint8_t *, unsigned int),
        void *pool, size_t size, void *device) {
    host_input = input;
    return jd_prepare(jd, host_input_size_t, pool, size, device);
}
#undef jd_prepare
#define jd_prepare host_prepare
"""

RUNNER = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "core/image/cover_jpeg.h"
#include "jpeg_decoder.h"
#include "driver/jpeg_decode.h"

static struct { void *ptr; size_t size; } blocks[16];
static size_t live, peak, pixel_bytes;
static int poison, fail_mode, hw_mode, hw_calls, pixel_calls;
static uint32_t hw_w, hw_h;
void __real_free(void *p);
void __wrap_free(void *p) {
    if (p) for (unsigned i = 0; i < 16; ++i) {
        if (blocks[i].ptr == p) {
            live -= blocks[i].size;
            blocks[i].ptr = NULL;
            break;
        }
    }
    __real_free(p);
}
static void *tracked_alloc(size_t align, size_t size) {
    void *p = NULL;
    assert(size && posix_memalign(&p, align, size) == 0);
    if (poison) memset(p, poison, size);
    for (unsigned i = 0; i < 16; ++i) if (!blocks[i].ptr) {
        blocks[i].ptr = p;
        blocks[i].size = size;
        live += size;
        if (live > peak) peak = live;
        return p;
    }
    abort();
}
void *heap_caps_aligned_alloc(size_t align, size_t size, unsigned caps) {
    ++pixel_calls;
    pixel_bytes = size;
    if (fail_mode == 2 || (fail_mode == 1 && (caps & MALLOC_CAP_SPIRAM))) return NULL;
    return tracked_alloc(align, size);
}
void *heap_caps_malloc(size_t size, unsigned caps) {
    (void)caps;
    if (fail_mode == 3) return NULL;
    return tracked_alloc(16, size);
}
static int64_t ns(void) {
    struct timespec t;
    assert(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
int64_t esp_timer_get_time(void) { return ns() / 1000; }

/* Only hardware control flow/packing is simulated, never software pixels. */
esp_err_t jpeg_new_decoder_engine(const jpeg_decode_engine_cfg_t *cfg, jpeg_decoder_handle_t *out) {
    (void)cfg;
    if (hw_mode == 2) return ESP_FAIL;
    *out = (void *)1;
    return ESP_OK;
}
esp_err_t jpeg_decoder_get_info(const uint8_t *data, uint32_t len, jpeg_decode_picture_info_t *out) {
    esp_jpeg_image_cfg_t cfg = { .indata = (uint8_t *)data, .indata_size = len };
    esp_jpeg_image_output_t info = {0};
    esp_err_t r = esp_jpeg_get_image_info(&cfg, &info);
    if (r != ESP_OK) return r;
    out->width = info.width; out->height = info.height;
    out->sample_method = JPEG_DOWN_SAMPLING_YUV420;
    hw_w = (info.width + 15) / 16 * 16;
    hw_h = (info.height + 15) / 16 * 16;
    return ESP_OK;
}
void *jpeg_alloc_decoder_mem(size_t size, const jpeg_decode_memory_alloc_cfg_t *cfg, size_t *actual) {
    (void)cfg;
    *actual = size;
    if (hw_mode == 3) return NULL;
    return tracked_alloc(64, size);
}
esp_err_t jpeg_decoder_process(jpeg_decoder_handle_t handle, const jpeg_decode_cfg_t *cfg,
        const uint8_t *data, uint32_t len, uint8_t *out, uint32_t size, uint32_t *actual) {
    (void)handle; (void)data; (void)len;
    ++hw_calls;
    assert(cfg->output_format == JPEG_DECODE_OUT_FORMAT_RGB565);
    assert(cfg->rgb_order == JPEG_DEC_RGB_ELEMENT_ORDER_BGR);
    assert(cfg->conv_std == JPEG_YUV_RGB_CONV_STD_BT601);
    if (hw_mode != 1) return ESP_FAIL;
    assert(size == hw_w * hw_h * 2);
    for (unsigned y = 0; y < hw_h; ++y) for (unsigned x = 0; x < hw_w; ++x)
        ((uint16_t *)out)[y * hw_w + x] = (uint16_t)(y * 31 + x);
    *actual = size;
    return ESP_OK;
}

int main(int argc, char **argv) {
    assert(argc == 7);
    FILE *f = fopen(argv[1], "rb"); assert(f);
    assert(fseek(f, 0, SEEK_END) == 0);
    long len = ftell(f); assert(len >= 0);
    rewind(f);
    uint8_t *jpeg = malloc(len ? (size_t)len : 1); assert(jpeg);
    assert(fread(jpeg, 1, len, f) == (size_t)len); fclose(f);
    int repeat = atoi(argv[3]);
    hw_mode = atoi(argv[4]); fail_mode = atoi(argv[5]);
    int verify = atoi(argv[6]);
    lv_image_dsc_t img = {0}, saved = {0};
    assert(cover_jpeg_decode(NULL, 1, &img) == ESP_ERR_INVALID_ARG);
    assert(cover_jpeg_decode(jpeg, 0, &img) == ESP_ERR_INVALID_ARG);
    assert(cover_jpeg_decode(jpeg, len, NULL) == ESP_ERR_INVALID_ARG);
    cover_jpeg_free(NULL); cover_jpeg_free(&img);
    uint8_t *reference = NULL;
    int result = ESP_FAIL;
    int64_t elapsed = 0;
    int rounds = verify ? 2 : repeat;
    for (int i = 0; i < rounds; ++i) {
        /* Two distinct dirty allocations prove all published bytes are written. */
        poison = verify ? (i == 0 ? 0xA5 : 0x5A) : 0;
        int64_t start = ns();
        result = cover_jpeg_decode(jpeg, len, &img);
        elapsed += ns() - start;
        if (result == ESP_OK) {
            assert(img.header.magic == LV_IMAGE_HEADER_MAGIC);
            assert(img.header.cf == LV_COLOR_FORMAT_RGB565 && img.header.flags == 0);
            assert(img.header.stride == img.header.w * 2);
            assert(img.data_size == img.header.w * img.header.h * 2);
            assert(img.data && (uintptr_t)img.data % 64 == 0);
            if (i == 0) {
                saved = img;
                f = fopen(argv[2], "wb"); assert(f);
                assert(fwrite(img.data, 1, img.data_size, f) == img.data_size); fclose(f);
                if (verify) {
                    reference = malloc(img.data_size); assert(reference);
                    memcpy(reference, img.data, img.data_size);
                }
            } else if (verify) {
                assert(img.data_size == saved.data_size);
                assert(memcmp(reference, img.data, img.data_size) == 0);
            }
        } else {
            lv_image_dsc_t empty = {0};
            assert(memcmp(&img, &empty, sizeof(img)) == 0);
        }
        cover_jpeg_free(&img);
        assert(!img.data && !img.data_size && !img.header.w && !live);
        cover_jpeg_free(&img);
    }
    printf("{\"status\":%d,\"w\":%u,\"h\":%u,\"bytes\":%u,"
           "\"pixel_alloc\":%zu,\"peak\":%zu,\"ms\":%.6f,\"hw_calls\":%d,\"pixel_calls\":%d}\n",
           result, saved.header.w, saved.header.h, saved.data_size,
           pixel_bytes, peak, elapsed / (double)rounds / 1000000, hw_calls, pixel_calls);
    free(reference); free(jpeg);
    return 0;
}
"""


def build(directory, source=SOURCE, *, hardware=False, sanitize=True):
    executable = directory / f"runner-{source.stem}-{int(hardware)}-{int(sanitize)}"
    command = shlex.split(os.environ.get("CC", "cc")) + [
        "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O2", "-g", "-Wall", "-Wextra",
        "-Werror=incompatible-pointer-types", "-Wno-unused-parameter",
        f"-DCONFIG_UI_COVER_HW_JPEG={int(hardware)}",
        "-I", str(directory), "-I", str(ROOT / "main"), "-I", str(JPEG / "include"),
        "-I", str(JPEG / "tjpgd"), str(directory / "runner.c"), str(source),
        str(JPEG / "jpeg_decoder.c"), str(JPEG / "tjpgd/tjpgd.c"),
        "-Wl,--wrap=free", "-no-pie", "-o", str(executable),
    ]
    if sanitize:
        # tjpgd's fixed-point arithmetic intentionally shifts signed values.
        command[1:1] = ["-fsanitize=address,undefined", "-fno-sanitize=shift",
                        "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
    subprocess.run(command, check=True)
    return executable


def jpeg_bytes(width, height, *, subsampling=2, gray=False, progressive=False, texture=False):
    if texture:
        # Deterministic AC-rich texture: avoid timing an unrealistic all-DC image.
        tile = Image.frombytes("RGB", (256, 256), bytes(
            value for y in range(256) for x in range(256)
            for value in ((x * 7 + y * 3) % 256, (x * 3 + y * 11) % 256,
                          (x * 13 + y * 5) % 256)))
        image = Image.new("RGB", (width, height))
        for y in range(0, height, 256):
            for x in range(0, width, 256):
                image.paste(tile, (x, y))
    else:
        image = Image.new("RGB", (width, height), (255, 0, 0))
        draw = ImageDraw.Draw(image)
        draw.rectangle((width // 2, 0, width - 1, height // 2), fill=(0, 255, 0))
        draw.rectangle((0, height // 2, width // 2, height - 1), fill=(0, 0, 255))
        draw.rectangle((width // 2, height // 2, width - 1, height - 1), fill=(128, 128, 128))
    if gray:
        image = image.convert("L")
    output = io.BytesIO()
    image.save(output, "JPEG", quality=91, subsampling=0 if gray else subsampling,
               progressive=progressive)
    return output.getvalue()


def check_colors(raw, w, h, gray=False):
    # Corners as well as interiors catch wrong stride, MCU edge holes, RGB/BGR,
    # and byte swapping. Keep away from lossy chroma boundaries.
    colors = ((255, 0, 0), (0, 255, 0), (0, 0, 255), (128, 128, 128))
    for y in {0, h // 4, h * 3 // 4, h - 1}:
        for x in {0, w // 4, w * 3 // 4, w - 1}:
            expected = colors[(2 if y >= h // 2 else 0) + (x >= w // 2)]
            if gray:
                level = round(sum(c * k for c, k in zip(expected, (0.299, 0.587, 0.114))))
                expected = (level,) * 3
            offset = (y * w + x) * 2
            value = int.from_bytes(raw[offset:offset + 2], "little")
            actual = ((value >> 11) * 255 // 31, ((value >> 5) & 63) * 255 // 63,
                      (value & 31) * 255 // 31)
            assert max(abs(a - b) for a, b in zip(actual, expected)) <= 12, (x, y, actual, expected)


def run_suite(directory, baseline_ref, repeat):
    for name, text in STUBS.items():
        path = directory / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
    (directory / "tjpgd.h").write_text(ADAPTER.replace("@TJPGD@", str(JPEG / "tjpgd/tjpgd.h")))
    (directory / "runner.c").write_text(RUNNER)
    software = build(directory)
    hardware = build(directory, hardware=True)
    input_path, output_path = directory / "input.jpg", directory / "output.rgb565"
    calls = 0

    def decode(data, executable=software, *, hw=0, fail=0, verify=True):
        nonlocal calls
        input_path.write_bytes(data)
        result = subprocess.run([str(executable), str(input_path), str(output_path),
                                 str(repeat), str(hw), str(fail), str(int(verify))],
                                check=True, capture_output=True, text=True,
                                env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1"})
        calls += 1
        info = json.loads(result.stdout)
        if result.stderr:
            info["diagnostic"] = result.stderr
        raw = output_path.read_bytes() if info["status"] == 0 else b""
        return info, raw

    # Explicit expected divisors, independent of the production selection code.
    cases = [(32, 48, 1), (239, 317, 1), (240, 240, 1), (460, 460, 1),
             (479, 701, 1), (480, 721, 2), (481, 723, 2),
             (959, 1201, 2), (960, 1281, 4), (961, 1283, 4),
             (1919, 2201, 4), (1920, 2561, 8), (1921, 2563, 8),
             (600, 600, 2), (1000, 1000, 4), (1024, 1024, 4),
             (1025, 1025, 4), (2048, 2048, 8), (2049, 2049, 8),
             (4095, 4095, 8), (4096, 4096, 8),
             (4096, 239, 1), (4096, 240, 1), (4096, 479, 1),
             (4096, 480, 2), (4096, 960, 4), (4096, 1920, 8)]
    for w, h, div in cases:
        for width, height in {(w, h), (h, w)}:
            data = jpeg_bytes(width, height)
            info, raw = decode(data)
            assert info["status"] == 0, (width, height, info)
            assert (info["w"], info["h"]) == (width // div, height // div), info
            assert info["pixel_alloc"] == info["bytes"] == len(raw), info
            assert min(info["w"], info["h"]) >= min(240, width, height)
            assert info["hw_calls"] == 0
            check_colors(raw, info["w"], info["h"])
    print(f"PASS dimensions/short-side boundaries/landscape+portrait/exact allocation ({calls} cases)")

    for div in (1, 2, 4, 8):
        for subsampling in (0, 1, 2):
            data = jpeg_bytes(241 * div + 1, 253 * div + 3, subsampling=subsampling)
            info, raw = decode(data)
            assert info["status"] == 0, (div, subsampling, info)
            check_colors(raw, info["w"], info["h"])
        info, raw = decode(jpeg_bytes(243 * div, 255 * div, gray=True))
        assert info["status"] == 0, (div, info)
        check_colors(raw, info["w"], info["h"], gray=True)
    for width, height in ((1, 1), (1, 4096), (4096, 1), (7, 9)):
        info, raw = decode(jpeg_bytes(width, height))
        assert info["status"] == 0 and (info["w"], info["h"]) == (width, height)
        assert len(raw) == info["pixel_alloc"] == width * height * 2
    print("PASS RGB565 byte order/colors, grayscale, 4:4:4/4:2:2/4:2:0, tiny/odd MCU edges")

    data = jpeg_bytes(1000, 1000)
    sof = data.index(b"\xff\xc0")
    sos = data.index(b"\xff\xda")
    scan = sos + 2 + int.from_bytes(data[sos + 2:sos + 4], "big")
    invalid = [b"", b"x", b"not a jpeg", b"\xff\xd8\xff\xe0\x00",
               data[:scan + 12], jpeg_bytes(640, 640, progressive=True)]
    # Every truncated header prefix exercises bounds, not merely SOI rejection.
    invalid.extend(data[:i] for i in range(2, scan + 1))
    # Invalid segment sizes before/after SOF, bad tables/sampling, duplicate SOF.
    for marker in (2, sof, sos):
        for length in (0, 1, 2, 3, 65535):
            modified = bytearray(data)
            modified[marker + 2:marker + 4] = length.to_bytes(2, "big")
            invalid.append(modified)
    sof_end = sof + 2 + int.from_bytes(data[sof + 2:sof + 4], "big")
    invalid.append(data[:sof_end] + data[sof:sof_end] + data[sof_end:])
    invalid.append(data[:sof_end] + b"\xff\xe1\xff\xff" + data[sof_end:])
    for offset in (data.index(b"\xff\xdb") + 4, sof + 11, sos + 4):
        modified = bytearray(data)
        modified[offset] = 0xFF
        invalid.append(modified)
    for payload in invalid:
        info, _ = decode(payload)
        assert info["status"] != 0, (len(payload), info)
    for width, height in ((4097, 240), (240, 4097), (65535, 65535), (0, 240), (240, 0)):
        modified = bytearray(data)
        modified[sof + 5:sof + 9] = height.to_bytes(2, "big") + width.to_bytes(2, "big")
        info, _ = decode(modified)
        assert info["status"] == (0x104 if width > 4096 or height > 4096 else -1), info
        assert info["pixel_alloc"] == 0
    for fail, status in ((1, 0), (2, 0x101), (3, 0x101)):
        info, _ = decode(data, fail=fail)
        assert info["status"] == status, info
    print("PASS malformed/truncated/progressive/oversized/zero-sized data, allocation failure and cleanup")

    for width, height in ((480, 480), (460, 462), (512, 512), (513, 480), (481, 481)):
        data = jpeg_bytes(width, height)
        for mode in (0, 1, 2, 3):
            info, raw = decode(data, hardware, hw=mode)
            assert info["status"] == 0, info
            eligible = width <= 512 and height <= 512 and width * height % 8 == 0
            if eligible and mode == 1:
                assert (info["w"], info["h"]) == (width, height)
                assert info["pixel_calls"] == 0 and info["hw_calls"] == 2
                for y in (0, height // 2, height - 1):
                    for x in (0, width // 2, width - 1):
                        offset = (y * width + x) * 2
                        assert int.from_bytes(raw[offset:offset + 2], "little") == (y * 31 + x) % 65536
            else:
                div = 2 if min(width, height) >= 480 else 1
                assert (info["w"], info["h"]) == (width // div, height // div)
                check_colors(raw, info["w"], info["h"])
                if not eligible or mode in (2, 3):
                    assert info["hw_calls"] == 0
    print("PASS hardware-first/512 limit/failure fallback/padded-row packing (hardware APIs stubbed)")
    print(f"PASS {calls} host invocations, dual dirty-buffer checks, ASan+UBSan, zero tracked leaks")

    if baseline_ref:
        old_source = directory / "baseline.c"
        old_source.write_bytes(subprocess.check_output(
            ["git", "show", f"{baseline_ref}:main/core/image/cover_jpeg.c"], cwd=ROOT))
        old = build(directory, old_source, sanitize=False)
        new = build(directory, sanitize=False)
        print("Benchmark: real software decoder, AC-rich JPEG, median of 3 batches, "
              f"{repeat} decodes/batch; peak = tracked pixel + decoder scratch allocations")
        for width, height in ((600, 600), (1000, 1000), (1920, 1920), (3000, 2000), (4096, 240)):
            data = jpeg_bytes(width, height, texture=True)
            results = {old: [], new: []}
            for _ in range(3):
                for executable in (old, new):
                    info, _ = decode(data, executable, verify=False)
                    assert info["status"] == 0
                    results[executable].append(info)
            before, after = results[old][0], results[new][0]
            old_ms = statistics.median(r["ms"] for r in results[old])
            new_ms = statistics.median(r["ms"] for r in results[new])
            print(f"  {width}x{height}: pixels {before['pixel_alloc']} -> {after['pixel_alloc']} B; "
                  f"peak {before['peak']} -> {after['peak']} B; "
                  f"{old_ms:.2f} -> {new_ms:.2f} ms ({old_ms / new_ms:.2f}x)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline-ref", help="Git revision for measured pre-change comparison")
    parser.add_argument("--repeat", type=int, default=7, help="Decodes per benchmark batch")
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    with tempfile.TemporaryDirectory(prefix="cover-jpeg-test-") as temporary:
        try:
            run_suite(Path(temporary), args.baseline_ref, args.repeat)
        except subprocess.CalledProcessError as error:
            if error.stdout:
                print(error.stdout)
            if error.stderr:
                print(error.stderr)
            raise


if __name__ == "__main__":
    main()
