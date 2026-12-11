/* SPDX-License-Identifier: Apache-2.0 */
/* libhwgl.so: EGL and GLES for a soft-float title, carried out by pdk-hwgl.
 *
 * A legacy title is a 32-bit soft-float process and cannot load the device's
 * GL driver, which is 64-bit Android code reached through libhybris. This
 * library takes the title's EGL and GL calls and sends them over a socket to
 * pdk-hwgl, a 64-bit helper it starts, which makes them on the GPU. The
 * helper renders a window surface into a pbuffer and, at eglSwapBuffers,
 * reads it back into memory this library shares with the compositor, where it
 * is shown as a wl_shm buffer on the title's own Wayland surface.
 *
 * The GL entry points are generated (hwgl_gen_guest.c); this file holds the
 * wire, EGL, and the calls that need the title's own state: client-side
 * vertex arrays, which GL reads only when drawing, and pixel storage. */
#define _GNU_SOURCE
#define EGL_NO_X11
#define MESA_EGL_NO_X11_HEADERS
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <wayland-client.h>
#include "wayland-android-client-protocol.h"

#include "hwgl_types.h"
#include "hwgl_guest.h"
#include "hwgl_proto.h"
#include "hwgl_gen_ops.h"

#define EXPORT __attribute__((visibility("default")))

/* ---------------------------------------------------------------- logging */

static int debug_on = -1;

__attribute__((format(printf, 1, 2))) static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("hwgl: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static int debug(void)
{
    if (debug_on < 0) {
        const char *e = getenv("PDK_HWGL_DEBUG");
        debug_on = e && *e && *e != '0';
    }
    return debug_on;
}

__attribute__((noreturn)) static void fatal(const char *what)
{
    logf_("%s: %s; the helper is gone, stopping", what, strerror(errno));
    _exit(1);
}

void hwgl_unimpl(const char *what)
{
    /* Once per name: a title calling one in a loop must not flood the log. */
    static const char *seen[256];
    static unsigned nseen;
    for (unsigned i = 0; i < nseen; i++)
        if (seen[i] == what)
            return;
    if (nseen < 256)
        seen[nseen++] = what;
    logf_("not implemented: %s", what);
}

/* ------------------------------------------------------------------- wire */

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static int sock = -1;
static uint8_t *obuf;
static size_t ocap, olen, ohdr;
static uint8_t *ibuf;
static size_t icap, ilen, ipos;
static long long n_calls, n_flushes;

#define FLUSH_AT (256 * 1024)

void hwgl_lock(void) { pthread_mutex_lock(&mtx); }
void hwgl_unlock(void) { pthread_mutex_unlock(&mtx); }

static void start_helper(void);

static void ensure(size_t n)
{
    if (olen + n <= ocap)
        return;
    /* olen - ohdr is the message so far (each flush ends a message, and
     * zeroes both) */
    if (olen - ohdr > HWGL_MAX_MESSAGE || n > HWGL_MAX_MESSAGE - (olen - ohdr))
        fatal("a call of more than 256 MiB");
    size_t c = ocap ? ocap : 1 << 20;
    while (c < olen + n)
        c *= 2;
    uint8_t *b = realloc(obuf, c);
    if (!b) {
        logf_("out of memory for %zu bytes", c);
        _exit(1);
    }
    obuf = b;
    ocap = c;
}

static void put_raw(const void *p, size_t n)
{
    ensure(n);
    memcpy(obuf + olen, p, n);
    olen += n;
}

void hwgl_put32(uint32_t v) { put_raw(&v, 4); }

void hwgl_putf(float v)
{
    uint32_t u;
    memcpy(&u, &v, 4);
    hwgl_put32(u);
}

void hwgl_begin(uint32_t op)
{
    if (sock < 0)
        start_helper();
    ohdr = olen;
    ensure(8);
    hwgl_put32(op);
    hwgl_put32(0);
}

void hwgl_put_blob(const void *p, size_t n)
{
    if (!p) {
        hwgl_put32(HWGL_NULL);
        return;
    }
    hwgl_put32((uint32_t)n);
    ensure(n + 3);
    memcpy(obuf + olen, p, n);
    olen += n;
    while (olen & 3)
        obuf[olen++] = 0;
}

void hwgl_put_out(const void *p, size_t n)
{
    hwgl_put32(p ? (uint32_t)n : HWGL_NULL);
}

/* send, not write: a helper that has died is reported (fatal), not a
 * SIGPIPE that ends the title with no word. */
static void write_all(int fd, const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            fatal("write");
        }
        p += w;
        n -= (size_t)w;
    }
}

static void flush(void)
{
    if (olen) {
        write_all(sock, obuf, olen);
        olen = ohdr = 0;
        n_flushes++;
    }
}

void hwgl_end(void)
{
    uint32_t total = (uint32_t)(olen - ohdr);
    memcpy(obuf + ohdr + 4, &total, 4);
    n_calls++;
    if (olen >= FLUSH_AT)
        flush();
}

static void read_all(int fd, void *p, size_t n)
{
    uint8_t *b = p;
    while (n) {
        ssize_t r = read(fd, b, n);
        if (r == 0) {
            errno = EPIPE;
            fatal("read");
        }
        if (r < 0) {
            if (errno == EINTR)
                continue;
            fatal("read");
        }
        b += r;
        n -= (size_t)r;
    }
}

void hwgl_call(void)
{
    uint32_t total;
    flush();
    read_all(sock, &total, 4);
    if (total < 4) {
        errno = EPROTO;
        fatal("reply");
    }
    size_t n = total - 4;
    if (n > icap) {
        uint8_t *b = realloc(ibuf, n);
        if (!b) {
            logf_("out of memory for a %zu byte reply", n);
            _exit(1);
        }
        ibuf = b;
        icap = n;
    }
    read_all(sock, ibuf, n);
    ilen = n;
    ipos = 0;
}

uint32_t hwgl_get32(void)
{
    uint32_t v = 0;
    if (ipos + 4 <= ilen)
        memcpy(&v, ibuf + ipos, 4);
    ipos += 4;
    return v;
}

void hwgl_get_out(void *p, size_t n)
{
    if (!p)
        return;
    if (ipos + n <= ilen)
        memcpy(p, ibuf + ipos, n);
    ipos += (n + 3) & ~(size_t)3;
}

size_t hwgl_get_blob(void *p, size_t cap)
{
    uint32_t n = hwgl_get32();
    if (n == HWGL_NULL)
        return 0;
    if (p && ipos + n <= ilen)
        memcpy(p, ibuf + ipos, n < cap ? n : cap);
    ipos += (n + 3) & ~(size_t)3;
    return n;
}

/* Sends the message just ended together with a file descriptor. */
static void flush_with_fd(int fd)
{
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct iovec iov = { obuf, olen };
    struct msghdr m = { 0 };
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = cbuf;
    m.msg_controllen = sizeof cbuf;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    ssize_t w;
    do
        w = sendmsg(sock, &m, MSG_NOSIGNAL);
    while (w < 0 && errno == EINTR);
    if (w < 0)
        fatal("sendmsg");
    if ((size_t)w < olen)
        write_all(sock, obuf + w, olen - (size_t)w);
    olen = ohdr = 0;
}

/* The one-byte message with file descriptors the helper sends after some
 * replies. Returns how many arrived. */
static int recv_fds(int *fds, int max)
{
    char byte, cbuf[CMSG_SPACE(sizeof(int) * 32)];
    struct iovec iov = { &byte, 1 };
    struct msghdr m = { 0 };
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = cbuf;
    m.msg_controllen = sizeof cbuf;
    ssize_t r;
    do
        r = recvmsg(sock, &m, MSG_CMSG_CLOEXEC);
    while (r < 0 && errno == EINTR);
    if (r != 1) {
        if (r == 0)
            errno = EPIPE;
        fatal("recvmsg");
    }
    int n = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
            continue;
        int k = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (int i = 0; i < k; i++) {
            int fd;
            memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
            if (n < max)
                fds[n++] = fd;
            else
                close(fd);
        }
    }
    return n;
}

/* PDK_HWGL_DEBUG: where a title crashed, as library+offset. dladdr is not
 * async-signal-safe; this is a debugging aid, and the process is dying. */
