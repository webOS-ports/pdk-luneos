/* SPDX-License-Identifier: Apache-2.0 */
/* Byte counts the registry gives only as COMPSIZE(...): how much memory a GL
 * call reads from, or writes to, a pointer the title passes. The encoder sends
 * that many bytes, and copies that many back, so a count that is too small
 * loses values and one that is too large reads or writes past the title's
 * buffer. Where a parameter is not known here, the count is one value: the
 * helper gives the driver a buffer with room to spare, so a driver writing
 * more cannot overrun anything, and the title gets the first value. */
#include <stddef.h>
#include <stdint.h>
#include "hwgl_types.h"

/* Pixel storage the title set with glPixelStorei; guest.c keeps these. */
int hwgl_pack_alignment = 4;
int hwgl_unpack_alignment = 4;

static size_t get_count(GLenum pname)
{
    switch (pname) {
    case 0x0BA6: case 0x0BA7: case 0x0BA8:   /* MODELVIEW/PROJECTION/TEXTURE_MATRIX */
    case 0x898D: case 0x898E: case 0x898F:   /* ..._FLOAT_AS_INT_BITS_OES */
        return 16;
    case 0x0BA2: case 0x0C10:                /* VIEWPORT, SCISSOR_BOX */
    case 0x0C22: case 0x0C23:                /* COLOR_CLEAR_VALUE, COLOR_WRITEMASK */
    case 0x0B00: case 0x0B03:                /* CURRENT_COLOR, CURRENT_TEXTURE_COORDS */
    case 0x0B66: case 0x0B53: case 0x8005:   /* FOG_COLOR, LIGHT_MODEL_AMBIENT, BLEND_COLOR */
        return 4;
    case 0x0B02: case 0x8129:                /* CURRENT_NORMAL, POINT_DISTANCE_ATTENUATION */
        return 3;
    case 0x0B70: case 0x846D: case 0x846E:   /* DEPTH_RANGE, ALIASED_POINT/LINE ranges */
    case 0x0B12: case 0x0B22: case 0x0D3A:   /* SMOOTH_POINT/LINE ranges, MAX_VIEWPORT_DIMS */
        return 2;
    case 0x86A3: {                            /* COMPRESSED_TEXTURE_FORMATS */
        extern void glGetIntegerv(GLenum, GLint *);
        GLint n = 0;
        glGetIntegerv(0x86A2, &n);
        return n > 0 && n < 4096 ? (size_t)n : 1;
    }
    case 0x8DF8: {                            /* SHADER_BINARY_FORMATS */
        extern void glGetIntegerv(GLenum, GLint *);
        GLint n = 0;
        glGetIntegerv(0x8DF9, &n);
        return n > 0 && n < 4096 ? (size_t)n : 1;
    }
    default:
        return 1;
    }
}

size_t hwgl_cs_glGetIntegerv_data(GLenum pname) { return 4 * get_count(pname); }
size_t hwgl_cs_glGetFloatv_data(GLenum pname) { return 4 * get_count(pname); }
size_t hwgl_cs_glGetFixedv_params(GLenum pname) { return 4 * get_count(pname); }
size_t hwgl_cs_glGetBooleanv_data(GLenum pname) { return get_count(pname); }

static size_t light_count(GLenum pname)
{
    switch (pname) {
    case 0x1200: case 0x1201: case 0x1202: case 0x1203: /* AMBIENT DIFFUSE SPECULAR POSITION */
        return 4;
    case 0x1204:                                        /* SPOT_DIRECTION */
        return 3;
    default:
        return 1;
    }
}

static size_t material_count(GLenum pname)
{
    return pname == 0x1601 ? 1 : 4;   /* SHININESS is one value, colours four */
}

size_t hwgl_cs_glLightfv_params(GLenum p) { return 4 * light_count(p); }
size_t hwgl_cs_glLightxv_params(GLenum p) { return 4 * light_count(p); }
size_t hwgl_cs_glGetLightfv_params(GLenum p) { return 4 * light_count(p); }
size_t hwgl_cs_glGetLightxv_params(GLenum p) { return 4 * light_count(p); }
size_t hwgl_cs_glMaterialfv_params(GLenum p) { return 4 * material_count(p); }
size_t hwgl_cs_glMaterialxv_param(GLenum p) { return 4 * material_count(p); }
size_t hwgl_cs_glGetMaterialfv_params(GLenum p) { return 4 * material_count(p); }
size_t hwgl_cs_glGetMaterialxv_params(GLenum p) { return 4 * material_count(p); }

