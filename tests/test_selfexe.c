// Tests for src/selfexe.c: the parts on their own, then libselfexe preloaded
// into selfexe_probe run as pdk-run runs a title through the loader (here the
// host's), as the kernel would start it, and without the variables.
//   test_selfexe <libselfexe.so> <selfexe_probe> <selfexe_probe_lost>
// The last is the probe naming an interpreter of the host loader's name that
// is not there, as a title's binary names /lib/ld-linux.so.3 on an image
// without it.
#define _GNU_SOURCE
#define SELFEXE_NO_INTERPOSE
#include "../src/selfexe.c"

#include <link.h>
#include <sys/wait.h>

static int s_fail;
#define CHECK(name, cond)                                                       \
    do {                                                                        \
        if (cond)                                                               \
            printf("ok   %s\n", name);                                          \
        else {                                                                  \
            printf("FAIL %s\n", name);                                          \
            s_fail++;                                                           \
        }                                                                       \
    } while (0)

static char s_host_loader[PATH_MAX];

// The host's loader, as this test was started with it.
static int find_loader(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    (void)data;
    if (info->dlpi_name && strstr(info->dlpi_name, "/ld-linux")) {
        snprintf(s_host_loader, sizeof(s_host_loader), "%s", info->dlpi_name);
        return 1;
    }
    return 0;
}

static const char *file_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static char s_out[16384];

// Runs argv with env (NULL-terminated, added to a minimal one); output in s_out.
static int run(char *const argv[], char *const env[])
{
    int pfd[2];
    if (pipe(pfd) != 0)
        return -1;
    const pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(pfd[1], 1);
        close(pfd[0]);
        close(pfd[1]);
        execve(argv[0], argv, env);
        _exit(127);
    }
    close(pfd[1]);
    size_t got = 0;
    ssize_t n;
    while (got < sizeof(s_out) - 1 && (n = read(pfd[0], s_out + got, sizeof(s_out) - 1 - got)) > 0)
        got += (size_t)n;
    s_out[got] = '\0';
    close(pfd[0]);
    int st;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int has(const char *line)
{
    char want[PATH_MAX + 64];
    snprintf(want, sizeof(want), "%s\n", line);
    return strstr(s_out, want) != NULL;
}

