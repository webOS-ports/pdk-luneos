// Host tests for src/texdecode.c, built from hand-made blocks whose decoded
// colours follow from the format descriptions in texdecode.c.
//
//   make test

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/texdecode.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xFFFF); put16(p + 2, v >> 16); }

static int px(const uint8_t *img, int w, int x, int y, int r, int g, int b, int a)
{
    const uint8_t *p = img + ((size_t)y * (size_t)w + (size_t)x) * 4;
    if (p[0] == r && p[1] == g && p[2] == b && p[3] == a)
        return 1;
    printf("    pixel (%d,%d) = %d,%d,%d,%d, want %d,%d,%d,%d\n", x, y, p[0], p[1], p[2], p[3], r, g, b, a);
    return 0;
}

// An ATC colour block: c0 (RGB555 + mode bit), c1 (RGB565), one index for all pixels.
static void atc_block(uint8_t *b, unsigned c0, unsigned c1, unsigned index)
{
    uint32_t idx = 0;
    for (int i = 0; i < 16; i++)
        idx |= (uint32_t)index << (2 * i);
    put16(b, c0);
    put16(b + 2, c1);
    put32(b + 4, idx);
}

static void test_sizes(void)
{
    CHECK(texdecode_size(TEX_ATC_RGB, 4, 4) == 8);
    CHECK(texdecode_size(TEX_ATC_RGB, 5, 5) == 32);
    CHECK(texdecode_size(TEX_ATC_RGBA_EXPLICIT_ALPHA, 8, 4) == 32);
    CHECK(texdecode_size(TEX_ATC_RGBA_INTERPOLATED_ALPHA, 1, 1) == 16);
    CHECK(texdecode_size(TEX_PVRTC_RGBA_4BPP, 16, 16) == 128);
    CHECK(texdecode_size(TEX_PVRTC_RGB_4BPP, 1, 1) == 32);     // padded to 8x8
    CHECK(texdecode_size(TEX_PVRTC_RGB_4BPP, 12, 16) == 0);    // not a power of two
    CHECK(texdecode_size(TEX_PVRTC_RGB_2BPP, 16, 8) == 32);
    CHECK(texdecode_size(TEX_PVRTC_RGBA_2BPP, 32, 32) == 256);
    CHECK(texdecode_size(TEX_PVRTC_RGB_2BPP, 1, 1) == 32);     // padded to 16x8
    CHECK(texdecode_size(TEX_PVRTC_RGB_2BPP, 8, 16) == 64);    // padded to 16x16
    CHECK(texdecode_size(TEX_PVRTC_RGBA_2BPP, 16, 24) == 0);   // not a power of two
    CHECK(texdecode_size(TEX_ATC_RGB, 0, 4) == 0);
    CHECK(texdecode_size(TEX_ATC_RGB, 4, -1) == 0);
    CHECK(texdecode_size(TEX_ATC_RGB, 4097, 4) == 0);
    CHECK(texdecode_size(0x1908, 4, 4) == 0);
    CHECK(texdecode_supported(TEX_ATC_RGB) && texdecode_supported(TEX_PVRTC_RGBA_4BPP));
    CHECK(texdecode_supported(TEX_PVRTC_RGB_2BPP) && texdecode_supported(TEX_PVRTC_RGBA_2BPP));
    CHECK(!texdecode_supported(0x8D64));                       // ETC1: Mesa's own
}

static void test_atc_rgb(void)
{
    uint8_t blk[8], img[16 * 4];
    // mode 0: c0 red (555), c1 blue (565)
    atc_block(blk, 0x7C00, 0x001F, 0);
    CHECK(texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img) == 0);
    CHECK(px(img, 4, 0, 0, 255, 0, 0, 255) && px(img, 4, 3, 3, 255, 0, 0, 255));
    atc_block(blk, 0x7C00, 0x001F, 3);
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 2, 1, 0, 0, 255, 255));
    atc_block(blk, 0x7C00, 0x001F, 1);
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 1, 2, 159, 0, 95, 255));                  // 5/8 c0 + 3/8 c1
    atc_block(blk, 0x7C00, 0x001F, 2);
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 1, 2, 95, 0, 159, 255));                  // 3/8 c0 + 5/8 c1
    // green: 5 bits in c0, 6 in c1
    atc_block(blk, 0x03E0, 0x07E0, 0);
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 0, 0, 0, 255, 0, 255));
    atc_block(blk, 0x03E0, 0x07E0, 3);
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 0, 0, 0, 255, 0, 255));
    atc_block(blk, 0x0000, 0x0020, 3);                         // c1's lowest green bit: 6 bits wide
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 0, 0, 0, 4, 0, 255));
    atc_block(blk, 0x0020, 0x0000, 0);                         // c0's: 5 bits wide
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 0, 0, 0, 8, 0, 255));
    // mode 1: black, c0 - c1/4, c0, c1
    atc_block(blk, 0x8000 | 0x7C00, 0x0000, 0);
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 0, 0, 0, 0, 0, 255));
    atc_block(blk, 0x8000 | 0x7FFF, 0xFFFF, 1);
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 0, 0, 192, 192, 192, 255));               // 255 - 255/4
    atc_block(blk, 0x8000 | 0x0000, 0xFFFF, 1);
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 0, 0, 0, 0, 0, 255));                     // clamped at 0
    atc_block(blk, 0x8000 | 0x7C00, 0x001F, 2);
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 0, 0, 255, 0, 0, 255));
}

