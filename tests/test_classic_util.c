// Host tests for src/classic/classic_util.c: the Palm OS host's paths, Luna
// calls, layout, pen, keys, text and scaling.
//
//   make test

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/classic/classic_util.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static const struct classic_dirs dirs = { "/app/engine/palmos", "/data", "/card", "/run/pc" };

static int goes_to(const char *from, const char *to)
{
    char buf[256];
    const char *got = classic_path(&dirs, from, buf, sizeof(buf));
    if (got && strcmp(got, to) == 0)
        return 1;
    printf("    %s -> %s, want %s\n", from, got ? got : "(null)", to);
    return 0;
}

static void test_path(void)
{
    char buf[16];
    CHECK(goes_to("/usr/lib/palmos/rom0/ROM.bin", "/app/engine/palmos/rom0/ROM.bin"));
    CHECK(goes_to("/var/lib/palmos/.preferences", "/data/.preferences"));
    CHECK(goes_to("/var/lib/palmos", "/data"));
    CHECK(goes_to("/var/lib/palmos/slot0/Install/a.prc", "/card/Install/a.prc"));
    CHECK(goes_to("/var/lib/palmos/slot0", "/card"));
    CHECK(goes_to("/var/lib/palmos/tmp/mactrl", "/run/pc/mactrl"));
    CHECK(goes_to("/tmp/mactrl", "/run/pc/mactrl"));
    CHECK(goes_to("/tmp", "/run/pc"));
    // names that only start the same
    CHECK(goes_to("/var/lib/palmos/slot01", "/data/slot01"));
    CHECK(goes_to("/tmpfile", "/tmpfile"));
    CHECK(goes_to("/var/lib/palmosx", "/var/lib/palmosx"));
    CHECK(goes_to("/proc/cpuinfo", "/proc/cpuinfo"));
    CHECK(goes_to("tmp/x", "tmp/x"));
    CHECK(goes_to("", ""));
    CHECK(classic_path(&dirs, NULL, buf, sizeof(buf)) == NULL);
    // "/run/pc/1234567" is 15 characters: it fits 16 bytes, one more does not
    CHECK(classic_path(&dirs, "/tmp/1234567", buf, sizeof(buf)) == buf);
    CHECK(strcmp(buf, "/run/pc/1234567") == 0);
    CHECK(classic_path(&dirs, "/tmp/12345678", buf, sizeof(buf)) == NULL);
}

static void test_luna(void)
{
    char buf[128];
    const char *uri = classic_luna("palm://com.palm.power/timeout/set",
        "{\"key\":\"com.motionapps.app.classic.alm.1\",\"id\":\"com.motionapps.app.classic\"}",
        "org.x", buf, sizeof(buf));
    CHECK(uri && strcmp(uri, "luna://com.palm.sleep/timeout/set") == 0);
    CHECK(strcmp(buf, "{\"key\":\"org.x.alm.1\",\"id\":\"org.x\"}") == 0);
    uri = classic_luna("palm://com.palm.power/timeout/clear", "{}", "org.x", buf, sizeof(buf));
    CHECK(uri && strcmp(uri, "luna://com.palm.sleep/timeout/clear") == 0 && strcmp(buf, "{}") == 0);
    uri = classic_luna("palm://com.palm.audio/systemsounds/playFeedback", "{}", "org.x", buf, sizeof(buf));
    CHECK(uri && strcmp(uri, "luna://com.palm.audio/systemsounds/playFeedback") == 0);
    CHECK(!classic_luna("palm://com.palm.power/com/palm/power/activityStart", "{}", "org.x", buf, sizeof(buf)));
    CHECK(!classic_luna("palm://com.palm.power/timeout/set", NULL, "org.x", buf, sizeof(buf)));
    // five characters and the end fit six bytes, not five
    CHECK(classic_luna("palm://com.palm.power/timeout/set", "12345", "x", buf, 6));
    CHECK(strcmp(buf, "12345") == 0);
    CHECK(!classic_luna("palm://com.palm.power/timeout/set", "12345", "x", buf, 5));
    CHECK(!classic_luna("palm://com.palm.power/timeout/set", "", "x", buf, 0));
}

static int overlap(const struct classic_rect *a, const struct classic_rect *b)
{
    return a->w > 0 && b->w > 0 && a->x < b->x + b->w && b->x < a->x + a->w &&
           a->y < b->y + b->h && b->y < a->y + a->h;
}