#if defined(__arm__)
static void where(const char *what, unsigned long a)
{
    Dl_info di = { 0 };
    char b[256];
    int n;
    if (dladdr((void *)a, &di) && di.dli_fname)
        n = snprintf(b, sizeof b, "hwgl:   %s %s+0x%lx (%s)\n", what, di.dli_fname,
                     a - (unsigned long)di.dli_fbase, di.dli_sname ? di.dli_sname : "?");
    else
        n = snprintf(b, sizeof b, "hwgl:   %s 0x%lx\n", what, a);
    if (n > 0 && write(2, b, (size_t)n) < 0) { }
}
#endif

static void on_crash(int sig, siginfo_t *si, void *uc)
{
    char b[96];
    int n = snprintf(b, sizeof b, "hwgl: signal %d at %p\n", sig, si->si_addr);
    if (n > 0 && write(2, b, (size_t)n) < 0) { }
#if defined(__arm__)
    const mcontext_t *m = &((ucontext_t *)uc)->uc_mcontext;
    where("pc", m->arm_pc);
    where("lr", m->arm_lr);
    /* a few words up the stack that point into code */
    const unsigned long *sp = (const unsigned long *)m->arm_sp;
    for (int i = 0, k = 0; i < 256 && k < 12; i++) {
        Dl_info di;
        if (dladdr((void *)sp[i], &di) && di.dli_fname && sp[i] - (unsigned long)di.dli_fbase > 0x1000) {
            where("stack", sp[i]);
            k++;
        }
    }
#else
    (void)uc;
#endif
    signal(sig, SIG_DFL);
    raise(sig);
}

static void crash_reporter(void)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
}

/* The helper is built for the device (aarch64, or hard-float armhf) and must
 * not see the title's environment: its LD_LIBRARY_PATH and LD_PRELOAD name
 * the soft-float sysroot's libraries. */
static void start_helper(void)
{
    if (debug())
        crash_reporter();
    const char *helper = getenv("PDK_HWGL_HELPER");
    if (!helper || !*helper)
        helper = "/opt/pdk/pdk-hwgl";
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0)
        fatal("socketpair");

    static const char *keep[] = { "HOME=", "XDG_RUNTIME_DIR=", "HYBRIS_",
                                  "PDK_HWGL_", "ANDROID_", "ASAN_OPTIONS=",
                                  "LSAN_OPTIONS=", "UBSAN_OPTIONS=", "TSAN_OPTIONS=", NULL };
    extern char **environ;
    size_t n = 0;
    for (char **e = environ; *e; e++)
        n++;
    char **env = calloc(n + 4, sizeof *env);
    if (!env)
        fatal("calloc");
    size_t k = 0;
    const char *plat = getenv("PDK_HWGL_EGL_PLATFORM");
    char platbuf[128];
    snprintf(platbuf, sizeof platbuf, "EGL_PLATFORM=%s", plat && *plat ? plat : "null");
    env[k++] = platbuf;
    env[k++] = "PATH=/usr/sbin:/usr/bin:/sbin:/bin";
    for (char **e = environ; *e && k < n + 2; e++)
        for (const char **p = keep; *p; p++)
            if (!strncmp(*e, *p, strlen(*p))) {
                env[k++] = *e;
                break;
            }
    env[k] = NULL;
    char *argv[] = { (char *)helper, NULL };

    pid_t pid = fork();
    if (pid < 0)
        fatal("fork");
    if (pid == 0) {
        /* Only async-signal-safe calls from here on. */
        if (sv[1] != 3) {
            if (dup2(sv[1], 3) < 0)
                _exit(127);
        } else {
            fcntl(3, F_SETFD, 0);
        }
        execve(helper, argv, env);
        _exit(127);
    }
    free(env);
    close(sv[1]);
    sock = sv[0];
    if (debug())
        logf_("started %s (pid %d)", helper, (int)pid);
}

static void __attribute__((destructor)) report(void)
{
    if (debug())
        logf_("%lld calls in %lld writes", n_calls, n_flushes);
}

/* ------------------------------------------------------ pixel storage */

extern int hwgl_pack_alignment, hwgl_unpack_alignment;
void hwgl_enc_glPixelStorei(GLenum pname, GLint param);

EXPORT void glPixelStorei(GLenum pname, GLint param)
{
    if (pname == 0x0D05)
        hwgl_pack_alignment = param;
    else if (pname == 0x0CF5)
        hwgl_unpack_alignment = param;
    hwgl_enc_glPixelStorei(pname, param);
}

/* ------------------------------------------------- client-side arrays */

struct carray {
    int enabled;
    GLint size;
    GLenum type;
    GLsizei stride;
    GLboolean normalized;
    const void *ptr;
    GLuint buffer;      /* GL_ARRAY_BUFFER bound when the pointer was set */
};

#define MAX_UNITS 8
#define MAX_ATTRIBS 16
/* What GL keeps per context and the guest must know to send client arrays:
 * the arrays, the buffers bound, and the GLES version. The buffers' contents
 * (struct shadow) belong to the share group, named by its first context. */
struct cstate {
    uint32_t id, group;
    EGLint version;
    int doomed;              /* destroyed while current: freed when released */
    struct carray fixed[HWGL_A_WEIGHT + 1];
    struct carray tex[MAX_UNITS];
    struct carray attr[MAX_ATTRIBS];
    int client_unit;
    GLuint bound_array, bound_element;
    GLenum error;            /* raised here, not by the helper's GL */
};
static struct cstate no_context;     /* GL calls with none current go nowhere */
static struct cstate *cs = &no_context;
static struct cstate **contexts;
static size_t ncontexts;

/* The first error stands until glGetError takes it, as in GL. */
static void set_error(GLenum e)
{
    if (!cs->error)
        cs->error = e;
}

static struct cstate *cstate_of(uint32_t id)
{
    for (size_t i = 0; id && i < ncontexts; i++)
        if (contexts[i]->id == id)
            return contexts[i];
    return NULL;
}

static struct cstate *cstate_new(uint32_t id, uint32_t share, EGLint version)
{
    struct cstate *c = calloc(1, sizeof *c);
    struct cstate **n = c ? realloc(contexts, (ncontexts + 1) * sizeof *n) : NULL;
    if (!n) {
        free(c);
        return NULL;
    }
    contexts = n;
    const struct cstate *sh = cstate_of(share);
    c->id = id;
    c->group = sh ? sh->group : id;
    c->version = version;
    contexts[ncontexts++] = c;
    return c;
}

static void cstate_free(struct cstate *c)
{
    for (size_t i = 0; i < ncontexts; i++)
        if (contexts[i] == c) {
            contexts[i] = contexts[--ncontexts];
            break;
        }
    free(c);
}

void hwgl_enc_glEnableClientState(GLenum);
void hwgl_enc_glDisableClientState(GLenum);
void hwgl_enc_glClientActiveTexture(GLenum);
void hwgl_enc_glBindBuffer(GLenum, GLuint);
void hwgl_enc_glDeleteBuffers(GLsizei, const GLuint *);
void hwgl_enc_glEnableVertexAttribArray(GLuint);
void hwgl_enc_glDisableVertexAttribArray(GLuint);
void hwgl_enc_glDrawArrays(GLenum, GLint, GLsizei);
void hwgl_enc_glFinish(void);
void hwgl_enc_glFlush(void);
GLenum hwgl_enc_glGetError(void);

static struct carray *client_state(GLenum cap)
{
    switch (cap) {
    case 0x8074: return &cs->fixed[HWGL_A_VERTEX];
    case 0x8076: return &cs->fixed[HWGL_A_COLOR];
    case 0x8075: return &cs->fixed[HWGL_A_NORMAL];
    case 0x8078: return &cs->tex[cs->client_unit];
    case 0x8B9C: return &cs->fixed[HWGL_A_POINTSIZE];
    case 0x8844: return &cs->fixed[HWGL_A_MATRIXINDEX];
    case 0x86AD: return &cs->fixed[HWGL_A_WEIGHT];
    default: return NULL;
    }
}

EXPORT void glEnableClientState(GLenum cap)
{
    struct carray *a = client_state(cap);
    if (a)
        a->enabled = 1;
    hwgl_enc_glEnableClientState(cap);
}

EXPORT void glDisableClientState(GLenum cap)
{
    struct carray *a = client_state(cap);
    if (a)
        a->enabled = 0;
    hwgl_enc_glDisableClientState(cap);
}

EXPORT void glClientActiveTexture(GLenum unit)
{
    unsigned u = unit - 0x84C0;
    if (u < MAX_UNITS)
        cs->client_unit = (int)u;
    hwgl_enc_glClientActiveTexture(unit);
}

EXPORT void glEnableVertexAttribArray(GLuint i)
{
    if (i < MAX_ATTRIBS)
        cs->attr[i].enabled = 1;
    hwgl_enc_glEnableVertexAttribArray(i);
}

