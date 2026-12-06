// Stands in for a library that wraps GL entry points of libGLESv2's and comes
// before it in the global scope: our libGLES_CM, which a title linking both GL
// libraries (apkenv) loads first, and whose glViewport scales a viewport on
// framebuffer 0 to the title's mode. This one halves it, and counts.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <string.h>

int shadow_viewports;

void glViewport(int x, int y, int w, int h);
void glViewport(int x, int y, int w, int h)
{
    static void (*real)(int, int, int, int);
    if (!real) {
        void *sym = dlsym(RTLD_NEXT, "glViewport");
        memcpy(&real, &sym, sizeof(real));
    }
    shadow_viewports++;
    if (real)
        real(x, y, w / 2, h / 2);
}
