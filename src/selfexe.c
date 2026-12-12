// /proc/self/exe as the title, when pdk-run starts it through the loader.
//
// pdk-run execs a title itself only where /lib/ld-linux.so.3 is the sysroot's
// loader and the binary has its executable bit. Otherwise it runs
// "loader ./game", and /proc/self/exe is the loader: engines that find their
// data beside their own binary then look in sysroot/lib (Azada HD reported
// sysroot/lib/arm-linux-gnueabi as its game path and quit for want of
// data.gpk), and 16 titles that ran on the BraX3 died at launch on a Q25 whose
// image had lost that link.
//
// pdk-run preloads this library on that path only, with
//   PDK_SELF_EXE     the title's binary
//   PDK_SELF_LOADER  the loader it runs it with
// and here readlink(), readlinkat() and realpath() of /proc/self/exe (or
// /proc/<own pid>/exe, /proc/thread-self/exe) give the title's path, as the
// kernel would have, and open()/fopen() of it open the title. Only while
// /proc/self/exe really is that loader: both variables are removed from the
// environment at start, so a program the title starts sees its own.
//
// A title that starts another of its binaries the kernel cannot start either:
// Snes9x's main picks armv6, armv7 or 3-armv7 and execv()s it, and without
// /lib/ld-linux.so.3 that fails. An exec of an ELF that names an interpreter
// of the loader's name that is not the loader goes through the loader, with
// the two variables set for it.
//
//   PDK_SELF_EXE_DEBUG=1  say what is answered

#define _GNU_SOURCE
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <link.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include "selfexe.h"

#ifdef O_TMPFILE
#define SELFEXE_O_TMPFILE O_TMPFILE
#else
#define SELFEXE_O_TMPFILE 0
#endif

static char s_exe[PATH_MAX];            // the title, canonical; "" when inactive
static size_t s_exe_len;
static char s_loader[PATH_MAX];         // the loader, as pdk-run named it
static char s_loader_real[PATH_MAX];    // and resolved

static ssize_t real_readlink(const char *path, char *buf, size_t size)
{
    return syscall(SYS_readlinkat, AT_FDCWD, path, buf, size);
}

int selfexe_is_self(const char *path, pid_t pid)
{
    if (!path)
        return 0;
    if (strcmp(path, "/proc/self/exe") == 0 || strcmp(path, "/proc/thread-self/exe") == 0)
        return 1;
    if (strncmp(path, "/proc/", 6) != 0)
        return 0;
    const char *p = path + 6;
    char *end;
    errno = 0;
    const long n = strtol(p, &end, 10);
    if (end == p || *p == '-' || *p == '+' || errno || strcmp(end, "/exe") != 0)
        return 0;
    return n == (long)pid;
}

size_t selfexe_copy(const char *target, char *buf, size_t size)
{
    const size_t len = strlen(target);
    const size_t n = len < size ? len : size;
    memcpy(buf, target, n);
    return n;
}

const char *selfexe_target(void)
{
    return s_exe[0] ? s_exe : NULL;
}

int selfexe_setup(const char *exe, const char *loader)
{
    s_exe[0] = '\0';
    s_exe_len = 0;
    s_loader[0] = s_loader_real[0] = '\0';
    if (!exe || !*exe || !loader || !*loader || strlen(loader) >= sizeof(s_loader))
        return 0;
    char self[PATH_MAX], want[PATH_MAX], game[PATH_MAX];
    const ssize_t n = real_readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n <= 0)
        return 0;
    self[n] = '\0';
    // Only when this process is the loader pdk-run named, not the title
    // started by the kernel, nor something the title started.
    if (!realpath(loader, want) || strcmp(self, want) != 0)
        return 0;
    if (!realpath(exe, game))
        return 0;
    s_exe_len = strlen(game);
    memcpy(s_exe, game, s_exe_len + 1);
    memcpy(s_loader, loader, strlen(loader) + 1);
    memcpy(s_loader_real, want, strlen(want) + 1);
    return 1;
}