EXPORT void glDisableVertexAttribArray(GLuint i)
{
    if (i < MAX_ATTRIBS)
        cs->attr[i].enabled = 0;
    hwgl_enc_glDisableVertexAttribArray(i);
}

EXPORT void glBindBuffer(GLenum target, GLuint buffer)
{
    if (target == 0x8892)
        cs->bound_array = buffer;
    else if (target == 0x8893)
        cs->bound_element = buffer;
    hwgl_enc_glBindBuffer(target, buffer);
}

/* Index buffers, mirrored: a draw from one with client arrays must know
 * which vertices to send, and the helper's copy cannot be read back
 * cheaply. Only what was uploaded through GL_ELEMENT_ARRAY_BUFFER. */
struct shadow {
    uint32_t group;
    GLuint id;
    uint8_t *data;
    size_t size;
};
static struct shadow *shadows;
static size_t nshadows, cap_shadows;

static struct shadow *shadow_of(GLuint id, int make)
{
    for (size_t i = 0; i < nshadows; i++)
        if (shadows[i].id == id && shadows[i].group == cs->group)
            return &shadows[i];
    if (!make || !id || !cs->group)
        return NULL;
    if (nshadows == cap_shadows) {
        size_t c = cap_shadows ? cap_shadows * 2 : 64;
        struct shadow *n = realloc(shadows, c * sizeof *n);
        if (!n)
            return NULL;
        shadows = n;
        cap_shadows = c;
    }
    struct shadow *sh = &shadows[nshadows++];
    sh->group = cs->group;
    sh->id = id;
    sh->data = NULL;
    sh->size = 0;
    return sh;
}

static void shadow_drop(GLuint id)
{
    struct shadow *sh = shadow_of(id, 0);
    if (!sh)
        return;
    free(sh->data);
    *sh = shadows[--nshadows];
}

/* The last context of a share group is gone: so are its buffers. */
static void shadow_drop_group(uint32_t group)
{
    for (size_t i = 0; i < ncontexts; i++)
        if (contexts[i]->group == group)
            return;
    for (size_t i = 0; i < nshadows;)
        if (shadows[i].group == group) {
            free(shadows[i].data);
            shadows[i] = shadows[--nshadows];
        } else
            i++;
}

static void context_gone(struct cstate *c)
{
    uint32_t group = c->group;
    cstate_free(c);
    shadow_drop_group(group);
}

void hwgl_enc_glBufferData(GLenum, GLsizeiptr, const void *, GLenum);
void hwgl_enc_glBufferSubData(GLenum, GLintptr, GLsizeiptr, const void *);

EXPORT void glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
    if (target == 0x8893 && cs->bound_element && size >= 0) {
        struct shadow *sh = shadow_of(cs->bound_element, 1);
        uint8_t *d = sh ? realloc(sh->data, (size_t)size ? (size_t)size : 1) : NULL;
        if (d) {
            sh->data = d;
            sh->size = (size_t)size;
            if (data)
                memcpy(d, data, (size_t)size);
            else
                memset(d, 0, (size_t)size);
        } else if (sh) {
            shadow_drop(cs->bound_element);
        }
    }
    hwgl_enc_glBufferData(target, size, data, usage);
}

EXPORT void glBufferSubData(GLenum target, GLintptr off, GLsizeiptr size, const void *data)
{
    if (target == 0x8893 && cs->bound_element && data && off >= 0 && size >= 0) {
        struct shadow *sh = shadow_of(cs->bound_element, 0);
        if (sh && (size_t)off <= sh->size && (size_t)size <= sh->size - (size_t)off)
            memcpy(sh->data + off, data, (size_t)size);
    }
    hwgl_enc_glBufferSubData(target, off, size, data);
}

EXPORT void glDeleteBuffers(GLsizei n, const GLuint *b)
{
    for (GLsizei i = 0; b && i < n; i++) {
        shadow_drop(b[i]);
        if (b[i] == cs->bound_array)
            cs->bound_array = 0;
        if (b[i] == cs->bound_element)
            cs->bound_element = 0;
    }
    hwgl_enc_glDeleteBuffers(n, b);
}

static void set_ptr(struct carray *a, GLint size, GLenum type, GLsizei stride,
                    GLboolean norm, const void *p)
{
    a->size = size;
    a->type = type;
    a->stride = stride;
    a->normalized = norm;
    a->ptr = p;
    a->buffer = cs->bound_array;
}

EXPORT void glVertexPointer(GLint s, GLenum t, GLsizei st, const void *p) { set_ptr(&cs->fixed[HWGL_A_VERTEX], s, t, st, 0, p); }
EXPORT void glColorPointer(GLint s, GLenum t, GLsizei st, const void *p) { set_ptr(&cs->fixed[HWGL_A_COLOR], s, t, st, 0, p); }
EXPORT void glNormalPointer(GLenum t, GLsizei st, const void *p) { set_ptr(&cs->fixed[HWGL_A_NORMAL], 3, t, st, 0, p); }
EXPORT void glTexCoordPointer(GLint s, GLenum t, GLsizei st, const void *p) { set_ptr(&cs->tex[cs->client_unit], s, t, st, 0, p); }
EXPORT void glPointSizePointerOES(GLenum t, GLsizei st, const void *p) { set_ptr(&cs->fixed[HWGL_A_POINTSIZE], 1, t, st, 0, p); }
EXPORT void glMatrixIndexPointerOES(GLint s, GLenum t, GLsizei st, const void *p) { set_ptr(&cs->fixed[HWGL_A_MATRIXINDEX], s, t, st, 0, p); }
EXPORT void glWeightPointerOES(GLint s, GLenum t, GLsizei st, const void *p) { set_ptr(&cs->fixed[HWGL_A_WEIGHT], s, t, st, 0, p); }

EXPORT void glVertexAttribPointer(GLuint i, GLint s, GLenum t, GLboolean n, GLsizei st, const void *p)
{
    if (i < MAX_ATTRIBS)
        set_ptr(&cs->attr[i], s, t, st, n, p);
    else
        hwgl_unimpl("glVertexAttribPointer(index >= 16)");
}

EXPORT void glGetPointerv(GLenum pname, void **params)
{
    const struct carray *a = NULL;
    switch (pname) {
    case 0x808E: a = &cs->fixed[HWGL_A_VERTEX]; break;
    case 0x8090: a = &cs->fixed[HWGL_A_COLOR]; break;
    case 0x808F: a = &cs->fixed[HWGL_A_NORMAL]; break;
    case 0x8092: a = &cs->tex[cs->client_unit]; break;
    case 0x898C: a = &cs->fixed[HWGL_A_POINTSIZE]; break;
    case 0x8849: a = &cs->fixed[HWGL_A_MATRIXINDEX]; break;
    case 0x86AC: a = &cs->fixed[HWGL_A_WEIGHT]; break;
    }
    if (params)
        *params = a ? (void *)a->ptr : NULL;
}

void hwgl_enc_glGetVertexAttribiv(GLuint, GLenum, GLint *);
void hwgl_enc_glGetVertexAttribfv(GLuint, GLenum, GLfloat *);

/* The array state of attribute I as the title set it. The helper's copy is
 * only brought up to date at each draw (send_arrays), so between draws its
 * size, stride, type and buffer can be another draw's. Returns 0 for a
 * pname that is not array state. */
static int attrib_state(GLuint i, GLenum pname, GLint *v)
{
    if (i >= MAX_ATTRIBS)
        return 0;
    const struct carray *a = &cs->attr[i];
    switch (pname) {
    case 0x8622: *v = a->enabled; return 1;                    /* ENABLED */
    case 0x8623: *v = a->size ? a->size : 4; return 1;         /* SIZE */
    case 0x8624: *v = a->stride; return 1;                     /* STRIDE */
    case 0x8625: *v = a->type ? (GLint)a->type : 0x1406; return 1;  /* TYPE */
    case 0x886A: *v = a->normalized; return 1;                 /* NORMALIZED */
    case 0x889F: *v = (GLint)a->buffer; return 1;              /* BUFFER_BINDING */
    }
    return 0;
}

EXPORT void glGetVertexAttribiv(GLuint i, GLenum pname, GLint *p)
{
    GLint v;
    if (p && attrib_state(i, pname, &v)) {
        if (debug() && pname == 0x8622) {
            static int told;
            GLint h = -1;
            hwgl_enc_glGetVertexAttribiv(i, pname, &h);
            if (h != v && told++ < 10)
                logf_("attribute %u: the helper says enabled %d, the title set %d", i, h, v);
        }
        *p = v;
        return;
    }
    hwgl_enc_glGetVertexAttribiv(i, pname, p);
}

