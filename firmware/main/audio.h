#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/* Called from the mic task every 20 ms with 320 mono samples. */
typedef void (*audio_mic_cb_t)(const int16_t *pcm, size_t samples, void *ctx);

esp_err_t audio_init(void);
void audio_mic_set_cb(audio_mic_cb_t cb, void *ctx); /* NULL to stop */
int audio_mic_level(void);
int audio_play_level(void);
/* Queues 16 kHz mono PCM16 for the speaker; blocks while the buffer is full. Returns bytes queued. */
size_t audio_play_write(const void *pcm, size_t len, int timeout_ms);
void audio_play_flush(void);
/* Bytes queued and played since start-up: what is queued now is heard once played reaches it. */
uint32_t audio_play_queued(void);
uint32_t audio_play_played(void);
bool audio_play_busy(void);
void audio_set_volume(int vol);
void audio_beep(int freq_hz, int ms);
