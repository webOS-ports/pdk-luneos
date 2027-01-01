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

// Whether that mode's window is a plain one, asked for without SDL_FULLSCREEN:
// the fullscreen flag the compositor's configure puts on it may be taken off.
CARD_FS_API void card_fullscreen_windowed(int windowed);

// After a swap or flip: asks for full screen the windows not yet asked, while
// a mode-set is pending. Cheap when nothing is.
CARD_FS_API void card_fullscreen_presented(void);

// When the title takes its events: hands on what the compositor told the card,
// its size and its close (as SDL_QUIT), for a title that presents nothing now.
CARD_FS_API void card_fullscreen_poll(void);

// Before the title quits SDL's video subsystem, while the Wayland connection
// is still open: what was made on it is let go of. A later mode-set starts
// afresh, on the connection of then.
CARD_FS_API void card_fullscreen_video_quit(void);

// What it did, for tests and PDK_SHIM_DEBUG: surfaces asked for full screen.
CARD_FS_API int card_fullscreen_asked(void);

#endif