static void test_atc_index_order(void)
{
    uint8_t blk[8], img[16 * 4];
    atc_block(blk, 0x7C00, 0x001F, 0);
    put32(blk + 4, 3u << (2 * 6));                             // pixel 6: x 2, y 1
    texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, sizeof(blk), img);
    CHECK(px(img, 4, 2, 1, 0, 0, 255, 255));
    CHECK(px(img, 4, 1, 2, 255, 0, 0, 255));
}

static void test_atc_alpha(void)
{
    uint8_t blk[16], img[16 * 4];
    memset(blk, 0, sizeof(blk));
    blk[0] = 0x2F;                                             // pixel 0: 0xF, pixel 1: 0x2
    blk[7] = 0x80;                                             // pixel 15: 0x8
    atc_block(blk + 8, 0x7FFF, 0xFFFF, 0);
    CHECK(texdecode_rgba(TEX_ATC_RGBA_EXPLICIT_ALPHA, 4, 4, blk, sizeof(blk), img) == 0);
    CHECK(px(img, 4, 0, 0, 255, 255, 255, 255));
    CHECK(px(img, 4, 1, 0, 255, 255, 255, 34));
    CHECK(px(img, 4, 2, 0, 255, 255, 255, 0));
    CHECK(px(img, 4, 3, 3, 255, 255, 255, 136));

    // interpolated (DXT5) alpha, eight values: a0 > a1
    memset(blk, 0, sizeof(blk));
    blk[0] = 210; blk[1] = 0;
    uint64_t bits = (uint64_t)1 << 3 | (uint64_t)2 << 6 | (uint64_t)7 << 45;  // px1: a1, px2: 6/7 a0 + 1/7 a1, px15: 1/7 a0
    for (int i = 0; i < 6; i++) blk[2 + i] = (uint8_t)(bits >> (8 * i));
    atc_block(blk + 8, 0x7FFF, 0xFFFF, 0);
    CHECK(texdecode_rgba(TEX_ATC_RGBA_INTERPOLATED_ALPHA, 4, 4, blk, sizeof(blk), img) == 0);
    CHECK(img[3] == 210 && img[4 + 3] == 0 && img[8 + 3] == 180 && img[60 + 3] == 30);
    // six values plus 0 and 255: a0 <= a1
    blk[0] = 0; blk[1] = 100;
    bits = (uint64_t)6 << 0 | (uint64_t)7 << 3 | (uint64_t)2 << 6;
    for (int i = 0; i < 6; i++) blk[2 + i] = (uint8_t)(bits >> (8 * i));
    texdecode_rgba(TEX_ATC_RGBA_INTERPOLATED_ALPHA, 4, 4, blk, sizeof(blk), img);
    CHECK(img[3] == 0 && img[4 + 3] == 255 && img[8 + 3] == 20);
}

static void test_atc_partial_blocks(void)
{
    // 6x5: 2x2 blocks; only the pixels inside the image are written
    uint8_t blk[32], img[6 * 5 * 4 + 4];
    for (int i = 0; i < 4; i++)
        atc_block(blk + 8 * i, i == 3 ? 0x001F : 0x7C00, 0x001F, 0);
    memset(img, 0xAB, sizeof(img));
    CHECK(texdecode_rgba(TEX_ATC_RGB, 6, 5, blk, sizeof(blk), img) == 0);
    CHECK(px(img, 6, 0, 0, 255, 0, 0, 255));
    CHECK(px(img, 6, 5, 4, 0, 0, 255, 255));                   // block (1,1)
    CHECK(px(img, 6, 4, 0, 255, 0, 0, 255));                   // block (1,0)
    CHECK(img[6 * 5 * 4] == 0xAB);                             // nothing past the image
}

