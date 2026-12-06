// src/sysv_shm.c: SysV shared memory emulated where the kernel has none.
//
// The host kernel has SysV IPC; each case runs in a child that a seccomp
// filter gives a kernel without it (shmget, shmat, shmdt and shmctl fail with
// ENOSYS), as on LuneOS's phones. $(OUT)/sysvtest/libPmLogLib.so stands in for
// Palm's library, whose calls are never emulated.
//
//   test_sysv_shm <path to the stand-in libPmLogLib.so>

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <glob.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__x86_64__)
#define ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define ARCH AUDIT_ARCH_AARCH64
#else
#error "test_sysv_shm: no seccomp arch for this host"
#endif

static const char *pmlog_lib;
static int failures;

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "  %s:%d: %s\n", __FILE__, __LINE__, #c); _exit(1); } } while (0)

// A kernel without SysV IPC, for this process and what it starts.
static void no_sysv(void)
{
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, ARCH, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_shmget, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_shmat, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_shmdt, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_shmctl, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
    };
    struct sock_fprog prog = { (unsigned short)(sizeof(f) / sizeof(f[0])), f };
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) != 0) {
        perror("seccomp");
        _exit(2);
    }
}

static key_t key_for(int n)
{
    return (key_t)(0x51500000 + ((getpid() & 0xffff) << 4) + n);
}

static void seg_path(char *out, size_t cap, key_t key)
{
    snprintf(out, cap, "/dev/shm/pdk-sysv-%d", (int)((unsigned)key & 0x7fffffffu));
}

static void run(const char *name, void (*fn)(void), int sysv, int on)
{
    fflush(stdout);
    const pid_t p = fork();
    if (p == 0) {
        if (!sysv)
            no_sysv();
        if (on)
            setenv("PDK_SYSV_SHM", "1", 1);
        else
            unsetenv("PDK_SYSV_SHM");
        fn();
        _exit(0);
    }
    int st = 0;
    waitpid(p, &st, 0);
    const int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok)
        failures++;
}

// --- cases -----------------------------------------------------------------------

static void off_is_untouched(void)
{
    errno = 0;
    CHECK(shmget(key_for(1), 128, IPC_CREAT | 0600) == -1 && errno == ENOSYS);
    char path[64];
    seg_path(path, sizeof(path), key_for(1));
    CHECK(access(path, F_OK) != 0);
    errno = 0;
    CHECK(shmat(5, NULL, 0) == (void *)-1 && errno == ENOSYS);
    CHECK(shmctl(5, IPC_RMID, NULL) == -1 && errno == ENOSYS);
}

static void shared_across_fork_and_exec(void)
{
    const key_t k = key_for(2);
    const int id = shmget(k, 128, IPC_CREAT | 0600);
    CHECK(id > 0);
    char *p = shmat(id, NULL, 0);
    CHECK(p != (void *)-1);
    for (int i = 0; i < 128; i++)
        CHECK(p[i] == 0);
    strcpy(p, "parent");
    // a child attaching by key after exec, as stockfish's engine does
    const pid_t c = fork();
    if (c == 0) {
        char ks[32];
        snprintf(ks, sizeof(ks), "%d", (int)k);
        execl("/proc/self/exe", "test_sysv_shm", "--attach", ks, (char *)NULL);
        _exit(3);
    }
    int st = 0;
    waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(strcmp(p, "child") == 0);
    // and one that inherits the attachment over fork
    const pid_t f = fork();
    if (f == 0) {
        strcpy(p, "forked");
        _exit(0);
    }
    waitpid(f, &st, 0);
    CHECK(strcmp(p, "forked") == 0);
    CHECK(shmdt(p) == 0);
    CHECK(shmctl(id, IPC_RMID, NULL) == 0);
}

