/* SPDX-License-Identifier: Apache-2.0 */
/* GL types as the GLES 1 and 2 headers define them, so that generated code
 * needs neither header (they cannot both be included cleanly). The guest is
 * 32-bit ARM, the helper 64-bit; only GLintptr and GLsizeiptr differ, and the
 * wire carries them as 32-bit values (the guest cannot hold more). */
#ifndef HWGL_TYPES_H
#define HWGL_TYPES_H
#include <stdint.h>
#include <stddef.h>

typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef signed char GLbyte;
typedef short GLshort;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef unsigned int GLuint;
typedef float GLfloat;
typedef float GLclampf;
typedef int32_t GLfixed;
typedef int32_t GLclampx;
typedef char GLchar;
typedef intptr_t GLintptr;
typedef intptr_t GLsizeiptr;
typedef void GLvoid;

#define HWGL_EXPORT __attribute__((visibility("default")))
#define HWGL_HIDDEN __attribute__((visibility("hidden")))
#endif