// A PVRTC 4bpp block: modulation word (one value for all pixels), colour word.
static void pvr_block(uint8_t *b, unsigned m, unsigned colA, unsigned colB)
{
    uint32_t mod = 0;
    for (int i = 0; i < 16; i++)
        mod |= (uint32_t)m << (2 * i);
    put32(b, mod);
    put32(b + 4, (colA & 0xFFFF) | ((uint32_t)colB << 16));
}

static void test_pvrtc_uniform(void)
{
    enum { W = 8, H = 8 };
    uint8_t data[32], img[W * H * 4];
    const unsigned black = 0x8000, white = 0xFFFF;             // opaque A: R5 G5 B4, bit 0 = mode
    for (int m = 0; m < 4; m++) {
        for (int i = 0; i < 4; i++)
            pvr_block(data + 8 * i, (unsigned)m, black & ~1u, white);
        CHECK(texdecode_rgba(TEX_PVRTC_RGBA_4BPP, W, H, data, sizeof(data), img) == 0);
        static const int want[4] = { 0, 95, 159, 255 };        // 0, 3/8, 5/8, 1 of B
        int ok = 1;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                ok &= px(img, W, x, y, want[m], want[m], want[m], 255);
        CHECK(ok);
    }
}

static void test_pvrtc_punchthrough(void)
{
    enum { W = 8, H = 8 };
    uint8_t data[32], img[W * H * 4];
    for (int i = 0; i < 4; i++)
        pvr_block(data + 8 * i, 2, 0x8000 | 1u, 0xFFFF);       // mode bit set, value 2
    texdecode_rgba(TEX_PVRTC_RGBA_4BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 3, 3, 127, 127, 127, 0));                 // half way, alpha 0
    texdecode_rgba(TEX_PVRTC_RGB_4BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 3, 3, 127, 127, 127, 255));               // RGB: always opaque
    for (int i = 0; i < 4; i++)
        pvr_block(data + 8 * i, 1, 0x8000 | 1u, 0xFFFF);
    texdecode_rgba(TEX_PVRTC_RGBA_4BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 3, 3, 127, 127, 127, 255));
}

static void test_pvrtc_translucent_colours(void)
{
    enum { W = 8, H = 8 };
    uint8_t data[32], img[W * H * 4];
    // translucent B: A3 R4 G4 B4 = alpha 7, red 15, green 0, blue 0
    for (int i = 0; i < 4; i++)
        pvr_block(data + 8 * i, 3, 0x0000, 0x7F00);
    texdecode_rgba(TEX_PVRTC_RGBA_4BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 5, 2, 255, 0, 0, 255));
    // translucent A: A3 R4 G4 B3 (bit 0 is the mode) = alpha 0, blue 7
    for (int i = 0; i < 4; i++)
        pvr_block(data + 8 * i, 0, 0x000E, 0xFFFF);
    texdecode_rgba(TEX_PVRTC_RGBA_4BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 5, 2, 0, 0, 255, 0));
}

// Morton order and the bilinear blend: in a 16x8 texture (4x2 blocks) give one
// block a different colour B and look at where it shows.
static void test_pvrtc_layout(void)
{
    enum { W = 16, H = 8 };
    uint8_t data[W * H / 2], img[W * H * 4];
    for (int i = 0; i < 8; i++)
        pvr_block(data + 8 * i, 3, 0x8000, 0x8000);            // black everywhere
    // block (2,1): bits of y and x interleaved, y lowest, then the rest of x: 1 | 0<<1 | 1<<2 = 5
    pvr_block(data + 8 * 5, 3, 0x8000, 0xFFFF);
    texdecode_rgba(TEX_PVRTC_RGBA_4BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 10, 6, 255, 255, 255, 255));              // that block's centre
    CHECK(px(img, W, 2, 2, 0, 0, 0, 255));                     // block (0,0)'s centre
    CHECK(px(img, W, 12, 6, 127, 127, 127, 255));              // half way to block (3,1)
    CHECK(px(img, W, 10, 0, 127, 127, 127, 255));              // wraps: half way to block (2,0)
}