int selfexe_interp(const char *path, char *buf, size_t size)
{
    if (!path || size == 0)
        return 0;
    const int fd = (int)syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    int found = 0;
    ElfW(Ehdr) eh;
    if (pread(fd, &eh, sizeof(eh), 0) != (ssize_t)sizeof(eh) ||
        memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != (__ELF_NATIVE_CLASS == 64 ? ELFCLASS64 : ELFCLASS32) ||
        eh.e_phentsize != sizeof(ElfW(Phdr)) || eh.e_phnum > 64)
        goto out;
    for (unsigned i = 0; i < eh.e_phnum && !found; i++) {
        ElfW(Phdr) ph;
        const off_t at = (off_t)eh.e_phoff + (off_t)i * (off_t)sizeof(ph);
        if (pread(fd, &ph, sizeof(ph), at) != (ssize_t)sizeof(ph))
            break;
        if (ph.p_type != PT_INTERP)
            continue;
        if (ph.p_filesz < 2 || ph.p_filesz > size)
            break;
        if (pread(fd, buf, ph.p_filesz, (off_t)ph.p_offset) != (ssize_t)ph.p_filesz)
            break;
        found = buf[ph.p_filesz - 1] == '\0' && strlen(buf) == ph.p_filesz - 1;
    }
out:
    close(fd);
    return found;
}

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

int selfexe_needs_loader(const char *path)
{
    char interp[PATH_MAX], real[PATH_MAX];
    if (!s_exe[0] || !selfexe_interp(path, interp, sizeof(interp)))
        return 0;
    if (strcmp(base_name(interp), base_name(s_loader)) != 0)
        return 0;
    // Where it does name this loader, the kernel can start it.
    return !realpath(interp, real) || strcmp(real, s_loader_real) != 0;
}

static int is_ours(const char *var)
{
    return strncmp(var, "PDK_SELF_EXE=", 13) == 0 || strncmp(var, "PDK_SELF_LOADER=", 16) == 0;
}

char **selfexe_exec_args(const char *path, char *const argv[], char *const envp[], char ***envp_out)
{
    size_t na = 0, ne = 0;
    while (argv && argv[na])
        na++;
    while (envp && envp[ne])
        ne++;
    // loader, path, argv[1..], NULL
    char **nargv = calloc(na + 3, sizeof(*nargv));
    char **nenv = calloc(ne + 3, sizeof(*nenv));
    // The loader takes a name without a '/' for a library to search for
    // (Snes9x's main runs "armv6"): give it one the kernel would have run.
    const char *dot = strchr(path, '/') ? "" : "./";
    const size_t lp = strlen(dot) + strlen(path) + 1;
    const size_t le = lp + sizeof("PDK_SELF_EXE=");
    const size_t ll = strlen(s_loader) + sizeof("PDK_SELF_LOADER=");
    char *prog = malloc(lp), *ve = malloc(le), *vl = malloc(ll);
    if (!nargv || !nenv || !prog || !ve || !vl) {
        free(nargv);
        free(nenv);
        free(prog);
        free(ve);
        free(vl);
        return NULL;
    }
    snprintf(prog, lp, "%s%s", dot, path);
    size_t a = 0;
    nargv[a++] = s_loader;
    nargv[a++] = prog;
    for (size_t i = 1; i < na; i++)
        nargv[a++] = argv[i];
    nargv[a] = NULL;
    size_t e = 0;
    for (size_t i = 0; i < ne; i++)
        if (!is_ours(envp[i]))
            nenv[e++] = envp[i];
    snprintf(ve, le, "PDK_SELF_EXE=%s", prog);
    snprintf(vl, ll, "PDK_SELF_LOADER=%s", s_loader);
    nenv[e++] = ve;
    nenv[e++] = vl;
    nenv[e] = NULL;
    *envp_out = nenv;
    return nargv;
}

void selfexe_exec_free(char **argv, char **envp)
{
    // selfexe_exec_args took the caller's out, so the two there are its own
    for (size_t i = 0; envp && envp[i]; i++)
        if (is_ours(envp[i]))
            free(envp[i]);
    free(envp);
    if (argv)
        free(argv[1]);                  // the program's name, made here
    free(argv);
}

#ifndef SELFEXE_NO_INTERPOSE

static int debug(void)
{
    const char *e = getenv("PDK_SELF_EXE_DEBUG");
    return e && *e && strcmp(e, "0") != 0;
}

__attribute__((constructor))
static void selfexe_init(void)
{
    const int on = selfexe_setup(getenv("PDK_SELF_EXE"), getenv("PDK_SELF_LOADER"));
    if (debug())
        fprintf(stderr, "[selfexe] %s\n", on ? s_exe : "inactive");
    unsetenv("PDK_SELF_EXE");
    unsetenv("PDK_SELF_LOADER");
}

static int is_self(const char *path)
{
    return s_exe[0] && selfexe_is_self(path, getpid());
}

static ssize_t answer(char *buf, size_t size)
{
    if (size == 0) {
        errno = EINVAL;
        return -1;
    }
    return (ssize_t)selfexe_copy(s_exe, buf, size);
}

