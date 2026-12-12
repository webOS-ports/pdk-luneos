// Run by test_selfexe with libselfexe preloaded: prints what this process
// learns about /proc/self/exe, one "key=value" per line.
//   selfexe_probe            the report
//   selfexe_probe exec L     run "L selfexe_probe": a program the title starts
//   selfexe_probe execv P    execv() P itself, as Snes9x's main starts its binary
//   selfexe_probe execvin D N  the same from directory D, by its bare name N
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "exec") == 0) {
        execl(argv[2], argv[2], argv[0], (char *)NULL);
        return 127;
    }
    if (argc == 4 && strcmp(argv[1], "execvin") == 0) {
        if (chdir(argv[2]) != 0)
            return 126;
        char *const args[] = { argv[3], NULL };
        execv(argv[3], args);
        printf("execfail=%d\n", errno);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "execv") == 0) {
        char *const args[] = { argv[2], NULL };
        execv(argv[2], args);
        printf("execfail=%d\n", errno);
        return 0;
    }
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    printf("readlink=%.*s\n", n > 0 ? (int)n : 0, buf);

    // what the kernel says, past any readlink in front of libc's
    n = syscall(SYS_readlinkat, AT_FDCWD, "/proc/self/exe", buf, sizeof(buf) - 1);
    printf("kernel=%.*s\n", n > 0 ? (int)n : 0, buf);

    char pidpath[64];
    snprintf(pidpath, sizeof(pidpath), "/proc/%ld/exe", (long)getpid());
    n = readlink(pidpath, buf, sizeof(buf) - 1);
    printf("readlink_pid=%.*s\n", n > 0 ? (int)n : 0, buf);

    n = readlinkat(AT_FDCWD, "/proc/thread-self/exe", buf, sizeof(buf) - 1);
    printf("readlinkat=%.*s\n", n > 0 ? (int)n : 0, buf);

    // Too small a buffer: readlink fills it and returns its size.
    memset(buf, 'X', sizeof(buf));
    n = readlink("/proc/self/exe", buf, 4);
    printf("short=%zd:%.5s\n", n, buf);

    errno = 0;
    n = readlink("/proc/self/exe", buf, 0);
    printf("zero=%zd:%d\n", n, errno);

    char *r = realpath("/proc/self/exe", NULL);
    printf("realpath=%s\n", r ? r : "");
    free(r);

    // open() of it reads this binary, not the loader: compare with argv[0]'s.
    unsigned char a[4096], b[4096];
    int fd = open("/proc/self/exe", O_RDONLY);
    ssize_t na = fd >= 0 ? read(fd, a, sizeof(a)) : -1;
    if (fd >= 0)
        close(fd);
    FILE *f = fopen(argv[0], "rb");
    size_t nb = f ? fread(b, 1, sizeof(b), f) : 0;
    if (f)
        fclose(f);
    printf("open_is_self=%d\n", na > 0 && (size_t)na == nb && memcmp(a, b, nb) == 0);

    f = fopen("/proc/self/exe", "rb");
    nb = f ? fread(b, 1, sizeof(b), f) : 0;
    if (f)
        fclose(f);
    printf("fopen_is_self=%d\n", na > 0 && (size_t)na == nb && memcmp(a, b, nb) == 0);

    printf("other=%zd\n", readlink("/proc/self/cwd", buf, sizeof(buf)) > 0 ? (ssize_t)1 : (ssize_t)0);
    const char *e = getenv("PDK_SELF_EXE");
    const char *l = getenv("PDK_SELF_LOADER");
    printf("env=%s,%s\n", e ? e : "-", l ? l : "-");
    return 0;
}
