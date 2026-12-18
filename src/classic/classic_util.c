// Paths, layout, keys, text and scaling for the Palm OS host. No SDL, no
// engine: tests/test_classic_util.c runs all of it on the build host.

#include "classic_util.h"

#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------- paths

// Is path prefix itself or something below it? Returns what follows prefix.
static const char *below(const char *path, const char *prefix)
{
    const size_t n = strlen(prefix);
    if (strncmp(path, prefix, n) != 0 || (path[n] != '\0' && path[n] != '/'))
        return NULL;
    return path + n;
}

const char *classic_path(const struct classic_dirs *d, const char *path, char *out, size_t cap)
{
    // the first match wins, so the deeper ones come first. On webOS
    // /var/lib/palmos/tmp was /tmp bound into place.
    const struct { const char *from, *to; } map[] = {
        { "/var/lib/palmos/slot0", d->card },
        { "/var/lib/palmos/tmp",   d->run },
        { "/var/lib/palmos",       d->data },
        { "/usr/lib/palmos",       d->engine },
        { "/tmp",                  d->run },
    };
    if (!path)
        return NULL;
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        const char *rest = below(path, map[i].from);
        if (!rest)
            continue;
        const int n = snprintf(out, cap, "%s%s", map[i].to, rest);
        return n >= 0 && (size_t)n < cap ? out : NULL;
    }
    return path;
}

// ---------------------------------------------------------------- Luna calls

const char *classic_luna(const char *uri, const char *payload, const char *app_id,
                         char *out, size_t cap)
{
    // Not the power activities: they kept a Pre awake for three minutes at a
    // time whenever Palm OS was used, and ten at each start.
    static const struct { const char *from, *to; } passed[] = {
        { "palm://com.palm.power/timeout/set",   "luna://com.palm.sleep/timeout/set" },
        { "palm://com.palm.power/timeout/clear", "luna://com.palm.sleep/timeout/clear" },
        { "palm://com.palm.audio/systemsounds/playFeedback",
          "luna://com.palm.audio/systemsounds/playFeedback" },
    };
    static const char old_id[] = "com.motionapps.app.classic";
    size_t i = 0;
    while (i < sizeof(passed) / sizeof(passed[0]) && strcmp(uri, passed[i].from) != 0)
        i++;
    if (i == sizeof(passed) / sizeof(passed[0]) || !payload || cap == 0)
        return NULL;
    size_t used = 0;
    const size_t id_len = strlen(app_id);
    while (*payload) {
        const int hit = strncmp(payload, old_id, sizeof(old_id) - 1) == 0;
        const char *add = hit ? app_id : payload;
        const size_t n = hit ? id_len : 1;
        if (n >= cap - used)
            return NULL;
        memcpy(out + used, add, n);
        used += n;
        payload += hit ? sizeof(old_id) - 1 : 1;
    }
    out[used] = '\0';
    return passed[i].to;
}

// ---------------------------------------------------------------- layout

// A card with room below or beside the square screen gets every button, in
// the arrangement of the Pre's Classic: the four application buttons around
// a five-way pad. One that is nearly square (a keyboard phone) gets a single
// column, as its keyboard has the rest.
#define GRID_COLS 5
#define GRID_ROWS 3
static const signed char below_screen[GRID_ROWS][GRID_COLS] = {
    { BTN_HARD1, BTN_FIND, BTN_UP,     BTN_KEYBOARD, BTN_HARD4 },
    { BTN_HOME,  BTN_LEFT, BTN_SELECT, BTN_RIGHT,    BTN_MENU  },
    { BTN_HARD2, BTN_NONE, BTN_DOWN,   BTN_NONE,     BTN_HARD3 },
};
#define SIDE_COLS 3
#define SIDE_ROWS 5
static const signed char beside_screen[SIDE_ROWS][SIDE_COLS] = {
    { BTN_HOME,  BTN_FIND,     BTN_MENU  },
    { BTN_NONE,  BTN_UP,       BTN_NONE  },
    { BTN_LEFT,  BTN_SELECT,   BTN_RIGHT },
    { BTN_NONE,  BTN_DOWN,     BTN_KEYBOARD },
    { BTN_HARD1, BTN_HARD2,    BTN_HARD3 },
};
static const signed char column[] = {
    BTN_HOME, BTN_MENU, BTN_FIND, BTN_UP, BTN_SELECT, BTN_DOWN,
};
#define COLUMN_ROWS ((int)sizeof(column))

