// Runs MotionApps' Palm OS engine, unmodified, where webOS is not.
//
// Classic for webOS was Palm OS 5 for ARM running natively on a Linux layer,
// libMA_PalmosLinuxDal.so. Its PalmClassic was a Luna service that forked and
// called PartsMain() there; MAPartsAdapter.so, a WebKit plugin, showed the
// result. This file is the fork, host.c the plugin, and nothing is left of
// the service.
//
// What the engine expects of webOS is answered here, by functions of the
// executable's own that come before the C library's for every library it
// loads. They are inert until classic_engine_run() (the host's side of the
// fork goes straight through):
//
// - paths below /var/lib/palmos, /usr/lib/palmos and /tmp go to the folders
//   in struct classic_dirs. webOS had a script bind-mount them, as root;
// - the frame buffer, a System V segment, is the host's shared mapping. Most
//   phone kernels have no System V shared memory;
// - the console ioctls succeed and do nothing. The engine puts /dev/tty0 into
//   graphics mode and turns its blanking off;
// - serial ports do not exist: /dev/ttyS0 can be the phone's own console;
// - no system() and no unmounting. It formats and unmounts cards so. popen()
//   is left alone: it asks date for the time zone with it;
// - alarms and the alarm sound go out through luna-send, other Luna calls
//   are dropped (classic_luna()).

#define _GNU_SOURCE
#include "engine.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utime.h>

#define EXPORT __attribute__((visibility("default")))

#define PATH_CAP 1024
#define FB_ID    0x50616c6d     // what our shmget() calls the frame buffer

static struct {
    int active;
    struct classic_dirs dirs;
    void *fb;
    const char *app_id;
} eng;

