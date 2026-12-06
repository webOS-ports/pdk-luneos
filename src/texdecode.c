// Software decoders for ATC and PVRTC (2 and 4 bpp) textures.
//
// Palm's devices decoded these in their GPUs: the TouchPad's Adreno 220 took
// ATC, the Pre's PowerVR SGX took PVRTC, and titles shipped their art in the
// format of the device they were built for. Mesa takes neither, so
// glCompressedTexImage2D fails with GL_INVALID_ENUM and the texture stays
// empty: Shrek Kart HD (ATC) and Avatar (PVRTC) draw white where their art
// should be. The GLES shim decodes them here and uploads plain RGBA instead.
//
// Written from the formats' published descriptions:
//
// ATC, per 4x4 block, 8 bytes of colour, preceded for the RGBA variants by 8
// bytes of alpha. Colour: two 16-bit endpoints and 32 bits of 2-bit indices.
// The first endpoint is RGB555 with its top bit choosing the mode, the second
// RGB565. Mode 0 takes the endpoints and the two colours at 3/8 and 5/8
// between them; mode 1 takes black, c0 - c1/4, c0 and c1. Explicit alpha is
// 16 4-bit values; interpolated alpha is the DXT5 alpha block.
//
// PVRTC 4 bpp, per 4x4 block, 32 bits of 2-bit modulation and 32 bits of two
// colours, A and B, each in an opaque or a translucent form. A pixel blends
// A and B, each of them interpolated bilinearly from the four blocks nearest
// the pixel, by its modulation value: 0, 3/8, 5/8 or 1 of B; or, when colour
// A's lowest bit is set, 0, 1/2, 1/2 with alpha 0 ("punch-through"), or 1.
// Blocks are stored in Morton order.
//
// PVRTC 2 bpp works the same way on 8x4 blocks, with colour A's lowest bit
// choosing how the 32 bits of modulation are read. Clear: one bit per pixel,
// 0 or 1 of B. Set: two bits for each pixel where x + y is even (values 0, 3/8,
// 5/8, 1 as above), and each other pixel takes the mean of its stored
// neighbours - left, right, above and below, across block edges too - or, as
// the modulation word's lowest bit and then bit 20 say, of only the two beside
// it or the two above and below it. Those two flag bits are not data: the
// pixel at (0,0) takes bit 1 for both of its bits, and the one at (4,2) bit 21.
// There is no punch-through alpha.

#include "texdecode.h"

#include <stdlib.h>
#include <string.h>

#define MAX_DIM 4096

