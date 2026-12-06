// SPDX-License-Identifier: Apache-2.0
//
// libEGL_title.so: libEGL as SDL2 opens it for a title that wraps EGL itself.
//
// SDL2 opens libEGL for itself and takes every EGL function with dlsym on that
// handle, so a function the title defines in front of libEGL is never called.
// On webOS the title's SDL called the process's EGL, and some titles counted
// on it: apkenv's eglCreateContext records the game's first context, which it
// then shares with each thread the game loads textures on. Never recorded,
// Cut the Rope's loader waited for a context for ever, on its loading bar.
//
// pdk-run points SDL2 here (SDL_VIDEO_EGL_DRIVER) for those titles. This
// library needs libEGL.so.1, so a lookup on its handle finds the real EGL,
// except for eglCreateContext: the process's, the title's own where it has
// one (which itself goes on to libEGL), libEGL's otherwise.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stddef.h>
#include <string.h>

typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef int EGLint;

typedef EGLContext (*create_context_fn)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);

// Where this library is loaded, to tell its own functions from others'.
static int here(const void *p)
{
    static const char anchor = 0;
    Dl_info mine, theirs;
    return dladdr(&anchor, &mine) && dladdr(p, &theirs) && mine.dli_fbase == theirs.dli_fbase;
}

static create_context_fn create_context(void)
{
    static create_context_fn fn;
    create_context_fn f = __atomic_load_n(&fn, __ATOMIC_ACQUIRE);
    if (f)
        return f;
    const void *p = dlsym(RTLD_DEFAULT, "eglCreateContext");
    if (!p || here(p))                  // in the global scope, this library is first
        p = dlsym(RTLD_NEXT, "eglCreateContext");
    if (!p)
        return NULL;
    memcpy(&f, &p, sizeof(f));
    __atomic_store_n(&fn, f, __ATOMIC_RELEASE);
    return f;
}

EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share, const EGLint *attrs);
EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share, const EGLint *attrs)
{
    const create_context_fn f = create_context();
    return f ? f(dpy, config, share, attrs) : NULL;
}
