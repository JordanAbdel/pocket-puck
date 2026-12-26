/* The puck's character: the JARVIS look from Roamies, as LED dots.
 *
 * Ported to C from Roamies' showcase/roamies/jarvis.js and its LED matrix renderer
 * (10-dither.js): a globe of points on a sphere with a lit heart, rippled by the voice,
 * shown as teal LED cells with a soft glow. Roamies is by KenKaiii, AGPL-3.0; this file
 * is a derivative of that code and carries the same licence.
 *
 * Each frame: points are written into a grid of LED cells (the brightest write wins),
 * then the grid is painted as round-cornered dots over a blurred copy of itself (the glow). */
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "character.h"

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define HOT IRAM_ATTR
#else
#define HOT
#endif

#define TAU 6.2831853f
#define WRAP (5 * TAU)      /* seconds; each sinf(s_t * k) needs k to be a multiple of 0.2 */
#define NPTS 520            /* points on the globe, as in Roamies */
#define LV 4                /* brightest LED level; 0 is off */
#define clampf(v, a, b) ((v) < (a) ? (a) : (v) > (b) ? (b) : (v))

typedef struct {
    float pal[LV + 1][3];   /* colour of each LED level */
    float spin;             /* turns of the globe per second, in radians */
    float wavy;             /* how much the voice ripples the surface */
    float sleepy;           /* 1: heart shrinks to a dot, slow breath */
    float hype;             /* acting: bigger heart */
    float shake;            /* error: quick side to side shake */
    float scan;             /* thinking: an arc of light sweeping round */
    float wide;             /* listening: heart opens wide */
    float glow;             /* strength of the glow */
} pose_t;

/* Roamies' sidekick palette: off, then four LED levels from dim teal to near white. */
#define TEAL {{0, 0, 0}, {14, 92, 96}, {40, 196, 184}, {120, 255, 226}, {230, 255, 250}}
#define DIM  {{0, 0, 0}, {10, 46, 52}, {22, 96, 96}, {50, 140, 132}, {110, 170, 166}}
#define RED  {{0, 0, 0}, {96, 24, 16}, {200, 70, 44}, {255, 140, 104}, {255, 232, 222}}

static const pose_t POSES[PUCK_STATE_COUNT] = {
    /*                   palette spin  wavy  sleepy hype shake scan wide glow */
    [PUCK_BOOT]      = {TEAL, 1.2f,  .3f,  0,     0,   0,    0,   0,   .45f},
    [PUCK_OFFLINE]   = {DIM,  .10f,  .05f, 1,     0,   0,    0,   0,   .30f},
    [PUCK_IDLE]      = {TEAL, .32f,  .12f, 0,     0,   0,    0,   0,   .45f},
    [PUCK_LISTENING] = {TEAL, .32f,  1,    0,     0,   0,    0,   1,   .55f},
    [PUCK_THINKING]  = {TEAL, 1.6f,  .12f, 0,     0,   0,    1,   0,   .45f},
    [PUCK_SPEAKING]  = {TEAL, .32f,  1,    0,     0,   0,    0,   0,   .55f},
    [PUCK_ACTING]    = {TEAL, 3.0f,  .7f,  0,     1,   0,    1,   0,   .55f},
    [PUCK_ERROR]     = {RED,  .32f,  .12f, 0,     0,   1,    0,   0,   .45f},
};

static pose_t P;
static puck_state_t s_state;
/* Each point's place, and the sine and cosine of where it sits in the two ripples: down the
 * globe, and round it. Moving a ripple is then two multiplies a point, not a sine. */
typedef struct { float x, y, z, sin_y, cos_y, sin_a, cos_a; } point_t;
static point_t *s_pts;
static uint32_t s_last;
static float s_t, s_level, s_spin, s_grow;
static float s_blink_at = 3, s_open = 1, s_lx, s_ly, s_tlx, s_tly, s_next_look;
static uint32_t s_rand = 0x2545F491;

/* LED grid */
#define GRID_MAX 40
#define CELL 8                   /* pixels per cell, */
#define DOT 6                    /* of which lit; the rest is the gap */
static int s_gw, s_gh;           /* cells across and down */
static uint8_t s_cells[GRID_MAX * GRID_MAX]; /* level per cell */
static float s_blur[GRID_MAX * GRID_MAX];    /* glow per cell; both in internal RAM, for speed */

