// Stands in for sdl12-compat's SDL 1.2 SDL_GetMouseState in test_sdl_shim,
// which returns Uint8 where SDL2's returns Uint32: linked between the shim and
// the SDL2 stub, so the shim's RTLD_NEXT finds this one and its dlopen() of
// libSDL2-2.0.so.0 finds SDL2's. Same pointer as the SDL2 stub.

extern int stub_mouse_x, stub_mouse_y;
extern unsigned stub_mouse_buttons;

unsigned char SDL_GetMouseState(int *x, int *y)
{
    if (x) *x = stub_mouse_x;
    if (y) *y = stub_mouse_y;
    return (unsigned char)stub_mouse_buttons;
}
