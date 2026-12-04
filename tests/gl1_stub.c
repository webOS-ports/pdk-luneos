// Stands in for the GLES 1 shim of a title that links libGLES_CM but draws
// with GLES 2: its pdk_gl_begin declines. test_sdl_shim loads it into one
// child only, with RTLD_GLOBAL, where the SDL shim's dlsym finds it.
int stub_gl1_calls;
int pdk_gl_begin(int w, int h);
int pdk_gl_begin(int w, int h)
{
    (void)w;
    (void)h;
    stub_gl1_calls++;
    return 0;
}
