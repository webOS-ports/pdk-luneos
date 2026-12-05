// The pixels of a title's software surface as GL takes them: see swframe.c.

#ifndef PDK_SWFRAME_H
#define PDK_SWFRAME_H

#include <stddef.h>
#include <stdint.h>

// Linked into the SDL shim only; kept to itself there.
#if defined(__GNUC__)
#define SWFRAME_API __attribute__((visibility("hidden")))
#else
#define SWFRAME_API
#endif

// An SDL 1.2 pixel format, the parts of it a conversion reads.
struct swframe_format {
    int bytes;                  // per pixel, 1 to 4
    uint32_t mask[3];           // red, green, blue (2 to 4 bytes)
    uint8_t shift[3];
    const uint8_t *palette;     // 1 byte: ncolors SDL_Colors, r g b unused
    int ncolors;
};

// Write a w x h image, its rows pitch bytes apart and its top row first, to
// out as packed RGBA (w * h * 4 bytes), bottom row first: the order GL reads a
// texture's rows in, the first at the frame's bottom. Alpha is 255; a palette
// index past the palette is black. Returns 0, or -1 for a bad size, pitch or
// format (out untouched).
SWFRAME_API int swframe_rgba(const struct swframe_format *f, const void *pixels, size_t pitch,
                             int w, int h, uint8_t *out);

#endif