static int expand(unsigned v, int bits)
{
    switch (bits) {
    case 3: return (int)((v << 5) | (v << 2) | (v >> 1));
    case 4: return (int)(v * 17u);
    case 5: return (int)((v << 3) | (v >> 2));
    case 6: return (int)((v << 2) | (v >> 4));
    default: return (int)v;
    }
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int is_pow2(int v)
{
    return v > 0 && (v & (v - 1)) == 0;
}

int texdecode_supported(uint32_t format)
{
    switch (format) {
    case TEX_ATC_RGB:
    case TEX_ATC_RGBA_EXPLICIT_ALPHA:
    case TEX_ATC_RGBA_INTERPOLATED_ALPHA:
    case TEX_PVRTC_RGB_4BPP:
    case TEX_PVRTC_RGBA_4BPP:
    case TEX_PVRTC_RGB_2BPP:
    case TEX_PVRTC_RGBA_2BPP:
        return 1;
    default:
        return 0;
    }
}

size_t texdecode_size(uint32_t format, int w, int h)
{
    if (w <= 0 || h <= 0 || w > MAX_DIM || h > MAX_DIM)
        return 0;
    const size_t bw = ((size_t)w + 3) / 4, bh = ((size_t)h + 3) / 4;
    switch (format) {
    case TEX_ATC_RGB:
        return bw * bh * 8;
    case TEX_ATC_RGBA_EXPLICIT_ALPHA:
    case TEX_ATC_RGBA_INTERPOLATED_ALPHA:
        return bw * bh * 16;
    case TEX_PVRTC_RGB_4BPP:
    case TEX_PVRTC_RGBA_4BPP:
        if (!is_pow2(w) || !is_pow2(h))
            return 0;
        return (size_t)(w < 8 ? 8 : w) * (size_t)(h < 8 ? 8 : h) / 2;
    case TEX_PVRTC_RGB_2BPP:
    case TEX_PVRTC_RGBA_2BPP:
        if (!is_pow2(w) || !is_pow2(h))
            return 0;
        return (size_t)(w < 16 ? 16 : w) * (size_t)(h < 8 ? 8 : h) / 4;
    default:
        return 0;
    }
}

// ------------------------------------------------------------------- ATC

static void atc_colours(const uint8_t *blk, int pal[4][3])
{
    const unsigned c0 = (unsigned)blk[0] | ((unsigned)blk[1] << 8);
    const unsigned c1 = (unsigned)blk[2] | ((unsigned)blk[3] << 8);
    const int a[3] = { expand((c0 >> 10) & 31, 5), expand((c0 >> 5) & 31, 5), expand(c0 & 31, 5) };
    const int b[3] = { expand((c1 >> 11) & 31, 5), expand((c1 >> 5) & 63, 6), expand(c1 & 31, 5) };
    for (int k = 0; k < 3; k++) {
        if (c0 & 0x8000u) {
            const int d = a[k] - b[k] / 4;
            pal[0][k] = 0;
            pal[1][k] = d < 0 ? 0 : d;
            pal[2][k] = a[k];
            pal[3][k] = b[k];
        } else {
            pal[0][k] = a[k];
            pal[1][k] = (5 * a[k] + 3 * b[k]) / 8;
            pal[2][k] = (3 * a[k] + 5 * b[k]) / 8;
            pal[3][k] = b[k];
        }
    }
}

static void dxt5_alpha(const uint8_t *blk, int alpha[16])
{
    const int a0 = blk[0], a1 = blk[1];
    int pal[8] = { a0, a1, 0, 0, 0, 0, 0, 0 };
    if (a0 > a1) {
        for (int i = 1; i < 7; i++)
            pal[i + 1] = ((7 - i) * a0 + i * a1) / 7;
    } else {
        for (int i = 1; i < 5; i++)
            pal[i + 1] = ((5 - i) * a0 + i * a1) / 5;
        pal[6] = 0;
        pal[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++)
        bits |= (uint64_t)blk[2 + i] << (8 * i);
    for (int i = 0; i < 16; i++)
        alpha[i] = pal[(bits >> (3 * i)) & 7];
}

static void decode_atc(uint32_t format, int w, int h, const uint8_t *src, uint8_t *out)
{
    const int bw = (w + 3) / 4, bh = (h + 3) / 4;
    const int stride = format == TEX_ATC_RGB ? 8 : 16;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            const uint8_t *blk = src + ((size_t)by * (size_t)bw + (size_t)bx) * (size_t)stride;
            int alpha[16];
            if (format == TEX_ATC_RGBA_EXPLICIT_ALPHA) {
                for (int i = 0; i < 16; i++)
                    alpha[i] = expand((blk[i / 2] >> (4 * (i & 1))) & 15u, 4);
            } else if (format == TEX_ATC_RGBA_INTERPOLATED_ALPHA) {
                dxt5_alpha(blk, alpha);
            } else {
                for (int i = 0; i < 16; i++)
                    alpha[i] = 255;
            }
            const uint8_t *col = blk + stride - 8;
            int pal[4][3];
            atc_colours(col, pal);
            const uint32_t idx = le32(col + 4);
            for (int i = 0; i < 16; i++) {
                const int x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                if (x >= w || y >= h)
                    continue;
                const int *c = pal[(idx >> (2 * i)) & 3];
                uint8_t *p = out + ((size_t)y * (size_t)w + (size_t)x) * 4;
                p[0] = (uint8_t)c[0];
                p[1] = (uint8_t)c[1];
                p[2] = (uint8_t)c[2];
                p[3] = (uint8_t)alpha[i];
            }
        }
    }
}