static int within(const struct classic_rect *r, int w, int h)
{
    return r->x >= 0 && r->y >= 0 && r->x + r->w <= w && r->y + r->h <= h;
}

static void sound_layout(int w, int h)
{
    struct classic_layout l;
    const int before = failures;
    CHECK(classic_layout(w, h, &l) == 0);
    CHECK(l.screen.w == l.screen.h && l.screen.w > 0 && within(&l.screen, w, h));
    for (int a = 0; a < BTN_COUNT; a++) {
        CHECK(within(&l.button[a], w, h));
        CHECK(!overlap(&l.button[a], &l.screen));
        for (int b = a + 1; b < BTN_COUNT; b++)
            CHECK(!overlap(&l.button[a], &l.button[b]));
    }
    // leaving an application is always possible
    CHECK(l.button[BTN_HOME].w > 0 && l.button[BTN_MENU].w > 0 && l.button[BTN_SELECT].w > 0);
    if (failures != before)
        printf("    card %dx%d\n", w, h);
}

static void test_layout(void)
{
    struct classic_layout l, kept;
    for (int w = 160; w <= 2100; w += 97)
        for (int h = 160; h <= 2100; h += 89)
            sound_layout(w, h);
    sound_layout(16384, 16384);

    // the BraX3's card: as wide as it is, buttons below, all centred
    CHECK(classic_layout(720, 1390, &l) == 0);
    CHECK(l.screen.x == 0 && l.screen.w == 720 && l.screen.y == 119);
    for (int b = 0; b < BTN_COUNT; b++)
        CHECK(l.button[b].w > 0 && l.button[b].y >= 119 + 720);
    // a TouchPad's: as high as it is, buttons to the right
    CHECK(classic_layout(1024, 740, &l) == 0);
    CHECK(l.screen.h == 740 && l.button[BTN_HOME].x >= l.screen.x + 740);
    // a Q25's: one column of them
    CHECK(classic_layout(720, 608, &l) == 0);
    CHECK(l.screen.h == 608 && l.button[BTN_HOME].x == 608 && l.button[BTN_HOME].w == 112);
    CHECK(l.button[BTN_HARD1].w == 0);

    memset(&kept, 0x5a, sizeof(kept));
    l = kept;
    CHECK(classic_layout(159, 800, &l) == -1 && classic_layout(800, 159, &l) == -1);
    CHECK(classic_layout(16385, 800, &l) == -1 && classic_layout(800, 16385, &l) == -1);
    CHECK(classic_layout(-5, 800, &l) == -1 && classic_layout(800, 800, NULL) == -1);
    CHECK(memcmp(&l, &kept, sizeof(l)) == 0);
}

static void test_pen(void)
{
    struct classic_layout l;
    int x, y;
    CHECK(classic_layout(720, 1390, &l) == 0);
    CHECK(classic_pen(&l, 0, 119, &x, &y) == 1 && x == 0 && y == 0);
    CHECK(classic_pen(&l, 719, 838, &x, &y) == 1 && x == 319 && y == 319);
    CHECK(classic_pen(&l, 360, 119 + 360, &x, &y) == 1 && x == 160 && y == 160);
    // a stroke that leaves the screen stays at its edge
    CHECK(classic_pen(&l, -50, 5000, &x, &y) == 0 && x == 0 && y == 319);
    CHECK(classic_pen(&l, 720, 118, &x, &y) == 0 && x == 319 && y == 0);
    memset(&l, 0, sizeof(l));
    CHECK(classic_pen(&l, 5, 5, &x, &y) == 0 && x == 0 && y == 0);
}

static void test_buttons(void)
{
    struct classic_layout l;
    CHECK(classic_layout(720, 1390, &l) == 0);
    for (int b = 0; b < BTN_COUNT; b++) {
        const struct classic_rect *r = &l.button[b];
        CHECK(classic_button_at(&l, r->x, r->y) == (enum classic_button)b);
        CHECK(classic_button_at(&l, r->x + r->w - 1, r->y + r->h - 1) == (enum classic_button)b);
        CHECK(classic_icon((enum classic_button)b) != NULL);
        // each does one thing
        const int key = classic_button_key((enum classic_button)b) != 0;
        const int chr = classic_button_chr((enum classic_button)b) != 0;
        CHECK(key + chr == (b == BTN_KEYBOARD ? 0 : 1));
    }
    CHECK(classic_button_at(&l, 360, 400) == BTN_NONE);
    CHECK(classic_icon(BTN_NONE) == NULL && classic_icon(BTN_COUNT) == NULL);
    CHECK(classic_button_key(BTN_NONE) == 0 && classic_button_chr(BTN_NONE) == 0);
    CHECK(classic_button_key(BTN_UP) == 103 && classic_button_key(BTN_HARD4) == 62);
    CHECK(classic_button_chr(BTN_HOME) == 0x108 && classic_button_chr(BTN_FIND) == 0x10a);
}

