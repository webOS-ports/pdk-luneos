/* SPDX-License-Identifier: Apache-2.0 */
/* pdk-hwgl: makes a legacy title's GL calls on the device's GPU.
 *
 * libhwgl.so starts this 64-bit helper with its end of a socket as fd 3 and
 * sends it the title's EGL and GL calls (hwgl_proto.h). The helper makes them
 * through the system's libEGL and libGLES (libhybris over the Android driver
 * on halium devices). A window surface is a pbuffer here. At each swap the
 * helper copies it, on the GPU, into one of a few gralloc buffers the title
 * has handed to the compositor through android_wlegl (gpu_present), or where
 * that is not available reads it back into memory shared for wl_shm
 * (present).
 *
 * Trust: the only peer is the title that started this helper, as the same
 * user, over a socketpair nobody else holds. A title that sent malformed
 * calls could do no more here than in its own process, so the decoders keep
 * the reader in bounds (hwgl_rd_*) but leave sizes the GL implies (a
 * texture's bytes from its width, height and format) to the encoder, which
 * computes them with the same rules. */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <signal.h>
#include <ucontext.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "hwgl_types.h"
#include "hwgl_host.h"
#include "hwgl_proto.h"
#include "hwgl_gen_ops.h"

#define SOCK 3
#define MAXDIM 16384          /* the largest window side, as GL's textures */

static int debug_on;
static volatile uint32_t cur_op;
static volatile long long cur_call;

__attribute__((format(printf, 1, 2))) static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("pdk-hwgl: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* ------------------------------------------------------------ libraries */

static void *lib_egl, *lib_gles1, *lib_gles2;
static __eglMustCastToProperFunctionPointerType (*p_eglGetProcAddress)(const char *);

static void *need(void *lib, const char *name)
{
    void *p = dlsym(lib, name);
    if (!p) {
        logf_("%s is missing from the system EGL", name);
        exit(2);
    }
    return p;
}

static int cur_api;

int hwgl_host_api(void) { return cur_api; }

/* Whether a GL name carries an extension's suffix (glDrawTexiOES), as against
 * a core one (glBindFramebuffer). */
static int ext_name(const char *name)
{
    static const char *const sfx[] = { "OES", "EXT", "KHR", "IMG", "ARB", "AMD", "APPLE",
                                       "ARM", "NV", "QCOM", "ANGLE", "INTEL", "MESA", "ANDROID" };
    size_t n = strlen(name);
    for (size_t i = 0; i < sizeof sfx / sizeof *sfx; i++) {
        size_t k = strlen(sfx[i]);
        if (n > k && !strcmp(name + n - k, sfx[i]))
            return 1;
    }
    return 0;
}

void *hwgl_host_proc_api(const char *name, int api)
{
    void *first = api ? lib_gles2 : lib_gles1, *second = api ? lib_gles1 : lib_gles2;
    void *p = first ? dlsym(first, name) : NULL;
    /* A core function GLES 1 lacks (a GLES 2 one) is none under a GLES 1
     * context: through libhybris eglGetProcAddress and libGLESv2 give one
     * that jumps through the GLES 1 driver's empty slot for it. Mesa ignores
     * such a call, and so does the decoder when it has no function. */
    if (!p && !api && lib_gles1 && !ext_name(name))
        return NULL;
    if (!p && p_eglGetProcAddress)
        p = (void *)p_eglGetProcAddress(name);
    if (!p && second)
        p = dlsym(second, name);
    if (!p)
        logf_("no %s in the system GL", name);
    return p;
}

/* A call the system GL has no function for, under the current context's API:
 * nothing is done, as Mesa does, and outputs read zero. Said once a name. */
void hwgl_host_missing(const char *name)
{
    static const char *said[64];
    static unsigned nsaid;
    for (unsigned i = 0; i < nsaid; i++)
        if (said[i] == name)
            return;
    if (nsaid < 64)
        said[nsaid++] = name;
    logf_("%s under a GLES %d context: the system GL has none, ignored", name, cur_api ? 2 : 1);
}

#define E(name) static __typeof__(name) *p_##name
E(eglGetDisplay); E(eglInitialize); E(eglBindAPI); E(eglGetConfigs);
E(eglChooseConfig); E(eglGetConfigAttrib); E(eglCreateContext);
E(eglDestroyContext); E(eglCreatePbufferSurface); E(eglDestroySurface);
E(eglMakeCurrent); E(eglGetError); E(eglBindTexImage); E(eglReleaseTexImage);
#undef E
static EGLImageKHR (*p_eglCreateImageKHR)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer,
                                          const EGLint *);
static EGLBoolean (*p_eglDestroyImageKHR)(EGLDisplay, EGLImageKHR);

static void load_libs(void)
{
    const char *egl = getenv("PDK_HWGL_LIBEGL");
    lib_egl = dlopen(egl && *egl ? egl : "libEGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    if (!lib_egl) {
        logf_("cannot load the system EGL: %s", dlerror());
        exit(2);
    }
    lib_gles2 = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL);
    lib_gles1 = dlopen("libGLESv1_CM.so.1", RTLD_NOW | RTLD_GLOBAL);
    if (!lib_gles2 && !lib_gles1) {
        logf_("cannot load the system GLES: %s", dlerror());
        exit(2);
    }
#define L(name) p_##name = need(lib_egl, #name)
    L(eglGetDisplay); L(eglInitialize); L(eglBindAPI); L(eglGetConfigs);
    L(eglChooseConfig); L(eglGetConfigAttrib); L(eglCreateContext);
    L(eglDestroyContext); L(eglCreatePbufferSurface); L(eglDestroySurface);
    L(eglMakeCurrent); L(eglGetError); L(eglGetProcAddress);
    L(eglBindTexImage); L(eglReleaseTexImage);
#undef L
    /* extensions: may be missing */
    *(void **)&p_eglCreateImageKHR = (void *)p_eglGetProcAddress("eglCreateImageKHR");
    *(void **)&p_eglDestroyImageKHR = (void *)p_eglGetProcAddress("eglDestroyImageKHR");
}

/* ----------------------------------------------------------------- wire */

struct hwgl_rd {
    const uint8_t *p, *end;
    int bad;
};

static uint8_t *rbuf;
static size_t rcap, rlen;
static int fdq[16];
static int nfdq;

static uint8_t *wbuf;
static size_t wcap, wlen;

struct out { void *p; size_t n; int own; };   /* own: malloc'd, not in the arena */
static struct out outs[16];
static int nouts;
static uint8_t *arena;
static size_t arena_cap, arena_len;

uint32_t hwgl_rd32(struct hwgl_rd *r)
{
    uint32_t v = 0;
    if (r->end - r->p < 4) {
        r->bad = 1;
        return 0;
    }
    memcpy(&v, r->p, 4);
    r->p += 4;
    return v;
}

