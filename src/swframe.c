// A title's software surface turned into the RGBA rows of a GL texture, for the
// SDL shim's frame of a landscape software title (see SDL_SetVideoMode there).
// Any format SDL 1.2 gives a screen: 8 bits through a palette, 15, 16, 24 and
// 32 bits through masks.

#include <string.h>
#include "swframe.h"

#define MAX_DIM 4096

// A channel's value scaled to 0..255: 5 bits of 31 to 255, not to 248.
static uint8_t channel(uint32_t pixel, uint32_t mask, uint8_t shift)
{
    const uint32_t max = shift < 32 ? mask >> shift : 0;
    if (!max)
        return 0;
    const uint32_t v = (pixel & mask) >> shift;
    return (uint8_t)((v * 255u + max / 2u) / max);
}

static int format_ok(const struct swframe_format *f)
{
    if (f->bytes == 1)
        return f->ncolors >= 0 && (f->ncolors == 0 || f->palette);
    if (f->bytes < 2 || f->bytes > 4)
        return 0;
    for (int c = 0; c < 3; c++) {
        // a mask and its shift that leave the pixel's bits, or no mask at all
        if (f->shift[c] >= 32 || (f->mask[c] >> f->shift[c]) << f->shift[c] != f->mask[c])
            return 0;
        if (f->bytes < 4 && (f->mask[c] >> (8 * f->bytes)) != 0)
            return 0;
    }
    return 1;
}

int swframe_rgba(const struct swframe_format *f, const void *pixels, size_t pitch,
                 int w, int h, uint8_t *out)
{
    if (!f || !pixels || !out || w <= 0 || h <= 0 || w > MAX_DIM || h > MAX_DIM || !format_ok(f) ||
        pitch < (size_t)w * (size_t)f->bytes)
        return -1;
    const uint8_t *src = pixels;
    for (int y = 0; y < h; y++) {
        const uint8_t *s = src + (size_t)y * pitch;
        uint8_t *d = out + (size_t)(h - 1 - y) * (size_t)w * 4u;
        for (int x = 0; x < w; x++, d += 4) {
            if (f->bytes == 1) {
                const uint8_t i = s[x];
                if (i < f->ncolors) {
                    memcpy(d, f->palette + (size_t)i * 4u, 3);
                } else {
                    d[0] = d[1] = d[2] = 0;
                }
            } else {
                uint32_t p = 0;
                if (f->bytes == 2) {
                    uint16_t v;
                    memcpy(&v, s + 2 * (size_t)x, 2);
                    p = v;
                } else if (f->bytes == 3) {
                    // as SDL 1.2 lays a 24-bit pixel out on a little-endian CPU
                    const uint8_t *b = s + 3 * (size_t)x;
                    p = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16;
                } else {
                    memcpy(&p, s + 4 * (size_t)x, 4);
                }
                for (int c = 0; c < 3; c++)
                    d[c] = channel(p, f->mask[c], f->shift[c]);
            }
            d[3] = 255;
        }
    }
    return 0;
}
