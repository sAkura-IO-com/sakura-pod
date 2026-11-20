#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint32_t TickType_t;
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(x) ((TickType_t)(x))
void host_enter_critical(portMUX_TYPE *m);
void host_exit_critical(portMUX_TYPE *m);
#define portENTER_CRITICAL(m) host_enter_critical(m)
#define portEXIT_CRITICAL(m) host_exit_critical(m)