float hwgl_rdf(struct hwgl_rd *r)
{
    uint32_t u = hwgl_rd32(r);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

const void *hwgl_rd_blob(struct hwgl_rd *r, size_t *np)
{
    uint32_t n = hwgl_rd32(r);
    if (np)
        *np = 0;
    if (n == HWGL_NULL || r->bad)
        return NULL;
    size_t padded = ((size_t)n + 3) & ~(size_t)3;
    if ((size_t)(r->end - r->p) < padded) {
        r->bad = 1;
        return NULL;
    }
    const void *p = r->p;
    r->p += padded;
    if (np)
        *np = n;
    return p;
}

/* An EGL attribute list: whole pairs then EGL_NONE, or NULL for none. */
static const EGLint *rd_attribs(struct hwgl_rd *r)
{
    size_t n;
    const EGLint *a = hwgl_rd_blob(r, &n);
    if (!a)
        return NULL;
    size_t k = n / sizeof *a;
    if (n % sizeof *a || k % 2 != 1 || a[k - 1] != EGL_NONE) {
        r->bad = 1;
        return NULL;
    }
    for (size_t i = 0; i + 1 < k; i += 2)
        if (a[i] == EGL_NONE) {
            r->bad = 1;
            return NULL;
        }
    return a;
}

/* Output memory has 256 bytes to spare beyond what the title asked for, so a
 * driver that writes more values than compsize.c expects writes them here. */
void *hwgl_rd_out(struct hwgl_rd *r)
{
    uint32_t n = hwgl_rd32(r);
    if (n == HWGL_NULL || r->bad)
        return NULL;
    if (nouts == 16 || n > (64u << 20)) {
        r->bad = 1;
        return NULL;
    }
    size_t want = ((size_t)n + 256 + 15) & ~(size_t)15;
    void *p;
    int own = 0;
    if (arena_len + want <= arena_cap) {
        p = arena + arena_len;
        arena_len += want;
    } else if (!nouts) {
        size_t c = arena_cap ? arena_cap : 1 << 16;
        while (c < want)
            c *= 2;
        free(arena);
        arena = malloc(c);
        arena_cap = arena ? c : 0;
        if (!arena) {
            r->bad = 1;
            return NULL;
        }
        p = arena;
        arena_len = want;
    } else {
        /* earlier outputs of this call point into the arena: this one
         * gets a block of its own, freed when the call is done */
        p = malloc(want);
        if (!p) {
            r->bad = 1;
            return NULL;
        }
        own = 1;
    }
    memset(p, 0, want);
    outs[nouts].p = p;
    outs[nouts].n = n;
    outs[nouts].own = own;
    nouts++;
    return p;
}

int hwgl_rd_bad(const struct hwgl_rd *r) { return r->bad; }

int hwgl_host_fail(struct hwgl_rd *r, const char *what)
{
    logf_("bad or unsupported call: %s%s", what, r && r->bad ? " (message too short)" : "");
    return -2;
}

static void wput(const void *p, size_t n)
{
    if (wlen + n > wcap) {
        size_t c = wcap ? wcap : 1 << 16;
        while (c < wlen + n)
            c *= 2;
        uint8_t *b = realloc(wbuf, c);
        if (!b) {
            logf_("out of memory");
            exit(2);
        }
        wbuf = b;
        wcap = c;
    }
    memcpy(wbuf + wlen, p, n);
    wlen += n;
}

void hwgl_reply_begin(struct hwgl_rd *r)
{
    (void)r;
    uint32_t z = 0;
    wlen = 0;
    wput(&z, 4);
}

void hwgl_reply32(struct hwgl_rd *r, uint32_t v)
{
    (void)r;
    wput(&v, 4);
}

void hwgl_reply_blob(struct hwgl_rd *r, const void *p, size_t n)
{
    (void)r;
    static const uint8_t zero[4];
    uint32_t len = p ? (uint32_t)n : HWGL_NULL;
    wput(&len, 4);
    if (p) {
        wput(p, n);
        wput(zero, (4 - (n & 3)) & 3);
    }
}

void hwgl_reply_outs(struct hwgl_rd *r)
{
    (void)r;
    static const uint8_t zero[4];
    for (int i = 0; i < nouts; i++) {
        wput(outs[i].p, outs[i].n);
        wput(zero, (4 - (outs[i].n & 3)) & 3);
    }
}

void hwgl_reply_end(struct hwgl_rd *r)
{
    (void)r;
    uint32_t total = (uint32_t)wlen;
    memcpy(wbuf, &total, 4);
    const uint8_t *p = wbuf;
    size_t n = wlen;
    while (n) {
        ssize_t w = send(SOCK, p, n, MSG_NOSIGNAL);   /* the title gone: exit 1, logged */
        if (w < 0) {
            if (errno == EINTR)
                continue;
            logf_("write: %s", strerror(errno));
            exit(1);
        }
        p += w;
        n -= (size_t)w;
    }
}

static void reply_simple(uint32_t a, uint32_t b, int two)
{
    hwgl_reply_begin(NULL);
    hwgl_reply32(NULL, a);
    if (two)
        hwgl_reply32(NULL, b);
    hwgl_reply_end(NULL);
}

static int pop_fd(void)
{
    if (!nfdq)
        return -1;
    int fd = fdq[0];
    memmove(fdq, fdq + 1, (size_t)--nfdq * sizeof *fdq);
    return fd;
}

/* ------------------------------------------------------------------ EGL */

static EGLDisplay dpy;
#define MAXCFG 512
static EGLConfig cfgs[MAXCFG];
static EGLint ncfgs;
#define MAXOBJ 256
static EGLContext ctxs[MAXOBJ];
static int ctx_api[MAXOBJ];
static EGLImageKHR images[MAXOBJ];

#define MAXSLOTS 8

struct surf {
    EGLSurface s;
    EGLConfig cfg;
    int window;
    int w, h, slots;
    uint8_t *mem;
    size_t size;
    /* gralloc buffers, and the context that copies the pbuffer into them */
    int gpu;
    EGLContext pctx;
    EGLClientBuffer nb[MAXSLOTS];
    EGLImageKHR img[MAXSLOTS];
    GLuint rb[MAXSLOTS], fbo[MAXSLOTS];
    int stride[MAXSLOTS];
    EGLSyncKHR fence;  /* after the copy into the previous frame's buffer */
    int fence_slot;
};
static struct surf surfs[MAXOBJ];
static uint32_t cur_draw, cur_read, cur_ctx;

static uint32_t cfg_id(EGLConfig c)
{
    for (EGLint i = 0; i < ncfgs; i++)
        if (cfgs[i] == c)
            return (uint32_t)i + 1;
    return 0;
}

static EGLConfig cfg_of(uint32_t id) { return id && id <= (uint32_t)ncfgs ? cfgs[id - 1] : NULL; }

/* Ids go round, 1 to MAXOBJ - 1, rather than starting from the lowest free
 * one: an EGL handle a title freed does not come back for the next object.
 * Code that keeps something per context took a new context with the old
 * one's id for the old one: the frame shims bound the frame of a context
 * destroyed a moment before (PCSX ReARMed), as a driver's pointers, which do
 * not come back so soon, never let them. */
static uint32_t next_id(uint32_t *last, int (*used)(uint32_t))
{
    for (uint32_t k = 1; k < MAXOBJ; k++) {
        uint32_t i = (*last + k - 1) % (MAXOBJ - 1) + 1;
        if (!used(i)) {
            *last = i;
            return i;
        }
    }
    return 0;
}

static int surf_used(uint32_t i) { return surfs[i].s != NULL; }
static int ctx_used(uint32_t i) { return ctxs[i] != NULL; }
static int image_used(uint32_t i) { return images[i] != NULL; }

static uint32_t new_slot(int surf)
{
    static uint32_t last_surf, last_ctx;
    return surf ? next_id(&last_surf, surf_used) : next_id(&last_ctx, ctx_used);
}

static uint32_t new_image(void)
{
    static uint32_t last;
    return next_id(&last, image_used);
}

static void reply_configs(EGLBoolean ok, EGLConfig *list, EGLint n, uint32_t max)
{
    hwgl_reply_begin(NULL);
    hwgl_reply32(NULL, ok);
    uint32_t cnt = max ? ((uint32_t)n < max ? (uint32_t)n : max) : (uint32_t)n;
    hwgl_reply32(NULL, cnt);
    for (uint32_t i = 0; i < cnt; i++)
        hwgl_reply32(NULL, list ? cfg_id(list[i]) : 0);
    hwgl_reply_end(NULL);
}

static void (*p_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
static void (*p_glGetIntegerv)(GLenum, GLint *);
static void (*p_glPixelStorei)(GLenum, GLint);
static void (*p_glBindFramebuffer)(GLenum, GLuint);
static const GLubyte *(*p_glGetString)(GLenum);

/* The entry points of the current context's API. */
static void gl_procs(void)
{
    static struct {
        int done;
        void *rp, *gi, *ps, *bf, *gs;
    } t[2];
    int a = cur_api;
    if (!t[a].done) {
        t[a].done = 1;
        t[a].rp = hwgl_host_proc_api("glReadPixels", a);
        t[a].gi = hwgl_host_proc_api("glGetIntegerv", a);
        t[a].ps = hwgl_host_proc_api("glPixelStorei", a);
        t[a].gs = hwgl_host_proc_api("glGetString", a);
        t[a].bf = hwgl_host_proc_api(a ? "glBindFramebuffer" : "glBindFramebufferOES", a);
        if (!t[a].rp || !t[a].gi || !t[a].ps || !t[a].gs) {
            logf_("the system GL lacks glReadPixels, glGetIntegerv, glPixelStorei or glGetString");
            exit(2);
        }
    }
    p_glReadPixels = t[a].rp;
    p_glGetIntegerv = t[a].gi;
    p_glPixelStorei = t[a].ps;
    p_glGetString = t[a].gs;
    p_glBindFramebuffer = t[a].bf;
}

static int make_pbuffer(struct surf *s)
{
    EGLint a[] = { EGL_WIDTH, s->w, EGL_HEIGHT, s->h, EGL_NONE };
    s->s = p_eglCreatePbufferSurface(dpy, s->cfg, a);
    return s->s ? 0 : -1;
}

static int map_frames(struct surf *s, int fd)
{
    s->size = (size_t)s->w * (size_t)s->h * 4;
    if (fd < 0)
        return -1;
    /* a file shorter than the frames would end the helper with SIGBUS at
     * the first copy */
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < 0 || (size_t)st.st_size < s->size * (size_t)s->slots) {
        close(fd);
        return -1;
    }
    void *m = mmap(NULL, s->size * (size_t)s->slots, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED)
        return -1;
    s->mem = m;
    return 0;
}

static void unmap_frames(struct surf *s)
{
    if (s->mem)
        munmap(s->mem, s->size * (size_t)s->slots);
    s->mem = NULL;
}

/* ------------------------------------------------------ gralloc frames */

/* hybris's EGL_HYBRIS_native_buffer2 (hybris_nativebufferext.h) */
#define EGL_NATIVE_BUFFER_HYBRIS 0x3140
#define HAL_PIXEL_FORMAT_RGBX_8888 2
#define GRALLOC_USAGE_HW_TEXTURE 0x100
#define GRALLOC_USAGE_HW_RENDER 0x200

static struct {
    int tried, ok;
    EGLBoolean (*create)(EGLint, EGLint, EGLint, EGLint, EGLint *, EGLClientBuffer *);
    EGLBoolean (*release)(EGLClientBuffer);
    void (*info)(EGLClientBuffer, int *, int *);
    void (*serialize)(EGLClientBuffer, int *, int *);
    EGLImageKHR (*create_image)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *);
    EGLBoolean (*destroy_image)(EGLDisplay, EGLImageKHR);
    void (*gen_fb)(GLsizei, GLuint *), (*del_fb)(GLsizei, const GLuint *);
    void (*gen_rb)(GLsizei, GLuint *), (*del_rb)(GLsizei, const GLuint *);
    void (*bind_fb)(GLenum, GLuint), (*bind_rb)(GLenum, GLuint);
    void (*fb_rb)(GLenum, GLenum, GLenum, GLuint);
    GLenum (*status)(GLenum);
    void (*image_rb)(GLenum, void *);
    void (*blit)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
    void (*finish)(void), (*flush)(void);
    EGLSyncKHR (*create_sync)(EGLDisplay, EGLenum, const EGLint *);
    EGLint (*wait_sync)(EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR);
    EGLBoolean (*destroy_sync)(EGLDisplay, EGLSyncKHR);
    int sync;          /* PDK_HWGL_SYNC=1: wait for each copy at once */
} G;

