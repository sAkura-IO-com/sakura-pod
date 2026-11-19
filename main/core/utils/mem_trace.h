/**
 * @file mem_trace.h
 * @brief 旧项目 mem_trace 的兼容 shim：映射到本项目 mem_log / 空宏
 */
#pragma once

#include "core/diag/mem_log.h"

#define mem_trace_log(stage) mem_log_mark(stage)
#define mem_trace_ptr(tag, what, bytes, ptr) ((void)(tag), (void)(what), (void)(bytes), (void)(ptr))
#define mem_trace_caps(name, caps) ((void)(name), (void)(caps))