static float rnd(void)
{
    s_rand = s_rand * 1664525u + 1013904223u;
    return (s_rand >> 8) / 16777216.0f;
}

void character_init(uint32_t now_ms)
{
    if (!s_pts) s_pts = calloc(NPTS, sizeof(point_t));
    if (!s_pts) abort();
    for (int i = 0; i < NPTS; i++) { /* golden spiral: points spread evenly over a sphere */
        float y = 1 - 2 * (i + 0.5f) / NPTS, r = sqrtf(1 - y * y), a = i * 2.39996f;
        float x = cosf(a) * r, z = sinf(a) * r, round = atan2f(z, x) * 5;
        s_pts[i] = (point_t){x, y, z, sinf(y * 7), cosf(y * 7), sinf(round), cosf(round)};
    }
    s_last = now_ms;
    s_state = PUCK_BOOT;
    P = POSES[PUCK_BOOT];
    s_grow = 0;
}

void character_set_state(puck_state_t st)
{
    if (st < PUCK_STATE_COUNT) s_state = st;
}

/* The voice level as Roamies' JARVIS works it out: the real level while talking or
 * listening, a slow breath otherwise. */
static float level(void)
{
    float t = s_t;
    if (s_state == PUCK_SPEAKING) return clampf(0.3f + s_level * 0.9f, 0, 1);
    if (s_state == PUCK_LISTENING) return clampf(0.2f + s_level * 0.9f, 0, 1);
    if (s_state == PUCK_THINKING || s_state == PUCK_ACTING) return 0.25f;
    return 0.12f + 0.05f * sinf(t * 1.4f);
}

void character_update(uint32_t now_ms, float lvl)
{
    float dt = (now_ms - s_last) / 1000.0f;
    s_last = now_ms;
    if (dt > 0.1f) dt = 0.1f;
    s_t += dt;
    /* The clock wraps where every movement below is back at its start. Left to grow, it makes
     * sinf() several times slower after a minute, and the movement coarse after some days. */
    if (s_t > WRAP) {
        s_t -= WRAP;
        s_blink_at -= WRAP;
        s_next_look -= WRAP;
    }

    float k = 1 - expf(-dt * 6);
    float *a = (float *)&P;
    const float *b = (const float *)&POSES[s_state];
    for (unsigned i = 0; i < sizeof(pose_t) / sizeof(float); i++) a[i] += (b[i] - a[i]) * k;
    s_grow += (1 - s_grow) * (1 - expf(-dt * 3.5f)); /* the globe opens out at start-up */

    lvl = clampf(lvl, 0, 1);
    s_level += (lvl - s_level) * (1 - expf(-dt * (lvl > s_level ? 30 : 10)));
    s_spin += P.spin * dt;
    if (s_spin > TAU) s_spin -= TAU;

    /* The heart blinks: it closes to a line now and then. */
    if (s_t > s_blink_at) s_blink_at = s_t + (rnd() < 0.2f ? 0.35f : 2.5f + rnd() * 4);
    float bl = s_blink_at - s_t; /* time to the next blink */
    s_open = bl < 0.12f ? bl / 0.12f : 1;

    /* It glances about: the heart drifts toward where it is looking. */
    if (s_t > s_next_look) {
        s_tlx = (rnd() * 2 - 1) * 0.6f;
        s_tly = (rnd() * 2 - 1) * 0.4f;
        s_next_look = s_t + 1.2f + rnd() * 3;
    }
    float lk = 1 - expf(-dt * 4);
    s_lx += (s_tlx * (1 - P.sleepy) - s_lx) * lk;
    s_ly += (s_tly * (1 - P.sleepy) - s_ly) * lk;
}

/* ---------- the LED grid ---------- */

static void put(float x, float y, int l)
{
    int gx = (int)lroundf(x), gy = (int)lroundf(y);
    if (gx < 0 || gy < 0 || gx >= s_gw || gy >= s_gh) return;
    uint8_t *c = &s_cells[gy * s_gw + gx];
    if (l > *c) *c = (uint8_t)l;
}

