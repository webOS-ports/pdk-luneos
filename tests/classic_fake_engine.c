// A stand-in for MotionApps' engine, for running src/classic's host and its
// interposers on the build machine, under the sanitizers (make
// test-classic-host). It is built as libMA_PalmosLinuxDal.so and does what the
// engine does at the edges: asks for the screen as a SysV segment, opens its
// pipes and folders by the paths it had on webOS, imports what is in the
// card's Install folder, makes Luna calls, and writes a "database" when the
// Home character comes, as Palm OS does when an application is left.
// Everything it is sent goes to /var/lib/palmos/events.log for the test.

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>
#include <utime.h>

struct ls_error { int word[7]; };
int LSErrorInit(struct ls_error *e);
void LSErrorFree(struct ls_error *e);
int LSRegister(const char *name, void **handle, struct ls_error *e);
int LSCall(void *handle, const char *uri, const char *payload, void *callback, void *context,
           void *token, struct ls_error *e);
int PartsMain(int argc, void *argv);

static volatile sig_atomic_t stop;

static void on_usr1(int sig)
{
    (void)sig;
    stop = 1;
}

static void fail(const char *what)
{
    fprintf(stderr, "fake engine: %s failed\n", what);
    _exit(3);
}

static void write_db(const char *text)
{
    FILE *f = fopen("/var/lib/palmos/datamgr/PALM_DM/MemoDB.tmp", "w");
    if (!f || fputs(text, f) < 0 || fclose(f) != 0)
        fail("database");
    if (rename("/var/lib/palmos/datamgr/PALM_DM/MemoDB.tmp", "/var/lib/palmos/datamgr/PALM_DM/MemoDB") != 0)
        fail("rename");
}

// The engine was built against a C library whose stat() is __xstat(), which
// the host maps; this one's is not, so sizes are found by seeking.
static long size_of(const char *path)
{
    const int fd = open(path, O_RDONLY);
    const long n = fd < 0 ? -1 : (long)lseek(fd, 0, SEEK_END);
    if (fd >= 0)
        close(fd);
    return n;
}

// What the engine does with a module that did not load. The headers call it
// undefined; the host answers it.
__attribute__((no_sanitize("undefined"))) static int unload(void *handle)
{
    void *volatile h = handle;
    return dlclose(h);
}

static void import_card(FILE *log)
{
    DIR *d = opendir("/var/lib/palmos/slot0/Install");
    if (!d)
        fail("opendir");
    const struct dirent *e;
    while ((e = readdir(d))) {
        char p[512];
        if (e->d_name[0] == '.')
            continue;
        snprintf(p, sizeof(p), "/var/lib/palmos/slot0/Install/%s", e->d_name);
        const long size = size_of(p);
        if (size < 0 || remove(p) != 0)
            fail("import");
        fprintf(log, "imported %s %ld\n", e->d_name, size);
    }
    closedir(d);
}

int PartsMain(int argc, void *argv)
{
    (void)argc;
    (void)argv;
    signal(SIGUSR1, on_usr1);

    const int id = shmget(ftok("/usr/lib/palmos", 1), 320 * 320 * 2, IPC_CREAT | 0600);
    uint16_t *fb = id < 0 ? NULL : shmat(id, NULL, 0);
    if (!fb || fb == (void *)-1)
        fail("screen");
    const int screen = open("/tmp/mafb", O_RDWR), ctrl = open("/tmp/mactrl", O_RDWR | O_NONBLOCK),
              keys = open("/tmp/makbd", O_RDWR | O_NONBLOCK);
    if (screen < 0 || ctrl < 0 || keys < 0)
        fail("pipes");
    if (mkdir("/var/lib/palmos/datamgr/PALM_DM", 0755) != 0)
        fail("mkdir");
    FILE *log = fopen("/var/lib/palmos/events.log", "w");
    if (!log)
        fail("log");
    setvbuf(log, NULL, _IOLBF, 0);

    // the rest of what the engine asks the C library for by its own paths
    struct statfs fs;
    char tmpl[] = "/tmp/fakeXXXXXX";
    const int tmp = mkstemp(tmpl);
    if (statfs("/var/lib/palmos/slot0", &fs) != 0)
        fail("statfs");
    if (tmp < 0 || close(tmp) != 0)
        fail("mkstemp");
    if (utime(tmpl, NULL) != 0 || size_of(tmpl) != 0 || unlink(tmpl) != 0)
        fail("utime, open or unlink");
    if (mkfifo("/tmp/taskkalfifo", 0600) != 0)
        fail("mkfifo");
    if (mkdir("/var/lib/palmos/gone", 0755) != 0 || rmdir("/var/lib/palmos/gone") != 0)
        fail("mkdir or rmdir");
    fprintf(log, "card %llu\n", (unsigned long long)fs.f_blocks * (unsigned long long)fs.f_bsize);
    import_card(log);

    // generated code, made executable as the engine makes its own
    void *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED || mprotect(code, 4096, PROT_READ | PROT_EXEC) != 0)
        fail("mprotect");

    // a module it does not have, and the unload of it that follows
    void *none = dlopen("libMA_NotThere.so", RTLD_LAZY);
    if (none || unload(none) != 0)
        fail("dlclose");

    struct ls_error err;
    void *bus = NULL;
    LSErrorInit(&err);
    if (!LSRegister("com.motionapps.app.classic", &bus, &err) || !bus ||
        !LSCall(bus, "palm://com.palm.power/timeout/set",
                "{\"wakeup\":true,\"key\":\"com.motionapps.app.classic.alm.1\","
                "\"uri\":\"palm://com.palm.applicationManager/launch\","
                "\"params\":{\"id\":\"com.motionapps.app.classic\",\"params\":{\"alm\":1}},"
                "\"at\":\"01/02/2027 03:04:05\"}", NULL, NULL, NULL, &err) ||
        !LSCall(bus, "palm://com.motionapps.nowhere/report", "{}", NULL, NULL, NULL, &err))
        fail("luna");
    LSErrorFree(&err);

    write_db("empty\n");
    memset(fb, 0xff, 320 * 320 * 2);
    if (write(screen, "x", 1) != 1)
        fail("mafb");

    char typed[256] = "";
    size_t n = 0;
    while (!stop) {
        struct pollfd p[2] = { { .fd = ctrl, .events = POLLIN }, { .fd = keys, .events = POLLIN } };
        if (poll(p, 2, 50) <= 0)
            continue;
        int16_t m[4];
        while (read(ctrl, m, sizeof(m)) == (ssize_t)sizeof(m)) {
            fprintf(log, "ctrl %d %d %d %d\n", m[0], m[1], m[2], m[3]);
            if (m[0] == 1 && m[1] == 0x108) {
                write_db(typed);            // Home: the application is left
            } else if (m[0] == 1 && m[1] > 0 && m[1] < 0x100 && n + 1 < sizeof(typed)) {
                typed[n++] = (char)m[1];
                typed[n] = '\0';
            } else if (m[0] >= 2 && m[0] <= 4 && m[2] >= 0 && m[2] < 320 && m[3] >= 0 && m[3] < 320) {
                fb[m[3] * 320 + m[2]] = 0;
            }
            if (write(screen, "x", 1) != 1)
                fail("mafb");
        }
        struct { uint32_t sec, usec; uint16_t type, code; int32_t value; } ev;
        while (read(keys, &ev, sizeof(ev)) == (ssize_t)sizeof(ev))
            fprintf(log, "key %u %u %d\n", ev.type, ev.code, ev.value);
    }
    fprintf(log, "stopped\n");
    fclose(log);
    _exit(0);
}
