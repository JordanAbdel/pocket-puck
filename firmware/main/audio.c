/* Mic and speaker on the board's ES8311 codec (one mic), one duplex I2S bus at
 * 16 kHz, 16-bit stereo. Speech is 16 kHz mono, so the mic keeps the left
 * channel (the ES8311 puts its ADC there) and the speaker gets each sample on both. */
#include <string.h>
#include "bsp/esp-bsp.h"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "audio.h"
#include "protocol.h"

static const char *TAG = "audio";

#define FRAME_SAMPLES PROTO_MIC_FRAME_SAMPLES /* 20 ms */

static esp_codec_dev_handle_t s_spk, s_mic;

/* ---- speaker ring buffer (PSRAM) ---- */
static uint8_t *s_ring;
static size_t s_cap, s_head, s_tail, s_used;
static SemaphoreHandle_t s_lock, s_has_data, s_has_space;
static volatile uint32_t s_total_in, s_total_out;
static volatile bool s_playing;
static volatile int s_play_level; /* recent peak, 0..32767, for the character's mouth */
static volatile uint32_t s_gen; /* bumped by flush: a writer waiting for room gives up */

static size_t ring_read(uint8_t *dst, size_t len)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t n = len < s_used ? len : s_used;
    n &= ~(size_t)1; /* whole samples */
    for (size_t i = 0; i < n; i++) dst[i] = s_ring[(s_tail + i) % s_cap];
    s_tail = (s_tail + n) % s_cap;
    s_used -= n;
    s_total_out += n;
    xSemaphoreGive(s_lock);
    if (n) xSemaphoreGive(s_has_space);
    return n;
}

size_t audio_play_write(const void *pcm, size_t len, int timeout_ms)
{
    const uint8_t *p = pcm;
    size_t done = 0;
    uint32_t gen = s_gen;
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    while (done < len) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (gen != s_gen) { /* flushed while we waited: this audio is stale */
            xSemaphoreGive(s_lock);
            break;
        }
        size_t space = s_cap - s_used, n = len - done < space ? len - done : space;
        for (size_t i = 0; i < n; i++) s_ring[(s_head + i) % s_cap] = p[done + i];
        s_head = (s_head + n) % s_cap;
        s_used += n;
        s_total_in += n;
        xSemaphoreGive(s_lock);
        done += n;
        if (n) xSemaphoreGive(s_has_data);
        if (done < len) { /* full: wait for the speaker to make room (TCP backpressure upstream) */
            TickType_t now = xTaskGetTickCount();
            if (now >= deadline || xSemaphoreTake(s_has_space, deadline - now) != pdTRUE) break;
        }
    }
    return done;
}

void audio_play_flush(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_head = s_tail = s_used = 0;
    s_total_out = s_total_in;
    s_gen++;
    xSemaphoreGive(s_lock);
    xSemaphoreGive(s_has_space); /* wake a waiting writer so it sees the flush */
}

uint32_t audio_play_queued(void)
{
    return s_total_in;
}

uint32_t audio_play_played(void)
{
    return s_total_out;
}

bool audio_play_busy(void)
{
    return s_used > 0 || s_playing;
}

static void speaker_task(void *arg)
{
    int16_t mono[FRAME_SAMPLES];
    int16_t stereo[FRAME_SAMPLES * 2];
    for (;;) {
        size_t n = ring_read((uint8_t *)mono, sizeof(mono));
        if (!n) {
            s_playing = false;
            s_play_level = 0;
            xSemaphoreTake(s_has_data, pdMS_TO_TICKS(100));
            continue;
        }
        s_playing = true;
        size_t samples = n / 2;
        int peak = 0;
        for (size_t i = 0; i < samples; i++) {
            stereo[2 * i] = stereo[2 * i + 1] = mono[i];
            int a = mono[i] < 0 ? -mono[i] : mono[i];
            if (a > peak) peak = a;
        }
        s_play_level = (s_play_level + peak) / 2;
        esp_codec_dev_write(s_spk, stereo, samples * 4);
    }
}

