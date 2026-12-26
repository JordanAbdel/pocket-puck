#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ChatGPT over the owner's own plan ("Sign in with ChatGPT"), and speech to text.
 * Everything blocks and may write flash: call it from one task with its stack in internal RAM. */
typedef enum { GPT_OK, GPT_STOPPED, GPT_FAILED, GPT_SIGN_IN /* the sign-in has ended */ } gpt_result_t;
typedef bool (*gpt_go_t)(void); /* false = stop: something else was asked for */

extern char g_gpt_error[96]; /* what to show after GPT_FAILED */

bool gpt_ready(void);         /* holds an access token with time left on it */
gpt_result_t gpt_renew(void); /* gets one, and saves the new refresh token */
gpt_result_t gpt_transcribe(const int16_t *pcm, size_t samples, gpt_go_t go, char *out, size_t len);
/* on_text gets the reply as it comes; on_search is called when ChatGPT looks something up. */
gpt_result_t gpt_ask(const char *history, const char *said, gpt_go_t go, void (*on_text)(const char *), void (*on_search)(void));
