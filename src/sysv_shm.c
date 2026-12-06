// Linked into libpdl: System V shared memory for the titles that need it, on
// kernels that have none.
//
// Android kernels, and so LuneOS's on most phones, are built without
// CONFIG_SYSVIPC: shmget() and the rest fail with ENOSYS. webOS had them, and
// a PDK binary that keeps state in a segment gives up without one. Advanced
// Chess's stockfish plugin creates three 128-byte segments keyed on its pid,
// forks and execs its engine, and the engine attaches them by the same keys
// (from getppid()); with no segment the plugin exits at once and the page says
// "Engine not ready".
//
// Here a keyed segment is a file in /dev/shm, pdk-sysv-<id>, mapped shared:
// what one process writes another sees, across fork and exec, as with SysV.
// shmctl(IPC_RMID) unlinks it, and the mappings stay until shmdt() or exit, as
// a removed segment's attachments do. The id is the key's low 31 bits.
//
// It is off unless PDK_SYSV_SHM is set (pdk-run sets it for the titles that
// need it), each call goes to the C library first and is only emulated when
// that fails with ENOSYS, and libPmLogLib's own calls are never emulated:
// every PDK process loads it and pmlog_lock.c is written for its shmget()
// failing. Not emulated: IPC_PRIVATE, shmat() at a given address, and shmctl()
// other than IPC_STAT and IPC_RMID. Segments nobody removes stay in /dev/shm
// until pdk-run removes those nobody maps, at the next launch.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <unistd.h>

#define SHM_DIR      "/dev/shm"
#define MAX_ATTACHED 64

typedef int (*shmget_fn)(key_t, size_t, int);
typedef void *(*shmat_fn)(int, const void *, int);
typedef int (*shmdt_fn)(const void *);
typedef int (*shmctl_fn)(int, int, struct shmid_ds *);

static struct {
    pthread_mutex_t lock;
    struct { void *addr; size_t size; } at[MAX_ATTACHED];
} shm = { PTHREAD_MUTEX_INITIALIZER, { { NULL, 0 } } };

static int active(void)
{
    const char *v = getenv("PDK_SYSV_SHM");
    return v && *v && strcmp(v, "0") != 0;
}

// Was the call made from libPmLogLib? Told by the return address, so a call
// that was its caller's last, compiled as a tail call, would look like the
// caller's own; libPmLogLib looks at what shmget() returns before shmat().
static int from_pmloglib(const void *caller)
{
    Dl_info info;
    return dladdr(caller, &info) && info.dli_fname && strstr(info.dli_fname, "libPmLogLib");
}

static void seg_path(char *out, size_t cap, int id)
{
    snprintf(out, cap, SHM_DIR "/pdk-sysv-%d", id);
}

// Create the segment whole, then put it in place: whoever opens it by its
// name sees its final size.
static int create(const char *path, int id, size_t size, int mode)
{
    char tmp[96];
    snprintf(tmp, sizeof(tmp), SHM_DIR "/pdk-sysv-%d.%ld.tmp", id, (long)getpid());
    const int fd = open(tmp, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, (mode_t)mode);
    if (fd < 0)
        return -1;
    // open() applies the umask; a segment has the mode it was asked for
    if (fchmod(fd, (mode_t)mode) != 0 || ftruncate(fd, (off_t)size) != 0) {
        const int e = errno;
        close(fd);
        unlink(tmp);
        errno = e;
        return -1;
    }
    close(fd);
    const int r = link(tmp, path);
    const int e = errno;
    unlink(tmp);
    errno = e;
    return r;
}

static int emulated_get(key_t key, size_t size, int flags)
{
    const int id = (int)((unsigned)key & 0x7fffffffu);
    if (id == 0) {
        errno = EINVAL;
        return -1;
    }
    char path[64];
    seg_path(path, sizeof(path), id);
    if (flags & IPC_CREAT) {
        if (size == 0) {
            errno = EINVAL;
            return -1;
        }
        if (create(path, id, size, flags & 0777) == 0)
            return id;
        if (errno != EEXIST)
            return -1;
        if (flags & IPC_EXCL)
            return -1;      // errno is EEXIST
    }
    struct stat st;
    if (stat(path, &st) != 0)
        return -1;          // ENOENT: no such segment and no IPC_CREAT
    if (size > (size_t)st.st_size) {
        errno = EINVAL;
        return -1;
    }
    return id;
}

