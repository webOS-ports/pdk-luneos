// A PDK title's card full screen, status bar and gesture area hidden, as on
// webOS: see card_fullscreen.c.
#ifndef PDK_CARD_FULLSCREEN_H
#define PDK_CARD_FULLSCREEN_H

#if defined(__GNUC__)
#define CARD_FS_API __attribute__((visibility("hidden")))
#else
#define CARD_FS_API
#endif

// A mode was set: its window is asked for full screen at the next present.
CARD_FS_API void card_fullscreen_mode_set(void);

// After a swap or flip: asks for full screen the windows not yet asked, while
// a mode-set is pending. Cheap when nothing is.
CARD_FS_API void card_fullscreen_presented(void);

// What it did, for tests and PDK_SHIM_DEBUG: surfaces asked for full screen.
CARD_FS_API int card_fullscreen_asked(void);

#endif
