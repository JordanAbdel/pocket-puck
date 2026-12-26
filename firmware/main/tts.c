#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "picoapi.h"
#include "picoapid.h"
#include "esp_picorsrc.h"
#include "tts.h"

#define MEM_SIZE 1100000 /* what the Pico component asks for; it comes from PSRAM */

#ifdef TTS_HOST
extern const char *ta_bin, *sg_bin;
#else
extern const char ta_bin[] asm("_binary_picotts_ta_bin_start");
extern const char ta_end[] asm("_binary_picotts_ta_bin_end");
extern const char sg_bin[] asm("_binary_picotts_sg_bin_start");
extern const char sg_end[] asm("_binary_picotts_sg_bin_end");
#endif

const char *const TTS_VOICE_NAMES[TTS_VOICES] = {"Normal", "Deep", "Slow", "Quick"};
static const struct { int pitch, speed; } VOICE[TTS_VOICES] = {{100, 100}, {78, 98}, {100, 82}, {100, 122}};

static pico_System s_sys;
static pico_Engine s_engine;

#ifndef TTS_HOST
/* PSRAM reads several times faster than flash. */
static const char *fast(const char *from, const char *end)
{
    char *p = malloc(end - from);
    return p ? memcpy(p, from, end - from) : from;
}
#endif

bool tts_init(void)
{
    static const pico_Char name[] = "Voice";
    pico_Resource ta, sg;
    pico_Retstring res;
#ifdef TTS_HOST
    const char *ta_from = ta_bin, *sg_from = sg_bin;
#else
    const char *ta_from = fast(ta_bin, ta_end), *sg_from = fast(sg_bin, sg_end);
#endif
    void *mem = malloc(MEM_SIZE);
    if (!mem || pico_initialize(mem, MEM_SIZE, &s_sys) != PICO_OK) return false;
    return esp_pico_loadResource(s_sys, ta_from, &ta) == PICO_OK && esp_pico_loadResource(s_sys, sg_from, &sg) == PICO_OK
        && pico_createVoiceDefinition(s_sys, name) == PICO_OK
        && pico_getResourceName(s_sys, ta, res) == PICO_OK
        && pico_addResourceToVoiceDefinition(s_sys, name, (const pico_Char *)res) == PICO_OK
        && pico_getResourceName(s_sys, sg, res) == PICO_OK
        && pico_addResourceToVoiceDefinition(s_sys, name, (const pico_Char *)res) == PICO_OK
        && pico_newEngine(s_sys, name, &s_engine) == PICO_OK;
}

bool tts_say(const char *text, const char *voice, tts_out_t out, void *ctx)
{
    if (!s_engine) return false;
    char buf[400];
    int v = 0;
    for (int i = 0; i < TTS_VOICES; i++)
        if (strcmp(voice, TTS_VOICE_NAMES[i]) == 0) v = i;
    snprintf(buf, sizeof(buf), "<pitch level='%d'><speed level='%d'>%s</speed></pitch>", VOICE[v].pitch, VOICE[v].speed, text);
    const pico_Char *p = (const pico_Char *)buf;
    int left = (int)strlen(buf) + 1; /* the 0 at the end tells Pico to speak what it has */
    while (left > 0) {
        pico_Int16 took = 0;
        if (pico_putTextUtf8(s_engine, p, (pico_Int16)left, &took) != PICO_OK) break;
        p += took;
        left -= took;
        pico_Status st;
        do {
            int16_t pcm[256];
            pico_Int16 bytes = 0, type;
            st = pico_getData(s_engine, pcm, sizeof(pcm), &bytes, &type);
            if (bytes > 0 && !out(pcm, bytes / 2, ctx)) {
                pico_resetEngine(s_engine, PICO_RESET_SOFT);
                return true;
            }
        } while (st == PICO_STEP_BUSY);
        if (st != PICO_STEP_IDLE) break;
    }
    if (!left) return true;
    pico_resetEngine(s_engine, PICO_RESET_FULL);
    return false;
}
