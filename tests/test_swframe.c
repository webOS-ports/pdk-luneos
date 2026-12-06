// Host tests for src/swframe.c: a software surface's pixels, in each format
// SDL 1.2 gives a screen, as the RGBA rows of a GL texture, bottom row first.
//
//   make test

#include <stdio.h>
#include <string.h>

#include "../src/swframe.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int px_is(const uint8_t *out, int w, int x, int row, int r, int g, int b)
{
    const uint8_t *p = out + ((size_t)row * (size_t)w + (size_t)x) * 4u;
    if (p[0] == r && p[1] == g && p[2] == b && p[3] == 255)
        return 1;
    printf("    pixel %d of row %d is %d,%d,%d,%d, want %d,%d,%d,255\n", x, row, p[0], p[1], p[2],
           p[3], r, g, b);
    return 0;
}

// A 2x2 image through a palette, its rows padded to 4 bytes: the top row ends
// up last. An index past the palette is black.
static void test_palette(void)
{
    const uint8_t colors[3][4] = { { 10, 20, 30, 0 }, { 40, 50, 60, 0 }, { 70, 80, 90, 0 } };
    const struct swframe_format f = { 1, { 0, 0, 0 }, { 0, 0, 0 }, &colors[0][0], 3 };
    const uint8_t pixels[8] = { 0, 1, 0xEE, 0xEE,    // top row, then padding
                                2, 200, 0xEE, 0xEE };
    uint8_t out[16];
    memset(out, 0xAB, sizeof(out));
    CHECK(swframe_rgba(&f, pixels, 4, 2, 2, out) == 0);
    CHECK(px_is(out, 2, 0, 1, 10, 20, 30));          // top row last
    CHECK(px_is(out, 2, 1, 1, 40, 50, 60));
    CHECK(px_is(out, 2, 0, 0, 70, 80, 90));
    CHECK(px_is(out, 2, 1, 0, 0, 0, 0));             // index 200 of 3
}

// RGB 565: each channel's full value is 255, not 248 or 252.
static void test_565(void)
{
    const struct swframe_format f = { 2, { 0xF800, 0x07E0, 0x001F }, { 11, 5, 0 }, NULL, 0 };
    const uint16_t pixels[4] = { 0xF800, 0x07E0, 0x001F, 0x8410 };
    uint8_t out[16];
    CHECK(swframe_rgba(&f, pixels, 8, 4, 1, out) == 0);
    CHECK(px_is(out, 4, 0, 0, 255, 0, 0));
    CHECK(px_is(out, 4, 1, 0, 0, 255, 0));
    CHECK(px_is(out, 4, 2, 0, 0, 0, 255));
    CHECK(px_is(out, 4, 3, 0, 132, 130, 132));       // 16/31, 32/63, 16/31 of 255
}

// RGB 555, the high bit unused.
static void test_555(void)
{
    const struct swframe_format f = { 2, { 0x7C00, 0x03E0, 0x001F }, { 10, 5, 0 }, NULL, 0 };
    const uint16_t pixels[2] = { 0xFC00, 0x03FF };
    uint8_t out[8];
    CHECK(swframe_rgba(&f, pixels, 4, 2, 1, out) == 0);
    CHECK(px_is(out, 2, 0, 0, 255, 0, 0));
    CHECK(px_is(out, 2, 1, 0, 0, 255, 255));
}

// 24 bits, three bytes a pixel, low byte first.
static void test_24(void)
{
    const struct swframe_format f = { 3, { 0xFF0000, 0x00FF00, 0x0000FF }, { 16, 8, 0 }, NULL, 0 };
    const uint8_t pixels[6] = { 0x03, 0x02, 0x01, 0xCC, 0xBB, 0xAA };
    uint8_t out[8];
    CHECK(swframe_rgba(&f, pixels, 6, 2, 1, out) == 0);
    CHECK(px_is(out, 2, 0, 0, 1, 2, 3));
    CHECK(px_is(out, 2, 1, 0, 0xAA, 0xBB, 0xCC));
}

// 32 bits as XRGB and as ABGR: the alpha byte is dropped, alpha is 255.
static void test_32(void)
{
    const struct swframe_format xrgb = { 4, { 0xFF0000, 0x00FF00, 0x0000FF }, { 16, 8, 0 }, NULL, 0 };
    const struct swframe_format abgr = { 4, { 0x0000FF, 0x00FF00, 0xFF0000 }, { 0, 8, 16 }, NULL, 0 };
    const uint32_t pixels[2] = { 0x00112233, 0x80445566 };
    uint8_t out[8];
    CHECK(swframe_rgba(&xrgb, pixels, 8, 2, 1, out) == 0);
    CHECK(px_is(out, 2, 0, 0, 0x11, 0x22, 0x33));
    CHECK(px_is(out, 2, 1, 0, 0x44, 0x55, 0x66));
    CHECK(swframe_rgba(&abgr, pixels, 8, 2, 1, out) == 0);
    CHECK(px_is(out, 2, 0, 0, 0x33, 0x22, 0x11));
    CHECK(px_is(out, 2, 1, 0, 0x66, 0x55, 0x44));
}

