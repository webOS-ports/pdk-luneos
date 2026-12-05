// Host test for the libraries in glfwd/ (src/gl_forward.c, src/egl_forward.c):
// a lookup on their handle, as apkenv and SDL2 make it, finds the frame's
// wrappers where there are some, the GL library's own functions otherwise,
// and the process's own eglCreateContext. Built twice: with an
// eglCreateContext of its own, as apkenv has (-DOWN_HOOK, -rdynamic, linked
// with libEGL), the library loaded locally as SDL2 loads it; and without,
// not linked with libEGL and the library loaded globally, first in the global
// scope, where its own eglCreateContext is the first found.
//
//   make test

#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// dlopen, saying why where it fails
static void *open_lib(const char *name, int flags)
{
    void *h = dlopen(name, flags);
    if (!h)
        printf("  dlopen %s: %s\n", name, dlerror());
    return h;
}

static void *sym(void *handle, const char *name)
{
    return handle ? dlsym(handle, name) : NULL;
}

#ifdef OWN_HOOK
// as apkenv's: records the first context, then goes on to libEGL
int hook_calls;
void *hook_first;
EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *attrs)
{
    EGLContext (*real)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    void *p = dlsym(RTLD_NEXT, "eglCreateContext");
    memcpy(&real, &p, sizeof(real));
    hook_calls++;
    EGLContext x = real ? real(d, c, share, attrs) : EGL_NO_CONTEXT;
    if (!hook_first) hook_first = x;
    return x;
}
#endif

static EGLDisplay made_on = EGL_NO_DISPLAY;

// a context made through the handle, as SDL2 makes it
static EGLContext context_through(void *egl)
{
    PFNEGLGETPROCADDRESSPROC proc = NULL;
    void *p = sym(egl, "eglGetProcAddress");
    memcpy(&proc, &p, sizeof(proc));
    if (!proc) return EGL_NO_CONTEXT;
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_display =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)proc("eglGetPlatformDisplayEXT");
    EGLBoolean (*init)(EGLDisplay, EGLint *, EGLint *);
    EGLBoolean (*choose)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    EGLBoolean (*bind_api)(EGLenum);
    EGLContext (*create)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    p = sym(egl, "eglInitialize"); memcpy(&init, &p, sizeof(init));
    p = sym(egl, "eglChooseConfig"); memcpy(&choose, &p, sizeof(choose));
    p = sym(egl, "eglBindAPI"); memcpy(&bind_api, &p, sizeof(bind_api));
    p = sym(egl, "eglCreateContext"); memcpy(&create, &p, sizeof(create));
    if (!get_display || !init || !choose || !bind_api || !create) return EGL_NO_CONTEXT;
    EGLDisplay d = get_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (d == EGL_NO_DISPLAY || !init(d, NULL, NULL)) return EGL_NO_CONTEXT;
    made_on = d;
    const EGLint want[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                            EGL_NONE };
    EGLConfig c;
    EGLint n = 0;
    if (!choose(d, want, &c, 1, &n) || n < 1) return EGL_NO_CONTEXT;
    (void)bind_api(EGL_OPENGL_ES_API);
    const EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    return create(d, c, EGL_NO_CONTEXT, es2);
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: %s libEGL_title.so glfwd/libGLESv2.so glfwd/libGLESv1_CM.so\n", argv[0]);
        return 2;
    }
    setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);

    // GLES 2: the frame's wrappers, the GL library's own functions otherwise
    void *fwd2 = open_lib(argv[2], RTLD_NOW | RTLD_LOCAL);
    Dl_info frame_at = { 0 };                   // linked in, by path: found by a symbol of its
    const int found = dladdr(dlsym(RTLD_DEFAULT, "pdk_gl2_begin"), &frame_at);
    void *frame = found ? open_lib(frame_at.dli_fname, RTLD_NOW | RTLD_NOLOAD) : NULL;
    void *gles2 = open_lib("libGLESv2.so.2", RTLD_NOW | RTLD_NOLOAD);
    CHECK(fwd2 && frame && gles2);
    CHECK(sym(fwd2, "glBindFramebuffer") && sym(fwd2, "glBindFramebuffer") == sym(frame, "glBindFramebuffer"));
    CHECK(sym(fwd2, "glGetIntegerv") && sym(fwd2, "glGetIntegerv") == sym(frame, "glGetIntegerv"));
    CHECK(sym(fwd2, "glDrawArrays") && sym(fwd2, "glDrawArrays") == sym(gles2, "glDrawArrays"));

    // GLES 1: the shim's, then the GL library's
    void *fwd1 = open_lib(argv[3], RTLD_NOW | RTLD_LOCAL);
    void *shim = open_lib("libGLES_CM.so", RTLD_NOW | RTLD_NOLOAD);
    void *gles1 = open_lib("libGLESv1_CM.so.1", RTLD_NOW | RTLD_NOLOAD);
    CHECK(fwd1 && shim && gles1);
    CHECK(sym(fwd1, "glBindFramebufferOES") && sym(fwd1, "glBindFramebufferOES") == sym(shim, "glBindFramebufferOES"));
    CHECK(sym(fwd1, "glViewport") && sym(fwd1, "glViewport") == sym(shim, "glViewport"));
    CHECK(sym(fwd1, "glOrthof") && sym(fwd1, "glOrthof") == sym(gles1, "glOrthof"));

    // EGL: libEGL's, but for eglCreateContext, which is the process's
#ifdef OWN_HOOK
    void *egl = open_lib(argv[1], RTLD_NOW | RTLD_LOCAL);
#else
    void *egl = open_lib(argv[1], RTLD_NOW | RTLD_GLOBAL);
#endif
    void *real_egl = open_lib("libEGL.so.1", RTLD_NOW | RTLD_NOLOAD);
    CHECK(egl && real_egl);
    CHECK(sym(egl, "eglInitialize") && sym(egl, "eglInitialize") == sym(real_egl, "eglInitialize"));
    CHECK(sym(egl, "eglCreateContext") && sym(egl, "eglCreateContext") != sym(real_egl, "eglCreateContext"));
    EGLContext x = context_through(egl);
    CHECK(x != EGL_NO_CONTEXT);
#ifdef OWN_HOOK
    CHECK(hook_calls == 1 && hook_first == x);
    const char *what = "a process with an eglCreateContext of its own";
#else
    // libEGL's, not this library's own again (which would go round for ever)
    CHECK(dlsym(RTLD_DEFAULT, "eglCreateContext") == sym(egl, "eglCreateContext"));
    const char *what = "a process without an eglCreateContext of its own";
#endif
    // all of Mesa's let go, so that a leak checker sees only what is left of ours
    EGLBoolean (*destroy)(EGLDisplay, EGLContext);
    EGLBoolean (*terminate)(EGLDisplay);
    EGLBoolean (*release)(void);
    void *p = sym(egl, "eglDestroyContext"); memcpy(&destroy, &p, sizeof(destroy));
    p = sym(egl, "eglTerminate"); memcpy(&terminate, &p, sizeof(terminate));
    p = sym(egl, "eglReleaseThread"); memcpy(&release, &p, sizeof(release));
    if (destroy && x != EGL_NO_CONTEXT) (void)destroy(made_on, x);
    if (terminate && made_on != EGL_NO_DISPLAY) (void)terminate(made_on);
    if (release) (void)release();
    printf("%s %s\n", failures ? "FAIL" : "ok  ", what);
    printf(failures ? "1 failed\n" : "all passed\n");
    return failures ? 1 : 0;
}
