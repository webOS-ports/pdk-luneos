// SPDX-License-Identifier: Apache-2.0
//
// Linked into the SDL shim (libSDL-1.2.so.0): a stream from SDL_RWFromFile or
// SDL_RWFromFP carries its FILE where SDL 1.2 kept it.
//
// SDL 1.2's SDL_RWops ends in a union whose stdio member is { int autoclose;
// FILE *fp; }, and titles read it: Smart Office takes rw->hidden.stdio.fp for
// fileno() and fstat() on every document it opens. sdl12-compat keeps the same
// size and leaves that union zeroed (eight pointers of padding), with its SDL2
// stream after it, so the title called fileno(NULL) and crashed while it loaded
// its first document. Here the two fields are filled from the SDL2 stream
// underneath when that is a stdio one: the same FILE, so the title and SDL
// share one file position, as they did on webOS. Any other stream is left as
// sdl12-compat made it.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define RW20_STDFILE 2u                    // SDL_RWOPS_STDFILE

typedef void (*rw_fn)(void);

// SDL2's SDL_RWops, up to its stdio member (SDL_bool is an int)
struct rw20 {
    rw_fn size, seek, read, write, close;
    uint32_t type;
    union {
        struct { int autoclose; FILE *fp; } stdio;
    } hidden;
};

// sdl12-compat's SDL12_RWops, its padding seen as SDL 1.2's union
struct rw12 {
    rw_fn seek, read, write, close;
    uint32_t type;
    union {
        struct { int autoclose; FILE *fp; } stdio;
        void *padding[8];
    } hidden;
    struct rw20 *rwops20;
};

void *SDL_RWFromFile(const char *file, const char *mode);
void *SDL_RWFromFP(void *fp, int autoclose);

static void *next_sym(void **cache, const char *name)
{
    void *p = __atomic_load_n(cache, __ATOMIC_ACQUIRE);
    if (!p) {
        p = dlsym(RTLD_NEXT, name);
        if (p)
            __atomic_store_n(cache, p, __ATOMIC_RELEASE);
    }
    return p;
}

static void *expose_stdio(void *p)
{
    struct rw12 *rw = p;
    if (rw && rw->rwops20->type == RW20_STDFILE) {      // sdl12-compat makes none without one
        rw->hidden.stdio.autoclose = rw->rwops20->hidden.stdio.autoclose;
        rw->hidden.stdio.fp = rw->rwops20->hidden.stdio.fp;
    }
    return p;
}

void *SDL_RWFromFile(const char *file, const char *mode)
{
    static void *cache;
    void *p = next_sym(&cache, "SDL_RWFromFile");
    void *(*fn)(const char *, const char *);
    memcpy(&fn, &p, sizeof(fn));
    return fn ? expose_stdio(fn(file, mode)) : NULL;
}

void *SDL_RWFromFP(void *fp, int autoclose)
{
    static void *cache;
    void *p = next_sym(&cache, "SDL_RWFromFP");
    void *(*fn)(void *, int);
    memcpy(&fn, &p, sizeof(fn));
    return fn ? expose_stdio(fn(fp, autoclose)) : NULL;
}
