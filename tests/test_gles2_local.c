// Host test for src/gles2_frame.c in a title that never links libGLESv2: one
// that draws into a software surface, whose GLES 2 is opened by SDL2 for
// itself, out of the global scope, where RTLD_NEXT does not look. The frame
// is still begun, filled from pixels and turned onto the card, on Mesa's
// llvmpipe with a pbuffer as the card.
//
// Linked with libgles2frame and libEGL only; libGLESv2 is dlopen()ed locally,
// as SDL2 opens it.
//
//   make test

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// the library's
int pdk_gl2_begin(int w, int h);
void pdk_gl2_present(void);
int pdk_gl2_upload(const void *rgba, int w, int h);
const unsigned char *glGetString(unsigned name);

#define CARD_W 64
#define CARD_H 128

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static EGLDisplay dpy = EGL_NO_DISPLAY;

static int egl_up(void)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_display =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (!get_display) return 0;
    EGLDisplay d = get_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (d == EGL_NO_DISPLAY || !eglInitialize(d, NULL, NULL)) return 0;
    dpy = d;
    const EGLint want[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                            EGL_NONE };
    EGLConfig c;
    EGLint n = 0;
    if (!eglChooseConfig(d, want, &c, 1, &n) || n < 1) return 0;
    const EGLint size[] = { EGL_WIDTH, CARD_W, EGL_HEIGHT, CARD_H, EGL_NONE };
    EGLSurface s = eglCreatePbufferSurface(d, c, size);
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, es2);
    return s != EGL_NO_SURFACE && x != EGL_NO_CONTEXT && eglMakeCurrent(d, s, s, x);
}

int main(void)
{
    setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
    CHECK(dlsym(RTLD_DEFAULT, "glReadPixels") == NULL);   // not in the global scope
    void *gles = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!gles || !egl_up()) {
        printf("FAIL no GLES 2 context\n");
        return 1;
    }
    void (*read_pixels)(int, int, int, int, unsigned, unsigned, void *);
    void *sym = dlsym(gles, "glReadPixels");
    memcpy(&read_pixels, &sym, sizeof(read_pixels));

    static unsigned char rgba[32][48][4];
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 48; x++) {
            rgba[y][x][0] = x < 24 ? 255 : 0;                 // left red, right blue
            rgba[y][x][2] = x < 24 ? 0 : 255;
        }
    CHECK(pdk_gl2_begin(48, 32) == 1);
    CHECK(pdk_gl2_upload(rgba, 48, 32) == 1);
    pdk_gl2_present();
    // the card, past the library's glBindFramebuffer, whose 0 is the frame
    void (*bind)(unsigned, unsigned);
    sym = dlsym(gles, "glBindFramebuffer");
    memcpy(&bind, &sym, sizeof(bind));
    bind(0x8D40 /* FRAMEBUFFER */, 0);
    // turned: the frame's left is at the card's top
    unsigned char top[4] = { 0 }, bottom[4] = { 0 };
    read_pixels(32, 100, 1, 1, 0x1908, 0x1401, top);      // RGBA, UNSIGNED_BYTE
    read_pixels(32, 28, 1, 1, 0x1908, 0x1401, bottom);
    CHECK(top[0] == 255 && top[2] == 0 && top[3] == 255);
    CHECK(bottom[0] == 0 && bottom[2] == 255 && bottom[3] == 255);
    // all of Mesa's let go, so that a leak checker sees only what is left of ours
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglTerminate(dpy);
    eglReleaseThread();
    dlclose(gles);
    // SDL unloads its libGLESv2 at a new mode; what the frame took from it
    // must still be there (PCSX ReARMed called glGetString into nothing)
    void *still = dlopen("libGLESv2.so.2", RTLD_LAZY | RTLD_NOLOAD);
    CHECK(still != NULL);
    if (still) dlclose(still);
    CHECK(glGetString(0x1F00 /* VENDOR */) == NULL);    // no context now: and no fault
    printf("%s a frame without libGLESv2 in the global scope\n", failures ? "FAIL" : "ok  ");
    printf(failures ? "1 failed\n" : "all passed\n");
    return failures ? 1 : 0;
}
