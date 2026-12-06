// See hybrid_wire.h.

#include "hybrid_wire.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static uint32_t get32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

unsigned char *wire_encode(const char *const *v, size_t n, size_t *len)
{
    if (!len || (n && !v) || n > WIRE_MAX_STRINGS)
        return NULL;
    size_t body = 4;                    // the count
    for (size_t i = 0; i < n; i++) {
        if (!v[i])
            return NULL;
        const size_t s = strlen(v[i]);
        // s first, so that WIRE_MAX_MESSAGE - 4 - s can not wrap
        if (s > WIRE_MAX_MESSAGE - 4 || body > WIRE_MAX_MESSAGE - 4 - s)
            return NULL;
        body += 4 + s;
    }
    unsigned char *out = malloc(4 + body);
    if (!out)
        return NULL;
    put32(out, (uint32_t)body);
    put32(out + 4, (uint32_t)n);
    size_t at = 8;
    for (size_t i = 0; i < n; i++) {
        const size_t s = strlen(v[i]);
        put32(out + at, (uint32_t)s);
        memcpy(out + at + 4, v[i], s);
        at += 4 + s;
    }
    *len = 4 + body;
    return out;
}

int wire_send(int fd, const char *const *v, size_t n)
{
    size_t len = 0;
    unsigned char *buf = wire_encode(v, n, &len);
    if (!buf) {
        errno = EINVAL;
        return -1;
    }
    size_t done = 0;
    while (done < len) {
        const ssize_t w = send(fd, buf + done, len - done, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            if (errno == ENOTSOCK) {        // a pipe in the tests
                const ssize_t p = write(fd, buf + done, len - done);
                if (p >= 0) {
                    done += (size_t)p;
                    continue;
                }
                if (errno == EINTR)
                    continue;
            }
            const int e = errno;
            free(buf);
            errno = e;
            return -1;
        }
        done += (size_t)w;
    }
    free(buf);
    return 0;
}

int wire_feed(struct wire_reader *r, const void *data, size_t len)
{
    if (!r || (len && !data))
        return -1;
    if (len > SIZE_MAX - r->len)
        return -1;
    if (r->len + len > r->cap) {
        size_t cap = r->cap ? r->cap : 4096;
        while (cap < r->len + len) {
            if (cap > SIZE_MAX / 2)
                return -1;
            cap *= 2;
        }
        unsigned char *b = realloc(r->buf, cap);
        if (!b)
            return -1;
        r->buf = b;
        r->cap = cap;
    }
    if (len)
        memcpy(r->buf + r->len, data, len);
    r->len += len;
    return 0;
}

int wire_fill(int fd, struct wire_reader *r)
{
    unsigned char tmp[16384];
    ssize_t got;
    do {
        got = read(fd, tmp, sizeof(tmp));
    } while (got < 0 && errno == EINTR);
    if (got <= 0)
        return (int)got;
    if (wire_feed(r, tmp, (size_t)got) != 0) {
        errno = ENOMEM;
        return -1;
    }
    return (int)got;
}

int wire_next(struct wire_reader *r, char ***v, size_t *n)
{
    if (!r || !v || !n)
        return -1;
    if (r->len < 4)
        return 0;
    const uint32_t body = get32(r->buf);
    if (body < 4 || body > WIRE_MAX_MESSAGE)
        return -1;
    if (r->len - 4 < body)
        return 0;
    const unsigned char *p = r->buf + 4;
    const uint32_t count = get32(p);
    if (count > WIRE_MAX_STRINGS || (size_t)count * 4 > body - 4)
        return -1;
    // check every length first, then copy into one block: pointers, then text
    size_t at = 4, text = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (body - at < 4)
            return -1;
        const uint32_t s = get32(p + at);
        at += 4;
        if (s > body - at || memchr(p + at, 0, s))
            return -1;
        at += s;
        text += (size_t)s + 1;
    }
    if (at != body)
        return -1;
    char **out = malloc(sizeof(char *) * ((size_t)count + 1) + text);
    if (!out)
        return -1;
    char *t = (char *)(out + count + 1);
    at = 4;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t s = get32(p + at);
        at += 4;
        memcpy(t, p + at, s);
        t[s] = '\0';
        out[i] = t;
        t += s + 1;
        at += s;
    }
    out[count] = NULL;
    const size_t used = 4 + (size_t)body;
    memmove(r->buf, r->buf + used, r->len - used);
    r->len -= used;
    *v = out;
    *n = count;
    return 1;
}

void wire_reader_free(struct wire_reader *r)
{
    if (!r)
        return;
    free(r->buf);
    r->buf = NULL;
    r->len = r->cap = 0;
}