static size_t color_or_one(GLenum pname, GLenum color) { return pname == color ? 16 : 4; }
size_t hwgl_cs_glLightModelfv_params(GLenum p) { return color_or_one(p, 0x0B53); }
size_t hwgl_cs_glLightModelxv_param(GLenum p) { return color_or_one(p, 0x0B53); }
size_t hwgl_cs_glFogfv_params(GLenum p) { return color_or_one(p, 0x0B66); }
size_t hwgl_cs_glFogxv_param(GLenum p) { return color_or_one(p, 0x0B66); }
size_t hwgl_cs_glTexEnvfv_params(GLenum p) { return color_or_one(p, 0x2201); }
size_t hwgl_cs_glTexEnviv_params(GLenum p) { return color_or_one(p, 0x2201); }
size_t hwgl_cs_glTexEnvxv_params(GLenum p) { return color_or_one(p, 0x2201); }
size_t hwgl_cs_glGetTexEnvfv_params(GLenum p) { return color_or_one(p, 0x2201); }
size_t hwgl_cs_glGetTexEnviv_params(GLenum p) { return color_or_one(p, 0x2201); }
size_t hwgl_cs_glGetTexEnvxv_params(GLenum p) { return color_or_one(p, 0x2201); }
/* TEXTURE_CROP_RECT_OES is four values */
size_t hwgl_cs_glTexParameterfv_params(GLenum p) { return color_or_one(p, 0x8B9D); }
size_t hwgl_cs_glTexParameteriv_params(GLenum p) { return color_or_one(p, 0x8B9D); }
size_t hwgl_cs_glTexParameterxv_params(GLenum p) { return color_or_one(p, 0x8B9D); }
size_t hwgl_cs_glGetTexParameterfv_params(GLenum p) { return color_or_one(p, 0x8B9D); }
size_t hwgl_cs_glGetTexParameteriv_params(GLenum p) { return color_or_one(p, 0x8B9D); }
size_t hwgl_cs_glGetTexParameterxv_params(GLenum p) { return color_or_one(p, 0x8B9D); }
size_t hwgl_cs_glPointParameterfv_params(GLenum p) { return p == 0x8129 ? 12 : 4; }
size_t hwgl_cs_glPointParameterxv_params(GLenum p) { return p == 0x8129 ? 12 : 4; }

/* One value each. */
size_t hwgl_cs_glGetBufferParameteriv_params(GLenum p) { (void)p; return 4; }
size_t hwgl_cs_glGetRenderbufferParameteriv_params(GLenum p) { (void)p; return 4; }
size_t hwgl_cs_glGetRenderbufferParameterivOES_params(GLenum p) { (void)p; return 4; }
size_t hwgl_cs_glGetFramebufferAttachmentParameteriv_params(GLenum p) { (void)p; return 4; }
size_t hwgl_cs_glGetFramebufferAttachmentParameterivOES_params(GLenum p) { (void)p; return 4; }
size_t hwgl_cs_glGetShaderiv_params(GLenum p) { (void)p; return 4; }
size_t hwgl_cs_glGetProgramiv_params(GLenum p) { (void)p; return 4; }
/* A uniform's size depends on its type, which would need another query:
 * the first value only, for now. */
size_t hwgl_cs_glGetUniformfv_params(GLuint prog, GLint loc) { (void)prog; (void)loc; return 4; }
size_t hwgl_cs_glGetUniformiv_params(GLuint prog, GLint loc) { (void)prog; (void)loc; return 4; }

static size_t type_size(GLenum type)
{
    switch (type) {
    case 0x1400: case 0x1401: return 1;            /* BYTE, UNSIGNED_BYTE */
    case 0x1402: case 0x1403: case 0x8D61: return 2; /* SHORT, UNSIGNED_SHORT, HALF_FLOAT_OES */
    case 0x1404: case 0x1405: case 0x1406: case 0x140C: return 4; /* INT UINT FLOAT FIXED */
    default: return 0;
    }
}

static size_t pixel_size(GLenum format, GLenum type)
{
    size_t comps;
    switch (type) {
    case 0x8363: case 0x8033: case 0x8034:        /* 5_6_5, 4_4_4_4, 5_5_5_1 */
        return 2;
    default:
        break;
    }
    switch (format) {
    case 0x1906: case 0x1909: case 0x1902: case 0x1903: comps = 1; break; /* ALPHA LUMINANCE DEPTH RED */
    case 0x190A: case 0x8227: comps = 2; break;                           /* LUMINANCE_ALPHA RG */
    case 0x1907: comps = 3; break;                                        /* RGB */
    case 0x1908: case 0x80E1: comps = 4; break;                           /* RGBA BGRA */
    default: comps = 4; break;
    }
    return comps * (type_size(type) ? type_size(type) : 1);
}

static size_t image_size(GLsizei w, GLsizei h, GLenum format, GLenum type, int align)
{
    if (w <= 0 || h <= 0)
        return 0;
    size_t px = pixel_size(format, type);
    size_t row = (size_t)w * px;
    size_t a = align > 0 ? (size_t)align : 4;
    size_t stride = (row + a - 1) / a * a;
    return stride * (size_t)(h - 1) + row;
}

size_t hwgl_cs_glTexImage2D_pixels(GLenum f, GLenum t, GLsizei w, GLsizei h)
{
    return image_size(w, h, f, t, hwgl_unpack_alignment);
}
size_t hwgl_cs_glTexSubImage2D_pixels(GLenum f, GLenum t, GLsizei w, GLsizei h)
{
    return image_size(w, h, f, t, hwgl_unpack_alignment);
}
size_t hwgl_cs_glReadPixels_pixels(GLenum f, GLenum t, GLsizei w, GLsizei h)
{
    return image_size(w, h, f, t, hwgl_pack_alignment);
}