#define GP(f, name, api) (*(void **)&G.f = (api) < 0 ? (void *)p_eglGetProcAddress(name) : hwgl_host_proc_api(name, api))

static int gpu_procs(void)
{
    if (G.tried)
        return G.ok;
    G.tried = 1;
    const char *e = getenv("PDK_HWGL_SHM");
    if (e && *e == '1')
        return 0;
    GP(create, "eglHybrisCreateNativeBuffer", -1);
    GP(release, "eglHybrisReleaseNativeBuffer", -1);
    GP(info, "eglHybrisGetNativeBufferInfo", -1);
    GP(serialize, "eglHybrisSerializeNativeBuffer", -1);
    GP(create_image, "eglCreateImageKHR", -1);
    GP(destroy_image, "eglDestroyImageKHR", -1);
    GP(gen_fb, "glGenFramebuffers", 1);
    GP(del_fb, "glDeleteFramebuffers", 1);
    GP(gen_rb, "glGenRenderbuffers", 1);
    GP(del_rb, "glDeleteRenderbuffers", 1);
    GP(bind_fb, "glBindFramebuffer", 1);
    GP(bind_rb, "glBindRenderbuffer", 1);
    GP(fb_rb, "glFramebufferRenderbuffer", 1);
    GP(status, "glCheckFramebufferStatus", 1);
    GP(image_rb, "glEGLImageTargetRenderbufferStorageOES", 1);
    GP(blit, "glBlitFramebuffer", 1);
    GP(finish, "glFinish", 1);
    GP(flush, "glFlush", 1);
    GP(create_sync, "eglCreateSyncKHR", -1);
    GP(wait_sync, "eglClientWaitSyncKHR", -1);
    GP(destroy_sync, "eglDestroySyncKHR", -1);
    const char *sy = getenv("PDK_HWGL_SYNC");
    G.sync = (sy && *sy == '1') || !G.create_sync || !G.wait_sync || !G.destroy_sync;
    G.ok = G.create && G.release && G.info && G.serialize && G.create_image &&
           G.destroy_image && G.gen_fb && G.del_fb && G.gen_rb && G.del_rb && G.bind_fb &&
           G.bind_rb && G.fb_rb && G.status && G.image_rb && G.blit && G.finish && G.flush;
    if (!G.ok)
        logf_("no gralloc frames here; frames go through memory");
    return G.ok;
}

/* The title's own binding, put back after the present context was used. */
static void restore_current(void)
{
    p_eglMakeCurrent(dpy, surfs[cur_draw].s, surfs[cur_read].s, ctxs[cur_ctx]);
}

static void gpu_free(struct surf *s)
{
    if (!s->gpu)
        return;
    if (s->fence) {
        G.wait_sync(dpy, s->fence, 0, EGL_FOREVER_KHR);
        G.destroy_sync(dpy, s->fence);
        s->fence = NULL;
    }
    if (s->pctx && s->s && p_eglMakeCurrent(dpy, s->s, s->s, s->pctx)) {
        G.del_fb(s->slots, s->fbo);
        G.del_rb(s->slots, s->rb);
        restore_current();
    }
    for (int i = 0; i < s->slots; i++) {
        if (s->img[i])
            G.destroy_image(dpy, s->img[i]);
        if (s->nb[i])
            G.release(s->nb[i]);
        s->img[i] = NULL;
        s->nb[i] = NULL;
        s->rb[i] = s->fbo[i] = 0;
    }
    s->gpu = 0;
}

/* SLOTS gralloc buffers of the window's size, each the colour attachment of
 * a framebuffer in the surface's present context: a GLES 3 context of the
 * window's config, so that glBlitFramebuffer can copy the pbuffer into it
 * without touching any of the title's GL state. */