// ----------------------------------------------------------------- PVRTC

// Block index of block (x, y) in a bw x bh grid (both powers of two): the bits
// of y and x interleaved, y lowest, up to the smaller side; the rest of the
// longer side's coordinate above them.
static size_t morton(unsigned x, unsigned y, unsigned bw, unsigned bh)
{
    const unsigned minDim = bw < bh ? bw : bh;
    size_t r = 0;
    unsigned shift = 0;
    for (unsigned bit = 1; bit < minDim; bit <<= 1, shift++) {
        if (y & bit) r |= (size_t)1 << (2 * shift);
        if (x & bit) r |= (size_t)1 << (2 * shift + 1);
    }
    const unsigned rest = (bw > bh ? x : y) >> shift;
    return r | ((size_t)rest << (2 * shift));
}

// Colour A (top == 0) or B (top == 1) of a block's colour word, as RGBA 0..255.
static void pvrtc_colour(uint32_t word, int top, int rgba[4])
{
    const unsigned v = top ? (word >> 16) & 0xFFFFu : word & 0xFFFFu;
    if (v & 0x8000u) {  // opaque
        rgba[0] = expand((v >> 10) & 31, 5);
        rgba[1] = expand((v >> 5) & 31, 5);
        rgba[2] = top ? expand(v & 31, 5) : expand((v >> 1) & 15, 4);
        rgba[3] = 255;
    } else {            // translucent
        rgba[3] = expand((v >> 12) & 7, 3);
        rgba[0] = expand((v >> 8) & 15, 4);
        rgba[1] = expand((v >> 4) & 15, 4);
        rgba[2] = top ? expand(v & 15, 4) : expand((v >> 1) & 7, 3);
    }
}

static void decode_pvrtc4(int w, int h, const uint8_t *src, uint8_t *out, int opaque)
{
    const int pw = w < 8 ? 8 : w, ph = h < 8 ? 8 : h;
    const unsigned bw = (unsigned)pw / 4, bh = (unsigned)ph / 4;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            // the four blocks whose centres surround the pixel, and its weights
            // block centres sit at 4i + 2: qx is the block left of the pixel
            // (-1 for the first two columns, wrapping to the last block)
            const int px = x - 2, py = y - 2;
            const int qx = (px + 4) / 4 - 1, qy = (py + 4) / 4 - 1;
            const int fx = px - 4 * qx, fy = py - 4 * qy;
            const unsigned i0 = (unsigned)(qx + (int)bw) % bw, i1 = (i0 + 1) % bw;
            const unsigned j0 = (unsigned)(qy + (int)bh) % bh, j1 = (j0 + 1) % bh;
            const unsigned bi[4] = { i0, i1, i0, i1 }, bj[4] = { j0, j0, j1, j1 };
            const int wt[4] = { (4 - fx) * (4 - fy), fx * (4 - fy), (4 - fx) * fy, fx * fy };
            int ca[4] = { 0, 0, 0, 0 }, cb[4] = { 0, 0, 0, 0 };
            for (int n = 0; n < 4; n++) {
                const uint8_t *blk = src + morton(bi[n], bj[n], bw, bh) * 8;
                const uint32_t colour = le32(blk + 4);
                int a[4], b[4];
                pvrtc_colour(colour, 0, a);
                pvrtc_colour(colour, 1, b);
                for (int k = 0; k < 4; k++) {
                    ca[k] += a[k] * wt[n];
                    cb[k] += b[k] * wt[n];
                }
            }
            // this pixel's own block: its modulation value and mode
            const uint8_t *own = src + morton((unsigned)x / 4, (unsigned)y / 4, bw, bh) * 8;
            const uint32_t mod = le32(own);
            const uint32_t colour = le32(own + 4);
            const unsigned m = (mod >> (2 * ((y & 3) * 4 + (x & 3)))) & 3u;
            static const int mode0[4] = { 0, 3, 5, 8 }, mode1[4] = { 0, 4, 4, 8 };
            const int punch = (colour & 1u) && m == 2;
            const int f = (colour & 1u) ? mode1[m] : mode0[m];
            uint8_t *p = out + ((size_t)y * (size_t)w + (size_t)x) * 4;
            for (int k = 0; k < 4; k++)
                p[k] = (uint8_t)((ca[k] * (8 - f) + cb[k] * f) / (16 * 8));
            if (opaque)
                p[3] = 255;
            else if (punch)
                p[3] = 0;
        }
    }
}

