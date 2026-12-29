// Copyright (c) 2026 OldGuyDevelopment

#pragma once
#include <stddef.h>
#include <stdbool.h>

void   log_sink_init(void);
size_t log_sink_total(void);
/** Copies from offset *next on and moves it behind the last byte copied. */
size_t log_sink_read(size_t *next, char *dst, size_t max_len);
void   log_sink_set_debug(bool enable);
bool   log_sink_debug_enabled(void);