static int gpu_alloc(struct surf *s)
{
    if (!gpu_procs() || !s->s)
        return 0;
    if (!s->pctx) {
        const EGLint a[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        s->pctx = p_eglCreateContext(dpy, s->cfg, EGL_NO_CONTEXT, a);
        if (!s->pctx) {
            logf_("no GLES 3 context for the window's config (0x%x)", p_eglGetError());
            return 0;
        }
    }
    s->gpu = 1;
    for (int i = 0; i < s->slots; i++) {
        EGLint stride = 0;
        if (!G.create(s->w, s->h, GRALLOC_USAGE_HW_RENDER | GRALLOC_USAGE_HW_TEXTURE,
                      HAL_PIXEL_FORMAT_RGBX_8888, &stride, &s->nb[i])) {
            logf_("gralloc: no %dx%d buffer", s->w, s->h);
            gpu_free(s);
            return 0;
        }
        s->stride[i] = stride;
        const EGLint ia[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
        s->img[i] = G.create_image(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_HYBRIS, s->nb[i], ia);
        if (!s->img[i]) {
            logf_("no EGLImage for a gralloc buffer (0x%x)", p_eglGetError());
            gpu_free(s);
            return 0;
        }
    }
    if (!p_eglMakeCurrent(dpy, s->s, s->s, s->pctx)) {
        logf_("cannot make the present context current (0x%x)", p_eglGetError());
        gpu_free(s);
        return 0;
    }
    G.gen_rb(s->slots, s->rb);
    G.gen_fb(s->slots, s->fbo);
    int ok = 1;
    for (int i = 0; i < s->slots; i++) {
        G.bind_rb(0x8D41, s->rb[i]);                              /* RENDERBUFFER */
        G.image_rb(0x8D41, s->img[i]);
        G.bind_fb(0x8D40, s->fbo[i]);                             /* FRAMEBUFFER */
        G.fb_rb(0x8D40, 0x8CE0, 0x8D41, s->rb[i]);                /* COLOR_ATTACHMENT0 */
        GLenum st = G.status(0x8D40);
        if (st != 0x8CD5) {                                       /* COMPLETE */
            logf_("gralloc framebuffer incomplete (0x%x)", st);
            ok = 0;
        }
    }
    G.bind_fb(0x8D40, 0);
    restore_current();
    if (!ok)
        gpu_free(s);
    else if (debug_on)
        logf_("%d gralloc frames of %dx%d, stride %d", s->slots, s->w, s->h, s->stride[0]);
    return ok;
}

static double t_blit;
static long n_blit;
static double now(void);

/* The pbuffer into gralloc buffer SLOT, upright: GL's rows run bottom up,
 * a gralloc buffer's top down.
 *
 * The compositor takes no fence through android_wlegl, so a buffer goes to
 * it only once the GPU has written it. Rather than wait for this frame, the
 * swap hands back the previous one, whose copy has had a whole frame to
 * finish: the title draws its next frame while the GPU completes this one.
 * Returns the slot ready for the compositor, -1 for none yet, -2 on error. */
static int gpu_present(struct surf *s, uint32_t slot)
{
    if (slot >= (uint32_t)s->slots)
        return -2;
    double t0 = debug_on ? now() : 0;
    if (!p_eglMakeCurrent(dpy, s->s, s->s, s->pctx))
        return -2;
    G.bind_fb(0x8CA8, 0);                                         /* READ_FRAMEBUFFER */
    G.bind_fb(0x8CA9, s->fbo[slot]);                              /* DRAW_FRAMEBUFFER */
    G.blit(0, 0, s->w, s->h, 0, s->h, s->w, 0, 0x4000, 0x2600);   /* COLOR, NEAREST */
    EGLSyncKHR f = G.sync ? NULL : G.create_sync(dpy, EGL_SYNC_FENCE_KHR, NULL);
    if (f)
        G.flush();
    else
        G.finish();
    restore_current();
    int ready = (int)slot;
    if (f) {
        ready = -1;
        if (s->fence) {
            G.wait_sync(dpy, s->fence, 0, EGL_FOREVER_KHR);
            G.destroy_sync(dpy, s->fence);
            ready = s->fence_slot;
        }
        s->fence = f;
        s->fence_slot = (int)slot;
    }
    if (debug_on) {
        t_blit += now() - t0;
        if (++n_blit % 120 == 0) {
            logf_("per frame: copy to gralloc %.1f ms", t_blit * 1000 / 120);
            t_blit = 0;
        }
    }
    return ready;
}

static void reply_gpu_buffers(struct surf *s)
{
    int fds[MAXSLOTS * 4], nfd = 0, ok = 1;
    hwgl_reply_begin(NULL);
    hwgl_reply32(NULL, 1);
    hwgl_reply32(NULL, (uint32_t)s->slots);
    for (int i = 0; i < s->slots; i++) {
        int ni = 0, nf = 0;
        G.info(s->nb[i], &ni, &nf);
        int ints[256], bfd[4];
        if (ni < 0 || ni > 256 || nf < 0 || nf > 4 || nfd + nf > (int)(sizeof fds / sizeof *fds)) {
            ok = 0;
            break;
        }
        G.serialize(s->nb[i], ints, bfd);
        uint32_t hdr[7] = { (uint32_t)s->w, (uint32_t)s->h, (uint32_t)s->stride[i],
                            HAL_PIXEL_FORMAT_RGBX_8888,
                            GRALLOC_USAGE_HW_RENDER | GRALLOC_USAGE_HW_TEXTURE,
                            (uint32_t)ni, (uint32_t)nf };
        for (int k = 0; k < 7; k++)
            hwgl_reply32(NULL, hdr[k]);
        for (int k = 0; k < ni; k++)
            hwgl_reply32(NULL, (uint32_t)ints[k]);
        for (int k = 0; k < nf; k++)
            fds[nfd++] = bfd[k];
    }
    if (!ok) {
        logf_("a gralloc handle too large to send");
        hwgl_reply_begin(NULL);
        hwgl_reply32(NULL, 0);
        hwgl_reply_end(NULL);
        gpu_free(s);
        return;
    }
    hwgl_reply_end(NULL);
    char byte = 0, cbuf[CMSG_SPACE(sizeof fds)];
    struct iovec iov = { &byte, 1 };
    struct msghdr m = { 0 };
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    if (nfd) {
        memset(cbuf, 0, sizeof cbuf);
        m.msg_control = cbuf;
        m.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)nfd);
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfd);
        memcpy(CMSG_DATA(c), fds, sizeof(int) * (size_t)nfd);
    }
    ssize_t w;
    do
        w = sendmsg(SOCK, &m, MSG_NOSIGNAL);
    while (w < 0 && errno == EINTR);
    if (w != 1) {
        logf_("sendmsg: %s", strerror(errno));
        exit(1);
    }
}

static uint8_t *readback;
static size_t readback_cap;
static int no_read = -1;
static double t_read, t_conv;
static long n_present;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* The pbuffer as the compositor wants it: rows top first, XRGB. Returns
 * the slot ready for the compositor, as gpu_present does. */
static int present(struct surf *s, uint32_t slot)
{
    if (s->gpu)
        return gpu_present(s, slot);
    if (!s->mem || slot >= (uint32_t)s->slots)
        return -2;
    if (no_read < 0) {
        const char *e = getenv("PDK_HWGL_NOREAD");
        no_read = e && *e == '1';
    }
    if (no_read)
        return (int)slot;
    double t0 = now();
    gl_procs();
    size_t row = (size_t)s->w * 4;
    if (s->size > readback_cap) {
        free(readback);
        readback = malloc(s->size);
        readback_cap = readback ? s->size : 0;
        if (!readback)
            return -2;
    }
    GLint fb = 0, align = 4;
    p_glGetIntegerv(0x8CA6, &fb);          /* FRAMEBUFFER_BINDING */
    p_glGetIntegerv(0x0D05, &align);       /* PACK_ALIGNMENT */
    if (fb && p_glBindFramebuffer)
        p_glBindFramebuffer(0x8D40, 0);
    if (align != 4)
        p_glPixelStorei(0x0D05, 4);
    p_glReadPixels(0, 0, s->w, s->h, 0x1908, 0x1401, readback);  /* RGBA, UNSIGNED_BYTE */
    if (align != 4)
        p_glPixelStorei(0x0D05, align);
    if (fb && p_glBindFramebuffer)
        p_glBindFramebuffer(0x8D40, (GLuint)fb);
    double t1 = now();
    uint8_t *dst = s->mem + s->size * slot;
    for (int y = 0; y < s->h; y++) {
        const uint8_t *src = readback + (size_t)(s->h - 1 - y) * row;
        uint32_t *d = (uint32_t *)(dst + (size_t)y * row);
        for (int x = 0; x < s->w; x++) {
            const uint8_t *px = src + 4 * x;
            d[x] = 0xff000000u | (uint32_t)px[0] << 16 | (uint32_t)px[1] << 8 | px[2];
        }
    }
    t_read += t1 - t0;
    t_conv += now() - t1;
    if (debug_on && ++n_present % 120 == 0) {
        logf_("per frame: glReadPixels %.1f ms, turning upright %.1f ms",
              t_read * 1000 / 120, t_conv * 1000 / 120);
        t_read = t_conv = 0;
    }
    return (int)slot;
}

/* ------------------------------------------------------------ client arrays */

/* Fixed-function arrays, then 16 attributes, then texture units 1..7. */
#define ASLOTS (HWGL_A_ATTRIB + 16 + 8)
static uint8_t *abuf[ASLOTS];
static size_t acap[ASLOTS];

/* The last arrays set up and draws made, printed if the driver crashes. */
static struct trace {
    uint32_t kind, index, size, type, stride, buffer, first, count;
    size_t n;
    const void *ptr;
} trace[16];
static unsigned ntrace;

static void trace_add(uint32_t kind, uint32_t index, uint32_t size, uint32_t type,
                      uint32_t stride, uint32_t buffer, uint32_t first, size_t n, const void *ptr)
{
    struct trace *t = &trace[ntrace++ % 16];
    t->kind = kind; t->index = index; t->size = size; t->type = type; t->stride = stride;
    t->buffer = buffer; t->first = first; t->n = n; t->ptr = ptr; t->count = 0;
}

