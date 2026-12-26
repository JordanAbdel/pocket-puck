#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Cuts ChatGPT's text, as it streams in, into plain sentences: no markdown, links or characters
 * that the voice and the screen's font cannot handle. One sentence is one caption. */
#define SENTENCE_MAX 224

void speech_reset(void);
void speech_feed(const char *delta);
bool speech_next(char *out, size_t len, bool end); /* end: no more is coming, so give up the rest */
