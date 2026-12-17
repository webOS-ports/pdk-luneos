// Geometry of presenting a title's frame on the card: see present_geom.h.

#include "present_geom.h"

#define MAX_DIM 16384

// How a frame of mw x mh goes on a dw x dh drawable: 0, PRESENT_TOP_RIGHT or
// PRESENT_TOP_LEFT (see present_fit_hint).
static int turn_for(int mw, int mh, int dw, int dh, int orientation)
{
    if (mw > mh)
        return dh > dw ? PRESENT_TOP_RIGHT : 0;
    if (mh <= mw)
        return 0;
    const int sideways = orientation == 1 || orientation == 3;
    if (dw > dh || (dw == dh && sideways))
        return orientation == 3 ? PRESENT_TOP_LEFT : PRESENT_TOP_RIGHT;
    return 0;
}

int present_fit(int mw, int mh, int dw, int dh, int may_rotate, struct present_rect *r)
{
    return present_fit_hint(mw, mh, dw, dh, may_rotate, -1, r);
}

int present_fit_hint(int mw, int mh, int dw, int dh, int may_rotate, int orientation,
                     struct present_rect *r)
{
    if (!r || mw <= 0 || mh <= 0 || dw <= 0 || dh <= 0 ||
        mw > MAX_DIM || mh > MAX_DIM || dw > MAX_DIM || dh > MAX_DIM)
        return -1;
    const int rotated = may_rotate ? turn_for(mw, mh, dw, dh, orientation) : 0;
    if (rotated) {   // fit the turned frame
        const int t = mw;
        mw = mh;
        mh = t;
    }
    // the smaller of dw/mw and dh/mh, in integers: compare dw*mh with dh*mw
    long w, h;
    if ((long)dw * mh <= (long)dh * mw) {   // width is the limit
        w = dw;
        h = (long)mh * dw / mw;
    } else {                                 // height is the limit
        h = dh;
        w = (long)mw * dh / mh;
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    r->w = (int)w;
    r->h = (int)h;
    r->x = (int)((dw - w) / 2);
    r->y = (int)((dh - h) / 2);
    r->rotated = rotated;
    return 0;
}

static int clamp(long v, int hi)
{
    return v < 0 ? 0 : (v > hi ? hi : (int)v);
}

int present_map_point(const struct present_rect *r, int mw, int mh, int dh,
                      int wx, int wy, int *fx, int *fy)
{
    if (!r || r->w <= 0 || r->h <= 0 || mw <= 0 || mh <= 0 || dh <= 0)
        return -1;
    // window y runs down from the top, GL's up from the bottom: the frame's top
    // edge is at window row dh - (r->y + r->h)
    const long top = (long)dh - ((long)r->y + r->h);
    const long ox = (long)wx - r->x, oy = (long)wy - top;
    const int on = ox >= 0 && oy >= 0 && ox < r->w && oy < r->h;
    // the frame's own axes: turned top to the right, its x runs down the
    // drawable from the top of the rectangle and its y across from the right;
    // turned top to the left, its x runs up from the bottom and its y across
    // from the left
    long ax, ay, aw, ah;
    if (r->rotated == PRESENT_TOP_LEFT) {
        ax = (long)r->h - 1 - oy;
        ay = ox;
        aw = r->h;
        ah = r->w;
    } else if (r->rotated) {
        ax = oy;
        ay = (long)r->w - 1 - ox;
        aw = r->h;
        ah = r->w;
    } else {
        ax = ox;
        ay = oy;
        aw = r->w;
        ah = r->h;
    }
    // the frame pixel under the card pixel's centre, (a + 1/2) * m / a_size; a
    // point left of or above the frame comes out at or below 0 and clamps to 0
    if (fx) *fx = clamp((2 * ax + 1) * mw / (2 * aw), mw - 1);
    if (fy) *fy = clamp((2 * ay + 1) * mh / (2 * ah), mh - 1);
    return on;
}

// "WxH", alone or before an underscore, each side 1..4096
static int parse_screen(const char *s, int *w, int *h)
{
    int v[2] = { 0, 0 };
    for (int i = 0; i < 2; i++) {
        if (!s || *s < '0' || *s > '9')
            return 0;
        while (*s >= '0' && *s <= '9') {
            v[i] = v[i] * 10 + (*s - '0');
            if (v[i] > 4096)
                return 0;
            s++;
        }
        if (i == 0 && *s++ != 'x')
            return 0;
    }
    if ((*s && *s != '_') || v[0] < 1 || v[1] < 1)
        return 0;
    const int lo = v[0] < v[1] ? v[0] : v[1], hi = v[0] < v[1] ? v[1] : v[0];
    if (hi <= 480) {   // a phone: upright
        *w = lo;
        *h = hi;
    } else {           // the tablet: on its side
        *w = hi;
        *h = lo;
    }
    return 1;
}

int present_device_screen(const char *devices, const char *art, int *w, int *h)
{
    if (!w || !h)
        return 0;
    int touchpad = 0, other = 0;
    for (const char *p = devices; p && *p;) {
        long id = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            if (id < 100000) id = id * 10 + (*p - '0');
            p++;
            digits++;
        }
        if (digits) {
            if (id == 701) touchpad = 1; else other = 1;
        }
        if (*p) p++;   // the separator, or anything else
    }
    if (touchpad && !other) {
        *w = 1024;
        *h = 768;
        return 1;
    }
    if (other && !touchpad && devices && devices[0] == '1' && devices[1] == '0' &&
        devices[2] == '1' && devices[3] == '\0') {
        *w = 320;      // the Pre alone
        *h = 480;
        return 1;
    }
    return !touchpad && !other && parse_screen(art, w, h);
}

void present_palm_frame(const char *devices, const char *art, int *w, int *h)
{
    if (!w || !h || present_device_screen(devices, art, w, h))
        return;
    if ((*w == 480 || *w == 400) && *h == 320) {
        const int t = *w;
        *w = *h;
        *h = t;
    }
}
