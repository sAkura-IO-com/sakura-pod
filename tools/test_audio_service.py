#!/usr/bin/env python3
"""Real audio_service/mixer/SRC pthread regression tests; each case is a fresh process.

The host models only the RTOS primitives used by this service, not ESP scheduling
priorities, DMA or the BT SDK. Sink credits and independent completion watermarks
make backpressure deterministic. ASan/UBSan are on by default; leak detection is
off because the service owns permanent threads and has no deinit API.
"""

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
FIXTURES = ROOT / "tools/audio_service_test"
STUBS = {
    "esp_err.h": """#pragma once
 typedef int esp_err_t;
 #define ESP_OK 0
 #define ESP_ERR_NO_MEM 0x101
 #define ESP_ERR_INVALID_ARG 0x102
 #define ESP_ERR_INVALID_STATE 0x103
 #define ESP_ERR_TIMEOUT 0x107
 const char *esp_err_to_name(esp_err_t err);
 """,
    "esp_heap_caps.h": """#pragma once
 #include <stddef.h>
 #define MALLOC_CAP_SPIRAM 1u
 #define MALLOC_CAP_8BIT 2u
 #define MALLOC_CAP_DMA 4u
 void *heap_caps_malloc(size_t n, unsigned caps);
 void *heap_caps_calloc(size_t n, size_t size, unsigned caps);
 void heap_caps_free(void *p);
 size_t heap_caps_get_largest_free_block(unsigned caps);
 """,
    "dsps_dotprod.h": """#pragma once
 #include "esp_err.h"
 esp_err_t dsps_dotprod_f32(const float *a, const float *b, float *out, int n);
 """,
    "esp_timer.h": """#pragma once
 #include <stdint.h>
 int64_t esp_timer_get_time(void);
 """,
    "esp_log.h": """#pragma once
 void host_log(const char *tag, const char *format, ...);
 #define ESP_LOGW(tag, ...) host_log(tag, __VA_ARGS__)
 #define ESP_LOGE(tag, ...) host_log(tag, __VA_ARGS__)
 #define ESP_LOGI(tag, ...) host_log(tag, __VA_ARGS__)
 """,
    "freertos/FreeRTOS.h": """#pragma once
 #include <stdint.h>
 #include <pthread.h>
 typedef uint32_t TickType_t;
 typedef int BaseType_t;
 typedef unsigned UBaseType_t;
 #define pdTRUE 1
 #define pdFALSE 0
 #define pdPASS 1
 #define portMAX_DELAY UINT32_MAX
 #define configTICK_RATE_HZ 1000
 #define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
 typedef pthread_mutex_t portMUX_TYPE;
 #define portMUX_INITIALIZER_UNLOCKED PTHREAD_MUTEX_INITIALIZER
 #define portENTER_CRITICAL(m) ((void)pthread_mutex_lock(m))
 #define portEXIT_CRITICAL(m) ((void)pthread_mutex_unlock(m))
 """,
    "freertos/semphr.h": """#pragma once
 #include "freertos/FreeRTOS.h"
 typedef struct host_semaphore {
     pthread_mutex_t lock;
     pthread_cond_t changed;
     unsigned count, waiters;
     int is_mutex, dynamic;
     pthread_t owner;
 } StaticSemaphore_t;
 typedef StaticSemaphore_t *SemaphoreHandle_t;
 SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *s);
 SemaphoreHandle_t xSemaphoreCreateMutex(void);
 SemaphoreHandle_t xSemaphoreCreateBinary(void);
 BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks);
 BaseType_t xSemaphoreGive(SemaphoreHandle_t s);
 void vSemaphoreDelete(SemaphoreHandle_t s);
 """,
    "freertos/task.h": """#pragma once
 #include "freertos/FreeRTOS.h"
 typedef struct host_task *TaskHandle_t;
 BaseType_t xTaskCreatePinnedToCore(void (*fn)(void *), const char *name,
     uint32_t stack, void *arg, UBaseType_t priority, TaskHandle_t *out, BaseType_t core);
 void vTaskDelete(TaskHandle_t task);
 TaskHandle_t xTaskGetCurrentTaskHandle(void);
 void xTaskNotifyGive(TaskHandle_t task);
 uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
 void vTaskDelay(TickType_t ticks);
 """,
    "freertos/queue.h": """#pragma once
 #include "freertos/FreeRTOS.h"
 typedef struct host_queue *QueueHandle_t;
 QueueHandle_t xQueueCreate(UBaseType_t capacity, UBaseType_t item_size);
 BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t ticks);
 BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t ticks);
 void vQueueDelete(QueueHandle_t q);
 """,
    # The actual wired header is intentionally used, so prototype drift fails to build.
    "core/storage/config_store.h": """#pragma once
 #include <stdbool.h>
 #include <stdint.h>
 void config_store_set_volume_deferred(uint8_t volume);
 void config_store_flush_pending(bool force);
 """,
    "core/utils/power_service.h": """#pragma once
 #include <stdbool.h>
 void power_service_set_audio_active(bool active);
 """,
}