/* ---- microphone ---- */
static audio_mic_cb_t s_mic_cb;
static void *s_mic_ctx;
static volatile int s_level; /* recent peak, 0..32767, for the UI */

static void mic_task(void *arg)
{
    int16_t stereo[FRAME_SAMPLES * 2];
    int16_t mono[FRAME_SAMPLES];
    for (;;) {
        if (esp_codec_dev_read(s_mic, stereo, sizeof(stereo)) != ESP_CODEC_DEV_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        int peak = 0;
        for (int i = 0; i < FRAME_SAMPLES; i++) {
            mono[i] = stereo[2 * i]; /* left: the ES8311's ADC */
            int a = mono[i] < 0 ? -mono[i] : mono[i];
            if (a > peak) peak = a;
        }
        s_level = (s_level * 3 + peak) / 4;
        audio_mic_cb_t cb = s_mic_cb;
        if (cb) cb(mono, FRAME_SAMPLES, s_mic_ctx);
    }
}

void audio_mic_set_cb(audio_mic_cb_t cb, void *ctx)
{
    s_mic_ctx = ctx;
    s_mic_cb = cb;
}

int audio_mic_level(void)
{
    return s_level;
}

int audio_play_level(void)
{
    return s_play_level;
}

esp_err_t audio_init(void)
{
    s_spk = bsp_audio_codec_speaker_init();
    s_mic = bsp_audio_codec_microphone_init();
    if (!s_spk || !s_mic) {
        ESP_LOGE(TAG, "codec init failed (spk %p, mic %p)", s_spk, s_mic);
        return ESP_FAIL;
    }
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = PROTO_RATE,
        .channel = 2,
        .bits_per_sample = 16,
    };
    if (esp_codec_dev_open(s_spk, &fs) != ESP_CODEC_DEV_OK || esp_codec_dev_open(s_mic, &fs) != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "codec open failed");
        return ESP_FAIL;
    }
    esp_codec_dev_set_out_vol(s_spk, CONFIG_GADGET_SPEAKER_VOLUME);
    esp_codec_dev_set_in_gain(s_mic, CONFIG_GADGET_MIC_GAIN_DB);

    s_cap = CONFIG_GADGET_PLAYBACK_BUFFER_KB * 1024;
    s_ring = heap_caps_malloc(s_cap, MALLOC_CAP_SPIRAM);
    s_lock = xSemaphoreCreateMutex();
    s_has_data = xSemaphoreCreateBinary();
    s_has_space = xSemaphoreCreateBinary();
    if (!s_ring || !s_lock || !s_has_data || !s_has_space) return ESP_ERR_NO_MEM;

    xTaskCreatePinnedToCore(speaker_task, "speaker", 4096, NULL, 7, NULL, 1);
    xTaskCreatePinnedToCore(mic_task, "mic", 4096, NULL, 7, NULL, 1);
    ESP_LOGI(TAG, "audio ready: 16 kHz, %u KB speaker buffer", (unsigned)(s_cap / 1024));
    return ESP_OK;
}

void audio_set_volume(int vol)
{
    esp_codec_dev_set_out_vol(s_spk, vol);
}

void audio_beep(int freq_hz, int ms)
{
    int samples = PROTO_RATE * ms / 1000;
    int16_t buf[FRAME_SAMPLES];
    int phase = 0, step = freq_hz * 65536 / PROTO_RATE;
    for (int done = 0; done < samples; done += FRAME_SAMPLES) {
        for (int i = 0; i < FRAME_SAMPLES; i++) {
            int t = phase >> 8 & 255; /* triangle wave, quiet */
            buf[i] = (int16_t)((t < 128 ? t : 255 - t) * 64 - 4096);
            phase += step;
        }
        int edge = done < 160 ? done : samples - done; /* short fade in/out */
        if (edge < 160)
            for (int i = 0; i < FRAME_SAMPLES; i++) buf[i] = buf[i] * edge / 160;
        audio_play_write(buf, sizeof(buf), 200);
    }
}
