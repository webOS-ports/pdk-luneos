// Host tests for src/present_geom.c: where a title's frame goes on the card,
// where a touch lands in it, and which frame a title gets.
//
//   make test

#include <stdio.h>
#include <string.h>

#include "../src/present_geom.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int rect_is(const struct present_rect *r, int x, int y, int w, int h, int rot)
{
    if (r->x == x && r->y == y && r->w == w && r->h == h && r->rotated == rot)
        return 1;
    printf("    rect %d,%d %dx%d rot %d, want %d,%d %dx%d rot %d\n", r->x, r->y, r->w, r->h,
           r->rotated, x, y, w, h, rot);
    return 0;
}

static void test_fit(void)
{
    struct present_rect r;
    // a Pre frame on the Brax3's card: width is the limit, bars top and bottom
    CHECK(present_fit(320, 480, 720, 1390, 1, &r) == 0);
    CHECK(rect_is(&r, 0, 155, 720, 1080, 0));
    // a frame wider than the drawable's proportion, not turned
    CHECK(present_fit(1024, 768, 720, 1390, 0, &r) == 0);
    CHECK(rect_is(&r, 0, 425, 720, 540, 0));
    // the same frame turned: it is 768 wide and 1024 high on the card
    CHECK(present_fit(1024, 768, 720, 1390, 1, &r) == 0);
    CHECK(rect_is(&r, 0, 215, 720, 960, 1));
    // height is the limit: bars left and right
    CHECK(present_fit(720, 1612, 720, 1390, 1, &r) == 0);
    CHECK(rect_is(&r, 50, 0, 620, 1390, 0));     // 720 * 1390 / 1612 = 620.8
    // the exact size: nothing to do
    CHECK(present_fit(720, 1390, 720, 1390, 1, &r) == 0);
    CHECK(rect_is(&r, 0, 0, 720, 1390, 0));
    // a landscape frame on a landscape drawable, or a portrait one on a
    // portrait drawable, is not turned
    CHECK(present_fit(1024, 768, 1390, 720, 1, &r) == 0);
    CHECK(r.rotated == 0);
    CHECK(present_fit(320, 480, 720, 1390, 1, &r) == 0 && r.rotated == 0);
    // a square frame is not turned
    CHECK(present_fit(512, 512, 720, 1390, 1, &r) == 0 && r.rotated == 0);
    // a tiny drawable still gives at least a pixel
    CHECK(present_fit(4000, 10, 3, 3, 0, &r) == 0 && r.w == 3 && r.h == 1);
    // refusals leave r alone
    memset(&r, 0x5A, sizeof(r));
    CHECK(present_fit(0, 480, 720, 1390, 1, &r) == -1);
    CHECK(present_fit(320, -1, 720, 1390, 1, &r) == -1);
    CHECK(present_fit(320, 480, 0, 1390, 1, &r) == -1);
    CHECK(present_fit(320, 480, 720, 20000, 1, &r) == -1);
    CHECK(present_fit(320, 480, 720, 1390, 1, NULL) == -1);
    CHECK(r.x == 0x5A5A5A5A);
}

