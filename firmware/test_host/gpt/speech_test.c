/* Runs the puck's sentence cutter and voice on the Mac.
 *   speech_test                      checks
 *   speech_test TA SG VOICE < text   16 kHz mono PCM16 on stdout, sentences on stderr */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "speech.h"
#include "tts.h"

const char *ta_bin, *sg_bin;
static int s_bad;

static void cut(const char *what, const char *in, const char *want)
{
    char got[2000] = "", one[SENTENCE_MAX];
    speech_reset();
    for (const char *p = in; *p;) { /* arrives in small pieces, as from the network */
        char d[4] = "";
        for (int i = 0; i < 3 && *p; i++) d[i] = *p++;
        speech_feed(d);
        while (speech_next(one, sizeof(one), false)) { strcat(got, one); strcat(got, "|"); }
    }
    while (speech_next(one, sizeof(one), true)) { strcat(got, one); strcat(got, "|"); }
    bool ok = strcmp(got, want) == 0;
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) printf("      got  %s\n      want %s\n", got, want), s_bad++;
}

static const char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) exit(2);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *b = aligned_alloc(16, (n + 31) & ~15L);
    fread(b, 1, n, f);
    fclose(f);
    return b;
}

static bool out(const int16_t *pcm, size_t n, void *ctx) { (void)ctx; return fwrite(pcm, 2, n, stdout) == n; }

int main(int argc, char **argv)
{
    if (argc == 4) {
        ta_bin = slurp(argv[1]);
        sg_bin = slurp(argv[2]);
        if (!tts_init()) return 3;
        char text[8000], one[SENTENCE_MAX];
        text[fread(text, 1, sizeof(text) - 1, stdin)] = 0;
        speech_feed(text);
        while (speech_next(one, sizeof(one), true)) {
            fprintf(stderr, "%s\n", one);
            if (!tts_say(one, argv[3], out, NULL)) return 4;
        }
        return 0;
    }
    cut("sentences", "It's sunny. Take a hat! Why not? Go", "It's sunny.|Take a hat!|Why not?|Go|");
    cut("numbers and short forms", "It is 3.5 km to Dr. Smith, e.g. by car. At 5 p.m. it closes.", "It is 3.5 km to Dr. Smith, e.g. by car.|At 5 p.m. it closes.|");
    cut("links", "Rain is due ([bom.gov.au](https://www.bom.gov.au/a?b=1. x)). See [the forecast. Now](https://x.y/z).", "Rain is due.|See the forecast. Now.|");
    cut("markdown", "## Plan\n- **Milk** and `eggs`\n* Bread\n1. Go home.\n", "Plan|Milk and eggs|Bread|1. Go home.|");
    cut("signs", "It\u2019s 26\u00B0C \u2014 caf\u00E9 \u201Copen\u201D \U0001F600 now.", "It's 26 degrees , cafe \"open\" now.|");
    cut("no voice tags", "If a<b then.", "If a less than b then.|");
    cut("nothing to say", "\U0001F600\n\n---\n", "");
    char longone[700] = "";
    for (int i = 0; i < 60; i++) strcat(longone, "wordy bits ");
    speech_reset();
    speech_feed(longone);
    char one[SENTENCE_MAX];
    size_t total = 0, most = 0;
    while (speech_next(one, sizeof(one), true)) { total += strlen(one) + 1; if (strlen(one) > most) most = strlen(one); }
    printf("%s  a long sentence is cut, whole (%zu, longest %zu)\n", total == strlen(longone) && most <= 200 ? "ok  " : "FAIL", total, most);
    s_bad += total != strlen(longone) || most > 200;
    return s_bad != 0;
}