// Three rows: the middle stays in the middle, and each row lands whole.
static void test_rows(void)
{
    const struct swframe_format f = { 4, { 0xFF0000, 0x00FF00, 0x0000FF }, { 16, 8, 0 }, NULL, 0 };
    const uint32_t pixels[3][3] = { { 0x010000, 0x020000, 0 },     // 2 wide, a word of padding
                                    { 0x030000, 0x040000, 0 },
                                    { 0x050000, 0x060000, 0 } };
    uint8_t out[24];
    CHECK(swframe_rgba(&f, pixels, 12, 2, 3, out) == 0);
    CHECK(px_is(out, 2, 0, 2, 1, 0, 0));
    CHECK(px_is(out, 2, 1, 2, 2, 0, 0));
    CHECK(px_is(out, 2, 0, 1, 3, 0, 0));
    CHECK(px_is(out, 2, 1, 1, 4, 0, 0));
    CHECK(px_is(out, 2, 0, 0, 5, 0, 0));
    CHECK(px_is(out, 2, 1, 0, 6, 0, 0));
}

// A mask missing leaves its channel at 0.
static void test_no_mask(void)
{
    const struct swframe_format f = { 2, { 0xF800, 0, 0x001F }, { 11, 0, 0 }, NULL, 0 };
    const uint16_t pixels[1] = { 0xFFFF };
    uint8_t out[4];
    CHECK(swframe_rgba(&f, pixels, 2, 1, 1, out) == 0);
    CHECK(px_is(out, 1, 0, 0, 255, 0, 255));
}

// Sizes, pitches and formats that cannot be read: refused, out untouched.
static void test_refused(void)
{
    const uint8_t colors[4] = { 1, 2, 3, 0 };
    const struct swframe_format pal = { 1, { 0, 0, 0 }, { 0, 0, 0 }, colors, 1 };
    const struct swframe_format rgb = { 2, { 0xF800, 0x07E0, 0x001F }, { 11, 5, 0 }, NULL, 0 };
    uint8_t pixels[64] = { 0 };
    uint8_t out[64];
    memset(out, 0xAB, sizeof(out));
    CHECK(swframe_rgba(NULL, pixels, 4, 1, 1, out) == -1);
    CHECK(swframe_rgba(&pal, NULL, 4, 1, 1, out) == -1);
    CHECK(swframe_rgba(&pal, pixels, 4, 1, 1, NULL) == -1);
    CHECK(swframe_rgba(&pal, pixels, 4, 0, 1, out) == -1);
    CHECK(swframe_rgba(&pal, pixels, 4, 1, 0, out) == -1);
    CHECK(swframe_rgba(&pal, pixels, 4, -1, 1, out) == -1);
    CHECK(swframe_rgba(&pal, pixels, 8192, 4097, 1, out) == -1);
    CHECK(swframe_rgba(&pal, pixels, 4, 1, 4097, out) == -1);
    CHECK(swframe_rgba(&rgb, pixels, 3, 2, 1, out) == -1);          // pitch below a row
    const struct swframe_format no_pal = { 1, { 0, 0, 0 }, { 0, 0, 0 }, NULL, 4 };
    CHECK(swframe_rgba(&no_pal, pixels, 4, 1, 1, out) == -1);
    const struct swframe_format neg = { 1, { 0, 0, 0 }, { 0, 0, 0 }, colors, -1 };
    CHECK(swframe_rgba(&neg, pixels, 4, 1, 1, out) == -1);
    const struct swframe_format five = { 5, { 0xFF, 0, 0 }, { 0, 0, 0 }, NULL, 0 };
    CHECK(swframe_rgba(&five, pixels, 8, 1, 1, out) == -1);
    const struct swframe_format zero = { 0, { 0, 0, 0 }, { 0, 0, 0 }, NULL, 0 };
    CHECK(swframe_rgba(&zero, pixels, 8, 1, 1, out) == -1);
    const struct swframe_format low = { 2, { 0xF800, 0x07E0, 0x001F }, { 12, 5, 0 }, NULL, 0 };
    CHECK(swframe_rgba(&low, pixels, 4, 1, 1, out) == -1);         // mask below its shift
    const struct swframe_format wide = { 2, { 0x1F0000, 0x07E0, 0x001F }, { 16, 5, 0 }, NULL, 0 };
    CHECK(swframe_rgba(&wide, pixels, 4, 1, 1, out) == -1);        // mask past 2 bytes
    const struct swframe_format far = { 4, { 0, 0, 0 }, { 32, 0, 0 }, NULL, 0 };
    CHECK(swframe_rgba(&far, pixels, 4, 1, 1, out) == -1);         // shift out of the word
    for (size_t i = 0; i < sizeof(out); i++)
        if (out[i] != 0xAB) { CHECK(out[i] == 0xAB); break; }
    // an empty palette is a black picture, not a refusal
    const struct swframe_format none = { 1, { 0, 0, 0 }, { 0, 0, 0 }, NULL, 0 };
    CHECK(swframe_rgba(&none, pixels, 1, 1, 1, out) == 0);
    CHECK(px_is(out, 1, 0, 0, 0, 0, 0));
}

static int run(const char *name, void (*fn)(void))
{
    const int before = failures;
    fn();
    printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
    return failures != before;
}

int main(void)
{
    int bad = 0;
    bad += run("8 bits through a palette, top row last", test_palette);
    bad += run("RGB 565 to full range", test_565);
    bad += run("RGB 555", test_555);
    bad += run("24 bits, low byte first", test_24);
    bad += run("32 bits, XRGB and ABGR", test_32);
    bad += run("rows in GL's order", test_rows);
    bad += run("a channel without a mask", test_no_mask);
    bad += run("bad sizes and formats refused", test_refused);
    printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad ? 1 : 0;
}
