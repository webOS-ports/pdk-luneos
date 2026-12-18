// The parts of the Palm OS host (host.c, engine.c) that need neither SDL nor
// the engine, so the host tests can run them: see classic_util.c.
#ifndef CLASSIC_UTIL_H
#define CLASSIC_UTIL_H

#include <stddef.h>
#include <stdint.h>

#define PALM_W 320
#define PALM_H 320
#define PALM_FB_BYTES (PALM_W * PALM_H * 2)

// Where the engine's fixed webOS paths are on LuneOS.
struct classic_dirs {
    const char *engine;   // holds palmos/rom0/ROM.bin: /usr/lib/palmos
    const char *data;     // databases and preferences: /var/lib/palmos
    const char *card;     // the "VirtualCard" volume:  /var/lib/palmos/slot0
    const char *run;      // pipes and scratch files:   /tmp
};

// Rewrite path as the engine names it. Returns path itself when it is not one
// of the engine's, out when it was rewritten, NULL when it does not fit.
const char *classic_path(const struct classic_dirs *d, const char *path, char *out, size_t cap);

enum classic_button {
    BTN_NONE = -1,
    BTN_HOME, BTN_MENU, BTN_FIND, BTN_KEYBOARD,
    BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_SELECT,
    BTN_HARD1, BTN_HARD2, BTN_HARD3, BTN_HARD4,
    BTN_COUNT
};

struct classic_rect { int x, y, w, h; };

struct classic_layout {
    struct classic_rect screen;              // the Palm screen, always square
    struct classic_rect button[BTN_COUNT];   // w == 0: not shown on this card
};

// Place the Palm screen and its buttons on a card. Returns 0, or -1 for a
// card too small to use (the layout is then untouched).
int classic_layout(int card_w, int card_h, struct classic_layout *l);

// Where a Luna call the engine makes goes on LuneOS, or NULL for one to drop
// (or whose payload does not fit). Its alarms name the app to wake,
// "com.motionapps.app.classic": out is the payload with app_id for that.
const char *classic_luna(const char *uri, const char *payload, const char *app_id,
                         char *out, size_t cap);

// The button at a point of the card, or BTN_NONE.
enum classic_button classic_button_at(const struct classic_layout *l, int x, int y);

// A point of the card on the Palm screen, clamped to it. Returns 1 when the
// point is on the screen itself, 0 when it was clamped.
int classic_pen(const struct classic_layout *l, int x, int y, int *px, int *py);

// The Linux key code the engine's key manager knows a button by, or 0 for
// the ones sent as a character (see classic_button_chr) or not sent at all.
int classic_button_key(enum classic_button b);

// The virtual character of a button without a key, or 0.
int classic_button_chr(enum classic_button b);

// The next character of UTF-8 text as Palm OS's Latin encoding (Windows
// code page 1252). Advances *s. Returns 0 at the end and -1 for a character
// Palm OS has none for, or a bad sequence.
int classic_next_chr(const char **s);

// A 16x16 one-bit picture of a button, top row first, leftmost pixel in bit
// 15. NULL for BTN_NONE and anything out of range.
const uint16_t *classic_icon(enum classic_button b);

// Scale the 320x320 RGB565 screen to side x side XRGB8888 pixels. Each Palm
// pixel keeps its own colour, and only output pixels that straddle two are
// mixed, so text stays sharp at sizes that are no multiple of 320. pitch is
// in pixels. side is 1..CLASSIC_MAX_SIDE; anything else does nothing.
#define CLASSIC_MAX_SIDE 4096
void classic_scale(const uint16_t *src, uint32_t *dst, int side, int pitch);

#endif