// the exec'd half of the case above
static int attach(const char *ks)
{
    const key_t k = (key_t)strtol(ks, NULL, 10);
    const int id = shmget(k, 128, 0);
    if (id <= 0)
        return 10;
    char *p = shmat(id, NULL, 0);
    if (p == (void *)-1)
        return 11;
    if (strcmp(p, "parent") != 0)
        return 12;
    strcpy(p, "child");
    return shmdt(p) == 0 ? 0 : 13;
}

static void get_flags(void)
{
    const key_t k = key_for(3);
    CHECK(shmget(k, 64, 0) == -1 && errno == ENOENT);
    CHECK(shmget(k, 0, IPC_CREAT | 0600) == -1 && errno == EINVAL);
    umask(022);
    const int id = shmget(k, 64, IPC_CREAT | 0666);
    CHECK(id == (int)((unsigned)k & 0x7fffffffu));
    CHECK(shmget(k, 64, IPC_CREAT | IPC_EXCL | 0600) == -1 && errno == EEXIST);
    CHECK(shmget(k, 64, IPC_CREAT | 0600) == id);
    CHECK(shmget(k, 32, 0) == id);
    CHECK(shmget(k, 65, 0) == -1 && errno == EINVAL);
    struct shmid_ds ds;
    CHECK(shmctl(id, IPC_STAT, &ds) == 0);
    CHECK(ds.shm_segsz == 64 && (ds.shm_perm.mode & 0777) == 0666);
    CHECK(shmctl(id, IPC_STAT, NULL) == -1 && errno == EFAULT);
    CHECK(shmctl(id, IPC_INFO, &ds) == -1 && errno == EINVAL);
    CHECK(shmctl(id, IPC_RMID, NULL) == 0);
    CHECK(shmget(k, 64, 0) == -1 && errno == ENOENT);
    CHECK(shmctl(id, IPC_RMID, NULL) == -1 && errno == EINVAL);
    // no temporary files left behind
    glob_t g;
    char pat[64];
    snprintf(pat, sizeof(pat), "/dev/shm/pdk-sysv-%d*", id);
    CHECK(glob(pat, 0, NULL, &g) == GLOB_NOMATCH);
}

static void removed_stays_attached(void)
{
    const int id = shmget(key_for(4), 16, IPC_CREAT | 0600);
    CHECK(id > 0);
    char *p = shmat(id, NULL, 0);
    CHECK(p != (void *)-1);
    CHECK(shmctl(id, IPC_RMID, NULL) == 0);
    strcpy(p, "still");                 // the attachment outlives the name
    CHECK(strcmp(p, "still") == 0);
    CHECK(shmat(id, NULL, 0) == (void *)-1 && errno == EINVAL);
    CHECK(shmdt(p) == 0);
}

static void read_only(void)
{
    const int id = shmget(key_for(5), 16, IPC_CREAT | 0600);
    CHECK(id > 0);
    char *rw = shmat(id, NULL, 0);
    strcpy(rw, "ro");
    const pid_t c = fork();
    if (c == 0) {
        char *p = shmat(id, NULL, SHM_RDONLY);
        if (p == (void *)-1 || strcmp(p, "ro") != 0)
            _exit(5);
        signal(SIGSEGV, SIG_DFL);       // a sanitizer's handler would report it
        p[0] = 'x';                     // must fault
        _exit(6);
    }
    int st = 0;
    waitpid(c, &st, 0);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
    CHECK(shmdt(rw) == 0 && shmctl(id, IPC_RMID, NULL) == 0);
}

static void what_is_not_emulated(void)
{
    // IPC_PRIVATE, an address, a bad id, a detach of something never attached
    CHECK(shmget(IPC_PRIVATE, 16, IPC_CREAT | 0600) == -1 && errno == ENOSYS);
    const int id = shmget(key_for(6), 16, IPC_CREAT | 0600);
    CHECK(id > 0);
    CHECK(shmat(id, (void *)0x10000000, 0) == (void *)-1 && errno == EINVAL);
    CHECK(shmat(0, NULL, 0) == (void *)-1 && errno == EINVAL);
    CHECK(shmat(0x7ffffff0, NULL, 0) == (void *)-1 && errno == EINVAL);
    int x = 0;
    CHECK(shmdt(&x) == -1 && errno == ENOSYS);
    CHECK(shmctl(id, IPC_RMID, NULL) == 0);
}

