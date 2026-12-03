// Where a title's frame goes on the card, and where a touch on the card lands
// in the title's frame. Shared by the GLES shim, which draws the frame, and the
// SDL shim, which maps touches with the same numbers. See present_geom.c.

#ifndef PDK_PRESENT_GEOM_H
#define PDK_PRESENT_GEOM_H

// Linked into both shims; each keeps its own copy to itself.
#if defined(__GNUC__)
#define PRESENT_API __attribute__((visibility("hidden")))
#else
#define PRESENT_API
#endif

// The frame's rectangle on the drawable, in GL window coordinates (origin at
// the bottom left).
struct present_rect {
    int x, y, w, h;
    int rotated;    // the frame is turned a quarter: its top at the drawable's right
};

// Fit a mw x mh frame into a dw x dh drawable at one scale for both axes,
// centred, the rest left as bars. With may_rotate, a landscape frame on a
// portrait drawable is turned a quarter (top to the right), so it fills the
// drawable's height instead of a band across it. That is the way the phone
// titles turn their own picture in an upright frame, and the way a Pre was
// held: gesture area on the right. r->w and r->h are then the turned frame's
// size on the drawable. Returns 0, or -1 for a size that is not
// positive (r untouched).
PRESENT_API int present_fit(int mw, int mh, int dw, int dh, int may_rotate, struct present_rect *r);

// Map a point in window coordinates (origin at the top left, as SDL gives
// touches) on a drawable dh pixels high to the frame's own coordinates (origin
// at the top left, as the title reads them), clamped to the frame. Returns 1
// when the point is on the frame, 0 when it is on a bar (still clamped), -1
// for a bad rectangle or size.
PRESENT_API int present_map_point(const struct present_rect *r, int mw, int mh, int dh,
                      int wx, int wy, int *fx, int *fy);

// The frame a GL title gets, from the mode it asked for (*w x *h) and the
// devices its package lists (PDK_DEVICES, "101,103", or NULL). A title sold
// only for the Pre (101) gets the Pre's 320x480 screen, one sold only for the
// TouchPad (701) the TouchPad's 1024x768, whatever it asked for: Driver HD asks
// for 1024x768 and draws a 320x480 layout. Any other title gets what it asked
// for, except that a phone screen turned on its side (480x320, 400x320) is
// given upright, the way the phones gave it: Avatar and Brothers in Arms 2 ask
// for 480x320 and turn their own picture inside a 320x480 viewport.
PRESENT_API void present_palm_frame(const char *devices, const char *art, int *w, int *h);

// The screen of the one device a title was made for: 1 and *w x *h set to
// 1024x768 for the TouchPad alone (701), 320x480 for the Pre alone (101);
// otherwise 0 and *w, *h untouched. libpdl reports it from PDL_GetScreenMetrics
// so the title sees the same screen there as its GL surface: Angry Birds Rio HD
// picks its art folder from the two, and has none for a mismatch.
//
// Without a devices list, art ("480x320", "1024x768_palmhd": PDK_ART_SCREEN,
// the one screen-named folder a title ships its fonts in) names the screen
// instead: a phone's (up to 480 pixels) upright, a tablet's on its side.
PRESENT_API int present_device_screen(const char *devices, const char *art, int *w, int *h);

#endif
