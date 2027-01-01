// Stands in for sdl12-compat's SDL 1.2 SDL_GetMouseState in test_sdl_shim,
// which returns Uint8 where SDL2's returns Uint32: linked between the shim and
// the SDL2 stub, so the shim's RTLD_NEXT finds this one and its dlopen() of
// libSDL2-2.0.so.0 finds SDL2's. Same pointer as the SDL2 stub.

extern int stub_mouse_x, stub_mouse_y;
extern unsigned stub_mouse_buttons;

// sdl12-compat's GL function lookup: an address of its own for any name, so a
// test can tell it from a shim's
char stub_real_proc;
void *SDL_GL_GetProcAddress(const char *name)
{
    return name ? &stub_real_proc : (void *)0;
}

// sdl12-compat's GL library loading: how often it was asked
int stub_gl_loads;
int SDL_GL_LoadLibrary(const char *path)
{
    (void)path;
    stub_gl_loads++;
    return 0;
}

// sdl12-compat's cursor state: what the shim passed on, and how often
int stub_cursor_shown = 1, stub_cursor_calls;

int SDL_ShowCursor(int toggle)
{
    const int was = stub_cursor_shown;
    if (toggle >= 0)
        stub_cursor_shown = toggle;
    stub_cursor_calls++;
    return was;
}

unsigned char SDL_GetMouseState(int *x, int *y)
{
    if (x) *x = stub_mouse_x;
    if (y) *y = stub_mouse_y;
    return (unsigned char)stub_mouse_buttons;
}

// sdl12-compat's surfaces, enough of them for the screen the shim gives a
// software title a frame for: the public SDL 1.2 head, a format with its masks
// and a palette of 256 for 8 bits, as SDL 1.2 makes one. The structs carry the
// shim's tags: it calls several of these through pointers of its own types,
// which clang's -fsanitize=function checks.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct SDL_Color { uint8_t r, g, b, unused; };
struct SDL_Palette { int ncolors; struct SDL_Color *colors; };
struct SDL_PixelFormat {
    struct SDL_Palette *palette;
    uint8_t bits, bytes, rloss, gloss, bloss, aloss, rshift, gshift, bshift, ashift;
    uint32_t rmask, gmask, bmask, amask, colorkey;
    uint8_t alpha;
};
struct SDL_Surface {
    uint32_t flags;
    struct SDL_PixelFormat *format;
    int w, h;
    uint16_t pitch;
    void *pixels;
    int offset;
    void *hwdata;
    struct { int16_t x, y; uint16_t w, h; } clip_rect;
};

int stub_surfaces_made, stub_surfaces_freed, stub_create_fail;
int stub_quits, stub_subsystem_quits;
unsigned stub_quit_flags;

void SDL_Quit(void);
void SDL_Quit(void)
{
    stub_quits++;
}

void SDL_QuitSubSystem(unsigned flags);
void SDL_QuitSubSystem(unsigned flags)
{
    stub_subsystem_quits++;
    stub_quit_flags = flags;
}
int stub_flips, stub_updates, stub_swaps, stub_display_formats;
int stub_palette_flags = -1;                        // the flags of the last palette change
const struct SDL_PixelFormat *stub_converted_to;    // the format of the last conversion
uint32_t stub_converted_flags;
static struct SDL_Surface stub_screen;              // sdl12-compat's own screen
struct SDL_Surface *stub_video_surface = &stub_screen;

static uint8_t shift_of(uint32_t mask)
{
    uint8_t s = 0;
    while (mask && !(mask & 1u)) {
        mask >>= 1;
        s++;
    }
    return s;
}

struct SDL_Surface *SDL_CreateRGBSurface(uint32_t flags, int w, int h, int bpp, uint32_t r,
                                         uint32_t g, uint32_t b, uint32_t a)
{
    if (stub_create_fail)
        return NULL;
    struct SDL_Surface *s = calloc(1, sizeof(*s));
    struct SDL_PixelFormat *f = calloc(1, sizeof(*f));
    const int bytes = (bpp + 7) / 8;
    const int pitch = (w * bytes + 3) & ~3;
    void *pixels = calloc((size_t)pitch, (size_t)h);
    struct SDL_Palette *pal = bpp == 8 ? calloc(1, sizeof(*pal)) : NULL;
    struct SDL_Color *colors = bpp == 8 ? calloc(256, sizeof(*colors)) : NULL;
    if (!s || !f || !pixels || (bpp == 8 && (!pal || !colors))) {
        free(s); free(f); free(pixels); free(pal); free(colors);
        return NULL;
    }
    if (pal) {
        pal->ncolors = 256;
        pal->colors = colors;
    }
    *f = (struct SDL_PixelFormat){ pal, (uint8_t)bpp, (uint8_t)bytes, 0, 0, 0, 0, shift_of(r),
                                   shift_of(g), shift_of(b), shift_of(a), r, g, b, a, 0, 255 };
    s->flags = flags;
    s->format = f;
    s->w = w;
    s->h = h;
    s->pitch = (uint16_t)pitch;
    s->pixels = pixels;
    stub_surfaces_made++;
    return s;
}

void SDL_FreeSurface(struct SDL_Surface *s)
{
    if (!s || s == &stub_screen)
        return;
    if (s->format->palette)
        free(s->format->palette->colors);
    free(s->format->palette);
    free(s->format);
    free(s->pixels);
    free(s);
    stub_surfaces_freed++;
}

struct SDL_Surface *SDL_ConvertSurface(struct SDL_Surface *s, const struct SDL_PixelFormat *format,
                                       uint32_t flags)
{
    (void)s;
    stub_converted_to = format;
    stub_converted_flags = flags;
    return &stub_screen;
}

struct SDL_Surface *SDL_DisplayFormat(struct SDL_Surface *s)
{
    (void)s;
    stub_display_formats++;
    return &stub_screen;
}

struct SDL_Surface *SDL_GetVideoSurface(void) { return stub_video_surface; }

int SDL_Flip(struct SDL_Surface *s) { (void)s; stub_flips++; return 0; }

void SDL_UpdateRect(struct SDL_Surface *s, int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    (void)s; (void)x; (void)y; (void)w; (void)h;
    stub_updates++;
}

void SDL_UpdateRects(struct SDL_Surface *s, int n, void *rects)
{
    (void)s; (void)n; (void)rects;
    stub_updates++;
}

// The logical palette set as sdl12-compat sets it; the physical one is the
// screen's only, which this stub does not keep.
int SDL_SetPalette(struct SDL_Surface *s, int flags, const struct SDL_Color *colors, int first, int n)
{
    stub_palette_flags = flags;
    if (!s || !s->format || !s->format->palette || !(flags & 1))
        return 0;
    for (int i = 0; i < n && first + i < s->format->palette->ncolors; i++)
        s->format->palette->colors[first + i] = colors[i];
    return 1;
}

int SDL_SetColors(struct SDL_Surface *s, const struct SDL_Color *colors, int first, int n)
{
    return SDL_SetPalette(s, 3, colors, first, n);
}

void SDL_GL_SwapBuffers(void) { stub_swaps++; }
