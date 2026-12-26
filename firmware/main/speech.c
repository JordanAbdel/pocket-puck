#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "speech.h"

#define RAW_MAX 4096
#define SOFT_MAX 200 /* a longer sentence is cut at a comma or a space */

static char s_raw[RAW_MAX];
static size_t s_n;

void speech_reset(void)
{
    s_n = 0;
    s_raw[0] = 0;
}

void speech_feed(const char *delta)
{
    size_t n = strlen(delta);
    if (n > RAW_MAX - 1 - s_n) n = RAW_MAX - 1 - s_n;
    memcpy(s_raw + s_n, delta, n);
    s_n += n;
    s_raw[s_n] = 0;
}

static bool short_form(size_t dot) /* the full stop at `dot` ends "Dr", "e.g" and the like */
{
    static const char *const W[] = {"Mr", "Mrs", "Ms", "Dr", "St", "Mt", "No", "vs", "e.g", "i.e", "approx", "Prof"};
    size_t from = dot;
    while (from && !isspace((unsigned char)s_raw[from - 1]) && s_raw[from - 1] != '(') from--;
    for (size_t i = 0; i < sizeof(W) / sizeof(W[0]); i++)
        if (strlen(W[i]) == dot - from && strncmp(W[i], s_raw + from, dot - from) == 0) return true;
    return dot - from == 1 && isupper((unsigned char)s_raw[from]); /* an initial */
}

/* Where the first sentence ends (one past it), or 0 if it is not all here yet. */
static size_t sentence_end(bool end)
{
    int square = 0, round = 0;
    size_t soft = 0;
    for (size_t i = 0; i < s_n; i++) {
        char c = s_raw[i];
        if (c == '\n') {
            return i + 1;
        } else if (c == '[') square++;
        else if (c == ']') square -= square > 0;
        else if (c == '(') round++;
        else if (c == ')') round -= round > 0;
        if ((square || round) && i < 1000) continue; /* a link's own dots and spaces do not count */
        if (c == '.' || c == '!' || c == '?') {
            size_t j = i + 1;
            while (j < s_n && strchr("\"')*_", s_raw[j])) j++;
            if (j >= s_n) break; /* wait for what follows */
            if (isspace((unsigned char)s_raw[j])) {
                size_t k = j;
                while (k < s_n && (s_raw[k] == ' ' || s_raw[k] == '\t')) k++;
                if (k >= s_n) break;
                bool numbered = c == '.' && i && i <= 2 && isdigit((unsigned char)s_raw[i - 1]); /* "1. Milk" */
                if (!islower((unsigned char)s_raw[k]) && !(c == '.' && short_form(i)) && !numbered) return k;
            }
        }
        if (isspace((unsigned char)c) && i < SOFT_MAX) soft = i + 1;
        if (i >= SOFT_MAX && soft) return soft;
    }
    return end ? s_n : s_n >= RAW_MAX - 1 ? s_n : 0;
}

static const struct { const char *from, *to; } SWAP[] = {
    {"\u2018", "'"}, {"\u2019", "'"}, {"\u201C", "\""}, {"\u201D", "\""}, {"\u2013", "-"}, {"\u2014", ", "},
    {"\u2011", "-"}, {"\u2026", "..."}, {"\u00B0C", " degrees"}, {"\u00B0F", " degrees Fahrenheit"},
    {"\u00B0", " degrees"}, {"\u00A3", "GBP "}, {"\u20AC", "EUR "}, {"\u00D7", " times "}, {"\u00F7", " divided by "},
    {"\u00BD", " and a half"}, {"\u2212", "-"}, {"\u2248", "about "}, {"\u00A0", " "}, {"\u202F", " "},
    {"<", " less than "}, {">", " more than "}, {"\\", " "}, {"**", ""}, {"__", ""}, {"`", ""}, {"~~", ""},
};

/* Latin letters with accents, U+00C0 to U+00FF, without them. */
static const char PLAIN[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";

static void clean(const char *p, const char *stop, char *out, size_t len)
{
    size_t n = 0;
    while (p < stop && isspace((unsigned char)*p)) p++;
    while (p < stop && *p == '#') p++; /* a heading */
    if (stop - p > 1 && (*p == '-' || *p == '*') && p[1] == ' ') p++; /* a list item */
    if (stop - p > 3 && strncmp(p, "\u2022", 3) == 0) p += 3;
    while (p < stop && n + 24 < len) {
        if (p[0] == '(' && p[1] == '[') { /* ([site](address)): where it was found, not worth hearing */
            const char *q = strstr(p, "))");
            if (q && q < stop) {
                p = q + 2;
                if (n && out[n - 1] == ' ') n--;
                continue;
            }
        }
        if (p[0] == ']' && p[1] == '(') { /* [text](address) */
            const char *q = strchr(p, ')');
            if (q && q < stop) {
                p = q + 1;
                continue;
            }
        }
        if (*p == '[' || *p == ']') {
            p++;
            continue;
        }
        if (strncmp(p, "http://", 7) == 0 || strncmp(p, "https://", 8) == 0) {
            while (p < stop && !isspace((unsigned char)*p)) p++;
            continue;
        }
        size_t i = 0, count = sizeof(SWAP) / sizeof(SWAP[0]);
        while (i < count && strncmp(p, SWAP[i].from, strlen(SWAP[i].from)) != 0) i++;
        if (i < count) {
            for (const char *t = SWAP[i].to; *t; t++)
                if (*t != ' ' || (n && out[n - 1] != ' ')) out[n++] = *t;
            p += strlen(SWAP[i].from);
            continue;
        }
        unsigned char c = (unsigned char)*p;
        if (c == 0xC3 && ((unsigned char)p[1] & 0xC0) == 0x80) {
            out[n++] = PLAIN[(unsigned char)p[1] & 0x3F];
            p += 2;
        } else if (c >= 0x80) { /* emoji and the rest */
            for (p++; ((unsigned char)*p & 0xC0) == 0x80; p++) {}
        } else {
            if (isspace(c)) c = ' ';
            if (c >= ' ' && (c != ' ' || (n && out[n - 1] != ' '))) out[n++] = (char)c;
            p++;
        }
    }
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

bool speech_next(char *out, size_t len, bool end)
{
    for (;;) {
        size_t n = sentence_end(end);
        if (!n) return false;
        clean(s_raw, s_raw + n, out, len);
        memmove(s_raw, s_raw + n, s_n - n + 1);
        s_n -= n;
        for (const char *p = out; *p; p++)
            if (isalnum((unsigned char)*p)) return true; /* else nothing to say: go on to the next */
    }
}
