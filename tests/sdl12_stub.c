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