// PVRTC 2 bpp: the modulation of pixel (x, y) of a pw x ph image, in eighths of
// colour B. bw x bh blocks; coordinates wrap.
struct pvr2 {
    const uint8_t *src;
    int pw, ph;
    unsigned bw, bh;
};

// The block holding pixel (x, y), already wrapped: its modulation word with the
// flag bits replaced by data as described at the top, and its mode: 0 one bit
// per pixel, 1 mean of four, 2 of left and right, 3 of above and below.
static uint32_t pvr2_block(const struct pvr2 *t, int x, int y, int *mode)
{
    const uint8_t *blk = t->src + morton((unsigned)x / 8, (unsigned)y / 4, t->bw, t->bh) * 8;
    uint32_t bits = le32(blk);
    if (!(le32(blk + 4) & 1u)) {
        *mode = 0;
        return bits;
    }
    if (bits & 1u) {
        *mode = (bits & (1u << 20)) ? 3 : 2;
        bits = (bits & ~(1u << 20)) | ((bits >> 1) & (1u << 20));
    } else {
        *mode = 1;
    }
    return (bits & ~1u) | ((bits >> 1) & 1u);
}

// The value stored for pixel (x, y), wrapped into the image, which must be a
// stored one (x + y even) unless its block has one bit per pixel.
static int pvr2_stored(const struct pvr2 *t, int x, int y)
{
    static const int eighths[4] = { 0, 3, 5, 8 };
    x = (x + t->pw) % t->pw;
    y = (y + t->ph) % t->ph;
    int mode;
    const uint32_t bits = pvr2_block(t, x, y, &mode);
    const int lx = x & 7, ly = y & 3;
    if (mode == 0)
        return (bits >> (ly * 8 + lx)) & 1u ? 8 : 0;
    return eighths[(bits >> (2 * (ly * 4 + lx / 2))) & 3u];
}

static int pvr2_modulation(const struct pvr2 *t, int x, int y)
{
    int mode;
    (void)pvr2_block(t, x, y, &mode);
    if (mode == 0 || ((x ^ y) & 1) == 0)
        return pvr2_stored(t, x, y);
    const int h = pvr2_stored(t, x - 1, y) + pvr2_stored(t, x + 1, y);
    const int v = pvr2_stored(t, x, y - 1) + pvr2_stored(t, x, y + 1);
    switch (mode) {
    case 1: return (h + v + 2) / 4;
    case 2: return (h + 1) / 2;
    default: return (v + 1) / 2;
    }
}