int shmget(key_t key, size_t size, int flags)
{
    static shmget_fn real;
    if (!real)
        real = (shmget_fn)dlsym(RTLD_NEXT, "shmget");
    const int r = real ? real(key, size, flags) : (errno = ENOSYS, -1);
    if (r != -1 || errno != ENOSYS || key == IPC_PRIVATE || !active() ||
        from_pmloglib(__builtin_return_address(0)))
        return r;
    return emulated_get(key, size, flags);
}

void *shmat(int id, const void *addr, int flags)
{
    static shmat_fn real;
    if (!real)
        real = (shmat_fn)dlsym(RTLD_NEXT, "shmat");
    void *r = real ? real(id, addr, flags) : (errno = ENOSYS, (void *)-1);
    if (r != (void *)-1 || errno != ENOSYS || !active() ||
        from_pmloglib(__builtin_return_address(0)))
        return r;
    if (addr || id <= 0) {
        errno = EINVAL;
        return (void *)-1;
    }
    char path[64];
    seg_path(path, sizeof(path), id);
    const int ro = (flags & SHM_RDONLY) != 0;
    const int fd = open(path, (ro ? O_RDONLY : O_RDWR) | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT)
            errno = EINVAL;
        return (void *)-1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        errno = EINVAL;
        return (void *)-1;
    }
    void *p = mmap(NULL, (size_t)st.st_size, ro ? PROT_READ : PROT_READ | PROT_WRITE,
                   MAP_SHARED, fd, 0);
    const int e = errno;
    close(fd);
    if (p == MAP_FAILED) {
        errno = e;
        return (void *)-1;
    }
    pthread_mutex_lock(&shm.lock);
    int slot = -1;
    for (int i = 0; i < MAX_ATTACHED; i++)
        if (!shm.at[i].addr) {
            slot = i;
            break;
        }
    if (slot >= 0) {
        shm.at[slot].addr = p;
        shm.at[slot].size = (size_t)st.st_size;
    }
    pthread_mutex_unlock(&shm.lock);
    if (slot < 0) {
        munmap(p, (size_t)st.st_size);
        errno = EMFILE;         // SysV's SHMSEG limit
        return (void *)-1;
    }
    return p;
}

int shmdt(const void *addr)
{
    static shmdt_fn real;
    if (!real)
        real = (shmdt_fn)dlsym(RTLD_NEXT, "shmdt");
    size_t size = 0;
    pthread_mutex_lock(&shm.lock);
    for (int i = 0; addr && i < MAX_ATTACHED; i++)
        if (shm.at[i].addr == addr) {
            size = shm.at[i].size;
            shm.at[i].addr = NULL;
            shm.at[i].size = 0;
            break;
        }
    pthread_mutex_unlock(&shm.lock);
    if (size)
        return munmap((void *)addr, size);
    return real ? real(addr) : (errno = EINVAL, -1);
}

int shmctl(int id, int cmd, struct shmid_ds *buf)
{
    static shmctl_fn real;
    if (!real)
        real = (shmctl_fn)dlsym(RTLD_NEXT, "shmctl");
    const int r = real ? real(id, cmd, buf) : (errno = ENOSYS, -1);
    if (r != -1 || errno != ENOSYS || id <= 0 || !active() ||
        from_pmloglib(__builtin_return_address(0)))
        return r;
    char path[64];
    seg_path(path, sizeof(path), id);
    struct stat st;
    if (stat(path, &st) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (cmd == IPC_RMID)
        return unlink(path);
    if (cmd == IPC_STAT) {
        if (!buf) {
            errno = EFAULT;
            return -1;
        }
        memset(buf, 0, sizeof(*buf));
        buf->shm_perm.uid = buf->shm_perm.cuid = st.st_uid;
        buf->shm_perm.gid = buf->shm_perm.cgid = st.st_gid;
        buf->shm_perm.mode = st.st_mode & 0777;
        buf->shm_segsz = (size_t)st.st_size;
        return 0;
    }
    errno = EINVAL;
    return -1;
}