#define EXPORT __attribute__((visibility("default")))

EXPORT ssize_t readlink(const char *path, char *buf, size_t size)
{
    if (is_self(path))
        return answer(buf, size);
    return real_readlink(path, buf, size);
}

EXPORT ssize_t readlinkat(int dirfd, const char *path, char *buf, size_t size)
{
    if (path[0] == '/' && is_self(path))
        return answer(buf, size);
    return syscall(SYS_readlinkat, dirfd, path, buf, size);
}

// What -D_FORTIFY_SOURCE builds call; buflen is the buffer's real size.
EXPORT ssize_t __readlink_chk(const char *path, char *buf, size_t size, size_t buflen)
{
    if (size > buflen)
        abort();
    return readlink(path, buf, size);
}

EXPORT ssize_t __readlinkat_chk(int dirfd, const char *path, char *buf, size_t size, size_t buflen)
{
    if (size > buflen)
        abort();
    return readlinkat(dirfd, path, buf, size);
}

// glibc's realpath reads links with its internal readlink, past the ones here.
EXPORT char *realpath(const char *path, char *resolved)
{
    static char *(*next)(const char *, char *);
    if (is_self(path)) {
        if (resolved) {
            memcpy(resolved, s_exe, s_exe_len + 1);
            return resolved;
        }
        return strdup(s_exe);
    }
    if (!next)
        next = (char *(*)(const char *, char *))dlsym(RTLD_NEXT, "realpath");
    if (!next) {
        errno = ENOSYS;
        return NULL;
    }
    return next(path, resolved);
}

extern char **environ;

EXPORT int execve(const char *path, char *const argv[], char *const envp[])
{
    if (selfexe_needs_loader(path)) {
        char **nenv;
        char **nargv = selfexe_exec_args(path, argv, envp, &nenv);
        if (nargv) {
            if (debug())
                fprintf(stderr, "[selfexe] exec %s through %s\n", path, s_loader);
            syscall(SYS_execve, s_loader, nargv, nenv);
            const int err = errno;
            selfexe_exec_free(nargv, nenv);
            errno = err;
            return -1;
        }
    }
    return (int)syscall(SYS_execve, path, argv, envp);
}

EXPORT int execv(const char *path, char *const argv[])
{
    return execve(path, argv, environ);
}

// With a '/', execvp() is execv(); a name searched on PATH is left to libc.
EXPORT int execvp(const char *file, char *const argv[])
{
    static int (*next)(const char *, char *const[]);
    if (strchr(file, '/'))
        return execve(file, argv, environ);
    if (!next)
        next = (int (*)(const char *, char *const[]))dlsym(RTLD_NEXT, "execvp");
    if (!next) {
        errno = ENOSYS;
        return -1;
    }
    return next(file, argv);
}

EXPORT char *canonicalize_file_name(const char *path)
{
    return realpath(path, NULL);
}

// A title that reads its own binary (a checksum, data appended to it).
#define OPEN_LIKE(name, ...)                                                    \
    EXPORT int name(const char *path, int flags, ...)                           \
    {                                                                           \
        static int (*next)(const char *, int, ...);                             \
        mode_t mode = 0;                                                        \
        if (flags & (O_CREAT | SELFEXE_O_TMPFILE)) {                                    \
            va_list ap;                                                         \
            va_start(ap, flags);                                                \
            mode = (mode_t)va_arg(ap, int);                                     \
            va_end(ap);                                                         \
        }                                                                       \
        if (!next)                                                              \
            next = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, #name);    \
        if (!next) {                                                            \
            errno = ENOSYS;                                                     \
            return -1;                                                          \
        }                                                                       \
        return next(is_self(path) ? s_exe : path, flags, mode);                 \
    }

OPEN_LIKE(open)
OPEN_LIKE(open64)

EXPORT FILE *fopen(const char *path, const char *mode)
{
    static FILE *(*next)(const char *, const char *);
    if (!next)
        next = (FILE *(*)(const char *, const char *))dlsym(RTLD_NEXT, "fopen");
    if (!next) {
        errno = ENOSYS;
        return NULL;
    }
    return next(is_self(path) ? s_exe : path, mode);
}

EXPORT FILE *fopen64(const char *path, const char *mode)
{
    static FILE *(*next)(const char *, const char *);
    if (!next)
        next = (FILE *(*)(const char *, const char *))dlsym(RTLD_NEXT, "fopen64");
    if (!next) {
        errno = ENOSYS;
        return NULL;
    }
    return next(is_self(path) ? s_exe : path, mode);
}

#endif
