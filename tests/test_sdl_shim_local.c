// Host test for src/sdl_webos_shim.c loaded as KOReader's luajit loads it:
// with dlopen(RTLD_LOCAL), by a program that links SDL2 itself, so SDL2 is in
// the global scope and sdl12-compat (tests/sdl12_stub.c, the shim's own
// dependency here) is not. The shim's calls of sdl12-compat must still reach
// sdl12-compat, not SDL2's calls of the same names (tests/sdl2_stub.c counts
// any that do).
//
//   make test

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

extern int stub_sdl2_calls;               // SDL2's calls of sdl12-compat's names
int stub_ctx_here(void);
void stub_reset(void);

// libgles2frame's frame for the title's turned screen (found by the shim with
// dlsym, hence -rdynamic): taken, and each upload shown
int pdk_gl2_begin(int w, int h);
int pdk_gl2_begin(int w, int h) { (void)w; (void)h; return 1; }
void pdk_gl2_present(void);
void pdk_gl2_present(void) {}
int pdk_gl2_upload(const void *rgba, int w, int h);
int pdk_gl2_upload(const void *rgba, int w, int h) { (void)rgba; (void)w; (void)h; return stub_ctx_here(); }
int pdk_gl2_map_point(int wx, int wy, int *fx, int *fy);
int pdk_gl2_map_point(int wx, int wy, int *fx, int *fy) { *fx = wx; *fy = wy; return 1; }

typedef struct {
    void *palette;
    uint8_t bits, bytes;
    uint8_t loss[4], shift[4];
    uint32_t rmask, gmask, bmask;
} pixel_format;
typedef struct { uint32_t flags; pixel_format *format; int w, h; } surface;
// the shim's own type for its surfaces, which clang's -fsanitize=function
// checks a call through a pointer against (incomplete, as test_sdl_shim has it)
struct SDL_Surface;

static void *shim;

static void *sym(const char *name)
{
    void *p = shim ? dlsym(shim, name) : NULL;
    if (!p)
        printf("  no %s\n", name);
    return p;
}

static void *open_shim(void)
{
    char path[4096];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 64);
    if (n <= 0)
        return NULL;
    path[n] = '\0';
    char *slash = strrchr(path, '/');
    if (!slash)
        return NULL;
    snprintf(slash, sizeof(path) - (size_t)(slash - path), "/shimtest/local/libsdlshim.so");
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h)
        printf("  %s\n", dlerror());
    return h;
}

int main(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    unsetenv("PDK_DEVICES");
    unsetenv("PDK_ART_SCREEN");
    unsetenv("PDK_SW_NO_FRAME");
    shim = open_shim();
    CHECK(shim != NULL);
    struct SDL_Surface *(*set_mode)(int, int, int, uint32_t);
    struct SDL_Surface *(*display_format)(struct SDL_Surface *);
    void *(*gles_proc)(const char *);
    int (*gles_load)(const char *);
    void *p = sym("SDL_SetVideoMode");
    memcpy(&set_mode, &p, sizeof(p));
    p = sym("SDL_DisplayFormat");
    memcpy(&display_format, &p, sizeof(p));
    p = sym("SDL_GLES_GetProcAddress");
    memcpy(&gles_proc, &p, sizeof(p));
    p = sym("SDL_GLES_LoadLibrary");
    memcpy(&gles_load, &p, sizeof(p));
    int *freed = sym("stub_surfaces_freed"), *loads = sym("stub_gl_loads");
    const void *const *converted_to = sym("stub_converted_to");
    void *real_proc = sym("stub_real_proc");
    if (!set_mode || !display_format || !gles_proc || !gles_load || !freed || !loads || !converted_to
        || !real_proc) {
        printf("FAIL the shim and its sdl12-compat, loaded RTLD_LOCAL\n");
        return 1;
    }

    // KOReader's screen: its depth and masks, as SDL 1.2 has them
    surface *s = (surface *)set_mode(1024, 768, 16, 0x80000000u);
    CHECK(s && s->w == 1024 && s->h == 768);
    CHECK(s && s->format && s->format->bits == 16 && s->format->bytes == 2);
    CHECK(s && s->format && s->format->rmask == 0xF800 && s->format->gmask == 0x07E0
          && s->format->bmask == 0x001F);
    // converted to by sdl12-compat
    surface art = { 0, NULL, 4, 4 };
    CHECK(display_format((struct SDL_Surface *)&art) != NULL);
    CHECK(s && *converted_to == (const void *)s->format);
    // and let go by it once four later screens are kept
    const int was_freed = *freed;
    for (int i = 0; i < 4; i++) {
        s = (surface *)set_mode(800, 600, 32, 0);
        CHECK(s && s->format && s->format->bits == 32);
    }
    CHECK(*freed == was_freed);
    CHECK(set_mode(800, 600, 32, 0) != NULL);
    CHECK(*freed == was_freed + 1);
    // the GLES names are sdl12-compat's GL_ ones
    CHECK(gles_proc("eglGetDisplay") == real_proc);
    CHECK(gles_load(NULL) == 0 && *loads == 1);
    CHECK(stub_sdl2_calls == 0);

    printf("%s the shim's sdl12-compat calls reach it when it is loaded RTLD_LOCAL\n",
           failures ? "FAIL" : "ok  ");
    return failures ? 1 : 0;
}