CASES = [
    "four_producers_wired", "four_producers_bt", "stalled_sink_safety",
    "cancel_pause", "cancel_flush", "cancel_close_reuse",
    "live_flush_receipt", "live_close_reuse_receipt",
    "drain_partial_native", "drain_partial_fir_tail",
    "route_handoff_no_duplicate", "bt_buffer_watermarks", "bt_idle_silence", "bt_live_starvation_keeps_stream", "bt_track_gap_keeps_stream", "interrupt_gate", "disconnect_gate",
    "resume_only_target", "command_epoch", "delayed_intent_epoch", "boot_success", "boot_failure",
    "bt_suspend_start", "bt_suspend_flush_start", "bt_automatic_flush",
    "local_volume_persistence", "remote_volume_no_echo",
    "shutdown_waits_close", "shutdown_timeout",
]


def build_harness(directory, sanitize):
    for name, text in STUBS.items():
        path = directory / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
    for name in ("host.h", "host.c", "cases.c"):
        (directory / name).write_bytes((FIXTURES / name).read_bytes())
    executable = directory / "test_audio_service"
    command = shlex.split(os.environ.get("CC", "cc")) + [
        "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O1", "-g", "-pthread",
        "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer",
        "-I", str(directory), "-I", str(ROOT / "main"),
        str(directory / "host.c"), str(directory / "cases.c"),
        *(str(ROOT / f"main/core/audio/{name}.c")
          for name in ("audio_service", "audio_mixer", "audio_resampler")),
        "-lm", "-o", str(executable),
    ]
    if sanitize:
        command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-fno-pie", "-no-pie"]
    subprocess.run(command, check=True, capture_output=True, text=True, timeout=60)
    return executable


class AudioServiceTests(unittest.TestCase):
    executable = None
    case_timeout = 10


def make_test(name):
    def test(self):
        env = os.environ.copy()
        env["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1:abort_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
        try:
            result = subprocess.run([str(self.executable), name], capture_output=True,
                                    text=True, timeout=self.case_timeout, env=env,
                                    cwd=self.executable.parent)
        except subprocess.TimeoutExpired as exc:
            self.fail(f"{name}: subprocess deadline exceeded\n{exc.stdout!r}\n{exc.stderr!r}")
        self.assertEqual(result.returncode, 0, f"{name}\n{result.stdout}{result.stderr}")
    return test


for case in CASES:
    setattr(AudioServiceTests, "test_" + case, make_test(case))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--no-sanitize", action="store_true")
    parser.add_argument("--case-timeout", type=float, default=10)
    args, remaining = parser.parse_known_args()
    AudioServiceTests.case_timeout = args.case_timeout
    with tempfile.TemporaryDirectory(prefix="audio-service-test-") as tmp:
        try:
            AudioServiceTests.executable = build_harness(Path(tmp), not args.no_sanitize)
        except subprocess.CalledProcessError as exc:
            print(exc.stdout or "", file=sys.stderr)
            print(exc.stderr or "", file=sys.stderr)
            return 1
        result = unittest.main(argv=[sys.argv[0]] + remaining, exit=False).result
        print(f"Real service/renderer/control/mixer/SRC: {result.testsRun} cases; "
              f"{'no sanitizers' if args.no_sanitize else 'ASan+UBSan (no deinit, LSan off)'}. "
              "pthread functional scheduling, not ESP priority/ISR/DMA/BT SDK validation.")
        return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
