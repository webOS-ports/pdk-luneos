// Software decoders for the compressed texture formats of the Palm-era GPUs,
// which Mesa does not take: ATC (Qualcomm Adreno, the TouchPad) and PVRTC
// (PowerVR SGX, the Pre and Pixi). See texdecode.c.

#ifndef PDK_TEXDECODE_H
#define PDK_TEXDECODE_H

#include <stddef.h>
#include <stdint.h>

#define TEX_ATC_RGB                    0x8C92u  // GL_ATC_RGB_AMD
#define TEX_ATC_RGBA_EXPLICIT_ALPHA    0x8C93u  // GL_ATC_RGBA_EXPLICIT_ALPHA_AMD
#define TEX_ATC_RGBA_INTERPOLATED_ALPHA 0x87EEu // GL_ATC_RGBA_INTERPOLATED_ALPHA_AMD
#define TEX_PVRTC_RGB_4BPP             0x8C00u  // GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG
#define TEX_PVRTC_RGBA_4BPP            0x8C02u  // GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG
#define TEX_PVRTC_RGB_2BPP             0x8C01u  // GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG
#define TEX_PVRTC_RGBA_2BPP            0x8C03u  // GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG

// Whether texdecode_rgba() decodes this format.
int texdecode_supported(uint32_t format);

// The number of bytes of compressed data a w x h image of this format needs,
// or 0 for an unsupported format or a size out of range.
size_t texdecode_size(uint32_t format, int w, int h);

// Decode a w x h image of the given format from src (srclen bytes) into out,
// w * h * 4 bytes of RGBA, rows top to bottom as GL takes them. Returns 0, or -1
// (out untouched) for an unsupported format, a bad size or too little data.
int texdecode_rgba(uint32_t format, int w, int h, const void *src, size_t srclen,
                   uint8_t *out);

// The extension names under which the Palm GPUs offered these formats, which
// titles look for before they choose how to load their art.
#define TEX_EXT_PVRTC "GL_IMG_texture_compression_pvrtc"
#define TEX_EXT_ATC   "GL_AMD_compressed_ATC_texture"

// have, a GL_EXTENSIONS string, with TEX_EXT_PVRTC and TEX_EXT_ATC added where
// it lacks them, in a buffer from malloc(). NULL when it has both (or have is
// NULL, or there is no memory): then have itself is the answer. Each name added
// is followed by a space, as Mesa's and the Palm drivers' names are: some
// titles take a name only where a space ends it (N.O.V.A. 2's engine never saw
// the last one, and found ATC unsupported).
char *texdecode_extensions(const char *have);

#endif
