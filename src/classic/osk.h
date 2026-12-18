// The phone's on-screen keyboard: see osk.c.
#ifndef CLASSIC_OSK_H
#define CLASSIC_OSK_H

struct SDL_Window;

struct classic_osk_events {
    void (*text)(const char *utf8);     // typed
    void (*key)(unsigned keysym);       // a key that is no text, XKB keysym
    void (*erase)(unsigned chars);      // delete this many before the cursor
};

// Returns 0, or -1 where there is no such keyboard (not LuneOS's compositor).
int classic_osk_init(struct SDL_Window *window, const struct classic_osk_events *events);

// Show or hide it, by what it is now.
void classic_osk_toggle(void);

void classic_osk_quit(void);

#endif