static void trace_dump(void)
{
    char b[200];
    for (unsigned i = ntrace > 16 ? ntrace - 16 : 0; i < ntrace; i++) {
        const struct trace *t = &trace[i % 16];
        int n = t->kind >= 100
            ? snprintf(b, sizeof b, "  draw mode 0x%x count %u type 0x%x indices %s%p\n",
                       t->index, t->count, t->type, t->kind == 101 ? "at offset " : "", t->ptr)
            : snprintf(b, sizeof b, "  array kind %u index %u size %u type 0x%x stride %u buffer %u "
                       "first %u bytes %zu base %p\n", t->kind, t->index, t->size, t->type,
                       t->stride, t->buffer, t->first, t->n, t->ptr);
        if (n > 0 && write(2, b, (size_t)n < sizeof b ? (size_t)n : sizeof b - 1) < 0) { }
    }
}

static void op_array(struct hwgl_rd *r)
{
    static void (*vp)(GLint, GLenum, GLsizei, const void *), (*cp)(GLint, GLenum, GLsizei, const void *),
        (*np)(GLenum, GLsizei, const void *), (*tp)(GLint, GLenum, GLsizei, const void *),
        (*pp)(GLenum, GLsizei, const void *), (*mp)(GLint, GLenum, GLsizei, const void *),
        (*wp)(GLint, GLenum, GLsizei, const void *),
        (*ap)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *),
        (*cat)(GLenum), (*bbs[2])(GLenum, GLuint);
    static int init;
    if (!init) {
        init = 1;
        gl_procs();
        vp = hwgl_host_proc_api("glVertexPointer", 0);
        cp = hwgl_host_proc_api("glColorPointer", 0);
        np = hwgl_host_proc_api("glNormalPointer", 0);
        tp = hwgl_host_proc_api("glTexCoordPointer", 0);
        pp = lib_gles1 ? dlsym(lib_gles1, "glPointSizePointerOES") : NULL;
        mp = lib_gles1 ? dlsym(lib_gles1, "glMatrixIndexPointerOES") : NULL;
        wp = lib_gles1 ? dlsym(lib_gles1, "glWeightPointerOES") : NULL;
        ap = hwgl_host_proc_api("glVertexAttribPointer", 1);
        cat = hwgl_host_proc_api("glClientActiveTexture", 0);
    }
    if (!bbs[cur_api])
        bbs[cur_api] = hwgl_host_proc_api("glBindBuffer", cur_api);
    void (*bb)(GLenum, GLuint) = bbs[cur_api];
    uint32_t kind = hwgl_rd32(r), index = hwgl_rd32(r);
    GLint size = (GLint)hwgl_rd32(r);
    GLenum type = hwgl_rd32(r);
    GLsizei stride = (GLsizei)hwgl_rd32(r);
    GLboolean norm = (GLboolean)hwgl_rd32(r);
    GLuint buffer = hwgl_rd32(r);
    uint32_t mode = hwgl_rd32(r);
    const uint8_t *ptr;
    if (mode == 0) {
        ptr = (const uint8_t *)(uintptr_t)hwgl_rd32(r);
    } else {
        uint32_t first = hwgl_rd32(r);
        size_t n;
        const void *data = hwgl_rd_blob(r, &n);
        if (r->bad || kind > HWGL_A_ATTRIB || index >= 16)
            return;
        size_t slot = kind == HWGL_A_ATTRIB ? HWGL_A_ATTRIB + index
                    : kind == HWGL_A_TEXCOORD && index ? HWGL_A_ATTRIB + 16 + (index & 7)
                    : kind;
        /* Slack on both sides: Mali's vertex fetch reads a little outside
         * the range the indices name (seen 32 bytes before the first
         * vertex), which must not run off the allocation. */
        enum { SLACK = 4096 };
        if (n + 2 * SLACK > acap[slot]) {
            free(abuf[slot]);
            abuf[slot] = malloc(n + 2 * SLACK);
            acap[slot] = abuf[slot] ? n + 2 * SLACK : 0;
        }
        if (!abuf[slot]) {
            r->bad = 1;
            return;
        }
        uint8_t *dst = abuf[slot] + SLACK;
        if (n)
            memcpy(dst, data, n);
        size_t esz = (size_t)size * (type == 0x1400 || type == 0x1401 ? 1 : type == 0x1402 || type == 0x1403 || type == 0x8D61 ? 2 : 4);
        if (kind == HWGL_A_NORMAL)
            esz = 3 * (type == 0x1400 ? 1 : type == 0x1402 ? 2 : 4);
        size_t st = stride ? (size_t)stride : esz;
        /* The driver reads vertex i at ptr + i * stride. */
        ptr = (const uint8_t *)((uintptr_t)dst - (uintptr_t)first * st);
        trace_add(kind, index, (uint32_t)size, type, (uint32_t)stride, buffer, first, n, dst);
    }
    if (r->bad)
        return;
    /* GLES 1 has only the fixed-function arrays and GLES 2 only generic
     * attributes: the other kind under a context is ignored, as Mesa does,
     * rather than called through libhybris's empty slot for it. */
    if ((kind == HWGL_A_ATTRIB) != (cur_api == 1)) {
        hwgl_host_missing(kind == HWGL_A_ATTRIB ? "glVertexAttribPointer" : "glVertexPointer and the like");
        return;
    }
    GLint was_buf = 0;
    p_glGetIntegerv(0x8894, &was_buf);     /* ARRAY_BUFFER_BINDING */
    if ((GLuint)was_buf != buffer && bb)
        bb(0x8892, buffer);
    switch (kind) {
    case HWGL_A_VERTEX: if (vp) vp(size, type, stride, ptr); break;
    case HWGL_A_COLOR: if (cp) cp(size, type, stride, ptr); break;
    case HWGL_A_NORMAL: if (np) np(type, stride, ptr); break;
    case HWGL_A_TEXCOORD: {
        GLint was = 0x84C0;
        p_glGetIntegerv(0x84E1, &was);     /* CLIENT_ACTIVE_TEXTURE */
        if ((GLuint)was != 0x84C0 + index && cat)
            cat(0x84C0 + index);
        if (tp)
            tp(size, type, stride, ptr);
        if ((GLuint)was != 0x84C0 + index && cat)
            cat((GLenum)was);
        break;
    }
    case HWGL_A_POINTSIZE: if (pp) pp(type, stride, ptr); break;
    case HWGL_A_MATRIXINDEX: if (mp) mp(size, type, stride, ptr); break;
    case HWGL_A_WEIGHT: if (wp) wp(size, type, stride, ptr); break;
    case HWGL_A_ATTRIB: if (ap) ap(index, size, type, norm, stride, ptr); break;
    }
    if ((GLuint)was_buf != buffer && bb)
        bb(0x8892, (GLuint)was_buf);
}

/* ------------------------------------------------------------ dispatch */

static void outs_done(void)
{
    for (int i = 0; i < nouts; i++)
        if (outs[i].own)
            free(outs[i].p);
    nouts = 0;
    arena_len = 0;
}

