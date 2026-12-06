// SPDX-License-Identifier: Apache-2.0
//
// glsl_fixup: GLSL ES sources the Palm GPUs' compilers took and Mesa's refuses.
//
// A C preprocessor ignores what follows #endif or #else on its line, and the
// Palm drivers did the same; Mesa's glcpp stops with "syntax error". N.O.V.A.
// 2's engine has "#endif]" in its texture shader, and ten of its shaders
// failed to compile, the menu's labels and panels among what they draw.

#ifndef GLSL_FIXUP_H
#define GLSL_FIXUP_H

#include <stddef.h>

// The source of len bytes with whatever follows #endif or #else on its line
// turned to spaces, up to a comment, which stays (as does a line continued
// with a backslash); lines and columns are kept. A new string (free it), or
// NULL when there is nothing to change or no memory: then pass on the source.
char *glsl_fixup(const char *src, size_t len);

#endif
