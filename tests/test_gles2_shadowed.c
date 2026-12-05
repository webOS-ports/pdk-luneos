// Host test for src/gles2_frame.c behind another library's wrappers of GL
// entry points: the frame's own GL goes to libGLESv2, not to them. apkenv
// links our libGLES_CM and libGLESv2 both, the first loaded first, and the
// GLES 1 shim's glViewport scaled the frame's own present into a corner.
//
// Linked with libgles2frame, the wrapping stub, then libGLESv2 and libEGL; on
// Mesa's llvmpipe with a pbuffer as the card.
//
//   make test

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// the library's
int pdk_gl2_begin(int w, int h);
void pdk_gl2_present(void);
int pdk_gl2_upload(const void *rgba, int w, int h);
// the stub's
extern int shadow_viewports;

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
    if (!egl_up()) {
        printf("FAIL no GLES 2 context\n");
        return 1;
    }
    static unsigned char rgba[32][48][4];
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 48; x++) {
            rgba[y][x][0] = x < 24 ? 255 : 0;                 // left red, right blue
            rgba[y][x][2] = x < 24 ? 0 : 255;
        }
    CHECK(pdk_gl2_begin(48, 32) == 1);
    CHECK(pdk_gl2_upload(rgba, 48, 32) == 1);
    shadow_viewports = 0;
    pdk_gl2_present();
    CHECK(shadow_viewports == 0);
    // the whole card, turned: the frame's left at its top, its right at the
    // bottom, and its far side, which a halved viewport would leave out.
    // The card past the library's glBindFramebuffer, whose 0 is the frame.
    void *gles = dlopen("libGLESv2.so.2", RTLD_LAZY | RTLD_NOLOAD);
    void *sym = gles ? dlsym(gles, "glBindFramebuffer") : NULL;
    void (*bind)(GLenum, GLuint);
    memcpy(&bind, &sym, sizeof(bind));
    CHECK(bind != NULL);
    if (bind)
        bind(GL_FRAMEBUFFER, 0);
    unsigned char top[4] = { 0 }, bottom[4] = { 0 }, far[4] = { 0 };
    glReadPixels(32, 100, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, top);
    glReadPixels(32, 28, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bottom);
    glReadPixels(60, 100, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, far);
    CHECK(top[0] == 255 && top[2] == 0 && top[3] == 255);
    CHECK(bottom[0] == 0 && bottom[2] == 255 && bottom[3] == 255);
    CHECK(far[3] == 255 && (far[0] == 255 || far[2] == 255));
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglTerminate(dpy);
    eglReleaseThread();
    if (gles)
        dlclose(gles);
    printf("%s a frame behind another library's GL wrappers\n", failures ? "FAIL" : "ok  ");
    printf(failures ? "1 failed\n" : "all passed\n");
    return failures ? 1 : 0;
}