static int dispatch(uint32_t op, struct hwgl_rd *r)
{
    outs_done();
    if (op < HWGL_OP_GEN_COUNT)
        return hwgl_host_dispatch_gen(op, r);

    switch (op) {
    case HWGL_OP_E_INIT: {
        EGLint maj = 0, min = 0;
        dpy = p_eglGetDisplay(EGL_DEFAULT_DISPLAY);
        EGLBoolean ok = dpy && p_eglInitialize(dpy, &maj, &min);
        if (ok) {
            p_eglBindAPI(EGL_OPENGL_ES_API);
            p_eglGetConfigs(dpy, cfgs, MAXCFG, &ncfgs);
        } else {
            logf_("eglInitialize failed: 0x%x", p_eglGetError());
        }
        if (debug_on)
            logf_("EGL %d.%d, %d configs", maj, min, ncfgs);
        hwgl_reply_begin(r);
        hwgl_reply32(r, ok);
        hwgl_reply32(r, (uint32_t)maj);
        hwgl_reply32(r, (uint32_t)min);
        hwgl_reply_end(r);
        return 0;
    }
    case HWGL_OP_E_CHOOSE_CONFIG: {
        const EGLint *a = rd_attribs(r);
        uint32_t max = hwgl_rd32(r);
        if (r->bad || !a)
            return hwgl_host_fail(r, "eglChooseConfig");
        EGLConfig list[MAXCFG];
        EGLint got = 0;
        EGLBoolean ok = p_eglChooseConfig(dpy, a, list, MAXCFG, &got);
        reply_configs(ok, list, got, max);
        return 0;
    }
    case HWGL_OP_E_GET_CONFIGS: {
        uint32_t max = hwgl_rd32(r);
        reply_configs(EGL_TRUE, cfgs, ncfgs, max);
        return 0;
    }
    case HWGL_OP_E_CONFIG_ATTRIB: {
        EGLConfig c = cfg_of(hwgl_rd32(r));
        EGLint attr = (EGLint)hwgl_rd32(r), v = 0;
        EGLBoolean ok = c && p_eglGetConfigAttrib(dpy, c, attr, &v);
        reply_simple(ok, (uint32_t)v, 1);
        return 0;
    }
    case HWGL_OP_E_CREATE_CONTEXT: {
        EGLConfig c = cfg_of(hwgl_rd32(r));
        uint32_t share = hwgl_rd32(r);
        const EGLint *a = rd_attribs(r);
        if (r->bad)
            return hwgl_host_fail(r, "eglCreateContext");
        uint32_t id = new_slot(0);
        EGLContext ctx = EGL_NO_CONTEXT;
        if (id)
            ctx = p_eglCreateContext(dpy, c, share < MAXOBJ ? ctxs[share] : EGL_NO_CONTEXT, a);
        if (ctx) {
            ctxs[id] = ctx;
            ctx_api[id] = 0;
            for (const EGLint *q = a; q && *q != EGL_NONE; q += 2)
                if (q[0] == EGL_CONTEXT_CLIENT_VERSION)   /* = EGL_CONTEXT_MAJOR_VERSION */
                    ctx_api[id] = q[1] >= 2;
        }
        reply_simple(ctx ? id : 0, ctx ? 0 : (uint32_t)p_eglGetError(), 1);
        return 0;
    }
    case HWGL_OP_E_DESTROY_CONTEXT: {
        uint32_t id = hwgl_rd32(r);
        EGLBoolean ok = id && id < MAXOBJ && ctxs[id] && p_eglDestroyContext(dpy, ctxs[id]);
        if (ok)
            ctxs[id] = NULL;
        reply_simple(ok, 0, 0);
        return 0;
    }
    case HWGL_OP_E_CREATE_PBUFFER: {
        EGLConfig c = cfg_of(hwgl_rd32(r));
        const EGLint *a = rd_attribs(r);
        if (r->bad)
            return hwgl_host_fail(r, "eglCreatePbufferSurface");
        uint32_t id = new_slot(1);
        EGLSurface s = EGL_NO_SURFACE;
        if (id)
            s = p_eglCreatePbufferSurface(dpy, c, a);
        if (s) {
            memset(&surfs[id], 0, sizeof surfs[id]);
            surfs[id].s = s;
            surfs[id].cfg = c;
        }
        reply_simple(s ? id : 0, s ? 0 : (uint32_t)p_eglGetError(), 1);
        return 0;
    }
    case HWGL_OP_E_CREATE_WINDOW: {
        EGLConfig c = cfg_of(hwgl_rd32(r));
        int w = (int)hwgl_rd32(r), h = (int)hwgl_rd32(r), slots = (int)hwgl_rd32(r);
        int fd = pop_fd();
        uint32_t id = new_slot(1);
        struct surf *s = id ? &surfs[id] : NULL;
        uint32_t err = 0;
        if (r->bad || !s || !c || w <= 0 || h <= 0 || w > MAXDIM || h > MAXDIM ||
            slots <= 0 || slots > MAXSLOTS) {
            if (fd >= 0)
                close(fd);
            reply_simple(0, EGL_BAD_PARAMETER, 1);
            return 0;
        }
        memset(s, 0, sizeof *s);
        s->cfg = c;
        s->window = 1;
        s->w = w;
        s->h = h;
        s->slots = slots;
        if (fd >= 0 && map_frames(s, fd) < 0) {
            err = EGL_BAD_ALLOC;
        } else if (make_pbuffer(s) < 0) {
            err = (uint32_t)p_eglGetError();
            unmap_frames(s);
            s->s = NULL;
        }
        if (debug_on)
            logf_("window %u: %dx%d pbuffer %s", id, w, h, err ? "failed" : "made");
        reply_simple(err ? 0 : id, err, 1);
        return 0;
    }
    case HWGL_OP_E_RESIZE_WINDOW: {
        uint32_t id = hwgl_rd32(r);
        int w = (int)hwgl_rd32(r), h = (int)hwgl_rd32(r), slots = (int)hwgl_rd32(r);
        int fd = pop_fd();
        struct surf *s = id && id < MAXOBJ && surfs[id].window ? &surfs[id] : NULL;
        int ok = 0;
        if (s && w > 0 && h > 0 && w <= MAXDIM && h <= MAXDIM && slots > 0 && slots <= MAXSLOTS) {
            gpu_free(s);
            unmap_frames(s);
            EGLSurface old = s->s;
            s->w = w;
            s->h = h;
            s->slots = slots;
            if ((fd < 0 || map_frames(s, fd) == 0) && make_pbuffer(s) == 0) {
                ok = 1;
                if (cur_draw == id || cur_read == id)
                    p_eglMakeCurrent(dpy, surfs[cur_draw].s, surfs[cur_read].s, ctxs[cur_ctx]);
                p_eglDestroySurface(dpy, old);
            }
        } else if (fd >= 0) {
            close(fd);
        }
        reply_simple(ok, 0, 0);
        return 0;
    }
    case HWGL_OP_E_DESTROY_SURFACE: {
        uint32_t id = hwgl_rd32(r);
        int ok = 0;
        if (id && id < MAXOBJ && surfs[id].s) {
            gpu_free(&surfs[id]);
            if (surfs[id].pctx)
                p_eglDestroyContext(dpy, surfs[id].pctx);
            p_eglDestroySurface(dpy, surfs[id].s);
            unmap_frames(&surfs[id]);
            memset(&surfs[id], 0, sizeof surfs[id]);
            ok = 1;
        }
        reply_simple(ok, 0, 0);
        return 0;
    }
    case HWGL_OP_E_SWITCH: {
        /* another title thread's binding, made current before its GL
         * calls; it was current once, so only a surface or context
         * destroyed since can fail it, and then GL goes nowhere */
        uint32_t d = hwgl_rd32(r), rd = hwgl_rd32(r), c = hwgl_rd32(r);
        if (r->bad || d >= MAXOBJ || rd >= MAXOBJ || c >= MAXOBJ)
            return hwgl_host_fail(r, "context switch");
        if (!p_eglMakeCurrent(dpy, surfs[d].s, surfs[rd].s, ctxs[c])) {
            logf_("context switch to %u failed: 0x%x", c, (unsigned)p_eglGetError());
            p_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            d = rd = c = 0;
        }
        cur_draw = d;
        cur_read = rd;
        cur_ctx = c;
        cur_api = ctx_api[c];
        return 0;
    }
    case HWGL_OP_E_CREATE_IMAGE: {
        uint32_t c = hwgl_rd32(r), target = hwgl_rd32(r), name = hwgl_rd32(r);
        const EGLint *a = rd_attribs(r);
        if (r->bad || !a || c >= MAXOBJ)
            return hwgl_host_fail(r, "eglCreateImageKHR");
        uint32_t id = new_image();
        EGLImageKHR img = EGL_NO_IMAGE_KHR;
        if (id && p_eglCreateImageKHR)
            img = p_eglCreateImageKHR(dpy, ctxs[c], target, (EGLClientBuffer)(uintptr_t)name, a);
        if (img)
            images[id] = img;
        reply_simple(img ? id : 0,
                     img ? 0 : p_eglCreateImageKHR ? (uint32_t)p_eglGetError() : EGL_BAD_PARAMETER, 1);
        return 0;
    }
    case HWGL_OP_E_DESTROY_IMAGE: {
        uint32_t id = hwgl_rd32(r);
        EGLBoolean ok = id && id < MAXOBJ && images[id] && p_eglDestroyImageKHR &&
                        p_eglDestroyImageKHR(dpy, images[id]);
        if (ok)
            images[id] = NULL;
        reply_simple(ok, 0, 0);
        return 0;
    }
    case HWGL_OP_G_EGL_IMAGE_TARGET: {
        uint32_t kind = hwgl_rd32(r), target = hwgl_rd32(r), id = hwgl_rd32(r);
        if (r->bad || kind > 1)
            return hwgl_host_fail(r, "glEGLImageTarget");
        void (*f)(GLenum, void *);
        *(void **)&f = hwgl_host_proc_api(kind ? "glEGLImageTargetRenderbufferStorageOES"
                                               : "glEGLImageTargetTexture2DOES", cur_api);
        /* the guest refuses an image that is not one; should one come,
         * the driver is not handed a null image */
        if (f && id && id < MAXOBJ && images[id])
            f(target, images[id]);
        return 0;
    }
    case HWGL_OP_E_BIND_TEX_IMAGE: {
        uint32_t id = hwgl_rd32(r), buffer = hwgl_rd32(r), bind = hwgl_rd32(r);
        EGLSurface s = id && id < MAXOBJ && !surfs[id].window ? surfs[id].s : EGL_NO_SURFACE;
        EGLBoolean ok = EGL_FALSE;
        uint32_t err = EGL_BAD_SURFACE;
        if (s) {
            ok = bind ? p_eglBindTexImage(dpy, s, (EGLint)buffer)
                      : p_eglReleaseTexImage(dpy, s, (EGLint)buffer);
            err = ok ? 0 : (uint32_t)p_eglGetError();
        }
        reply_simple(ok, err, 1);
        return 0;
    }
    case HWGL_OP_E_MAKE_CURRENT: {
        uint32_t d = hwgl_rd32(r), rd = hwgl_rd32(r), c = hwgl_rd32(r);
        if (d >= MAXOBJ || rd >= MAXOBJ || c >= MAXOBJ)
            return hwgl_host_fail(r, "eglMakeCurrent");
        EGLBoolean ok = p_eglMakeCurrent(dpy, surfs[d].s, surfs[rd].s, ctxs[c]);
        uint32_t err = ok ? 0 : (uint32_t)p_eglGetError();
        if (ok) {
            int first = !cur_ctx && c;
            cur_draw = d;
            cur_read = rd;
            cur_ctx = c;
            cur_api = ctx_api[c];
            if (first && debug_on) {
                gl_procs();
                logf_("GL_RENDERER %s, GL_VERSION %s", p_glGetString(0x1F01), p_glGetString(0x1F02));
            }
        }
        reply_simple(ok, err, 1);
        return 0;
    }
    case HWGL_OP_E_GPU_BUFFERS: {
        uint32_t id = hwgl_rd32(r);
        struct surf *s = id && id < MAXOBJ && surfs[id].window ? &surfs[id] : NULL;
        if (s && !s->gpu && !s->mem && gpu_alloc(s)) {
            reply_gpu_buffers(s);
        } else {
            hwgl_reply_begin(NULL);
            hwgl_reply32(NULL, 0);
            hwgl_reply_end(NULL);
        }
        return 0;
    }
    case HWGL_OP_E_SWAP: {
        uint32_t id = hwgl_rd32(r), slot = hwgl_rd32(r);
        int ready = id && id < MAXOBJ && surfs[id].s ? present(&surfs[id], slot) : -2;
        reply_simple(ready > -2, ready >= 0 ? (uint32_t)ready : HWGL_NULL, 1);
        return 0;
    }
    case HWGL_OP_E_PRESENT_PENDING: {
        uint32_t id = hwgl_rd32(r);
        if (r->bad)
            return hwgl_host_fail(r, "present pending");
        struct surf *s = id && id < MAXOBJ && surfs[id].s ? &surfs[id] : NULL;
        uint32_t ready = HWGL_NULL;
        if (s && s->fence) {
            G.wait_sync(dpy, s->fence, 0, EGL_FOREVER_KHR);
            G.destroy_sync(dpy, s->fence);
            s->fence = NULL;
            ready = (uint32_t)s->fence_slot;
        }
        hwgl_reply_begin(r);
        hwgl_reply32(r, ready);
        hwgl_reply_end(r);
        return 0;
    }
    case HWGL_OP_G_GET_STRING: {
        GLenum name = hwgl_rd32(r);
        gl_procs();
        const GLubyte *s = p_glGetString(name);
        hwgl_reply_begin(r);
        hwgl_reply_blob(r, s, s ? strlen((const char *)s) + 1 : 0);
        hwgl_reply_end(r);
        return 0;
    }
    case HWGL_OP_G_ARRAY:
        gl_procs();
        op_array(r);
        return r->bad ? hwgl_host_fail(r, "array") : 0;
    case HWGL_OP_G_DRAW_ELEMENTS_DATA: {
        static void (*des[2])(GLenum, GLsizei, GLenum, const void *);
        if (!des[cur_api])
            des[cur_api] = hwgl_host_proc_api("glDrawElements", cur_api);
        void (*de)(GLenum, GLsizei, GLenum, const void *) = des[cur_api];
        GLenum mode = hwgl_rd32(r);
        GLsizei count = (GLsizei)hwgl_rd32(r);
        GLenum type = hwgl_rd32(r);
        size_t n;
        const void *idx = hwgl_rd_blob(r, &n);
        size_t each = type == 0x1401 ? 1 : type == 0x1403 ? 2 : type == 0x1405 ? 4 : 0;
        if (r->bad || !de || !idx || count < 0 || !each || n / each < (size_t)count)
            return hwgl_host_fail(r, "glDrawElements");
        trace_add(100, mode, 0, type, 0, 0, 0, 0, idx);
        trace[(ntrace - 1) % 16].count = (uint32_t)count;
        de(mode, count, type, idx);
        return 0;
    }
    case HWGL_OP_G_DRAW_ELEMENTS_BUFFER: {
        static void (*des[2])(GLenum, GLsizei, GLenum, const void *);
        if (!des[cur_api])
            des[cur_api] = hwgl_host_proc_api("glDrawElements", cur_api);
        GLenum mode = hwgl_rd32(r);
        GLsizei count = (GLsizei)hwgl_rd32(r);
        GLenum type = hwgl_rd32(r);
        uint32_t off = hwgl_rd32(r);
        if (r->bad || !des[cur_api])
            return hwgl_host_fail(r, "glDrawElements");
        trace_add(101, mode, 0, type, 0, 0, 0, 0, (const void *)(uintptr_t)off);
        trace[(ntrace - 1) % 16].count = (uint32_t)count;
        des[cur_api](mode, count, type, (const void *)(uintptr_t)off);
        return 0;
    }
    case HWGL_OP_G_SHADER_SOURCE: {
        static void (*ss)(GLuint, GLsizei, const GLchar *const *, const GLint *);
        if (!ss)
            ss = hwgl_host_proc_api("glShaderSource", 1);
        GLuint shader = hwgl_rd32(r);
        uint32_t count = hwgl_rd32(r);
        if (count > 1024)
            return hwgl_host_fail(r, "glShaderSource");
        const GLchar **src = calloc(count + 1, sizeof *src);
        GLint *len = calloc(count + 1, sizeof *len);
        if (!src || !len) {
            free(src);
            free(len);
            return hwgl_host_fail(r, "glShaderSource");
        }
        for (uint32_t i = 0; i < count; i++) {
            size_t n;
            src[i] = hwgl_rd_blob(r, &n);
            len[i] = (GLint)n;
        }
        if (!r->bad && ss && cur_api == 1)
            ss(shader, (GLsizei)count, src, len);
        else if (!r->bad)
            hwgl_host_missing("glShaderSource");
        free(src);
        free(len);
        return r->bad ? hwgl_host_fail(r, "glShaderSource") : 0;
    }
    }
    logf_("unknown op 0x%x", op);
    return -2;
}

