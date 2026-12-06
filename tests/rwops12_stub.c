// SPDX-License-Identifier: Apache-2.0
//
// Stands in for sdl12-compat behind src/sdl_rwops.c: SDL_RWFromFile and
// SDL_RWFromFP give an SDL12_RWops as sdl12-compat 1.2.76 builds it (its
// struct and RWops20to12, zeroed, the SDL2 stream last) over an SDL2 stream
// laid out by SDL2's own header. A file named "stub:memory" opens as a memory
// stream, as SDL2 opens files without stdio (Android's assets).

// SDL2's header declares the SDL2 functions under these names; the stub
// defines sdl12-compat's.
#define SDL_RWFromFile SDL20_RWFromFile
#define SDL_RWFromFP SDL20_RWFromFP
#include <SDL2/SDL_rwops.h>
#undef SDL_RWFromFile
#undef SDL_RWFromFP
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct SDL12_RWops {
    int (*seek)(struct SDL12_RWops *context, int offset, int whence);
    int (*read)(struct SDL12_RWops *context, void *ptr, int size, int maxnum);
    int (*write)(struct SDL12_RWops *context, const void *ptr, int size, int num);
    int (*close)(struct SDL12_RWops *context);
    Uint32 type;
    void *padding[8];
    SDL_RWops *rwops20;
} SDL12_RWops;

int stub_fail;                       // the next stream is not made

static SDL12_RWops *RWops20to12(SDL_RWops *rwops20)
{
    if (!rwops20)
        return NULL;
    SDL12_RWops *rwops12 = malloc(sizeof(*rwops12));
    if (!rwops12) {
        free(rwops20);
        return NULL;
    }
    memset(rwops12, 0, sizeof(*rwops12));
    rwops12->type = rwops20->type;
    rwops12->rwops20 = rwops20;
    return rwops12;
}

static SDL_RWops *stdio20(FILE *fp, int autoclose)
{
    if (!fp || stub_fail)
        return NULL;
    SDL_RWops *rw = calloc(1, sizeof(*rw));
    if (!rw)
        return NULL;
    rw->type = SDL_RWOPS_STDFILE;
    rw->hidden.stdio.autoclose = autoclose ? SDL_TRUE : SDL_FALSE;
    rw->hidden.stdio.fp = fp;
    return rw;
}

static char stub_mem[16] = "memory";

static SDL_RWops *memory20(void)
{
    SDL_RWops *rw = calloc(1, sizeof(*rw));
    if (!rw)
        return NULL;
    rw->type = SDL_RWOPS_MEMORY;
    rw->hidden.mem.base = (Uint8 *)stub_mem;
    rw->hidden.mem.here = (Uint8 *)stub_mem;
    rw->hidden.mem.stop = (Uint8 *)stub_mem + sizeof(stub_mem);
    return rw;
}

void *SDL_RWFromFile(const char *file, const char *mode);
void *SDL_RWFromFile(const char *file, const char *mode)
{
    if (stub_fail)
        return NULL;
    if (strcmp(file, "stub:memory") == 0)
        return RWops20to12(memory20());
    FILE *fp = fopen(file, mode);
    SDL12_RWops *rw = RWops20to12(stdio20(fp, 1));
    if (!rw && fp)
        fclose(fp);
    return rw;
}

void *SDL_RWFromFP(void *fp, int autoclose);
void *SDL_RWFromFP(void *fp, int autoclose)
{
    return RWops20to12(stdio20(fp, autoclose));
}

// what a title's SDL_FreeRW and close would release
void stub_free(void *p);
void stub_free(void *p)
{
    SDL12_RWops *rw = p;
    if (!rw)
        return;
    if (rw->rwops20->type == SDL_RWOPS_STDFILE && rw->rwops20->hidden.stdio.autoclose)
        fclose(rw->rwops20->hidden.stdio.fp);
    free(rw->rwops20);
    free(rw);
}