static void detach_unmaps(void)
{
    const int id = shmget(key_for(7), 4096, IPC_CREAT | 0600);
    char *p = shmat(id, NULL, 0);
    CHECK(p != (void *)-1);
    CHECK(shmdt(p) == 0);
    // unmapped: msync on it fails with ENOMEM
    CHECK(msync(p, 4096, MS_ASYNC) == -1 && errno == ENOMEM);
    CHECK(shmdt(p) == -1 && errno == ENOSYS);   // not ours any more
    CHECK(shmctl(id, IPC_RMID, NULL) == 0);
}

static void many_attachments(void)
{
    const int id = shmget(key_for(8), 16, IPC_CREAT | 0600);
    void *p[65];
    int n = 0;
    for (; n < 65; n++) {
        p[n] = shmat(id, NULL, 0);
        if (p[n] == (void *)-1)
            break;
    }
    CHECK(n == 64 && errno == EMFILE);
    for (int i = 0; i < n; i++)
        CHECK(shmdt(p[i]) == 0);
    CHECK(shmat(id, NULL, 0) != (void *)-1);   // a slot again
    CHECK(shmctl(id, IPC_RMID, NULL) == 0);
}

static void pmloglib_not_emulated(void)
{
    void *h = dlopen(pmlog_lib, RTLD_NOW);
    CHECK(h);
    int (*get)(int) = (int (*)(int))dlsym(h, "pmlog_test_shmget");
    CHECK(get);
    errno = 0;
    CHECK(get(key_for(9)) == -1 && errno == ENOSYS);
    char path[64];
    seg_path(path, sizeof(path), key_for(9));
    CHECK(access(path, F_OK) != 0);
}

static void real_sysv_is_used(void)
{
    // a kernel with SysV IPC: nothing is emulated, no file is made
    const key_t k = key_for(10);
    errno = ENOSYS;                     // left over from something earlier
    const int id = shmget(k, 64, IPC_CREAT | 0600);
    CHECK(id >= 0);
    char path[64];
    seg_path(path, sizeof(path), k);
    CHECK(access(path, F_OK) != 0);
    // the kernel's own refusal is the answer
    CHECK(shmget(k, 64, IPC_CREAT | IPC_EXCL | 0600) == -1 && errno == EEXIST);
    CHECK(access(path, F_OK) != 0);
    char *p = shmat(id, NULL, 0);
    CHECK(p != (void *)-1);
    CHECK(shmdt(p) == 0);
    CHECK(shmctl(id, IPC_RMID, NULL) == 0);
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--attach") == 0)
        return attach(argv[2]);
    if (argc != 2) {
        fprintf(stderr, "usage: %s <libPmLogLib stand-in>\n", argv[0]);
        return 2;
    }
    pmlog_lib = argv[1];
    run("off: everything goes to the kernel", off_is_untouched, 0, 0);
    run("a segment is shared across fork and exec", shared_across_fork_and_exec, 0, 1);
    run("shmget: IPC_CREAT, IPC_EXCL, sizes; shmctl: IPC_STAT, IPC_RMID", get_flags, 0, 1);
    run("a removed segment stays attached", removed_stays_attached, 0, 1);
    run("SHM_RDONLY maps read only", read_only, 0, 1);
    run("IPC_PRIVATE, addresses and bad ids are not emulated", what_is_not_emulated, 0, 1);
    run("shmdt unmaps", detach_unmaps, 0, 1);
    run("at most 64 attachments", many_attachments, 0, 1);
    run("libPmLogLib's calls are not emulated", pmloglib_not_emulated, 0, 1);
    run("a kernel with SysV IPC is used as it is", real_sysv_is_used, 1, 1);
    if (failures) {
        printf("%d failed\n", failures);
        return 1;
    }
    printf("all passed\n");
    return 0;
}