/* ---------------------------------------------------------------- main */

static int fill(void)
{
    if (rcap - rlen < 65536) {
        size_t c = rcap ? rcap * 2 : 1 << 20;
        uint8_t *b = realloc(rbuf, c);
        if (!b) {
            logf_("out of memory");
            exit(2);
        }
        rbuf = b;
        rcap = c;
    }
    char cbuf[CMSG_SPACE(4 * sizeof(int))];
    struct iovec iov = { rbuf + rlen, rcap - rlen };
    struct msghdr m = { 0 };
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = cbuf;
    m.msg_controllen = sizeof cbuf;
    ssize_t n = recvmsg(SOCK, &m, MSG_CMSG_CLOEXEC);
    if (n < 0) {
        if (errno == EINTR)
            return 1;
        logf_("recvmsg: %s", strerror(errno));
        return 0;
    }
    if (n == 0)
        return 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < k; i++) {
                int fd;
                memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
                if (nfdq < 16)
                    fdq[nfdq++] = fd;
                else
                    close(fd);
            }
        }
    rlen += (size_t)n;
    return 1;
}

/* A crash names the call it happened in: the title only sees the socket
 * close. */
static const char *op_name(uint32_t op);
static void trace_dump(void);

static void on_crash(int sig, siginfo_t *si, void *uc)
{
    char b[200];
    unsigned long lr = 0;
#if defined(__aarch64__)
    lr = (unsigned long)((ucontext_t *)uc)->uc_mcontext.regs[30];
#else
    (void)uc;
#endif
    Dl_info di = { 0 };
    dladdr((void *)lr, &di);
    int n = snprintf(b, sizeof b, "pdk-hwgl: signal %d at %p in call %lld (%s), lr %s+0x%lx\n",
                     sig, si->si_addr, (long long)cur_call, op_name(cur_op),
                     di.dli_fname ? di.dli_fname : "?", lr - (unsigned long)di.dli_fbase);
    if (n > 0 && write(2, b, (size_t)n < sizeof b ? (size_t)n : sizeof b - 1) < 0) { }
    trace_dump();
    void *bt[32];
    int k = backtrace(bt, 32);
    backtrace_symbols_fd(bt, k, 2);
    signal(sig, SIG_DFL);
    raise(sig);
}

