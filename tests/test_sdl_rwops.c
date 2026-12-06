// SPDX-License-Identifier: Apache-2.0
//
// src/sdl_rwops.c in front of a stub sdl12-compat: a title reading SDL 1.2's
// rw->hidden.stdio finds the stream's FILE, as Smart Office does.

#include <SDL/SDL_rwops.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern int stub_fail;
void stub_free(void *p);

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void from_file(const char *path)
{
    SDL_RWops *rw = SDL_RWFromFile(path, "rb");
    CHECK(rw != NULL);
    if (!rw)
        return;
    CHECK(rw->hidden.stdio.fp != NULL);
    CHECK(rw->hidden.stdio.autoclose == 1);
    struct stat a, b;
    if (rw->hidden.stdio.fp) {
        CHECK(fstat(fileno(rw->hidden.stdio.fp), &a) == 0);
        CHECK(stat(path, &b) == 0);
        CHECK(a.st_ino == b.st_ino && a.st_dev == b.st_dev);
        char c = 0;
        CHECK(fread(&c, 1, 1, rw->hidden.stdio.fp) == 1 && c == 0x7f);
    }
    stub_free(rw);
}

static void from_fp(const char *path)
{
    FILE *fp = fopen(path, "rb");
    CHECK(fp != NULL);
    if (!fp)
        return;
    SDL_RWops *rw = SDL_RWFromFP(fp, 0);
    CHECK(rw != NULL);
    if (rw) {
        CHECK(rw->hidden.stdio.fp == fp);
        CHECK(rw->hidden.stdio.autoclose == 0);
        stub_free(rw);
    }
    fclose(fp);
}

static void memory_left_alone(void)
{
    SDL_RWops *rw = SDL_RWFromFile("stub:memory", "rb");   // not a stdio stream
    CHECK(rw != NULL);
    if (!rw)
        return;
    static const char zero[sizeof(rw->hidden)];
    CHECK(memcmp(&rw->hidden, zero, sizeof(zero)) == 0);
    stub_free(rw);
}

static void none_made(const char *path)
{
    CHECK(SDL_RWFromFile("/nonexistent/rwops-test", "rb") == NULL);
    CHECK(SDL_RWFromFP(NULL, 1) == NULL);
    stub_fail = 1;
    CHECK(SDL_RWFromFile(path, "rb") == NULL);
    stub_fail = 0;
}

int main(int argc, char **argv)
{
    const char *path = argc > 0 ? argv[0] : "";    // this test, an ELF file: 0x7f 'E' 'L' 'F'
    from_file(path);
    from_fp(path);
    memory_left_alone();
    none_made(path);
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("test_sdl_rwops: all passed");
    return 0;
}
