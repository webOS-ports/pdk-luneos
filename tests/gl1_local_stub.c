// Stands in for the GLES 1 shim (our libGLES_CM.so) of a title that loads it
// through a library it dlopens without RTLD_GLOBAL, after its mode-set, as
// Xash3D's renderer does. test_sdl_shim loads it with RTLD_LOCAL, so the SDL
// shim's dlsym(RTLD_DEFAULT) does not see it. Built with soname libGLES_CM.so.

int stub_begin_calls, stub_begin_w, stub_begin_h, stub_begin_take = 1;
int stub_present_calls;
static int begun;               // as the shim, which maps nothing without a frame

int pdk_gl_begin(int w, int h);
int pdk_gl_begin(int w, int h)
{
    stub_begin_calls++;
    stub_begin_w = w;
    stub_begin_h = h;
    begun = stub_begin_take;
    return stub_begin_take;
}

void pdk_gl_present(void);
void pdk_gl_present(void) { stub_present_calls++; }

// a touch at three times the window point, unlike every other stand-in's
int pdk_gl_map_point(int wx, int wy, int *fx, int *fy);
int pdk_gl_map_point(int wx, int wy, int *fx, int *fy)
{
    if (!begun)
        return 0;
    *fx = wx * 3;
    *fy = wy * 3;
    return 1;
}

// a GL wrapper of the shim's
void glViewport(int x, int y, int w, int h);
void glViewport(int x, int y, int w, int h)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
}