static const char *op_name(uint32_t op)
{
    static const char *const hand[] = {
        "eglInitialize", "eglChooseConfig", "eglGetConfigs", "eglGetConfigAttrib",
        "eglCreateContext", "eglDestroyContext", "eglCreatePbufferSurface",
        "eglCreateWindowSurface", "(window resize)", "eglDestroySurface", "eglMakeCurrent",
        "eglSwapBuffers", "glGetString", "(client array)", "glDrawElements (client indices)",
        "glShaderSource", "(gralloc buffers)", "glDrawElements (index buffer)",
        "(context switch)", "eglCreateImageKHR", "eglDestroyImageKHR",
        "glEGLImageTarget*OES", "eglBindTexImage", "(pending frame)",
    };
    if (op && op < HWGL_OP_GEN_COUNT)
        return hwgl_gen_op_names[op];
    if (op >= 0x1000 && op - 0x1000 < sizeof hand / sizeof *hand)
        return hand[op - 0x1000];
    return "?";
}

/* PDK_HWGL_CHECK=1: glGetError after every call, the first errors logged
 * with the call that raised them. Takes the errors from the title, so for
 * debugging only. */
static void check_call(uint32_t op, long long call, uint32_t arg0)
{
    static int seen;
    static GLenum (*ge[2])(void);
    if (!cur_ctx || op == HWGL_OP_glGetError || seen >= 200)
        return;
    /* GLES 2 only: through libhybris a GLES 2 entry point under a GLES 1
     * context jumps through an empty slot. */
    if (cur_api == 1 && (op == HWGL_OP_glCheckFramebufferStatus || op == HWGL_OP_glBindFramebuffer)) {
        GLenum (*st)(GLenum) = hwgl_host_proc_api("glCheckFramebufferStatus", 1);
        GLenum v = st ? st(0x8D40) : 0;
        static GLenum last = 0x8CD5;
        if (v != 0x8CD5 && v != last)
            logf_("call %lld: %s: framebuffer status 0x%x", call, op_name(op), v);
        last = v;
    }
    if (cur_api == 1 && (op == HWGL_OP_glCompileShader || op == HWGL_OP_glLinkProgram)) {
        int prog = op == HWGL_OP_glLinkProgram;
        void (*iv)(GLuint, GLenum, GLint *) = hwgl_host_proc_api(prog ? "glGetProgramiv" : "glGetShaderiv", 1);
        void (*il)(GLuint, GLsizei, GLsizei *, char *) =
            hwgl_host_proc_api(prog ? "glGetProgramInfoLog" : "glGetShaderInfoLog", 1);
        GLint ok = 1;
        if (iv)
            iv(arg0, prog ? 0x8B82 : 0x8B81, &ok);   /* LINK_STATUS, COMPILE_STATUS */
        if (ok && prog) {
            void (*ga)(GLuint, GLuint, GLsizei, GLsizei *, GLint *, GLenum *, char *) =
                hwgl_host_proc_api("glGetActiveAttrib", 1);
            GLint (*gl_)(GLuint, const char *) = hwgl_host_proc_api("glGetAttribLocation", 1);
            GLint na = 0;
            if (iv)
                iv(arg0, 0x8B89, &na);               /* ACTIVE_ATTRIBUTES */
            char line[512] = "";
            size_t k = 0;
            for (GLint i = 0; iv && i < na && ga && gl_ && k < sizeof line - 1; i++) {
                char nm[64] = "";
                GLint sz = 0;
                GLenum ty = 0;
                ga(arg0, (GLuint)i, sizeof nm, NULL, &sz, &ty, nm);
                int w = snprintf(line + k, sizeof line - k, " %s@%d(0x%x)", nm, gl_(arg0, nm), ty);
                if (w < 0)
                    break;
                k += (size_t)w;
            }
            logf_("program %u attributes:%s", arg0, line);
        }
        if (!ok && il) {
            char log[1024] = "";
            il(arg0, sizeof log, NULL, log);
            logf_("call %lld: %s %u failed: %s", call, prog ? "program" : "shader", arg0, log);
            if (!prog) {
                void (*src)(GLuint, GLsizei, GLsizei *, char *) = hwgl_host_proc_api("glGetShaderSource", 1);
                static char text[16384];
                if (src) {
                    src(arg0, sizeof text, NULL, text);
                    logf_("source:\n%s", text);
                }
            }
        }
    }
    if (!ge[cur_api])
        ge[cur_api] = hwgl_host_proc_api("glGetError", cur_api);
    GLenum e = ge[cur_api] ? ge[cur_api]() : 0;
    if (e) {
        seen++;
        logf_("call %lld: %s raised GL error 0x%x", call, op_name(op), e);
    }
}

int main(void)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    const char *d = getenv("PDK_HWGL_DEBUG");
    debug_on = d && *d && *d != '0';
    const char *ck = getenv("PDK_HWGL_CHECK");
    int check_on = ck && *ck == '1';
    const char *tr = getenv("PDK_HWGL_TRACE");
    long long trace_n = tr ? strtoll(tr, NULL, 10) : 0;
    const char *tf = getenv("PDK_HWGL_TRACE_FROM");
    long long trace_from = tf ? strtoll(tf, NULL, 10) : 0;
    trace_n += trace_from;
    load_libs();
    long long calls = 0;
    for (;;) {
        size_t pos = 0;
        while (rlen - pos >= 8) {
            uint32_t op, total;
            memcpy(&op, rbuf + pos, 4);
            memcpy(&total, rbuf + pos + 4, 4);
            /* words only (blobs are padded), and no more than the largest
             * texture a title could send */
            if (total < 8 || total % 4 || total > HWGL_MAX_MESSAGE) {
                logf_("bad message length %u", total);
                return 1;
            }
            if (rlen - pos < total)
                break;
            struct hwgl_rd r = { rbuf + pos + 8, rbuf + pos + total, 0 };
            cur_op = op;
            cur_call = calls;
            uint32_t arg0 = 0;
            if (total >= 12)
                memcpy(&arg0, rbuf + pos + 8, 4);
            if (calls >= trace_from && calls < trace_n) {
                const uint8_t *a = rbuf + pos + 8;
                uint32_t w[4] = { 0 };
                memcpy(w, a, total - 8 < 16 ? total - 8 : 16);
                logf_("%lld %s %x %x %x %x (%u bytes)", calls, op_name(op), w[0], w[1], w[2], w[3], total - 8);
                if (op == HWGL_OP_G_ARRAY && total - 8 <= 160) {
                    /* at most 40 words of at most 9 characters */
                    char line[512] = "";
                    size_t k = 0;
                    for (uint32_t i = 0; i + 4 <= total - 8; i += 4) {
                        uint32_t v;
                        memcpy(&v, a + i, 4);
                        int wn = snprintf(line + k, sizeof line - k, " %x", v);
                        if (wn < 0 || (size_t)wn >= sizeof line - k)
                            break;
                        k += (size_t)wn;
                    }
                    logf_("   words:%s", line);
                }
            }
            if (dispatch(op, &r) < 0) {
                logf_("stopping at call %lld (%s)", calls, op_name(op));
                return 1;
            }
            if (check_on)
                check_call(op, calls, arg0);
            calls++;
            pos += total;
        }
        if (pos) {
            memmove(rbuf, rbuf + pos, rlen - pos);
            rlen -= pos;
        }
        if (!fill())
            break;
    }
    if (debug_on)
        logf_("title closed the connection after %lld calls", calls);
    return 0;
}
