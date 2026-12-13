// Linked into libpdl: /proc/meminfo as a webOS device of the time showed it.
//
// Titles that read /proc/meminfo themselves keep the figures in 32-bit ints,
// in bytes: a Pre had 256 MB and a TouchPad 1 GB, so nothing overflowed.
// Marmalade's loader (EA's Worms) reads MemFree that way; on a Q25 with 12 GB,
// 2.9 GB of it free, that came out negative and the title quit with
// "Insufficient memory to start application. Not enough memory to begin
// loading s3e file."
//
// So fopen("/proc/meminfo") gives a copy in which MemTotal is the TouchPad's
// 1 GB and every other figure in kB is scaled by the same factor, then capped
// at that too (VmallocTotal is terabytes): the proportions stay, so free plus
// cached stays within the total, and each figure fits a signed 32-bit int in
// bytes. A device with no more than 1 GB gets the real
// file. PDK_REAL_MEMINFO=1 turns it off. Only fopen() and fopen64() are
// covered, which is how the titles seen so far read it.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MEMINFO_PATH   "/proc/meminfo"
#define MEMINFO_CAP_KB 1048576ULL   // 1 GB, a TouchPad's

// Where the real figures come from; the tests point it elsewhere.
static const char *meminfo_source = MEMINFO_PATH;

typedef FILE *(*fopen_fn)(const char *, const char *);

static fopen_fn next_fopen(const char *name)
{
    return (fopen_fn)dlsym(RTLD_NEXT, name);
}

static int real_meminfo_wanted(void)
{
    const char *v = getenv("PDK_REAL_MEMINFO");
    return v && *v && strcmp(v, "0") != 0;
}

// The value of a "Key:   123 kB" line in kB, or -1 when the line is not one.
static long long kb_value(const char *line, size_t *key_len)
{
    const char *colon = strchr(line, ':');
    if (!colon)
        return -1;
    unsigned long long v;
    char unit[4];
    if (sscanf(colon + 1, "%llu %3s", &v, unit) != 2 || strcmp(unit, "kB") != 0)
        return -1;
    *key_len = (size_t)(colon - line);
    return v > (unsigned long long)0x7fffffffffffffffLL ? 0x7fffffffffffffffLL : (long long)v;
}

// The scaled copy of the real file, as a stream positioned at its start, or
// NULL to give the caller the real file.
static FILE *scaled_meminfo(fopen_fn real_fopen)
{
    FILE *in = real_fopen(meminfo_source, "r");
    if (!in)
        return NULL;
    char text[16384];
    size_t len = fread(text, 1, sizeof(text) - 1, in);
    fclose(in);
    text[len] = '\0';

    unsigned long long total = 0;
    for (const char *line = text; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        size_t key_len;
        long long v = kb_value(line, &key_len);
        if (v >= 0 && key_len == 8 && !strncmp(line, "MemTotal", 8)) {
            total = (unsigned long long)v;
            break;
        }
    }
    if (total <= MEMINFO_CAP_KB)
        return NULL;

    FILE *out = tmpfile();
    if (!out)
        return NULL;
    for (const char *line = text; line && *line; ) {
        const char *end = strchr(line, '\n');
        size_t n = end ? (size_t)(end - line) : strlen(line);
        char one[512];
        snprintf(one, sizeof(one), "%.*s", (int)(n < sizeof(one) - 1 ? n : sizeof(one) - 1), line);
        size_t key_len;
        long long v = kb_value(one, &key_len);
        if (v < 0) {
            fprintf(out, "%s\n", one);
        } else {
            // v * cap / total, without overflowing for terabyte figures
            unsigned long long s = (unsigned long long)v / total * MEMINFO_CAP_KB +
                                   (unsigned long long)v % total * MEMINFO_CAP_KB / total;
            if (s > MEMINFO_CAP_KB)
                s = MEMINFO_CAP_KB;
            int pad = 15 - (int)key_len;
            fprintf(out, "%.*s:%*s%8llu kB\n", (int)key_len, one, pad > 0 ? pad : 1, "", s);
        }
        line = end ? end + 1 : NULL;
    }
    if (fflush(out) || fseek(out, 0, SEEK_SET)) {
        fclose(out);
        return NULL;
    }
    return out;
}

static FILE *open_with(const char *name, const char *path, const char *mode)
{
    fopen_fn real = next_fopen(name);
    if (!real)
        return NULL;
    if (path && mode && mode[0] == 'r' && !strchr(mode, '+') &&
        !strcmp(path, MEMINFO_PATH) && !real_meminfo_wanted()) {
        FILE *f = scaled_meminfo(real);
        if (f)
            return f;
    }
    return real(path, mode);
}

__attribute__((visibility("default"))) FILE *fopen(const char *path, const char *mode)
{
    return open_with("fopen", path, mode);
}

__attribute__((visibility("default"))) FILE *fopen64(const char *path, const char *mode)
{
    return open_with("fopen64", path, mode);
}
