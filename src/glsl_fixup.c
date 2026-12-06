// SPDX-License-Identifier: Apache-2.0
//
// glsl_fixup: see glsl_fixup.h.

#include "glsl_fixup.h"

#include <stdlib.h>
#include <string.h>

static int blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

static int ident(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Is the line at s[i..end) a #endif or #else? Then where its word ends.
static int directive_end(const char *s, size_t i, size_t end, size_t *after)
{
    while (i < end && blank(s[i]))
        i++;
    if (i >= end || s[i] != '#')
        return 0;
    i++;
    while (i < end && blank(s[i]))
        i++;
    size_t n;
    if (end - i >= 5 && memcmp(s + i, "endif", 5) == 0)
        n = 5;
    else if (end - i >= 4 && memcmp(s + i, "else", 4) == 0)
        n = 4;
    else
        return 0;
    if (i + n < end && ident(s[i + n]))
        return 0;                       // #endiffy, #elsewhere: not these
    *after = i + n;
    return 1;
}

// Where the extra text after the directive ends: at a comment, or the line's end.
static size_t extra_end(const char *s, size_t i, size_t end)
{
    for (; i < end; i++)
        if (i + 1 < end && (s[i] == '/' || s[i] == '*') && (s[i + 1] == '/' || s[i + 1] == '*'))
            return i;                   // "//", "/*", or "*/" closing a comment the line is in
    return end;
}

char *glsl_fixup(const char *src, size_t len)
{
    if (!src || len == (size_t)-1)      // no room for its NUL
        return NULL;
    char *out = NULL;
    for (size_t line = 0; line < len;) {
        const char *nl = memchr(src + line, '\n', len - line);
        const size_t end = nl ? (size_t)(nl - src) : len;
        size_t after, last = end;
        while (last > line && src[last - 1] == '\r')
            last--;
        const int continued = last > line && src[last - 1] == '\\';
        if (!continued && directive_end(src, line, end, &after)) {
            const size_t stop = extra_end(src, after, end);
            for (size_t i = after; i < stop; i++) {
                if (blank(src[i]))
                    continue;
                if (!out) {
                    out = malloc(len + 1);
                    if (!out)
                        return NULL;
                    memcpy(out, src, len);
                    out[len] = '\0';
                }
                out[i] = ' ';
            }
        }
        if (!nl)
            break;                      // the last line had no newline
        line = end + 1;
    }
    return out;
}