static void test_fit_hint(void)
{
    struct present_rect r;
    // A Pre title on the TouchPad's landscape screen, as libnapp showed it:
    // turned, 480x320 scaled to the width, bars above and below
    CHECK(present_fit_hint(320, 480, 1024, 768, 1, -1, &r) == 0);
    CHECK(rect_is(&r, 0, 43, 1024, 682, PRESENT_TOP_RIGHT));   // 320 * 1024 / 480 = 682.7
    CHECK(present_fit(320, 480, 1024, 768, 1, &r) == 0 && r.rotated == PRESENT_TOP_RIGHT);
    // and held upright (0) it is the same: the shape decides
    CHECK(present_fit_hint(320, 480, 1024, 768, 1, 0, &r) == 0 && r.rotated == PRESENT_TOP_RIGHT);
    // Brothers In Arms on the Q25's square card, full screen: its picture is
    // turned in an upright 320x480 frame with the button to the right (270),
    // so the frame's right edge is up: top to the left
    CHECK(present_fit_hint(320, 480, 720, 720, 1, 3, &r) == 0);
    CHECK(rect_is(&r, 0, 120, 720, 480, PRESENT_TOP_LEFT));
    // with the button to the left (90) the other way round
    CHECK(present_fit_hint(320, 480, 720, 720, 1, 1, &r) == 0);
    CHECK(rect_is(&r, 0, 120, 720, 480, PRESENT_TOP_RIGHT));
    // and on the Q25's card under the status bar, 720x544, landscape
    CHECK(present_fit_hint(320, 480, 720, 544, 1, 3, &r) == 0);
    CHECK(rect_is(&r, 0, 32, 720, 480, PRESENT_TOP_LEFT));
    CHECK(present_fit_hint(320, 480, 720, 544, 1, 1, &r) == 0 && r.rotated == PRESENT_TOP_RIGHT);
    // upright (0), upside down (180) or not said: a square card shows it upright
    CHECK(present_fit_hint(320, 480, 720, 720, 1, 0, &r) == 0);
    CHECK(rect_is(&r, 120, 0, 480, 720, 0));
    CHECK(present_fit_hint(320, 480, 720, 720, 1, 2, &r) == 0 && r.rotated == 0);
    CHECK(present_fit_hint(320, 480, 720, 720, 1, -1, &r) == 0 && r.rotated == 0);
    CHECK(present_fit_hint(320, 480, 720, 720, 1, 7, &r) == 0 && r.rotated == 0);
    // on a portrait card the title is held as on the phone: not turned
    CHECK(present_fit_hint(320, 480, 720, 1390, 1, 3, &r) == 0 && r.rotated == 0);
    CHECK(present_fit_hint(320, 480, 720, 1390, 1, 1, &r) == 0 && r.rotated == 0);
    // a landscape frame on a square card, whatever it says, is upright
    CHECK(present_fit_hint(480, 320, 720, 720, 1, 3, &r) == 0 && r.rotated == 0);
    CHECK(present_fit_hint(480, 320, 720, 720, 1, 1, &r) == 0 && r.rotated == 0);
    // a landscape frame on a portrait card turns top to the right, as before
    CHECK(present_fit_hint(1024, 768, 720, 1390, 1, 1, &r) == 0 && r.rotated == PRESENT_TOP_RIGHT);
    // a square frame never turns
    CHECK(present_fit_hint(512, 512, 1024, 768, 1, 3, &r) == 0 && r.rotated == 0);
    // nothing turns without may_rotate
    CHECK(present_fit_hint(320, 480, 720, 720, 0, 3, &r) == 0 && r.rotated == 0);
    CHECK(present_fit_hint(320, 480, 1024, 768, 0, -1, &r) == 0 && r.rotated == 0);
    // refusals as present_fit's
    memset(&r, 0x5A, sizeof(r));
    CHECK(present_fit_hint(320, 0, 720, 720, 1, 3, &r) == -1);
    CHECK(present_fit_hint(320, 480, 720, 720, 1, 3, NULL) == -1);
    CHECK(r.x == 0x5A5A5A5A);
}

static int point_is(const struct present_rect *r, int mw, int mh, int dh, int wx, int wy,
                    int want_on, int fx, int fy)
{
    int x = -7, y = -7;
    const int on = present_map_point(r, mw, mh, dh, wx, wy, &x, &y);
    if (on == want_on && x == fx && y == fy)
        return 1;
    printf("    (%d,%d) -> %d,%d on %d, want %d,%d on %d\n", wx, wy, x, y, on, fx, fy, want_on);
    return 0;
}

static void test_map(void)
{
    struct present_rect r;
    // Pre frame, 2.25x, bars of 155 top and bottom
    present_fit(320, 480, 720, 1390, 1, &r);
    CHECK(point_is(&r, 320, 480, 1390, 0, 155, 1, 0, 0));          // frame's top left
    CHECK(point_is(&r, 320, 480, 1390, 719, 1234, 1, 319, 479));   // bottom right
    CHECK(point_is(&r, 320, 480, 1390, 360, 695, 1, 160, 240));    // centre
    CHECK(point_is(&r, 320, 480, 1390, 100, 10, 0, 44, 0));        // top bar: clamped
    CHECK(point_is(&r, 320, 480, 1390, 100, 1380, 0, 44, 479));    // bottom bar
    CHECK(point_is(&r, 320, 480, 1390, 0, 154, 0, 0, 0));          // just above
    CHECK(point_is(&r, 320, 480, 1390, 0, 1235, 0, 0, 479));       // just below
    // an odd remainder: 1391 - 1080 = 311, so 155 above and 156 below. The
    // frame's top is at window row 156 counted from the top, not 155.
    present_fit(320, 480, 720, 1391, 1, &r);
    CHECK(r.y == 155);
    CHECK(point_is(&r, 320, 480, 1391, 0, 155, 0, 0, 0));
    CHECK(point_is(&r, 320, 480, 1391, 0, 156, 1, 0, 0));
    CHECK(point_is(&r, 320, 480, 1391, 0, 1235, 1, 0, 479));
    CHECK(point_is(&r, 320, 480, 1391, 0, 1236, 0, 0, 479));
    // bars at the sides
    present_fit(720, 1612, 720, 1390, 1, &r);
    CHECK(point_is(&r, 720, 1612, 1390, 50, 0, 1, 0, 0));
    CHECK(point_is(&r, 720, 1612, 1390, 10, 700, 0, 0, 812));
    CHECK(point_is(&r, 720, 1612, 1390, 715, 700, 0, 719, 812));
}