static void test_pvrtc_small(void)
{
    // 1x1 and 4x2: stored as 8x8, only the image's own pixels written
    uint8_t data[32], img[4 * 2 * 4 + 4];
    for (int i = 0; i < 4; i++)
        pvr_block(data + 8 * i, 3, 0x8000, 0xFFFF);
    memset(img, 0xAB, sizeof(img));
    CHECK(texdecode_rgba(TEX_PVRTC_RGB_4BPP, 1, 1, data, sizeof(data), img) == 0);
    CHECK(px(img, 1, 0, 0, 255, 255, 255, 255) && img[4] == 0xAB);
    memset(img, 0xAB, sizeof(img));
    CHECK(texdecode_rgba(TEX_PVRTC_RGB_4BPP, 4, 2, data, sizeof(data), img) == 0);
    CHECK(px(img, 4, 3, 1, 255, 255, 255, 255) && img[4 * 2 * 4] == 0xAB);
}

// PVRTC 2bpp: 8x4 blocks. A block: modulation word, colour word (A low, B high).
static void pvr2_block(uint8_t *b, uint32_t mod, unsigned colA, unsigned colB)
{
    put32(b, mod);
    put32(b + 4, (colA & 0xFFFF) | ((uint32_t)colB << 16));
}

// Every block the same; black A, white B. mode: colour A's lowest bit.
static void pvr2_fill(uint8_t *data, size_t blocks, uint32_t mod, int mode)
{
    for (size_t i = 0; i < blocks; i++)
        pvr2_block(data + 8 * i, mod, 0x8000u | (unsigned)mode, 0xFFFF);
}

// The grey a modulation of f eighths of white gives.
static int grey(int f)
{
    return 255 * 32 * f / (32 * 8);
}

static void test_pvrtc2_direct(void)
{
    enum { W = 16, H = 8 };
    uint8_t data[32], img[W * H * 4];
    pvr2_fill(data, 4, 0xFFFFFFFFu, 0);
    CHECK(texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img) == 0);
    CHECK(px(img, W, 0, 0, 255, 255, 255, 255) && px(img, W, 13, 6, 255, 255, 255, 255));
    // one bit per pixel, row by row: only (3,1) of every block is B
    pvr2_fill(data, 4, 1u << (1 * 8 + 3), 0);
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 3, 1, 255, 255, 255, 255) && px(img, W, 11, 5, 255, 255, 255, 255));
    CHECK(px(img, W, 4, 1, 0, 0, 0, 255) && px(img, W, 3, 0, 0, 0, 0, 255));
}

// Two bits for the pixels where x + y is even, means for the others.
static void test_pvrtc2_interpolated(void)
{
    enum { W = 16, H = 8 };
    uint8_t data[32], img[W * H * 4];
    // all stored values 1 (3/8), but bit 0 is the flag (clear: mean of four) and
    // (0,0) takes bit 1 twice: 0
    pvr2_fill(data, 4, 0x55555554u, 1);
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 0, 0, 0, 0, 0, 255));
    CHECK(px(img, W, 2, 0, grey(3), grey(3), grey(3), 255));
    CHECK(px(img, W, 3, 0, grey(3), grey(3), grey(3), 255));  // neighbours all 3/8
    // (1,0): left (0,0) = 0, right 3, below 3, above (1,7) in the next block row 3
    CHECK(px(img, W, 1, 0, grey(2), grey(2), grey(2), 255));
    // bit 20 data in this mode: (4,2) keeps its own bits
    CHECK(px(img, W, 4, 2, grey(3), grey(3), grey(3), 255));

    // bit 0 set: bit 20 says only above and below (set) or only left and right
    // (clear); (4,2) takes bit 21 twice: 0
    pvr2_fill(data, 4, 0x55555555u, 1);                         // above and below
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 4, 2, 0, 0, 0, 255));
    CHECK(px(img, W, 5, 2, grey(3), grey(3), grey(3), 255));  // (5,1) and (5,3)
    CHECK(px(img, W, 3, 2, grey(3), grey(3), grey(3), 255));
    pvr2_fill(data, 4, 0x55455555u, 1);                         // left and right
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 4, 2, 0, 0, 0, 255));
    CHECK(px(img, W, 5, 2, grey(2), grey(2), grey(2), 255));  // (4,2) = 0 and (6,2) = 3
    CHECK(px(img, W, 3, 2, grey(2), grey(2), grey(2), 255));
    CHECK(px(img, W, 5, 1, grey(3), grey(3), grey(3), 255));
}