EXPORT void glGetVertexAttribfv(GLuint i, GLenum pname, GLfloat *p)
{
    GLint v;
    if (p && attrib_state(i, pname, &v)) {
        *p = (GLfloat)v;
        return;
    }
    hwgl_enc_glGetVertexAttribfv(i, pname, p);
}

EXPORT void glGetVertexAttribPointerv(GLuint i, GLenum pname, void **p)
{
    (void)pname;
    if (p)
        *p = i < MAX_ATTRIBS ? (void *)cs->attr[i].ptr : NULL;
}

static size_t type_bytes(GLenum t)
{
    switch (t) {
    case 0x1400: case 0x1401: return 1;
    case 0x1402: case 0x1403: case 0x8D61: return 2;
    default: return 4;
    }
}

static void send_array(int kind, int index, const struct carray *a, GLint first, GLint last)
{
    hwgl_begin(HWGL_OP_G_ARRAY);
    hwgl_put32((uint32_t)kind);
    hwgl_put32((uint32_t)index);
    hwgl_put32((uint32_t)a->size);
    hwgl_put32(a->type);
    hwgl_put32((uint32_t)a->stride);
    hwgl_put32(a->normalized);
    hwgl_put32(a->buffer);
    if (a->buffer) {
        hwgl_put32(0);
        hwgl_put32((uint32_t)(uintptr_t)a->ptr);
    } else {
        size_t elem = (size_t)a->size * type_bytes(a->type);
        size_t stride = a->stride ? (size_t)a->stride : elem;
        size_t n = last >= first ? (size_t)(last - first) * stride + elem : 0;
        hwgl_put32(1);
        hwgl_put32((uint32_t)first);
        hwgl_put_blob(a->ptr ? (const uint8_t *)a->ptr + (size_t)first * stride : NULL, n);
    }
    hwgl_end();
}

/* Sends every enabled array for vertices first..last, before a draw. */
static void send_arrays(GLint first, GLint last)
{
    for (int k = 0; k <= HWGL_A_WEIGHT; k++)
        if (k != HWGL_A_TEXCOORD && cs->fixed[k].enabled)
            send_array(k, 0, &cs->fixed[k], first, last);
    for (int u = 0; u < MAX_UNITS; u++)
        if (cs->tex[u].enabled)
            send_array(HWGL_A_TEXCOORD, u, &cs->tex[u], first, last);
    for (int i = 0; i < MAX_ATTRIBS; i++)
        if (cs->attr[i].enabled)
            send_array(HWGL_A_ATTRIB, i, &cs->attr[i], first, last);
}

EXPORT void glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    if (count < 0 || first < 0) {
        set_error(0x0501);                    /* GL_INVALID_VALUE */
        return;
    }
    if (count == 0)
        return;
    hwgl_lock();
    send_arrays(first, first + count - 1);
    hwgl_unlock();
    hwgl_enc_glDrawArrays(mode, first, count);
}

static void draw_elements_buffer(GLenum mode, GLsizei count, GLenum type, const void *offset)
{
    hwgl_begin(HWGL_OP_G_DRAW_ELEMENTS_BUFFER);
    hwgl_put32(mode);
    hwgl_put32((uint32_t)count);
    hwgl_put32(type);
    hwgl_put32((uint32_t)(uintptr_t)offset);
    hwgl_end();
}

EXPORT void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    if (count < 0 || (type != 0x1401 && type != 0x1403 && type != 0x1405)) {
        /* nothing to read the indices by: the GL's error, kept here */
        set_error(count < 0 ? 0x0501 : 0x0500);  /* INVALID_VALUE, _ENUM */
        return;
    }
    if (count == 0 || (!cs->bound_element && !indices))
        return;
    hwgl_lock();
    const void *idx = indices;
    if (cs->bound_element) {
        /* Client arrays need the vertex range, so the indices: from the
         * mirror of the buffer. */
        int client = 0;
        for (int k = 0; k <= HWGL_A_WEIGHT; k++)
            client |= cs->fixed[k].enabled && !cs->fixed[k].buffer;
        for (int u = 0; u < MAX_UNITS; u++)
            client |= cs->tex[u].enabled && !cs->tex[u].buffer;
        for (int i = 0; i < MAX_ATTRIBS; i++)
            client |= cs->attr[i].enabled && !cs->attr[i].buffer;
        idx = NULL;
        if (client) {
            const struct shadow *sh = shadow_of(cs->bound_element, 0);
            size_t off = (size_t)(uintptr_t)indices, need = (size_t)count * type_bytes(type);
            if (sh && off <= sh->size && need <= sh->size - off)
                idx = sh->data + off;
            else
                hwgl_unimpl("glDrawElements from an index buffer not uploaded as one");
        }
        if (!idx) {
            send_arrays(0, -1);
            draw_elements_buffer(mode, count, type, indices);
            hwgl_unlock();
            return;
        }
    }
    GLint lo = 0x7fffffff, hi = -1;
    for (GLsizei i = 0; i < count; i++) {
        GLint v = type == 0x1401 ? ((const uint8_t *)idx)[i]
                : type == 0x1403 ? ((const uint16_t *)idx)[i]
                : (GLint)((const uint32_t *)idx)[i];
        if (v < lo)
            lo = v;
        if (v > hi)
            hi = v;
    }
    send_arrays(lo, hi);
    if (cs->bound_element) {
        draw_elements_buffer(mode, count, type, indices);
    } else {
        hwgl_begin(HWGL_OP_G_DRAW_ELEMENTS_DATA);
        hwgl_put32(mode);
        hwgl_put32((uint32_t)count);
        hwgl_put32(type);
        hwgl_put_blob(indices, (size_t)count * type_bytes(type));
        hwgl_end();
    }
    hwgl_unlock();
}

EXPORT void glShaderSource(GLuint shader, GLsizei count, const GLchar *const *src, const GLint *len)
{
    hwgl_lock();
    hwgl_begin(HWGL_OP_G_SHADER_SOURCE);
    hwgl_put32(shader);
    hwgl_put32((uint32_t)count);
    for (GLsizei i = 0; i < count; i++) {
        size_t n = len && len[i] >= 0 ? (size_t)len[i] : (src[i] ? strlen(src[i]) : 0);
        hwgl_put_blob(src[i] ? src[i] : "", n);
    }
    hwgl_end();
    hwgl_unlock();
}

EXPORT const GLubyte *glGetString(GLenum name)
{
    static struct { GLenum name; char *s; } cache[8];
    for (int i = 0; i < 8; i++)
        if (cache[i].s && cache[i].name == name)
            return (const GLubyte *)cache[i].s;
    hwgl_lock();
    hwgl_begin(HWGL_OP_G_GET_STRING);
    hwgl_put32(name);
    hwgl_end();
    hwgl_call();
    uint32_t n = hwgl_get32();
    char *s = NULL;
    if (n != HWGL_NULL && ipos + n <= ilen) {
        s = calloc(1, (size_t)n + 1);
        if (s)
            memcpy(s, ibuf + ipos, n);
    }
    hwgl_unlock();
    if (!s)
        return NULL;
    for (int i = 0; i < 8; i++)
        if (!cache[i].s) {
            cache[i].name = name;
            cache[i].s = s;
            break;
        }
    return (const GLubyte *)s;
}

EXPORT void glFlush(void)
{
    hwgl_enc_glFlush();
    hwgl_lock();
    flush();
    hwgl_unlock();
}

EXPORT void glFinish(void) { hwgl_enc_glFinish(); }
EXPORT GLenum glGetError(void)
{
    hwgl_lock();
    GLenum e = cs->error;
    cs->error = 0;
    hwgl_unlock();
    return e ? e : hwgl_enc_glGetError();
}

EXPORT void *glMapBufferOES(GLenum t, GLenum a) { (void)t; (void)a; hwgl_unimpl("glMapBufferOES"); return NULL; }
EXPORT GLboolean glUnmapBufferOES(GLenum t) { (void)t; hwgl_unimpl("glUnmapBufferOES"); return 0; }
EXPORT void glGetBufferPointervOES(GLenum t, GLenum p, void **v) { (void)t; (void)p; if (v) *v = NULL; hwgl_unimpl("glGetBufferPointervOES"); }
EXPORT void glEGLImageTargetTexture2DOES(GLenum t, void *i) { (void)t; (void)i; hwgl_unimpl("glEGLImageTargetTexture2DOES"); }
EXPORT void glEGLImageTargetRenderbufferStorageOES(GLenum t, void *i) { (void)t; (void)i; hwgl_unimpl("glEGLImageTargetRenderbufferStorageOES"); }

