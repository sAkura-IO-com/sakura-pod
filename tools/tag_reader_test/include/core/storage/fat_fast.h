#pragma once
#include <stdio.h>
static inline void fat_fast_dir_begin(const char *p) { (void)p; }
static inline void fat_fast_dir_end(void) {}
static inline FILE *fat_fast_open(const char *p) { (void)p; return NULL; }