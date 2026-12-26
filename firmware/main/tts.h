#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The puck's own voice: SVOX Pico (Apache-2.0), British English, 16 kHz mono. Needs no network. */
typedef bool (*tts_out_t)(const int16_t *pcm, size_t samples, void *ctx); /* false = stop talking */

bool tts_init(void);
/* Speaks one sentence into out; returns once it is all made. voice: one of TTS_VOICES. */
bool tts_say(const char *text, const char *voice, tts_out_t out, void *ctx);

#define TTS_VOICES 4
extern const char *const TTS_VOICE_NAMES[TTS_VOICES];