static void test_map_turned(void)
{
    // 1024x768 turned on 720x1390: 720 wide, 960 high, top at window row 215.
    // The frame's top is at the card's right, its left edge at the card's top.
    struct present_rect r;
    present_fit(1024, 768, 720, 1390, 1, &r);
    CHECK(point_is(&r, 1024, 768, 1390, 719, 215, 1, 0, 0));       // frame top left: card top right
    CHECK(point_is(&r, 1024, 768, 1390, 719, 1174, 1, 1023, 0));   // frame top right: card bottom right
    CHECK(point_is(&r, 1024, 768, 1390, 0, 215, 1, 0, 767));       // frame bottom left: card top left
    CHECK(point_is(&r, 1024, 768, 1390, 0, 1174, 1, 1023, 767));   // frame bottom right: card bottom left
    CHECK(point_is(&r, 1024, 768, 1390, 360, 695, 1, 512, 383));   // centre
    CHECK(point_is(&r, 1024, 768, 1390, 360, 50, 0, 0, 383));      // top bar: clamped
    CHECK(point_is(&r, 1024, 768, 1390, 360, 1300, 0, 1023, 383)); // bottom bar
}

static void test_map_turned_ways(void)
{
    // 320x480 on 720x720 turned: 720 wide, 480 high, top at window row 120
    struct present_rect r;
    // top to the right: the frame's top left at the card's top right
    present_fit_hint(320, 480, 720, 720, 1, 1, &r);
    CHECK(point_is(&r, 320, 480, 720, 719, 120, 1, 0, 0));
    CHECK(point_is(&r, 320, 480, 720, 719, 599, 1, 319, 0));
    CHECK(point_is(&r, 320, 480, 720, 0, 120, 1, 0, 479));
    CHECK(point_is(&r, 320, 480, 720, 0, 599, 1, 319, 479));
    // top to the left: its top left at the card's bottom left, its top right
    // at the card's top left
    present_fit_hint(320, 480, 720, 720, 1, 3, &r);
    CHECK(point_is(&r, 320, 480, 720, 0, 599, 1, 0, 0));
    CHECK(point_is(&r, 320, 480, 720, 0, 120, 1, 319, 0));
    CHECK(point_is(&r, 320, 480, 720, 719, 599, 1, 0, 479));
    CHECK(point_is(&r, 320, 480, 720, 719, 120, 1, 319, 479));
    CHECK(point_is(&r, 320, 480, 720, 360, 360, 1, 159, 240));     // centre
    CHECK(point_is(&r, 320, 480, 720, 360, 50, 0, 319, 240));      // bar above: clamped
    CHECK(point_is(&r, 320, 480, 720, 360, 700, 0, 0, 240));       // bar below
}

static void test_map_refusals(void)
{
    struct present_rect r = { 0, 0, 0, 10, 0 };
    int x = 3, y = 4;
    CHECK(present_map_point(&r, 320, 480, 1390, 1, 1, &x, &y) == -1);
    CHECK(present_map_point(NULL, 320, 480, 1390, 1, 1, &x, &y) == -1);
    present_fit(320, 480, 720, 1390, 1, &r);
    CHECK(present_map_point(&r, 0, 480, 1390, 1, 1, &x, &y) == -1);
    CHECK(present_map_point(&r, 320, 480, 0, 1, 1, &x, &y) == -1);
    CHECK(x == 3 && y == 4);
    CHECK(present_map_point(&r, 320, 480, 1390, 360, 695, NULL, NULL) == 1);
}

static int frame_is(const char *devices, int w, int h, int ww, int wh)
{
    int x = w, y = h;
    present_palm_frame(devices, NULL, &x, &y);
    if (x == ww && y == wh)
        return 1;
    printf("    devices %s, %dx%d -> %dx%d, want %dx%d\n", devices ? devices : "NULL", w, h, x, y,
           ww, wh);
    return 0;
}