// A mean that reaches into the next block, which reads its own mode.
static void test_pvrtc2_neighbour_block(void)
{
    enum { W = 16, H = 8 };
    uint8_t data[32], img[W * H * 4];
    pvr2_fill(data, 4, 0, 1);                                   // stored zeros, mean of four
    pvr2_block(data, 0xFFFFFFFFu, 0x8000, 0xFFFF);              // block (0,0): one bit, all B
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 6, 1, 255, 255, 255, 255));
    // (8,1) in block (1,0): left (7,1) is block (0,0)'s 8, the rest 0
    CHECK(px(img, W, 8, 1, grey(2), grey(2), grey(2), 255));
    CHECK(px(img, W, 10, 1, 0, 0, 0, 255));
}

// The flag bits as data, wrapping at the image's edges, and the rounding of the
// mean. Blocks of a 16x8 image in memory: (0,0), (0,1), (1,0), (1,1).
static void test_pvrtc2_edges(void)
{
    enum { W = 16, H = 8 };
    uint8_t data[32], img[W * H * 4];
    // (0,0) is bit 1 twice: 11 in a mean-of-four block, 00 in a two-way one
    pvr2_fill(data, 4, 0x2, 1);
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 0, 0, 255, 255, 255, 255));
    pvr2_fill(data, 4, 0x55455555u, 1);
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 0, 0, 0, 0, 0, 255));

    // left of (0,1) is (15,1), in block (1,0): all B there, stored zeros elsewhere
    pvr2_fill(data, 4, 0, 1);
    pvr2_block(data + 8 * 2, 0xFFFFFFFFu, 0x8000, 0xFFFF);
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 0, 1, grey(2), grey(2), grey(2), 255));
    // above (1,0) is (1,7), in block (0,1)
    pvr2_fill(data, 4, 0, 1);
    pvr2_block(data + 8 * 1, 0xFFFFFFFFu, 0x8000, 0xFFFF);
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 1, 0, grey(2), grey(2), grey(2), 255));

    // (1,0): left (0,0) 0, right 3, below 3, above (1,7) 0: (6 + 2) / 4 = 2
    pvr2_fill(data, 4, 0x55555554u, 1);
    pvr2_block(data + 8 * 1, 0, 0x8001, 0xFFFF);
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 1, 0, grey(2), grey(2), grey(2), 255));
}

// Morton order on a grid that is not square (32x8: 4x2 blocks) and the 8x4
// bilinear blend of the colours.
static void test_pvrtc2_layout(void)
{
    enum { W = 32, H = 8 };
    uint8_t data[64], img[W * H * 4];
    for (int i = 0; i < 8; i++)
        pvr2_block(data + 8 * i, 0xFFFFFFFFu, 0x8000, 0x8000); // B black everywhere
    // block (2,1): y bit, x bit, then the rest of x: 1 | 0 << 1 | 1 << 2 = 5
    pvr2_block(data + 8 * 5, 0xFFFFFFFFu, 0x8000, 0xFFFF);
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, W, H, data, sizeof(data), img);
    CHECK(px(img, W, 20, 6, 255, 255, 255, 255));              // its centre
    CHECK(px(img, W, 4, 2, 0, 0, 0, 255));
    CHECK(px(img, W, 24, 6, 127, 127, 127, 255));              // half way to block (3,1)
    CHECK(px(img, W, 20, 0, 127, 127, 127, 255));              // wraps: half way to (2,0)
}

static void test_pvrtc2_alpha_and_small(void)
{
    uint8_t data[32], img[16 * 8 * 4 + 4];
    // translucent B: alpha 7, red 15
    for (int i = 0; i < 4; i++)
        pvr2_block(data + 8 * i, 0xFFFFFFFFu, 0x0000, 0x7F00);
    texdecode_rgba(TEX_PVRTC_RGBA_2BPP, 16, 8, data, sizeof(data), img);
    CHECK(px(img, 16, 5, 5, 255, 0, 0, 255));
    for (int i = 0; i < 4; i++)
        pvr2_block(data + 8 * i, 0, 0x000E, 0x7F00);           // A: alpha 0, blue 7
    texdecode_rgba(TEX_PVRTC_RGBA_2BPP, 16, 8, data, sizeof(data), img);
    CHECK(px(img, 16, 5, 5, 0, 0, 255, 0));
    texdecode_rgba(TEX_PVRTC_RGB_2BPP, 16, 8, data, sizeof(data), img);
    CHECK(px(img, 16, 5, 5, 0, 0, 255, 255));                  // RGB: opaque
    // 2x2: stored as 16x8, only its own pixels written
    memset(img, 0xAB, sizeof(img));
    CHECK(texdecode_rgba(TEX_PVRTC_RGB_2BPP, 2, 2, data, sizeof(data), img) == 0);
    CHECK(px(img, 2, 1, 1, 0, 0, 255, 255) && img[2 * 2 * 4] == 0xAB);
}

