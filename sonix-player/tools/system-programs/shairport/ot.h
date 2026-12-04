/*
 * ot.h - messages to Sonix Player; see audio_ot.c.
 *
 * Copyright (c) 2026 Sonix Player contributors. MIT licence, as Shairport
 * (see LICENSES).
 */
#ifndef _OT_H
#define _OT_H

#include <stddef.h>

void ot_meta(const char *message, size_t len);
void ot_meta_flag(const char *flag);
void ot_meta_text(const char *key, const char *text);

#endif