static int has_kv(const char *key, const char *value)
{
    char line[PATH_MAX + 64];
    snprintf(line, sizeof(line), "%s=%s", key, value);
    return has(line);
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: %s <libselfexe.so> <selfexe_probe> <selfexe_probe_lost>\n", argv[0]);
        return 2;
    }
    char lib[PATH_MAX], probe[PATH_MAX], lost[PATH_MAX], loader[PATH_MAX], self[PATH_MAX];
    if (!realpath(argv[1], lib) || !realpath(argv[2], probe) || !realpath(argv[3], lost)) {
        perror("realpath");
        return 2;
    }
    dl_iterate_phdr(find_loader, NULL);
    if (!s_host_loader[0] || !realpath(s_host_loader, loader)) {
        fprintf(stderr, "no loader found\n");
        return 2;
    }
    const ssize_t sn = readlink("/proc/self/exe", self, sizeof(self) - 1);
    self[sn > 0 ? sn : 0] = '\0';
    const pid_t me = getpid();
    char path[64];

    // which names are this process's exe
    CHECK("is_self /proc/self/exe", selfexe_is_self("/proc/self/exe", me));
    CHECK("is_self /proc/thread-self/exe", selfexe_is_self("/proc/thread-self/exe", me));
    snprintf(path, sizeof(path), "/proc/%ld/exe", (long)me);
    CHECK("is_self /proc/<pid>/exe", selfexe_is_self(path, me));
    snprintf(path, sizeof(path), "/proc/%ld/exe", (long)me + 1);
    CHECK("not another pid", !selfexe_is_self(path, me));
    snprintf(path, sizeof(path), "/proc/+%ld/exe", (long)me);
    CHECK("not /proc/+pid/exe", !selfexe_is_self(path, me));
    snprintf(path, sizeof(path), "/proc/%ldx/exe", (long)me);
    CHECK("not /proc/<pid>x/exe", !selfexe_is_self(path, me));
    CHECK("not /proc//exe", !selfexe_is_self("/proc//exe", me));
    CHECK("not /proc/self/exe/", !selfexe_is_self("/proc/self/exe/", me));
    CHECK("not /proc/self/cwd", !selfexe_is_self("/proc/self/cwd", me));
    CHECK("not relative", !selfexe_is_self("proc/self/exe", me));
    CHECK("not NULL", !selfexe_is_self(NULL, me));

    // readlink's copy: no NUL, cut at size
    char buf[16];
    memset(buf, 'X', sizeof(buf));
    CHECK("copy whole", selfexe_copy("/a/game", buf, sizeof(buf)) == 7 && memcmp(buf, "/a/gameX", 8) == 0);
    memset(buf, 'X', sizeof(buf));
    CHECK("copy cut", selfexe_copy("/a/game", buf, 3) == 3 && memcmp(buf, "/a/X", 4) == 0);

    // setup: only when this process is the loader named
    CHECK("setup: not the loader", !selfexe_setup(probe, loader) && !selfexe_target());
    CHECK("setup: is this one", selfexe_setup(probe, self) && selfexe_target() &&
          strcmp(selfexe_target(), probe) == 0);
    CHECK("setup: no game", !selfexe_setup("/nonexistent/game", self) && !selfexe_target());
    CHECK("setup: NULL", !selfexe_setup(NULL, self) && !selfexe_setup(probe, NULL) && !selfexe_target());
    CHECK("setup: empty", !selfexe_setup("", self) && !selfexe_setup(probe, "") && !selfexe_target());

    // A relative, symlinked name: the answer is canonical, as the kernel's.
    char link[64];
    snprintf(link, sizeof(link), "selfexe-link-%d", (int)me);
    unlink(link);
    if (symlink(probe, link) == 0) {
        CHECK("setup: canonical", selfexe_setup(link, self) && strcmp(selfexe_target(), probe) == 0);
        unlink(link);
    } else {
        CHECK("setup: canonical (symlink)", 0);
    }

    // the interpreter an ELF names
    char interp[PATH_MAX], resolved[PATH_MAX];
    CHECK("interp: the probe's", selfexe_interp(probe, interp, sizeof(interp)) &&
          realpath(interp, resolved) && strcmp(resolved, loader) == 0);
    CHECK("interp: the lost one's", selfexe_interp(lost, interp, sizeof(interp)) &&
          strcmp(file_name(interp), file_name(s_host_loader)) == 0 && access(interp, F_OK) != 0);
    CHECK("interp: too small a buffer", !selfexe_interp(probe, interp, 4));
    CHECK("interp: not an ELF", !selfexe_interp("/proc/self/status", interp, sizeof(interp)));
    CHECK("interp: no file", !selfexe_interp("/nonexistent/file", interp, sizeof(interp)));
    CHECK("interp: no PT_INTERP", !selfexe_interp(lib, interp, sizeof(interp)));

    // what runs a binary through the loader
    CHECK("setup for exec", selfexe_setup(probe, self));
    {
        char *av[] = { "name", "-x", "y", NULL };
        char *ev[] = { "A=1", "PDK_SELF_EXE=/old", "B=2", "PDK_SELF_LOADER=/old", NULL };
        char **ne = NULL;
        char **na = selfexe_exec_args("./bin", av, ev, &ne);
        CHECK("exec args", na && strcmp(na[0], self) == 0 && strcmp(na[1], "./bin") == 0 &&
              strcmp(na[2], "-x") == 0 && strcmp(na[3], "y") == 0 && !na[4]);
        char want_l[PATH_MAX + 32];
        snprintf(want_l, sizeof(want_l), "PDK_SELF_LOADER=%s", self);
        CHECK("exec env", ne && strcmp(ne[0], "A=1") == 0 && strcmp(ne[1], "B=2") == 0 &&
              strcmp(ne[2], "PDK_SELF_EXE=./bin") == 0 && strcmp(ne[3], want_l) == 0 && !ne[4]);
        selfexe_exec_free(na, ne);
        na = selfexe_exec_args("armv6", av, ev, &ne);
        CHECK("exec args: bare name", na && strcmp(na[1], "./armv6") == 0 && ne &&
              strcmp(ne[2], "PDK_SELF_EXE=./armv6") == 0);
        selfexe_exec_free(na, ne);
        char *av0[] = { NULL };
        na = selfexe_exec_args("/b", av0, NULL, &ne);
        CHECK("exec args: empty", na && strcmp(na[1], "/b") == 0 && !na[2] && ne &&
              strncmp(ne[0], "PDK_SELF_EXE=", 13) == 0 && !ne[2]);
        selfexe_exec_free(na, ne);
    }
    // set up with this test as the loader: the lost probe names another
    CHECK("needs loader: not that name", !selfexe_needs_loader(lost));
    selfexe_setup(NULL, NULL);
    CHECK("needs loader: not set up", !selfexe_needs_loader(lost));

    // preloaded, through the loader, as pdk-run runs a title
    char pre[PATH_MAX + 16], ex[PATH_MAX + 16], ld[PATH_MAX + 32];
    snprintf(pre, sizeof(pre), "LD_PRELOAD=%s", lib);
    snprintf(ex, sizeof(ex), "PDK_SELF_EXE=%s", probe);
    snprintf(ld, sizeof(ld), "PDK_SELF_LOADER=%s", s_host_loader);
    char *env_on[] = { pre, ex, ld, NULL };
    char *via_loader[] = { s_host_loader, probe, NULL };
    CHECK("loader: ran", run(via_loader, env_on) == 0);
    CHECK("loader: readlink", has_kv("readlink", probe));
    CHECK("loader: /proc/<pid>/exe", has_kv("readlink_pid", probe));
    CHECK("loader: readlinkat thread-self", has_kv("readlinkat", probe));
    char shortv[32];
    snprintf(shortv, sizeof(shortv), "short=4:%.4sX", probe);
    CHECK("loader: short buffer", has(shortv));
    char zero[32];
    snprintf(zero, sizeof(zero), "zero=-1:%d", EINVAL);
    CHECK("loader: zero size", has(zero));
    CHECK("loader: realpath", has_kv("realpath", probe));
    CHECK("loader: open reads the game", has("open_is_self=1"));
    CHECK("loader: fopen reads the game", has("fopen_is_self=1"));
    CHECK("loader: other links untouched", has("other=1"));
    CHECK("loader: variables removed", has("env=-,-"));

    // a program the title starts through the loader sees the loader
    char *via_exec[] = { s_host_loader, probe, "exec", s_host_loader, NULL };
    CHECK("child: ran", run(via_exec, env_on) == 0);
    CHECK("child: readlink is the loader", has_kv("readlink", loader));

    // the title execs a binary the kernel cannot start: through the loader
    char *via_execv[] = { s_host_loader, probe, "execv", lost, NULL };
    CHECK("execv: ran", run(via_execv, env_on) == 0);
    CHECK("execv: through the loader, as itself", has_kv("readlink", lost) && has_kv("kernel", loader));
    CHECK("execv: it reads itself", has("open_is_self=1"));
    CHECK("execv: variables removed", has("env=-,-"));
    // by a bare name, from its directory, as Snes9x's main runs "armv6"
    char lostdir[PATH_MAX];
    snprintf(lostdir, sizeof(lostdir), "%s", lost);
    *strrchr(lostdir, '/') = '\0';
    char *via_execvin[] = { s_host_loader, probe, "execvin", lostdir, (char *)file_name(lost), NULL };
    CHECK("execv bare name: ran", run(via_execvin, env_on) == 0);
    CHECK("execv bare name: through the loader, as itself", has_kv("readlink", lost) && has_kv("kernel", loader));
    // and one it can start, as it is
    char *via_execv_ok[] = { s_host_loader, probe, "execv", probe, NULL };
    CHECK("execv ok: ran", run(via_execv_ok, env_on) == 0);
    CHECK("execv ok: by the kernel", has_kv("kernel", probe) && has_kv("readlink", probe) &&
          has("env=-,-"));
    // not set up: left to fail, as without the library
    char *direct_execv[] = { probe, "execv", lost, NULL };
    CHECK("execv inactive: ran", run(direct_execv, env_on) == 0);
    char enoent[32];
    snprintf(enoent, sizeof(enoent), "execfail=%d", ENOENT);
    CHECK("execv inactive: fails as before", has(enoent));

    // started by the kernel: the variables change nothing
    char *direct[] = { probe, NULL };
    CHECK("direct: ran", run(direct, env_on) == 0);
    CHECK("direct: readlink", has_kv("readlink", probe));
    CHECK("direct: variables removed", has("env=-,-"));

    // through the loader without them: the loader, as without the library
    char *env_off[] = { pre, NULL };
    CHECK("no variables: ran", run(via_loader, env_off) == 0);
    CHECK("no variables: readlink is the loader", has_kv("readlink", loader));
    CHECK("no variables: realpath is the loader", has_kv("realpath", loader));
    CHECK("no variables: open reads the loader", has("open_is_self=0"));

    // a loader named that is not the one running
    char ld2[PATH_MAX + 32];
    snprintf(ld2, sizeof(ld2), "PDK_SELF_LOADER=%s", probe);
    char *env_wrong[] = { pre, ex, ld2, NULL };
    CHECK("other loader: ran", run(via_loader, env_wrong) == 0);
    CHECK("other loader: readlink is the loader", has_kv("readlink", loader));

    printf("%s: %d failed\n", s_fail ? "FAIL" : "PASS", s_fail);
    return s_fail != 0;
}