#define MIN_CARD 160
#define MAX_CARD 16384

static void grid(struct classic_layout *l, const signed char *cell, int cols, int rows,
                 int x, int y, int w, int h)
{
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) {
            const int b = cell[r * cols + c];
            if (b < 0)
                continue;
            // from the cell's edges, so rounding leaves no gaps between cells
            const int x0 = x + w * c / cols, x1 = x + w * (c + 1) / cols;
            const int y0 = y + h * r / rows, y1 = y + h * (r + 1) / rows;
            l->button[b] = (struct classic_rect){ x0, y0, x1 - x0, y1 - y0 };
        }
}

int classic_layout(int w, int h, struct classic_layout *l)
{
    if (!l || w < MIN_CARD || h < MIN_CARD || w > MAX_CARD || h > MAX_CARD)
        return -1;
    memset(l, 0, sizeof(*l));
    if (h - w >= w * 3 / 10) {                  // upright: buttons below
        const int room = h - w;
        const int bar = room < w * 3 / 5 ? room : w * 3 / 5;
        const int top = (room - bar) / 2;       // a tall card: centred
        l->screen = (struct classic_rect){ 0, top, w, w };
        grid(l, &below_screen[0][0], GRID_COLS, GRID_ROWS, 0, top + w, w, bar);
    } else if (w - h >= h * 3 / 10) {           // on its side: buttons right
        const int room = w - h;
        const int bar = room < h * 3 / 5 ? room : h * 3 / 5;
        const int left = (room - bar) / 2;
        l->screen = (struct classic_rect){ left, 0, h, h };
        grid(l, &beside_screen[0][0], SIDE_COLS, SIDE_ROWS, left + h, 0, bar, h);
    } else {                                    // nearly square: one column
        int bar = w / 9;
        if (w - h > bar)
            bar = w - h;
        const int side = w - bar < h ? w - bar : h;
        l->screen = (struct classic_rect){ 0, (h - side) / 2, side, side };
        grid(l, column, 1, COLUMN_ROWS, side, 0, w - side, h);
    }
    return 0;
}