/* -------------------------------------------------------------- Wayland */

/* struct wl_egl_window from wayland-egl-backend.h, version 3: libwayland-egl
 * keeps this layout for drivers, and the window SDL hands to
 * eglCreateWindowSurface is one. */
struct wl_egl_window {
    const intptr_t version;
    int width, height, dx, dy;
    int attached_width, attached_height;
    void *driver_private;
    void (*resize_callback)(struct wl_egl_window *, void *);
    void (*destroy_window_callback)(void *);
    struct wl_surface *surface;
};

/* One on screen, one the GPU is still copying into, one being handed over,
 * one spare for the compositor's late release. */
#define SLOTS 4

struct surface {
    int window;
    uint32_t id;
    struct wl_egl_window *win;
    int w, h;
    int gpu;           /* buf[] are gralloc buffers through android_wlegl */
    int pending;       /* the slot the helper has not handed back yet, or -1 */
    struct wl_callback *frame;  /* the compositor has not asked for a frame yet */
    int fd;
    size_t size;
    struct wl_shm_pool *pool;
    struct wl_buffer *buf[SLOTS];
    int busy[SLOTS];
};

static struct wl_display *wl_dpy;
static struct wl_event_queue *queue;
static struct wl_shm *shm;
static struct android_wlegl *wlegl;
static int swap_interval = -1;   /* -1: not yet read from PDK_HWGL_SWAP_INTERVAL */

static void reg_global(void *d, struct wl_registry *r, uint32_t name,
                       const char *iface, uint32_t ver)
{
    (void)d; (void)ver;
    if (!strcmp(iface, "wl_shm"))
        shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "android_wlegl"))
        wlegl = wl_registry_bind(r, name, &android_wlegl_interface, 1);
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener reg_listener = { reg_global, reg_remove };

static int wayland_setup(void)
{
    if (shm)
        return 0;
    if (!wl_dpy)
        return -1;
    queue = wl_display_create_queue(wl_dpy);
    struct wl_display *wrap = wl_proxy_create_wrapper(wl_dpy);
    wl_proxy_set_queue((struct wl_proxy *)wrap, queue);
    struct wl_registry *reg = wl_display_get_registry(wrap);
    wl_proxy_wrapper_destroy(wrap);
    wl_registry_add_listener(reg, &reg_listener, NULL);
    wl_display_roundtrip_queue(wl_dpy, queue);
    wl_registry_destroy(reg);
    return shm ? 0 : -1;
}

static void buf_release(void *data, struct wl_buffer *b)
{
    (void)b;
    *(int *)data = 0;
}
static const struct wl_buffer_listener buf_listener = { buf_release };

static void drop_buffers(struct surface *s)
{
    s->gpu = 0;
    s->pending = -1;
    if (s->frame) {
        wl_callback_destroy(s->frame);
        s->frame = NULL;
    }
    for (int i = 0; i < SLOTS; i++)
        if (s->buf[i]) {
            wl_buffer_destroy(s->buf[i]);
            s->buf[i] = NULL;
            s->busy[i] = 0;
        }
    if (s->pool) {
        wl_shm_pool_destroy(s->pool);
        s->pool = NULL;
    }
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
}

/* Frame memory for SLOTS frames, shared with the helper (which writes) and
 * the compositor (which reads). */
static int make_buffers(struct surface *s)
{
    s->size = (size_t)s->w * (size_t)s->h * 4;
    s->fd = memfd_create("hwgl-frame", MFD_CLOEXEC);
    if (s->fd < 0 || ftruncate(s->fd, (off_t)(s->size * SLOTS)) < 0)
        return -1;
    s->pool = wl_shm_create_pool(shm, s->fd, (int32_t)(s->size * SLOTS));
    for (int i = 0; i < SLOTS; i++) {
        s->buf[i] = wl_shm_pool_create_buffer(s->pool, (int32_t)(s->size * i), s->w, s->h,
                                              s->w * 4, WL_SHM_FORMAT_XRGB8888);
        wl_buffer_add_listener(s->buf[i], &buf_listener, &s->busy[i]);
    }
    return 0;
}

static void frame_done(void *data, struct wl_callback *cb, uint32_t t)
{
    (void)t;
    wl_callback_destroy(cb);
    *(struct wl_callback **)data = NULL;
}
static const struct wl_callback_listener frame_listener = { frame_done };

/* The helper's gralloc buffers for the window as wl_buffers: the compositor
 * reads what the GPU drew, without a copy through memory. 0 when the helper
 * or the compositor cannot do that, and the window has no buffers yet. */
static int gpu_buffers(struct surface *s)
{
    static int off = -1;
    if (off < 0) {
        const char *e = getenv("PDK_HWGL_SHM");
        off = e && *e == '1';
    }
    if (off || !wlegl)
        return 0;
    hwgl_begin(HWGL_OP_E_GPU_BUFFERS);
    hwgl_put32(s->id);
    hwgl_end();
    hwgl_call();
    if (!hwgl_get32())
        return 0;
    int fds[32], used = 0, ok = 1;
    uint32_t n = hwgl_get32();
    struct { uint32_t w, h, stride, format, usage, ni, nf; int32_t ints[256]; } b[SLOTS];
    if (n != SLOTS)
        ok = 0;
    for (uint32_t i = 0; ok && i < n; i++) {
        b[i].w = hwgl_get32();
        b[i].h = hwgl_get32();
        b[i].stride = hwgl_get32();
        b[i].format = hwgl_get32();
        b[i].usage = hwgl_get32();
        b[i].ni = hwgl_get32();
        b[i].nf = hwgl_get32();
        if (b[i].ni > 256 || b[i].nf > 4) {
            ok = 0;
            break;
        }
        for (uint32_t k = 0; k < b[i].ni; k++)
            b[i].ints[k] = (int32_t)hwgl_get32();
    }
    /* The fds follow the reply as their own message whenever it said ok. */
    int nfd = recv_fds(fds, 32);
    for (uint32_t i = 0; ok && i < n; i++) {
        if (used + (int)b[i].nf > nfd) {
            ok = 0;
            break;
        }
        struct wl_array ints;
        wl_array_init(&ints);
        int32_t *d = wl_array_add(&ints, b[i].ni * sizeof(int32_t));
        if (!d) {
            wl_array_release(&ints);
            ok = 0;
            break;
        }
        memcpy(d, b[i].ints, b[i].ni * sizeof(int32_t));
        struct android_wlegl_handle *h = android_wlegl_create_handle(wlegl, (int32_t)b[i].nf, &ints);
        wl_array_release(&ints);
        for (uint32_t k = 0; k < b[i].nf; k++)
            android_wlegl_handle_add_fd(h, fds[used++]);
        s->buf[i] = android_wlegl_create_buffer(wlegl, (int32_t)b[i].w, (int32_t)b[i].h,
                                                (int32_t)b[i].stride, (int32_t)b[i].format,
                                                (int32_t)b[i].usage, h);
        android_wlegl_handle_destroy(h);
        wl_buffer_add_listener(s->buf[i], &buf_listener, &s->busy[i]);
        s->busy[i] = 0;
    }
    for (int i = 0; i < nfd; i++)
        close(fds[i]);     /* libwayland sent its own duplicates */
    if (!ok) {
        logf_("the helper's gralloc buffers did not arrive whole");
        for (int i = 0; i < SLOTS; i++)
            if (s->buf[i]) {
                wl_buffer_destroy(s->buf[i]);
                s->buf[i] = NULL;
            }
        return 0;
    }
    wl_display_flush(wl_dpy);
    s->gpu = 1;
    if (debug())
        logf_("window %u: %d gralloc frames, stride %u", s->id, SLOTS, b[0].stride);
    return 1;
}

/* Frames through shared memory: the helper reads each one back. Sent as a
 * resize to the same size, which hands the helper the memory. */
static int shm_buffers(struct surface *s)
{
    if (make_buffers(s) < 0)
        return 0;
    hwgl_begin(HWGL_OP_E_RESIZE_WINDOW);
    hwgl_put32(s->id);
    hwgl_put32((uint32_t)s->w);
    hwgl_put32((uint32_t)s->h);
    hwgl_put32(SLOTS);
    hwgl_end();
    flush_with_fd(s->fd);
    hwgl_call();
    return (int)hwgl_get32();
}