// The C library's function of the same name, looked up once. Threads may
// race to do it and store the same pointer.
#define REAL(name)                                                             \
    static __typeof__(&name) real_##name;                                      \
    if (!real_##name)                                                          \
        real_##name = (__typeof__(&name))dlsym(RTLD_NEXT, #name)

// The C library's headers say these arguments are never NULL, and a compiler
// that believes them drops the test. The engine is not held to that.
static int given(const void *p)
{
    const void *volatile v = p;
    return v != NULL;
}

// path, or where it is on LuneOS; sets errno and gives fail when too long
#define MAPPED(var, path, fail)                                                \
    char var##_buf[PATH_CAP];                                                  \
    const char *var = path;                                                    \
    if (eng.active && given(path)) {                                           \
        var = classic_path(&eng.dirs, path, var##_buf, sizeof(var##_buf));     \
        if (!var) {                                                            \
            errno = ENAMETOOLONG;                                              \
            return fail;                                                       \
        }                                                                      \
    }

// ---------------------------------------------------------------- files

EXPORT int open(const char *path, int flags, ...)
{
    REAL(open);
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    MAPPED(p, path, -1);
    if (eng.active && strcmp(p, "/dev/tty0") == 0)
        p = "/dev/null";
    if (eng.active && strncmp(p, "/dev/ttyS", 9) == 0) {
        errno = ENOENT;
        return -1;
    }
    return real_open(p, flags, mode);
}

EXPORT FILE *fopen(const char *path, const char *mode)
{
    REAL(fopen);
    MAPPED(p, path, NULL);
    return real_fopen(p, mode);
}

EXPORT DIR *opendir(const char *path)
{
    REAL(opendir);
    MAPPED(p, path, NULL);
    return real_opendir(p);
}

EXPORT int mkdir(const char *path, mode_t mode)
{
    REAL(mkdir);
    MAPPED(p, path, -1);
    return real_mkdir(p, mode);
}

EXPORT int rmdir(const char *path)
{
    REAL(rmdir);
    MAPPED(p, path, -1);
    return real_rmdir(p);
}

EXPORT int mkfifo(const char *path, mode_t mode)
{
    REAL(mkfifo);
    MAPPED(p, path, -1);
    return real_mkfifo(p, mode);
}

EXPORT int unlink(const char *path)
{
    REAL(unlink);
    MAPPED(p, path, -1);
    return real_unlink(p);
}

EXPORT int remove(const char *path)
{
    REAL(remove);
    MAPPED(p, path, -1);
    return real_remove(p);
}

EXPORT int rename(const char *from, const char *to)
{
    REAL(rename);
    MAPPED(f, from, -1);
    MAPPED(t, to, -1);
    return real_rename(f, t);
}

EXPORT int utime(const char *path, const struct utimbuf *times)
{
    REAL(utime);
    MAPPED(p, path, -1);
    return real_utime(p, times);
}

EXPORT key_t ftok(const char *path, int id)
{
    REAL(ftok);
    MAPPED(p, path, -1);
    return real_ftok(p, id);
}

// stat() in binaries of the engine's age. glibc keeps it for them alone, at
// its first version and in no header.
typedef int (*xstat_fn)(int, const char *, void *);
EXPORT int __xstat(int version, const char *path, void *st);
EXPORT int __xstat(int version, const char *path, void *st)
{
    static xstat_fn real;
    if (!real)
        real = (xstat_fn)dlsym(RTLD_NEXT, "__xstat");
    if (!real)
        real = (xstat_fn)dlvsym(RTLD_NEXT, "__xstat", "GLIBC_2.4");
    MAPPED(p, path, -1);
    if (!real) {
        errno = ENOSYS;
        return -1;
    }
    return real(version, p, st);
}

// Palm OS counts a card's bytes in 32 bits; a phone's storage overflows them.
// Show at most 1 GB, and no more free than that.
EXPORT int statfs(const char *path, struct statfs *st)
{
    REAL(statfs);
    MAPPED(p, path, -1);
    const int r = real_statfs(p, st);
    if (r == 0 && eng.active && st->f_bsize > 0) {
        const unsigned long long most = (1ull << 30) / (unsigned long long)st->f_bsize;
        if (st->f_blocks > most)
            st->f_blocks = (__typeof__(st->f_blocks))most;
        if (st->f_bfree > most)
            st->f_bfree = (__typeof__(st->f_bfree))most;
        if (st->f_bavail > most)
            st->f_bavail = (__typeof__(st->f_bavail))most;
    }
    return r;
}

// The caller gets its own template back, with the letters that were chosen.
EXPORT int mkstemp(char *template)
{
    REAL(mkstemp);
    MAPPED(p, template, -1);
    if (p == template)
        return real_mkstemp(template);
    const int fd = real_mkstemp(p_buf);
    const size_t n = strlen(template), m = strlen(p_buf);
    if (fd >= 0 && n >= 6 && m >= 6)
        memcpy(template + n - 6, p_buf + m - 6, 6);
    return fd;
}

// ---------------------------------------------------------------- the machine

EXPORT int ioctl(int fd, unsigned long request, ...)
{
    REAL(ioctl);
    va_list ap;
    va_start(ap, request);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (eng.active && (request == 0x541c /* TIOCLINUX */ || request == 0x4b3a /* KDSETMODE */))
        return 0;
    return real_ioctl(fd, request, arg);
}

EXPORT int system(const char *command)
{
    REAL(system);
    if (!eng.active)
        return real_system(command);
    fprintf(stderr, "classic: not running \"%s\"\n", command ? command : "");
    return command ? -1 : 0;
}

// The engine writes small pieces of ARM code, for calls between Palm OS and
// the libraries, and runs them without telling the CPU: its own
// HALInvalidateICache() is empty. What the instruction cache held of those
// pages before is run instead, now and then. It makes each executable when it
// is written, with this.
EXPORT int mprotect(void *addr, size_t len, int prot)
{
    REAL(mprotect);
    const int r = real_mprotect(addr, len, prot);
    if (r == 0 && eng.active && (prot & PROT_EXEC) && (prot & PROT_READ))
        __builtin___clear_cache((char *)addr, (char *)addr + len);
    return r;
}

// Palm OS's modules are shared libraries here. It unloads the ones it could not
// load as well, and dlclose(NULL) is a crash.
EXPORT void *dlopen(const char *file, int mode)
{
    REAL(dlopen);
    void *h = real_dlopen(file, mode);
    if (!h && eng.active)
        fprintf(stderr, "classic: module %s did not load\n", file ? file : "(null)");
    return h;
}

EXPORT int dlclose(void *handle)
{
    REAL(dlclose);
    return given(handle) || !eng.active ? real_dlclose(handle) : 0;
}

EXPORT int umount(const char *target);
EXPORT int umount(const char *target)
{
    REAL(umount);
    if (!eng.active)
        return real_umount(target);
    errno = EPERM;
    return -1;
}

EXPORT int shmget(key_t key, size_t size, int flags)
{
    REAL(shmget);
    if (eng.active && size == PALM_FB_BYTES)
        return FB_ID;
    return real_shmget(key, size, flags);
}

EXPORT void *shmat(int id, const void *addr, int flags)
{
    REAL(shmat);
    if (eng.active && id == FB_ID)
        return eng.fb;
    return real_shmat(id, addr, flags);
}

// ---------------------------------------------------------------- Luna

// LSError as webOS's luna-service2 laid it out; only ever handed back here.
struct ls_error { int word[7]; };

EXPORT int LSErrorInit(struct ls_error *e);
EXPORT void LSErrorFree(struct ls_error *e);
EXPORT int LSRegister(const char *name, void **handle, struct ls_error *e);
EXPORT int LSCall(void *handle, const char *uri, const char *payload, void *callback,
                  void *context, void *token, struct ls_error *e);

EXPORT int LSErrorInit(struct ls_error *e)
{
    memset(e, 0, sizeof(*e));
    return 1;
}

EXPORT void LSErrorFree(struct ls_error *e)
{
    (void)e;
}

EXPORT int LSRegister(const char *name, void **handle, struct ls_error *e)
{
    (void)name;
    (void)e;
    if (handle)
        *handle = &eng;         // only ever compared with NULL and passed back
    return 1;
}

struct luna_call {
    const char *uri;
    char payload[1024];
};

// luna-send is the phone's own, so without the paths and preloads pdk-run
// set for this process.
static void *send_call(void *arg)
{
    struct luna_call *c = arg;
    extern char **environ;
    size_t n = 0, kept = 0;
    while (environ[n])
        n++;
    char **env = calloc(n + 1, sizeof(*env));
    if (env) {
        for (size_t i = 0; i < n; i++)
            if (strncmp(environ[i], "LD_", 3) != 0)
                env[kept++] = environ[i];
        char prog[] = "/usr/bin/luna-send", opt[] = "-n", one[] = "1", uri[128];
        snprintf(uri, sizeof(uri), "%s", c->uri);
        char *argv[] = { prog, opt, one, uri, c->payload, NULL };
        pid_t pid;
        const int err = posix_spawn(&pid, prog, NULL, NULL, argv, env);
        if (err)
            fprintf(stderr, "classic: %s: %s\n", prog, strerror(err));
        else
            while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
                ;
        free(env);
    }
    free(c);
    return NULL;
}

EXPORT int LSCall(void *handle, const char *uri, const char *payload, void *callback,
                  void *context, void *token, struct ls_error *e)
{
    (void)handle;
    (void)callback;
    (void)context;
    (void)token;
    (void)e;
    struct luna_call *c = malloc(sizeof(*c));
    if (!c)
        return 0;
    c->uri = uri ? classic_luna(uri, payload, eng.app_id, c->payload, sizeof(c->payload)) : NULL;
    if (!c->uri) {
        free(c);
        return 1;
    }
    pthread_t t;
    if (pthread_create(&t, NULL, send_call, c) != 0) {
        free(c);
        return 0;
    }
    pthread_detach(t);
    return 1;
}

// ---------------------------------------------------------------- start

int classic_engine_run(const struct classic_dirs *dirs, void *fb, const char *app_id)
{
    // what PalmClassic was linked against, in an order in which each finds
    // the data of those it uses. The rest Palm OS loads itself.
    static const char *const libs[] = {
        "libMA_PartsLib.so", "libMA_PmRomTokenLib.so", "libMA_System.so",
        "libMA_Emul68kStub.so", "libMA_PalmosLinuxDal.so", "libMA_Ui.so", "libMA_PmSystem.so",
    };
    eng.dirs = *dirs;
    eng.fb = fb;
    eng.app_id = app_id;
    eng.active = 1;
    int (*parts_main)(int, void *) = NULL;
    for (size_t i = 0; i < sizeof(libs) / sizeof(libs[0]); i++) {
        void *h = dlopen(libs[i], RTLD_LAZY | RTLD_GLOBAL);
        if (!h) {
            fprintf(stderr, "classic: %s\n", dlerror());
            return -1;
        }
        if (!parts_main)
            parts_main = (int (*)(int, void *))dlsym(h, "PartsMain");
    }
    if (!parts_main) {
        fprintf(stderr, "classic: the engine has no PartsMain\n");
        return -1;
    }
    parts_main(0, NULL);
    fprintf(stderr, "classic: Palm OS returned\n");
    return -1;
}