static void decode_pvrtc2(int w, int h, const uint8_t *src, uint8_t *out, int opaque)
{
    const int pw = w < 16 ? 16 : w, ph = h < 8 ? 8 : h;
    const struct pvr2 t = { src, pw, ph, (unsigned)pw / 8, (unsigned)ph / 4 };
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            // as in decode_pvrtc4, with block centres at 8i + 4, 4j + 2
            const int px = x - 4, py = y - 2;
            const int qx = (px + 8) / 8 - 1, qy = (py + 4) / 4 - 1;
            const int fx = px - 8 * qx, fy = py - 4 * qy;
            const unsigned i0 = (unsigned)(qx + (int)t.bw) % t.bw, i1 = (i0 + 1) % t.bw;
            const unsigned j0 = (unsigned)(qy + (int)t.bh) % t.bh, j1 = (j0 + 1) % t.bh;
            const unsigned bi[4] = { i0, i1, i0, i1 }, bj[4] = { j0, j0, j1, j1 };
            const int wt[4] = { (8 - fx) * (4 - fy), fx * (4 - fy), (8 - fx) * fy, fx * fy };
            int ca[4] = { 0, 0, 0, 0 }, cb[4] = { 0, 0, 0, 0 };
            for (int n = 0; n < 4; n++) {
                const uint32_t colour = le32(src + morton(bi[n], bj[n], t.bw, t.bh) * 8 + 4);
                int a[4], b[4];
                pvrtc_colour(colour, 0, a);
                pvrtc_colour(colour, 1, b);
                for (int k = 0; k < 4; k++) {
                    ca[k] += a[k] * wt[n];
                    cb[k] += b[k] * wt[n];
                }
            }
            const int f = pvr2_modulation(&t, x, y);
            uint8_t *p = out + ((size_t)y * (size_t)w + (size_t)x) * 4;
            for (int k = 0; k < 4; k++)
                p[k] = (uint8_t)((ca[k] * (8 - f) + cb[k] * f) / (32 * 8));
            if (opaque)
                p[3] = 255;
        }
    }
}

int texdecode_rgba(uint32_t format, int w, int h, const void *src, size_t srclen,
                   uint8_t *out)
{
    const size_t need = texdecode_size(format, w, h);
    if (!need || !src || !out || srclen < need)
        return -1;
    switch (format) {
    case TEX_ATC_RGB:
    case TEX_ATC_RGBA_EXPLICIT_ALPHA:
    case TEX_ATC_RGBA_INTERPOLATED_ALPHA:
        decode_atc(format, w, h, (const uint8_t *)src, out);
        return 0;
    case TEX_PVRTC_RGB_4BPP:
    case TEX_PVRTC_RGBA_4BPP:
        decode_pvrtc4(w, h, (const uint8_t *)src, out, format == TEX_PVRTC_RGB_4BPP);
        return 0;
    case TEX_PVRTC_RGB_2BPP:
    case TEX_PVRTC_RGBA_2BPP:
        decode_pvrtc2(w, h, (const uint8_t *)src, out, format == TEX_PVRTC_RGB_2BPP);
        return 0;
    default:
        return -1;
    }
}

// --- the extension string ---------------------------------------------------

static int has_word(const char *list, const char *word)
{
    const size_t n = strlen(word);
    for (const char *p = list; (p = strstr(p, word)) != NULL; p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0'))
            return 1;
    return 0;
}

char *texdecode_extensions(const char *have)
{
    static const char *const ours[] = { TEX_EXT_PVRTC, TEX_EXT_ATC };
    enum { N_OURS = sizeof ours / sizeof ours[0] };
    if (!have)
        return NULL;
    int missing[N_OURS];
    size_t len = strlen(have), extra = 0;
    for (size_t i = 0; i < N_OURS; i++) {
        missing[i] = !has_word(have, ours[i]);
        if (missing[i])
            extra += strlen(ours[i]) + 1;   // the name and the space after it
    }
    if (extra == 0)
        return NULL;
    char *out = malloc(len + 1 + extra + 1);  // a space to end have's last name
    if (!out)
        return NULL;
    memcpy(out, have, len);
    if (len && out[len - 1] != ' ')
        out[len++] = ' ';
    for (size_t i = 0; i < N_OURS; i++) {
        if (!missing[i])
            continue;
        size_t n = strlen(ours[i]);
        memcpy(out + len, ours[i], n);
        len += n;
        out[len++] = ' ';
    }
    out[len] = '\0';
    return out;
}