/* ------------------------------------------------------------------ EGL */

static EGLint egl_error = EGL_SUCCESS;
static int egl_ready;
static EGLContext cur_ctx = EGL_NO_CONTEXT;
static EGLSurface cur_draw = EGL_NO_SURFACE, cur_read = EGL_NO_SURFACE;
#define DPY ((EGLDisplay)(uintptr_t)1)

static EGLBoolean fail(EGLint e)
{
    egl_error = e;
    return EGL_FALSE;
}

static int dpy_ok(EGLDisplay d)
{
    if (d != DPY) {
        egl_error = EGL_BAD_DISPLAY;
        return 0;
    }
    if (!egl_ready) {
        egl_error = EGL_NOT_INITIALIZED;
        return 0;
    }
    return 1;
}

EXPORT EGLint eglGetError(void)
{
    EGLint e = egl_error;
    egl_error = EGL_SUCCESS;
    return e;
}

EXPORT EGLDisplay eglGetDisplay(EGLNativeDisplayType nd)
{
    if (nd)
        wl_dpy = (struct wl_display *)nd;
    return DPY;
}

EXPORT EGLDisplay eglGetPlatformDisplay(EGLenum plat, void *nd, const EGLAttrib *a)
{
    (void)a;
    if (plat != EGL_PLATFORM_WAYLAND_KHR) {
        egl_error = EGL_BAD_PARAMETER;
        return EGL_NO_DISPLAY;
    }
    return eglGetDisplay((EGLNativeDisplayType)nd);
}

EXPORT EGLDisplay eglGetPlatformDisplayEXT(EGLenum plat, void *nd, const EGLint *a)
{
    (void)a;
    return eglGetPlatformDisplay(plat, nd, NULL);
}

EXPORT EGLBoolean eglInitialize(EGLDisplay d, EGLint *major, EGLint *minor)
{
    if (d != DPY)
        return fail(EGL_BAD_DISPLAY);
    if (!egl_ready) {
        hwgl_lock();
        hwgl_begin(HWGL_OP_E_INIT);
        hwgl_end();
        hwgl_call();
        egl_ready = (int)hwgl_get32();
        hwgl_unlock();
        if (!egl_ready)
            return fail(EGL_NOT_INITIALIZED);
    }
    if (major)
        *major = 1;
    if (minor)
        *minor = 4;
    return EGL_TRUE;
}

EXPORT EGLBoolean eglTerminate(EGLDisplay d) { return d == DPY ? EGL_TRUE : fail(EGL_BAD_DISPLAY); }
EXPORT EGLBoolean eglReleaseThread(void) { return EGL_TRUE; }
EXPORT EGLBoolean eglBindAPI(EGLenum api) { return api == EGL_OPENGL_ES_API ? EGL_TRUE : fail(EGL_BAD_PARAMETER); }
EXPORT EGLenum eglQueryAPI(void) { return EGL_OPENGL_ES_API; }

EXPORT const char *eglQueryString(EGLDisplay d, EGLint name)
{
    if (d == EGL_NO_DISPLAY && name == EGL_EXTENSIONS)
        return "EGL_EXT_client_extensions EGL_EXT_platform_base EGL_KHR_platform_wayland "
               "EGL_EXT_platform_wayland";
    if (!dpy_ok(d))
        return NULL;
    switch (name) {
    case EGL_VENDOR: return "pdk-luneos hwgl";
    case EGL_VERSION: return "1.4 hwgl";
    case EGL_CLIENT_APIS: return "OpenGL_ES";
    case EGL_EXTENSIONS: return "EGL_KHR_create_context EGL_KHR_surfaceless_context";
    }
    egl_error = EGL_BAD_PARAMETER;
    return NULL;
}

static size_t attrib_len(const EGLint *a)
{
    size_t n = 0;
    if (!a)
        return 0;
    while (a[n] != EGL_NONE)
        n += 2;
    return n + 1;
}

static EGLBoolean configs_reply(EGLConfig *configs, EGLint size, EGLint *num)
{
    uint32_t ok = hwgl_get32();
    uint32_t n = hwgl_get32();
    EGLint got = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t id = hwgl_get32();
        if (configs && got < size)
            configs[got++] = (EGLConfig)(uintptr_t)id;
    }
    if (num)
        *num = configs ? got : (EGLint)n;
    return ok ? EGL_TRUE : EGL_FALSE;
}

EXPORT EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *attr, EGLConfig *configs,
                                  EGLint size, EGLint *num)
{
    if (!dpy_ok(d))
        return EGL_FALSE;
    if (!num)
        return fail(EGL_BAD_PARAMETER);
    /* The helper draws into pbuffers: ask it for those in place of windows. */
    size_t n = attrib_len(attr);
    EGLint *a = calloc(n ? n : 1, sizeof *a);
    if (!a)
        return fail(EGL_BAD_ALLOC);
    if (n)
        memcpy(a, attr, n * sizeof *a);
    else
        a[0] = EGL_NONE;
    for (size_t i = 0; i + 1 < n; i += 2)
        if (a[i] == EGL_SURFACE_TYPE && a[i + 1] != EGL_DONT_CARE) {
            if (a[i + 1] & EGL_WINDOW_BIT)
                a[i + 1] = (a[i + 1] & ~EGL_WINDOW_BIT) | EGL_PBUFFER_BIT;
            a[i + 1] &= EGL_PBUFFER_BIT;
        } else if (a[i] == EGL_NATIVE_VISUAL_ID || a[i] == EGL_NATIVE_RENDERABLE) {
            a[i + 1] = EGL_DONT_CARE;
        }
    hwgl_lock();
    hwgl_begin(HWGL_OP_E_CHOOSE_CONFIG);
    hwgl_put_blob(a, (n ? n : 1) * sizeof *a);
    hwgl_put32(configs ? (uint32_t)size : 0);
    hwgl_end();
    hwgl_call();
    EGLBoolean r = configs_reply(configs, size, num);
    hwgl_unlock();
    free(a);
    return r;
}

EXPORT EGLBoolean eglGetConfigs(EGLDisplay d, EGLConfig *configs, EGLint size, EGLint *num)
{
    if (!dpy_ok(d))
        return EGL_FALSE;
    if (!num)
        return fail(EGL_BAD_PARAMETER);
    hwgl_lock();
    hwgl_begin(HWGL_OP_E_GET_CONFIGS);
    hwgl_put32(configs ? (uint32_t)size : 0);
    hwgl_end();
    hwgl_call();
    EGLBoolean r = configs_reply(configs, size, num);
    hwgl_unlock();
    return r;
}

EXPORT EGLBoolean eglGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint attr, EGLint *v)
{
    if (!dpy_ok(d))
        return EGL_FALSE;
    if (attr == EGL_NATIVE_VISUAL_ID || attr == EGL_NATIVE_VISUAL_TYPE) {
        *v = 0;
        return EGL_TRUE;
    }
    hwgl_lock();
    hwgl_begin(HWGL_OP_E_CONFIG_ATTRIB);
    hwgl_put32((uint32_t)(uintptr_t)c);
    hwgl_put32((uint32_t)attr);
    hwgl_end();
    hwgl_call();
    uint32_t ok = hwgl_get32();
    EGLint val = (EGLint)hwgl_get32();
    hwgl_unlock();
    if (!ok)
        return fail(EGL_BAD_ATTRIBUTE);
    if (attr == EGL_SURFACE_TYPE && (val & EGL_PBUFFER_BIT))
        val |= EGL_WINDOW_BIT;
    *v = val;
    return EGL_TRUE;
}

EXPORT EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *attr)
{
    if (!dpy_ok(d))
        return EGL_NO_CONTEXT;
    size_t n = attrib_len(attr);
    EGLint none = EGL_NONE;
    EGLint version = 1;
    for (size_t i = 0; i + 1 < n; i += 2)
        if (attr[i] == EGL_CONTEXT_CLIENT_VERSION)
            version = attr[i + 1];
    hwgl_lock();
    hwgl_begin(HWGL_OP_E_CREATE_CONTEXT);
    hwgl_put32((uint32_t)(uintptr_t)c);
    hwgl_put32((uint32_t)(uintptr_t)share);
    hwgl_put_blob(n ? (const void *)attr : &none, (n ? n : 1) * sizeof(EGLint));
    hwgl_end();
    hwgl_call();
    uint32_t id = hwgl_get32();
    EGLint err = (EGLint)hwgl_get32();
    struct cstate *st = id ? cstate_new(id, (uint32_t)(uintptr_t)share, version) : NULL;
    hwgl_unlock();
    if (id && !st) {
        eglDestroyContext(d, (EGLContext)(uintptr_t)id);
        id = 0;
        err = EGL_BAD_ALLOC;
    }
    if (!id) {
        egl_error = err ? err : EGL_BAD_ALLOC;
        return EGL_NO_CONTEXT;
    }
    if (debug())
        logf_("context %u, GLES %d", id, version);
    return (EGLContext)(uintptr_t)id;
}

