// The messages between pdk-hybridd and a hybrid plugin's libpdl, over the
// stream socket the plugin inherits (PDL_HYBRID_FD). See docs/hybrid.md.
//
// A message is a list of strings. On the wire:
//
//   u32 size of the rest, u32 count, then count times (u32 length, bytes)
//
// all little-endian. Strings are not NUL-terminated on the wire; a string
// holding a NUL is refused when read, so every string read is a C string.

#ifndef PDK_HYBRID_WIRE_H
#define PDK_HYBRID_WIRE_H

#include <stddef.h>

#if defined(__GNUC__)
#define WIRE_API __attribute__((visibility("hidden")))
#else
#define WIRE_API
#endif

// The largest message either side sends or takes: a reply to JavaScript can
// be a whole document (BibleZ returns chapters), but not without limit.
#define WIRE_MAX_MESSAGE ((size_t)16 * 1024 * 1024)
#define WIRE_MAX_STRINGS 4096u

// Encode v[0..n) into a new buffer; *len set. NULL on a bad argument, a
// message over WIRE_MAX_MESSAGE or out of memory. free() the result.
WIRE_API unsigned char *wire_encode(const char *const *v, size_t n, size_t *len);

// Write all of v[0..n) as one message to a blocking fd, retrying on EINTR and
// short writes, without SIGPIPE. 0, or -1 with errno set.
WIRE_API int wire_send(int fd, const char *const *v, size_t n);

// Bytes read from a stream, as yet unparsed.
struct wire_reader {
    unsigned char *buf;
    size_t len, cap;
};

// Read what fd has (one read()) onto r. >0 bytes read, 0 at end of file,
// -1 with errno set (EAGAIN for a non-blocking fd with nothing yet).
WIRE_API int wire_fill(int fd, struct wire_reader *r);

// Append len bytes to r, as wire_fill would have. 0, or -1 out of memory.
WIRE_API int wire_feed(struct wire_reader *r, const void *data, size_t len);

// Take the first whole message off r: 1 with *v (n strings, each a C string,
// all in one allocation: free(*v)) and *n set; 0 when r does not hold a whole
// message yet; -1 when what r holds can never be one (too big, a NUL in a
// string, lengths that do not add up). After -1 the stream is not usable.
WIRE_API int wire_next(struct wire_reader *r, char ***v, size_t *n);

WIRE_API void wire_reader_free(struct wire_reader *r);

#endif