static int inside(const struct classic_rect *r, int x, int y)
{
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

enum classic_button classic_button_at(const struct classic_layout *l, int x, int y)
{
    for (int b = 0; b < BTN_COUNT; b++)
        if (inside(&l->button[b], x, y))
            return (enum classic_button)b;
    return BTN_NONE;
}

static int to_palm(int v, int origin, int size, int palm)
{
    // the Palm pixel the card pixel lies in
    const long p = v < origin ? 0 : (long)(v - origin) * palm / size;
    return p >= palm ? palm - 1 : (int)p;
}

int classic_pen(const struct classic_layout *l, int x, int y, int *px, int *py)
{
    const struct classic_rect *s = &l->screen;
    if (s->w <= 0 || s->h <= 0) {
        *px = *py = 0;
        return 0;
    }
    *px = to_palm(x, s->x, s->w, PALM_W);
    *py = to_palm(y, s->y, s->h, PALM_H);
    return inside(s, x, y);
}

// ---------------------------------------------------------------- keys

int classic_button_key(enum classic_button b)
{
    // linux/input-event-codes.h numbers, as PalmClassic's own table sent them
    switch (b) {
    case BTN_UP:     return 103;   // KEY_UP
    case BTN_DOWN:   return 108;   // KEY_DOWN
    case BTN_LEFT:   return 105;   // KEY_LEFT
    case BTN_RIGHT:  return 106;   // KEY_RIGHT
    case BTN_SELECT: return 96;    // KEY_KPENTER
    case BTN_HARD1:  return 59;    // KEY_F1
    case BTN_HARD2:  return 60;
    case BTN_HARD3:  return 61;
    case BTN_HARD4:  return 62;
    default:         return 0;
    }
}

int classic_button_chr(enum classic_button b)
{
    switch (b) {
    case BTN_HOME: return 0x108;   // vchrLaunch
    case BTN_MENU: return 0x105;   // vchrMenu
    case BTN_FIND: return 0x10a;   // vchrFind
    default:       return 0;
    }
}

// Windows code page 1252, 0x80 to 0x9f; 0 where it has nothing.
static const uint16_t cp1252[32] = {
    0x20ac, 0,      0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
    0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017d, 0,
    0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
    0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0,      0x017e, 0x0178,
};

int classic_next_chr(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    if (!*p)
        return 0;
    uint32_t u;
    int more;
    if (*p < 0x80) {
        u = *p;
        more = 0;
    } else if (*p >= 0xc2 && *p < 0xe0) {
        u = *p & 0x1fu;
        more = 1;
    } else if (*p >= 0xe0 && *p < 0xf0) {
        u = *p & 0x0fu;
        more = 2;
    } else if (*p >= 0xf0 && *p < 0xf5) {
        u = *p & 0x07u;
        more = 3;
    } else {
        *s += 1;
        return -1;
    }
    p++;
    for (; more > 0; more--, p++) {
        if ((*p & 0xc0) != 0x80) {      // cut short, perhaps by the NUL
            *s = (const char *)p;
            return -1;
        }
        u = (u << 6) | (*p & 0x3fu);
    }
    *s = (const char *)p;
    if (u < 0x80 || (u >= 0xa0 && u <= 0xff))
        return (int)u;
    for (int i = 0; i < 32; i++)
        if (cp1252[i] && cp1252[i] == u)
            return 0x80 + i;
    return -1;
}

// ---------------------------------------------------------------- pictures

static const uint16_t icons[BTN_COUNT][16] = {
    [BTN_HOME] = { 0x0000, 0x0180, 0x03c0, 0x07e0, 0x0ff0, 0x1ff8, 0x3ffc, 0x7ffe,
                   0x1ff8, 0x1ff8, 0x1e78, 0x1e78, 0x1e78, 0x1e78, 0x0000, 0x0000 },
    [BTN_MENU] = { 0x0000, 0x0000, 0x0000, 0x3ffc, 0x3ffc, 0x0000, 0x0000, 0x3ffc,
                   0x3ffc, 0x0000, 0x0000, 0x3ffc, 0x3ffc, 0x0000, 0x0000, 0x0000 },
    [BTN_FIND] = { 0x0000, 0x0f80, 0x1fc0, 0x3060, 0x3060, 0x3060, 0x3060, 0x3060,
                   0x1fc0, 0x0fe0, 0x0070, 0x0038, 0x001c, 0x000c, 0x0000, 0x0000 },
    [BTN_KEYBOARD] = { 0x0000, 0x0000, 0x0000, 0x7ffe, 0x4002, 0x56aa, 0x4002, 0x56aa,
                       0x4002, 0x4ff2, 0x4002, 0x7ffe, 0x0000, 0x0000, 0x0000, 0x0000 },
    [BTN_UP] = { 0x0000, 0x0000, 0x0000, 0x0000, 0x0180, 0x03c0, 0x07e0, 0x0ff0,
                 0x1ff8, 0x3ffc, 0x7ffe, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000 },
    [BTN_DOWN] = { 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x7ffe, 0x3ffc, 0x1ff8,
                   0x0ff0, 0x07e0, 0x03c0, 0x0180, 0x0000, 0x0000, 0x0000, 0x0000 },
    [BTN_LEFT] = { 0x0000, 0x0020, 0x0060, 0x00e0, 0x01e0, 0x03e0, 0x07e0, 0x0fe0,
                   0x0fe0, 0x07e0, 0x03e0, 0x01e0, 0x00e0, 0x0060, 0x0020, 0x0000 },
    [BTN_RIGHT] = { 0x0000, 0x0400, 0x0600, 0x0700, 0x0780, 0x07c0, 0x07e0, 0x07f0,
                    0x07f0, 0x07e0, 0x07c0, 0x0780, 0x0700, 0x0600, 0x0400, 0x0000 },
    [BTN_SELECT] = { 0x0000, 0x0000, 0x07e0, 0x0ff0, 0x1ff8, 0x3ffc, 0x3ffc, 0x3ffc,
                     0x3ffc, 0x3ffc, 0x3ffc, 0x1ff8, 0x0ff0, 0x07e0, 0x0000, 0x0000 },
    // numbers: what each starts is set in Palm OS's own Prefs, Buttons
    [BTN_HARD1] = { 0x0000, 0x0000, 0x0180, 0x0380, 0x0780, 0x0f80, 0x0180, 0x0180,
                      0x0180, 0x0180, 0x0180, 0x0180, 0x0ff0, 0x0ff0, 0x0000, 0x0000 },
    [BTN_HARD2] = { 0x0000, 0x0000, 0x07e0, 0x0ff0, 0x1c38, 0x1838, 0x0038, 0x0070,
                      0x00e0, 0x01c0, 0x0380, 0x0700, 0x1ff8, 0x1ff8, 0x0000, 0x0000 },
    [BTN_HARD3] = { 0x0000, 0x0000, 0x0fe0, 0x1ff0, 0x1838, 0x0018, 0x0038, 0x03f0,
                      0x03f0, 0x0038, 0x0018, 0x1838, 0x1ff0, 0x0fe0, 0x0000, 0x0000 },
    [BTN_HARD4] = { 0x0000, 0x0000, 0x0070, 0x00f0, 0x01f0, 0x03b0, 0x0730, 0x0e30,
                      0x1c30, 0x1ff8, 0x1ff8, 0x0030, 0x0030, 0x0030, 0x0000, 0x0000 },
};

const uint16_t *classic_icon(enum classic_button b)
{
    return (int)b >= 0 && b < BTN_COUNT ? icons[b] : NULL;
}

static uint32_t rgb(uint16_t p)
{
    const uint32_t r = p >> 11, g = (p >> 5) & 63, b = p & 31;
    return 0xff000000u | ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
}

// a and b mixed, f/256 of b
static uint32_t mix(uint32_t a, uint32_t b, uint32_t f)
{
    const uint32_t rb = ((a & 0xff00ffu) * (256 - f) + (b & 0xff00ffu) * f) >> 8;
    const uint32_t g = ((a & 0x00ff00u) * (256 - f) + (b & 0x00ff00u) * f) >> 8;
    return 0xff000000u | (rb & 0xff00ffu) | (g & 0x00ff00u);
}

// Output pixel i of side covers [i, i+1) * 320 / side of the source. While
// side >= 320 that touches at most two source pixels: from, and from + 1 for
// the part (of 256) of it past their edge. Below 320 the nearest is taken.
static void span(int i, int side, int *from, uint32_t *part)
{
    const int at = i * PALM_W, end = at + PALM_W;      // in 1/side of a pixel
    *from = at / side;
    *part = 0;
    const int edge = (*from + 1) * side;
    if (side >= PALM_W && end > edge && *from + 1 < PALM_W)
        *part = (uint32_t)((end - edge) * 256 / PALM_W);
}

void classic_scale(const uint16_t *src, uint32_t *dst, int side, int pitch)
{
    if (side < 1 || side > CLASSIC_MAX_SIDE || pitch < side)
        return;
    for (int y = 0; y < side; y++) {
        int sy;
        uint32_t fy;
        span(y, side, &sy, &fy);
        uint32_t *out = dst + (size_t)y * (size_t)pitch;
        // a row inside one Palm row is the one above it again
        if (y > 0 && fy == 0) {
            int py;
            uint32_t pf;
            span(y - 1, side, &py, &pf);
            if (py == sy && pf == 0) {
                memcpy(out, out - pitch, (size_t)side * sizeof(*out));
                continue;
            }
        }
        const uint16_t *r0 = src + sy * PALM_W, *r1 = fy ? r0 + PALM_W : r0;
        for (int x = 0; x < side; x++) {
            int sx;
            uint32_t fx;
            span(x, side, &sx, &fx);
            uint32_t c = rgb(r0[sx]);
            if (fx)
                c = mix(c, rgb(r0[sx + 1]), fx);
            if (fy) {
                uint32_t d = rgb(r1[sx]);
                if (fx)
                    d = mix(d, rgb(r1[sx + 1]), fx);
                c = mix(c, d, fy);
            }
            out[x] = c;
        }
    }
}