EXPORT EGLBoolean eglDestroyContext(EGLDisplay d, EGLContext c)
{
    if (!dpy_ok(d))
        return EGL_FALSE;
    hwgl_lock();
    hwgl_begin(HWGL_OP_E_DESTROY_CONTEXT);
    hwgl_put32((uint32_t)(uintptr_t)c);
    hwgl_end();
    hwgl_call();
    uint32_t ok = hwgl_get32();
    struct cstate *st = ok ? cstate_of((uint32_t)(uintptr_t)c) : NULL;
    if (st && st == cs)
        st->doomed = 1;          /* EGL frees a current context when released */
    else if (st)
        context_gone(st);
    hwgl_unlock();
    return ok ? EGL_TRUE : fail(EGL_BAD_CONTEXT);
}

EXPORT EGLBoolean eglQueryContext(EGLDisplay d, EGLContext c, EGLint attr, EGLint *v)
{
    if (!dpy_ok(d))
        return EGL_FALSE;
    hwgl_lock();
    const struct cstate *st = cstate_of((uint32_t)(uintptr_t)c);
    EGLint version = st ? st->version : 0;
    hwgl_unlock();
    if (!version)
        return fail(EGL_BAD_CONTEXT);
    if (attr == EGL_CONTEXT_CLIENT_VERSION) {
        *v = version;
        return EGL_TRUE;
    }
    if (attr == EGL_CONTEXT_CLIENT_TYPE) {
        *v = EGL_OPENGL_ES_API;
        return EGL_TRUE;
    }
    if (attr == EGL_RENDER_BUFFER) {
        *v = EGL_BACK_BUFFER;
        return EGL_TRUE;
    }
    return fail(EGL_BAD_ATTRIBUTE);
}

static EGLSurface window_surface(EGLConfig c, struct wl_egl_window *win)
{
    if (!win)
        return (EGLSurface)(uintptr_t)fail(EGL_BAD_NATIVE_WINDOW);
    if (wayland_setup() < 0) {
        logf_("no wl_shm on the title's Wayland display");
        egl_error = EGL_BAD_NATIVE_WINDOW;
        return EGL_NO_SURFACE;
    }
    struct surface *s = calloc(1, sizeof *s);
    if (!s)
        return (EGLSurface)(uintptr_t)fail(EGL_BAD_ALLOC);
    s->window = 1;
    s->win = win;
    s->fd = -1;
    s->pending = -1;
    s->w = win->width > 0 ? win->width : 1;
    s->h = win->height > 0 ? win->height : 1;
    hwgl_lock();
    hwgl_begin(HWGL_OP_E_CREATE_WINDOW);
    hwgl_put32((uint32_t)(uintptr_t)c);
    hwgl_put32((uint32_t)s->w);
    hwgl_put32((uint32_t)s->h);
    hwgl_put32(SLOTS);
    hwgl_end();
    hwgl_call();
    s->id = hwgl_get32();
    EGLint err = (EGLint)hwgl_get32();
    if (s->id && !gpu_buffers(s) && !shm_buffers(s)) {
        hwgl_begin(HWGL_OP_E_DESTROY_SURFACE);
        hwgl_put32(s->id);
        hwgl_end();
        hwgl_call();
        s->id = 0;
        err = EGL_BAD_ALLOC;
    }
    hwgl_unlock();
    if (!s->id) {
        drop_buffers(s);
        free(s);
        egl_error = err ? err : EGL_BAD_ALLOC;
        return EGL_NO_SURFACE;
    }
    if (debug())
        logf_("window surface %u, %dx%d", s->id, s->w, s->h);
    return (EGLSurface)s;
}

EXPORT EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c, EGLNativeWindowType w, const EGLint *a)
{
    (void)a;
    if (!dpy_ok(d))
        return EGL_NO_SURFACE;
    return window_surface(c, (struct wl_egl_window *)w);
}

EXPORT EGLSurface eglCreatePlatformWindowSurface(EGLDisplay d, EGLConfig c, void *w, const EGLAttrib *a)
{
    (void)a;
    if (!dpy_ok(d))
        return EGL_NO_SURFACE;
    return window_surface(c, w);
}

EXPORT EGLSurface eglCreatePlatformWindowSurfaceEXT(EGLDisplay d, EGLConfig c, void *w, const EGLint *a)
{
    (void)a;
    if (!dpy_ok(d))
        return EGL_NO_SURFACE;
    return window_surface(c, w);
}

EXPORT EGLSurface eglCreatePbufferSurface(EGLDisplay d, EGLConfig c, const EGLint *attr)
{
    if (!dpy_ok(d))
        return EGL_NO_SURFACE;
    size_t n = attrib_len(attr);
    EGLint none = EGL_NONE;
    struct surface *s = calloc(1, sizeof *s);
    if (!s)
        return (EGLSurface)(uintptr_t)fail(EGL_BAD_ALLOC);
    s->fd = -1;
    for (size_t i = 0; i + 1 < n; i += 2) {
        if (attr[i] == EGL_WIDTH)
            s->w = attr[i + 1];
        if (attr[i] == EGL_HEIGHT)
            s->h = attr[i + 1];
    }
    hwgl_lock();
    hwgl_begin(HWGL_OP_E_CREATE_PBUFFER);
    hwgl_put32((uint32_t)(uintptr_t)c);
    hwgl_put_blob(n ? (const void *)attr : &none, (n ? n : 1) * sizeof(EGLint));
    hwgl_end();
    hwgl_call();
    s->id = hwgl_get32();
    EGLint err = (EGLint)hwgl_get32();
    hwgl_unlock();
    if (!s->id) {
        free(s);
        egl_error = err ? err : EGL_BAD_ALLOC;
        return EGL_NO_SURFACE;
    }
    return (EGLSurface)s;
}

EXPORT EGLBoolean eglDestroySurface(EGLDisplay d, EGLSurface surf)
{
    if (!dpy_ok(d))
        return EGL_FALSE;
    struct surface *s = surf;
    if (!s)
        return fail(EGL_BAD_SURFACE);
    hwgl_lock();
    hwgl_begin(HWGL_OP_E_DESTROY_SURFACE);
    hwgl_put32(s->id);
    hwgl_end();
    hwgl_call();
    hwgl_get32();
    hwgl_unlock();
    drop_buffers(s);
    free(s);
    return EGL_TRUE;
}

EXPORT EGLBoolean eglQuerySurface(EGLDisplay d, EGLSurface surf, EGLint attr, EGLint *v)
{
    if (!dpy_ok(d))
        return EGL_FALSE;
    struct surface *s = surf;
    if (!s)
        return fail(EGL_BAD_SURFACE);
    switch (attr) {
    case EGL_WIDTH: *v = s->w; return EGL_TRUE;
    case EGL_HEIGHT: *v = s->h; return EGL_TRUE;
    case EGL_RENDER_BUFFER: *v = s->window ? EGL_BACK_BUFFER : EGL_SINGLE_BUFFER; return EGL_TRUE;
    case EGL_SWAP_BEHAVIOR: *v = EGL_BUFFER_DESTROYED; return EGL_TRUE;
    case EGL_CONFIG_ID: *v = 0; return EGL_TRUE;
    }
    return fail(EGL_BAD_ATTRIBUTE);
}

EXPORT EGLBoolean eglSurfaceAttrib(EGLDisplay d, EGLSurface s, EGLint a, EGLint v)
{
    (void)s; (void)a; (void)v;
    return dpy_ok(d) ? EGL_TRUE : EGL_FALSE;
}