static void test_palm_frame(void)
{
    CHECK(frame_is("101", 1024, 768, 320, 480));      // Driver HD
    CHECK(frame_is("101", 480, 320, 320, 480));       // Avatar
    CHECK(frame_is("101", 320, 480, 320, 480));
    CHECK(frame_is("701", 0, 0, 1024, 768));
    CHECK(frame_is("701", 320, 480, 1024, 768));
    CHECK(frame_is("101,103,601,701", 1024, 768, 1024, 768));   // several: as asked
    CHECK(frame_is("101,103,601,701", 480, 320, 320, 480));     // ... but upright
    CHECK(frame_is("101,701", 800, 600, 800, 600));
    CHECK(frame_is("1010", 800, 600, 800, 600));      // not the Pre's id
    CHECK(frame_is("7010", 800, 600, 800, 600));      // not the TouchPad's
    CHECK(frame_is(NULL, 480, 320, 320, 480));
    CHECK(frame_is(NULL, 400, 320, 320, 400));        // the Pixi
    CHECK(frame_is(NULL, 1024, 768, 1024, 768));
    CHECK(frame_is(NULL, 480, 300, 480, 300));
    CHECK(frame_is("", 480, 320, 320, 480));
    CHECK(frame_is("x,701,", 10, 10, 1024, 768));     // junk around an id
    CHECK(frame_is("99999999999999999999", 10, 10, 10, 10));
    present_palm_frame("101", NULL, NULL, NULL);            // no crash
}

static void test_device_screen(void)
{
    int w = 7, h = 9;
    CHECK(present_device_screen("701", NULL, &w, &h) == 1 && w == 1024 && h == 768);
    w = 7; h = 9;
    CHECK(present_device_screen("101", NULL, &w, &h) == 1 && w == 320 && h == 480);
    w = 7; h = 9;
    CHECK(present_device_screen("101,701", NULL, &w, &h) == 0 && w == 7 && h == 9);
    CHECK(present_device_screen("101,103", NULL, &w, &h) == 0 && w == 7 && h == 9);
    CHECK(present_device_screen(NULL, NULL, &w, &h) == 0 && w == 7 && h == 9);
    CHECK(present_device_screen("", NULL, &w, &h) == 0 && w == 7 && h == 9);
    CHECK(present_device_screen("701", NULL, NULL, &h) == 0 && h == 9);
}

static int art_is(const char *devices, const char *art, int want, int ww, int wh)
{
    int w = 7, h = 9;
    const int got = present_device_screen(devices, art, &w, &h);
    if (got == want && w == ww && h == wh)
        return 1;
    printf("    devices %s art %s -> %d %dx%d, want %d %dx%d\n", devices ? devices : "NULL",
           art ? art : "NULL", got, w, h, want, ww, wh);
    return 0;
}

static void test_art_screen(void)
{
    CHECK(art_is(NULL, "480x320", 1, 320, 480));           // Angry Birds: a Pre
    CHECK(art_is(NULL, "400x320", 1, 320, 400));           // ... Pixi
    CHECK(art_is(NULL, "1024x768_palmhd", 1, 1024, 768));  // ... HD: the TouchPad
    CHECK(art_is("", "320x480", 1, 320, 480));
    CHECK(art_is(NULL, "768x1024", 1, 1024, 768));
    CHECK(art_is(NULL, "480x481", 1, 481, 480));           // past a phone's size
    CHECK(art_is("701", "480x320", 1, 1024, 768));         // the devices list wins
    CHECK(art_is("101,701", "480x320", 0, 7, 9));          // ... even when it says nothing
    CHECK(art_is(NULL, NULL, 0, 7, 9));
    CHECK(art_is(NULL, "", 0, 7, 9));
    CHECK(art_is(NULL, "480", 0, 7, 9));
    CHECK(art_is(NULL, "480x", 0, 7, 9));
    CHECK(art_is(NULL, "x320", 0, 7, 9));
    CHECK(art_is(NULL, "480y320", 0, 7, 9));
    CHECK(art_is(NULL, "480x320x2", 0, 7, 9));
    CHECK(art_is(NULL, "480x320lite", 0, 7, 9));
    CHECK(art_is(NULL, "0x320", 0, 7, 9));
    CHECK(art_is(NULL, "480x0", 0, 7, 9));
    CHECK(art_is(NULL, "4097x320", 0, 7, 9));
    CHECK(art_is(NULL, "4096x1", 1, 4096, 1));
    CHECK(art_is(NULL, "99999999999x320", 0, 7, 9));
    int w = 1024, h = 768;                                  // the frame follows it
    present_palm_frame(NULL, "480x320", &w, &h);
    CHECK(w == 320 && h == 480);
}

int main(void)
{
    test_fit();
    test_fit_hint();
    test_map();
    test_map_turned();
    test_map_turned_ways();
    test_map_refusals();
    test_palm_frame();
    test_device_screen();
    test_art_screen();
    printf("%s (%d failed)\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
}