// The names in an extension string as N.O.V.A. 2's engine reads them: a name
// counts only where a space ends it.
static int engine_sees(const char *list, const char *word)
{
    const size_t n = strlen(word);
    for (const char *p = list; (p = strstr(p, word)) != NULL; p += n)
        if ((p == list || p[-1] == ' ') && p[n] == ' ')
            return 1;
    return 0;
}

static void test_extensions(void)
{
    // each name added ends with a space, as Mesa's do
    char *s = texdecode_extensions("GL_OES_draw_texture GL_OES_matrix_get");
    CHECK(s && strcmp(s, "GL_OES_draw_texture GL_OES_matrix_get " TEX_EXT_PVRTC " " TEX_EXT_ATC " ") == 0);
    CHECK(s && engine_sees(s, TEX_EXT_PVRTC) && engine_sees(s, TEX_EXT_ATC));
    CHECK(s && engine_sees(s, "GL_OES_matrix_get"));       // have's last, now ended too
    free(s);
    // only the missing one is added, and a name that merely contains it does not count
    s = texdecode_extensions(TEX_EXT_PVRTC " GL_X_" TEX_EXT_ATC "_2");
    CHECK(s && strcmp(s, TEX_EXT_PVRTC " GL_X_" TEX_EXT_ATC "_2 " TEX_EXT_ATC " ") == 0);
    free(s);
    // Mesa's own: every name ends with a space, which is not doubled
    s = texdecode_extensions("GL_A " TEX_EXT_ATC " ");
    CHECK(s && strcmp(s, "GL_A " TEX_EXT_ATC " " TEX_EXT_PVRTC " ") == 0);
    CHECK(s && engine_sees(s, TEX_EXT_ATC) && engine_sees(s, TEX_EXT_PVRTC));
    free(s);
    s = texdecode_extensions("");
    CHECK(s && strcmp(s, TEX_EXT_PVRTC " " TEX_EXT_ATC " ") == 0);
    free(s);
    // both there already: nothing to change
    CHECK(texdecode_extensions(TEX_EXT_ATC " GL_B " TEX_EXT_PVRTC) == NULL);
    CHECK(texdecode_extensions(NULL) == NULL);
}

static void test_refusals(void)
{
    uint8_t blk[16] = { 0 }, img[64];
    memset(img, 0x5A, sizeof(img));
    CHECK(texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, 7, img) == -1);
    CHECK(texdecode_rgba(TEX_ATC_RGBA_EXPLICIT_ALPHA, 4, 4, blk, 15, img) == -1);
    CHECK(texdecode_rgba(TEX_PVRTC_RGB_4BPP, 4, 4, blk, 16, img) == -1);    // needs 32
    CHECK(texdecode_rgba(TEX_PVRTC_RGBA_2BPP, 4, 4, blk, 16, img) == -1);   // needs 32
    CHECK(texdecode_rgba(0x1908, 4, 4, blk, sizeof(blk), img) == -1);
    CHECK(texdecode_rgba(TEX_ATC_RGB, 4, 4, NULL, 8, img) == -1);
    CHECK(texdecode_rgba(TEX_ATC_RGB, 4, 4, blk, 8, NULL) == -1);
    CHECK(texdecode_rgba(TEX_ATC_RGB, -4, 4, blk, 8, img) == -1);
    int untouched = 1;
    for (size_t i = 0; i < sizeof(img); i++)
        untouched &= img[i] == 0x5A;
    CHECK(untouched);
}

int main(void)
{
    test_sizes();
    test_atc_rgb();
    test_atc_index_order();
    test_atc_alpha();
    test_atc_partial_blocks();
    test_pvrtc_uniform();
    test_pvrtc_punchthrough();
    test_pvrtc_translucent_colours();
    test_pvrtc_layout();
    test_pvrtc_small();
    test_pvrtc2_direct();
    test_pvrtc2_interpolated();
    test_pvrtc2_neighbour_block();
    test_pvrtc2_edges();
    test_pvrtc2_layout();
    test_pvrtc2_alpha_and_small();
    test_refusals();
    test_extensions();
    printf("%s (%d failed)\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
}