static void test_text(void)
{
    const char *s = "a\xc3\xa9\xe2\x82\xac\xe2\x80\x9c~";   // a, e acute, euro, quote, ~
    CHECK(classic_next_chr(&s) == 'a');
    CHECK(classic_next_chr(&s) == 0xe9);
    CHECK(classic_next_chr(&s) == 0x80);
    CHECK(classic_next_chr(&s) == 0x93);
    CHECK(classic_next_chr(&s) == '~');
    CHECK(classic_next_chr(&s) == 0);
    CHECK(classic_next_chr(&s) == 0);
    // what Palm OS has no character for is passed over whole
    s = "\xe4\xb8\xad\xf0\x9f\x98\x80\xc2\x81z";              // CJK, emoji, C1 control
    CHECK(classic_next_chr(&s) == -1);
    CHECK(classic_next_chr(&s) == -1);
    CHECK(classic_next_chr(&s) == -1);
    CHECK(classic_next_chr(&s) == 'z');
    // bad bytes end, and never run past the end of the string
    s = "\x80\xff\xc3(";
    CHECK(classic_next_chr(&s) == -1);
    CHECK(classic_next_chr(&s) == -1);
    CHECK(classic_next_chr(&s) == -1);
    CHECK(classic_next_chr(&s) == '(');
    s = "\xf0\x9f";
    CHECK(classic_next_chr(&s) == -1 && *s == '\0');
}

static void test_scale(void)
{
    static uint16_t src[PALM_W * PALM_H];
    for (int i = 0; i < PALM_W * PALM_H; i++)
        src[i] = (uint16_t)(i * 2654435761u >> 16);
    src[0] = 0xffff;
    src[1] = 0xf800;
    src[PALM_W] = 0x001f;
    const int sizes[] = { 1, 200, 320, 480, 608, 640, 720, 1200 };
    for (size_t n = 0; n < sizeof(sizes) / sizeof(sizes[0]); n++) {
        const int side = sizes[n], pitch = side + 3;
        uint32_t *dst = malloc((size_t)pitch * (size_t)side * 4);
        if (!dst)
            abort();
        for (int i = 0; i < pitch * side; i++)
            dst[i] = 0x12345678;
        classic_scale(src, dst, side, pitch);
        int opaque = 1, gap = 1;
        for (int y = 0; y < side; y++) {
            for (int x = 0; x < side; x++)
                opaque &= dst[y * pitch + x] >> 24 == 0xff;
            for (int x = side; x < pitch; x++)
                gap &= dst[y * pitch + x] == 0x12345678;
        }
        CHECK(opaque);          // every pixel written
        CHECK(gap);             // and none beside them
        CHECK(dst[0] == 0xffffffff);
        if (side == 640) {      // each Palm pixel four of these, none mixed
            CHECK(dst[1] == 0xffffffff && dst[2] == 0xffff0000 && dst[3] == 0xffff0000);
            CHECK(dst[pitch] == 0xffffffff && dst[2 * pitch] == 0xff0000ff);
        }
        if (side == 480) {      // the middle one of three is half and half
            CHECK(dst[1] == 0xffff7f7f && dst[2] == 0xffff0000);
            CHECK(dst[pitch] == 0xff7f7fff);
        }
        free(dst);
    }
    uint32_t one = 7;
    classic_scale(src, &one, 0, 5);
    classic_scale(src, &one, CLASSIC_MAX_SIDE + 1, CLASSIC_MAX_SIDE + 1);
    classic_scale(src, &one, 2, 1);
    CHECK(one == 7);
}

int main(void)
{
    test_path();
    test_luna();
    test_layout();
    test_pen();
    test_buttons();
    test_text();
    test_scale();
    printf("test_classic_util: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