EXPORT EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext c)
{
    if (d != DPY)
        return fail(EGL_BAD_DISPLAY);
    struct surface *sd = draw, *sr = read;
    hwgl_lock();
    hwgl_begin(HWGL_OP_E_MAKE_CURRENT);
    hwgl_put32(sd ? sd->id : 0);
    hwgl_put32(sr ? sr->id : 0);
    hwgl_put32((uint32_t)(uintptr_t)c);
    hwgl_end();
    hwgl_call();
    uint32_t ok = hwgl_get32();
    EGLint err = (EGLint)hwgl_get32();
    if (ok) {
        struct cstate *was = cs, *now = cstate_of((uint32_t)(uintptr_t)c);
        cs = now ? now : &no_context;
        if (was != cs && was->doomed)
            context_gone(was);
    }
    hwgl_unlock();
    if (!ok)
        return fail(err ? err : EGL_BAD_MATCH);
    cur_ctx = c;
    cur_draw = draw;
    cur_read = read;
    return EGL_TRUE;
}

EXPORT EGLContext eglGetCurrentContext(void) { return cur_ctx; }
EXPORT EGLDisplay eglGetCurrentDisplay(void) { return cur_ctx ? DPY : EGL_NO_DISPLAY; }
EXPORT EGLSurface eglGetCurrentSurface(EGLint which) { return which == EGL_READ ? cur_read : cur_draw; }
EXPORT EGLBoolean eglSwapInterval(EGLDisplay d, EGLint i)
{
    const char *e = getenv("PDK_HWGL_SWAP_INTERVAL");
    if (debug())
        logf_("swap interval %d%s", i, e && *e ? " (overridden)" : "");
    if (!(e && *e))
        swap_interval = i;
    return dpy_ok(d) ? EGL_TRUE : EGL_FALSE;
}
EXPORT EGLBoolean eglWaitClient(void) { glFinish(); return EGL_TRUE; }
EXPORT EGLBoolean eglWaitGL(void) { glFinish(); return EGL_TRUE; }
EXPORT EGLBoolean eglWaitNative(EGLint e) { (void)e; return EGL_TRUE; }

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

EXPORT EGLBoolean eglSwapBuffers(EGLDisplay d, EGLSurface surf)
{
    static long frames;
    static double t0;
    if (!dpy_ok(d))
        return EGL_FALSE;
    struct surface *s = surf;
    if (!s)
        return fail(EGL_BAD_SURFACE);
    if (!s->window)
        return EGL_TRUE;

    static double t_wait, t_call, t_last, t_frame;
    static int no_commit = -1;
    if (no_commit < 0) {
        const char *e = getenv("PDK_HWGL_NOCOMMIT");
        no_commit = e && *e == '1';
    }
    double ta = debug() ? now() : 0;

    if (swap_interval < 0) {
        const char *e = getenv("PDK_HWGL_SWAP_INTERVAL");
        swap_interval = e && *e ? (int)strtol(e, NULL, 10) : 1;
    }
    /* Swap interval 1, as Mesa keeps it: no new frame until the compositor
     * has shown the last one. */
    while (s->frame && swap_interval > 0)
        if (wl_display_dispatch_queue(wl_dpy, queue) < 0)
            return fail(EGL_BAD_NATIVE_WINDOW);

    /* A slot the compositor has given back. */
    int slot = -1;
    for (;;) {
        wl_display_dispatch_queue_pending(wl_dpy, queue);
        for (int i = 0; i < SLOTS; i++)
            if (!s->busy[i] && i != s->pending) {
                slot = i;
                break;
            }
        if (slot >= 0)
            break;
        if (wl_display_dispatch_queue(wl_dpy, queue) < 0)
            return fail(EGL_BAD_NATIVE_WINDOW);
    }

    double tb = debug() ? now() : 0;
    hwgl_lock();
    hwgl_begin(HWGL_OP_E_SWAP);
    hwgl_put32(s->id);
    hwgl_put32((uint32_t)slot);
    hwgl_end();
    hwgl_call();
    uint32_t ok = hwgl_get32();
    uint32_t ready = hwgl_get32();
    hwgl_unlock();
    if (!ok)
        return fail(EGL_BAD_SURFACE);
    /* The helper may hand back the frame before this one (gpu_present). */
    s->pending = ready == (uint32_t)slot ? -1 : slot;
    if (debug()) {
        double tc = now();
        t_wait += tb - ta;
        t_call += tc - tb;
        if (t_last)
            t_frame += ta - t_last;
        t_last = tc;
    }
    if (no_commit)
        return EGL_TRUE;

    if (ready < SLOTS) {
        s->busy[ready] = 1;
        if (swap_interval > 0 && !s->frame) {
            struct wl_surface *ws = wl_proxy_create_wrapper(s->win->surface);
            wl_proxy_set_queue((struct wl_proxy *)ws, queue);
            s->frame = wl_surface_frame(ws);
            wl_proxy_wrapper_destroy(ws);
            wl_callback_add_listener(s->frame, &frame_listener, &s->frame);
        }
        wl_surface_attach(s->win->surface, s->buf[ready], 0, 0);
        wl_surface_damage(s->win->surface, 0, 0, INT32_MAX, INT32_MAX);
        wl_surface_commit(s->win->surface);
        wl_display_flush(wl_dpy);
        s->win->attached_width = s->w;
        s->win->attached_height = s->h;
    }

    /* The title resized its window: the next frame is drawn at the new size. */
    if (s->win->width > 0 && s->win->height > 0 &&
        (s->win->width != s->w || s->win->height != s->h)) {
        drop_buffers(s);
        s->w = s->win->width;
        s->h = s->win->height;
        hwgl_lock();
        hwgl_begin(HWGL_OP_E_RESIZE_WINDOW);
        hwgl_put32(s->id);
        hwgl_put32((uint32_t)s->w);
        hwgl_put32((uint32_t)s->h);
        hwgl_put32(SLOTS);
        hwgl_end();
        hwgl_call();
        if (hwgl_get32() && !gpu_buffers(s) && !shm_buffers(s))
            logf_("window %u: no frames at %dx%d", s->id, s->w, s->h);
        hwgl_unlock();
    }

    if (debug()) {
        double t = now();
        if (!t0)
            t0 = t;
        if (++frames % 120 == 0) {
            logf_("%ld frames, %.1f fps over the last 120; per frame: drawing %.1f ms, "
                  "waiting for a buffer %.1f ms, swap call %.1f ms", frames, 120.0 / (t - t0),
                  t_frame * 1000 / 120, t_wait * 1000 / 120, t_call * 1000 / 120);
            t_frame = t_wait = t_call = 0;
            t0 = t;
        }
    }
    return EGL_TRUE;
}

EXPORT EGLBoolean eglSwapBuffersWithDamageKHR(EGLDisplay d, EGLSurface s, const EGLint *r, EGLint n)
{
    (void)r; (void)n;
    return eglSwapBuffers(d, s);
}

EXPORT EGLBoolean eglSwapBuffersWithDamageEXT(EGLDisplay d, EGLSurface s, const EGLint *r, EGLint n)
{
    (void)r; (void)n;
    return eglSwapBuffers(d, s);
}

EXPORT EGLBoolean eglCopyBuffers(EGLDisplay d, EGLSurface s, EGLNativePixmapType p)
{
    (void)d; (void)s; (void)p;
    hwgl_unimpl("eglCopyBuffers");
    return fail(EGL_BAD_NATIVE_PIXMAP);
}

EXPORT EGLBoolean eglBindTexImage(EGLDisplay d, EGLSurface s, EGLint b) { (void)d; (void)s; (void)b; hwgl_unimpl("eglBindTexImage"); return fail(EGL_BAD_SURFACE); }
EXPORT EGLBoolean eglReleaseTexImage(EGLDisplay d, EGLSurface s, EGLint b) { (void)d; (void)s; (void)b; return fail(EGL_BAD_SURFACE); }
EXPORT EGLSurface eglCreatePixmapSurface(EGLDisplay d, EGLConfig c, EGLNativePixmapType p, const EGLint *a)
{
    (void)d; (void)c; (void)p; (void)a;
    hwgl_unimpl("eglCreatePixmapSurface");
    egl_error = EGL_BAD_NATIVE_PIXMAP;
    return EGL_NO_SURFACE;
}

typedef void (*proc_t)(void);

EXPORT proc_t eglGetProcAddress(const char *name)
{
    static void *self;
    if (!name)
        return NULL;
    if (!self) {
        /* Found through a hidden function: the exported eglGetProcAddress may
         * be another library's (the GLES 1 shim has one), and its file would
         * hand that library's functions back as ours. */
        Dl_info info;
        if (dladdr((void *)fail, &info))
            self = dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
    }
    void *p = self ? dlsym(self, name) : NULL;
    if (!p && debug())
        logf_("eglGetProcAddress(%s): none", name);
    return (proc_t)p;
}
