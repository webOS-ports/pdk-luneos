/* SPDX-License-Identifier: Apache-2.0 */
/* The wire between libhwgl.so (in the title) and pdk-hwgl (the helper).
 *
 * A stream socket carries messages: u32 op, u32 total bytes (header
 * included), then 32-bit words. A data argument is u32 byte count (or
 * HWGL_NULL for a NULL pointer) followed by the bytes, padded to 4. An output
 * argument is only its u32 byte count (or HWGL_NULL); the helper returns it.
 * A call that returns something is answered with u32 total bytes, then the
 * return value if there is one, then each output in order, padded to 4.
 * File descriptors (the frame memory) travel as SCM_RIGHTS beside the
 * message that uses them. All words are little-endian, as both ends are. */
#ifndef HWGL_PROTO_H
#define HWGL_PROTO_H

#define HWGL_NULL 0xffffffffu

/* The longest message, header included: a 4096 x 4096 RGBA texture is 64 MiB. */
#define HWGL_MAX_MESSAGE (256u << 20)

/* Ops beyond the generated GL ones. */
enum {
    HWGL_OP_E_INIT = 0x1000,     /* -> ok, major, minor */
    HWGL_OP_E_CHOOSE_CONFIG,     /* blob attribs, max -> ok, n, n ids */
    HWGL_OP_E_GET_CONFIGS,       /* max -> ok, n, n ids */
    HWGL_OP_E_CONFIG_ATTRIB,     /* cfg, attr -> ok, value */
    HWGL_OP_E_CREATE_CONTEXT,    /* cfg, share, blob attribs -> id, err */
    HWGL_OP_E_DESTROY_CONTEXT,   /* id -> ok */
    HWGL_OP_E_CREATE_PBUFFER,    /* cfg, blob attribs -> id, err */
    HWGL_OP_E_CREATE_WINDOW,     /* cfg, w, h, slots + fd -> id, err */
    HWGL_OP_E_RESIZE_WINDOW,     /* id, w, h, slots + fd -> ok */
    HWGL_OP_E_DESTROY_SURFACE,   /* id -> ok */
    HWGL_OP_E_MAKE_CURRENT,      /* draw, read, ctx -> ok, err */
    HWGL_OP_E_SWAP,              /* surface, slot -> ok, slot ready or HWGL_NULL */
    HWGL_OP_G_GET_STRING,        /* name -> blob */
    HWGL_OP_G_ARRAY,             /* see hwgl_array_kind below */
    HWGL_OP_G_DRAW_ELEMENTS_DATA,/* mode, count, type, blob indices */
    HWGL_OP_G_SHADER_SOURCE,     /* shader, count, count blobs */
    HWGL_OP_E_GPU_BUFFERS,       /* id -> ok, n, n x (w, h, stride, format, usage,
                                  * nints, nfds, nints ints); when ok, a one-byte
                                  * message carrying all the fds follows */
    HWGL_OP_G_DRAW_ELEMENTS_BUFFER, /* mode, count, type, offset into the
                                  * bound GL_ELEMENT_ARRAY_BUFFER */
    HWGL_OP_E_SWITCH,            /* draw, read, ctx: make current, no answer;
                                  * sent before GL calls of another thread */
    HWGL_OP_E_CREATE_IMAGE,      /* ctx, target, buffer, blob attribs -> id, err */
    HWGL_OP_E_DESTROY_IMAGE,     /* id -> ok */
    HWGL_OP_G_EGL_IMAGE_TARGET,  /* 0 texture or 1 renderbuffer, target, image */
    HWGL_OP_E_BIND_TEX_IMAGE,    /* surface, buffer, 1 bind or 0 release -> ok, err */
    HWGL_OP_E_PRESENT_PENDING,   /* surface -> the slot whose copy was still
                                  * running at the last swap, or HWGL_NULL;
                                  * sent when the title stopped swapping */
};

/* Calls made in the current context (a swap reads its pixels): the helper
 * must have the calling thread's context current for them. */
static inline int hwgl_op_is_gl(uint32_t op)
{
    return op < 0x1000 || op == HWGL_OP_G_GET_STRING || op == HWGL_OP_G_ARRAY ||
           op == HWGL_OP_G_DRAW_ELEMENTS_DATA || op == HWGL_OP_G_SHADER_SOURCE ||
           op == HWGL_OP_G_DRAW_ELEMENTS_BUFFER || op == HWGL_OP_G_EGL_IMAGE_TARGET ||
           op == HWGL_OP_E_SWAP || op == HWGL_OP_E_BIND_TEX_IMAGE;
}

/* HWGL_OP_G_ARRAY: kind, index, size, type, stride, normalized, buffer,
 * then either 0, offset (pointer into the bound buffer)
 * or 1, first, blob (vertices first.. as the title's memory holds them). */
enum hwgl_array_kind {
    HWGL_A_VERTEX, HWGL_A_COLOR, HWGL_A_NORMAL, HWGL_A_TEXCOORD,
    HWGL_A_POINTSIZE, HWGL_A_MATRIXINDEX, HWGL_A_WEIGHT, HWGL_A_ATTRIB,
};
#endif