static float bayer(int x, int y) /* 4x4 ordered dither threshold, 0..1 */
{
    static const uint8_t B[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
    return B[(y & 3) * 4 + (x & 3)] / 16.0f;
}

static void draw_globe(float cx, float cy, float rad)
{
    float t = s_t, v = level();
    float yaw = s_spin + s_lx * 0.5f, pitch = -0.42f + s_ly * 0.25f;
    float cyw = cosf(yaw), syw = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    float shake = P.shake > 0.5f && fmodf(t, 0.9f) < 0.32f ? sinf(t * 48) * 0.6f * P.shake : 0;
    float breath = 1 + (0.015f + 0.015f * P.sleepy) * sinf(t * 1.4f);
    float wavy = P.wavy * (P.wavy > 0.5f ? v : 1);
    float speed = s_state == PUCK_SPEAKING ? 9 : 3;
    float full = rad * fminf(1, s_grow * 1.05f); /* the heart reaches full size a moment early */
    rad *= s_grow;
    float s1 = sinf(t * speed), c1 = cosf(t * speed), s2 = sinf(t * 4), c2 = cosf(t * 4);
    for (int i = 0; i < NPTS; i++) {
        const point_t *p = &s_pts[i];
        /* Ripples run over the surface; the voice raises them, bulging the points outward. */
        float band = (p->sin_y * c1 - p->cos_y * s1 + p->sin_a * c2 + p->cos_a * s2) * 0.5f;
        float r = rad * breath * (1 + wavy * 0.16f * band);
        float x = p->x * cyw + p->z * syw, z = -p->x * syw + p->z * cyw;
        float y = p->y * cp - z * sp;
        z = p->y * sp + z * cp;
        float px = cx + x * r + shake, py = cy + y * r;
        if (z < -0.15f) { /* the far side: a sparse dim scatter */
            if (bayer((int)floorf(px), (int)floorf(py)) < 0.5f) put(px, py, 1);
            continue;
        }
        /* Lit from the top left, brighter toward the viewer and on a ripple crest. */
        float lam = clampf(-x * 0.45f - y * 0.6f + z * 0.66f, 0, 1);
        float lv = 1 + lam * 1.6f + fmaxf(0, band) * wavy * 1.4f + (z > 0.7f ? 0.4f : 0);
        put(px, py, (int)clampf(lroundf(lv), 1, LV - 1));
    }

    /* The heart: a bright core that swells with the voice; a dot when asleep, a line on a blink. */
    int hr = (int)fmaxf(1, lroundf(full * (P.sleepy > 0.5f ? 0.1f : 0.17f + v * 0.07f) * (1 + 0.25f * P.hype)));
    int hx = (int)lroundf(cx + s_lx * rad * 0.18f), hy = (int)lroundf(cy + s_ly * rad * 0.14f);
    int hh = (int)lroundf(hr * (P.wide > 0.5f ? 1.25f : fminf(1, s_open)));
    for (int y = -hr - 1; y <= hr + 1; y++)
        for (int x = -hr - 1; x <= hr + 1; x++) {
            float d = hypotf(x / (hr + 0.5f), y / (hh + 0.5f > 0.5f ? hh + 0.5f : 0.5f));
            if (d > 1.35f) continue;
            put(hx + x, hy + y, d < 0.55f ? LV : d < 1 ? LV - 1 : 2);
        }
    if (hh == 0)
        for (int x = -hr; x <= hr; x++) put(hx + x, hy, LV);

    /* Thinking: a short arc of light sweeping round the globe, like the HUD scanning. */
    if (P.scan > 0.5f)
        for (int i = 0; i < 12; i++) {
            float a = t * 3.2f - i * 0.06f;
            put(cx + cosf(a) * (rad + 2), cy + sinf(a) * (rad + 2) * 0.96f, i < 3 ? LV : i < 7 ? LV - 1 : 2);
        }
}

/* A 5-wide running average along `lines` lines of `n` cells, in place. */
static void blur_lines(float *cells, int lines, int n, int line_step, int step)
{
    static float v[GRID_MAX + 5]; /* one line, with two dark cells before it and three after */
    for (int l = 0; l < lines; l++) {
        float *a = cells + l * line_step;
        v[0] = v[1] = v[n + 2] = v[n + 3] = v[n + 4] = 0;
        for (int i = 0; i < n; i++) v[i + 2] = a[i * step];
        for (int i = 0; i < n; i++) a[i * step] = (v[i] + v[i + 1] + v[i + 2] + v[i + 3] + v[i + 4]) * 0.2f;
    }
}

/* Glow: the grid blurred twice with a 5-cell box, so lit areas bleed light into the gaps. */
static void blur(void)
{
    for (int i = 0; i < s_gw * s_gh; i++) s_blur[i] = s_cells[i] * (1.0f / LV);
    for (int pass = 0; pass < 2; pass++) {
        blur_lines(s_blur, s_gh, s_gw, s_gw, 1);
        blur_lines(s_blur, s_gw, s_gh, 1, s_gw);
    }
}

static inline uint16_t rgb565(float r, float g, float b)
{
    int R = r > 255 ? 255 : (int)r, G = g > 255 ? 255 : (int)g, B = b > 255 ? 255 : (int)b;
    return (uint16_t)((R >> 3) << 11 | (G >> 2) << 5 | B >> 3);
}

static uint16_t s_lut[LV + 1][256]; /* colour of an LED level under each glow strength */

/* Every colour a frame can need: LED level by glow strength. Painting is then whole numbers
 * and look-ups. Made again only while the colours are changing from one state to another. */
static void make_colours(void)
{
    static float pal[LV + 1][3], glow = -1;
    float moved = fabsf(P.glow - glow) * 255;
    for (int i = 0; i < (LV + 1) * 3; i++) moved = fmaxf(moved, fabsf(P.pal[i / 3][i % 3] - pal[i / 3][i % 3]));
    if (moved < 0.5f) return;
    memcpy(pal, P.pal, sizeof(pal));
    glow = P.glow;
    for (int l = 0; l <= LV; l++)
        for (int i = 0; i < 256; i++) {
            float g = glow * i / 255.0f;
            const float *c = pal[LV - 1], *o = pal[l];
            s_lut[l][i] = l ? rgb565(c[0] * g + o[0], c[1] * g + o[1], c[2] * g + o[2])
                            : rgb565(c[0] * g, c[1] * g, c[2] * g);
        }
}

void character_prepare(int w, int h, float rad_cells)
{
    s_gw = w / CELL;
    s_gh = h / CELL;
    if (s_gw > GRID_MAX || s_gh > GRID_MAX) s_gw = s_gh = 0;
    memset(s_cells, 0, s_gw * s_gh);
    draw_globe((s_gw - 1) / 2.0f, (s_gh - 1) / 2.0f, rad_cells);
    blur();

    make_colours();
}

/* The hot loop, kept in fast memory. Each cell is 8 pixels: 6 lit, 2 dark. The glow is smooth,
 * so it is worked out for every second pixel, at its place between the cell centres. */
void HOT character_row(uint16_t *out, int y)
{
    static int32_t line[GRID_MAX + 2]; /* this row's glow at each cell centre, 0..255 in 1/256ths */
    int32_t *glow = line + 1;
    int gw = s_gw, cy = y / CELL, iy = y % CELL;
    if (cy >= s_gh) return;
    int y0 = iy < CELL / 2 ? cy - 1 : cy;
    float wy = (iy + 0.5f) / CELL + (iy < CELL / 2 ? 0.5f : -0.5f);
    const float *ga = s_blur + (y0 < 0 ? 0 : y0) * gw, *gb = s_blur + (y0 + 1 >= s_gh ? s_gh - 1 : y0 + 1) * gw;
    float ka = (1 - wy) * (255 * 256), kb = wy * (255 * 256);
    for (int i = 0; i < gw; i++) glow[i] = (int32_t)(ga[i] * ka + gb[i] * kb);
    glow[-1] = glow[0];
    glow[gw] = glow[gw - 1];

    const uint8_t *cells = s_cells + cy * gw;
    bool lit = iy < DOT, edge = iy == 0 || iy == DOT - 1;
    const uint16_t *off = s_lut[0];
    for (int c = 0; c < gw; c++, out += CELL) {
        int32_t m = glow[c], d = m - glow[c - 1], e = glow[c + 1] - m;
        int g0 = (m - ((d * 7) >> 4)) >> 8, g2 = (m - ((d * 3) >> 4)) >> 8;
        int g4 = (m + (e >> 4)) >> 8, g6 = (m + ((e * 5) >> 4)) >> 8;
        const uint16_t *on = lit ? s_lut[cells[c]] : off, *rim = edge ? off : on; /* corners are cut */
        out[0] = rim[g0];
        out[1] = on[g0];
        out[2] = out[3] = on[g2];
        out[4] = on[g4];
        out[5] = rim[g4];
        out[6] = out[7] = off[g6];
    }
}
