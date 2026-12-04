// Host tests for src/pmlog_lock.c: the libPmLogLib lock that is left held when
// its shared memory cannot be set up is released by the time main() runs, and
// in every other case the lock is left as libPmLogLib's constructor left it.
// tests/pmlog_stub.c stands in for libPmLogLib. Constructors run at load, so
// each case is this program run again with PMLOG_STUB_MODE set.
//
//   make test

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// the stub's
extern int stub_depth;
extern int stub_locks;
extern int stub_unlocks;
// pmlog_lock.c's, which forward to the stub's
int PmLogPrvLock(void);
int PmLogPrvUnlock(void);

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int child(const char *mode)
{
    if (strcmp(mode, "shm-fails") == 0) {
        // the constructor's lock, and the release
        CHECK(stub_locks == 1);
        CHECK(stub_unlocks == 1);
        CHECK(stub_depth == 0);
    } else if (strcmp(mode, "ok") == 0) {
        CHECK(stub_locks == 1);
        CHECK(stub_unlocks == 1);
        CHECK(stub_depth == 0);
    } else if (strcmp(mode, "before-lock") == 0) {
        CHECK(stub_locks == 0);
        CHECK(stub_unlocks == 0);
    } else if (strcmp(mode, "lock-fails") == 0) {
        // no lock was taken, so none is released
        CHECK(stub_locks == 1);
        CHECK(stub_unlocks == 0);
        CHECK(stub_depth == 0);
    } else if (strcmp(mode, "balanced") == 0) {
        // released by its caller, so not released again
        CHECK(stub_locks == 1);
        CHECK(stub_unlocks == 1);
        CHECK(stub_depth == 0);
    } else if (strcmp(mode, "segment-held") == 0) {
        CHECK(stub_locks == 1);
        CHECK(stub_unlocks == 0);
        CHECK(stub_depth == 1);
        return failures;    // the lock below would nest in the one held
    }
    // later logging locks and unlocks through the forwarders as before
    int locks = stub_locks, unlocks = stub_unlocks;
    CHECK(PmLogPrvLock() == 0);
    CHECK(stub_depth == 1);
    CHECK(PmLogPrvUnlock() == 0);
    CHECK(stub_depth == 0);
    CHECK(stub_locks == locks + 1);
    CHECK(stub_unlocks == unlocks + 1);
    return failures;
}

static int run(const char *self, const char *mode)
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    if (pid == 0) {
        setenv("PMLOG_STUB_MODE", mode, 1);
        execl(self, self, mode, (char *)NULL);
        perror("execl");
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("FAIL %s\n", mode);
        return 1;
    }
    printf("ok   %s\n", mode);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1)
        return child(argv[1]) != 0;
    static const char *const modes[] = { "shm-fails", "ok", "before-lock", "segment-held",
                                        "lock-fails", "balanced" };
    int failed = 0;
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++)
        failed += run("/proc/self/exe", modes[i]);
    printf("%s\n", failed ? "FAILED" : "all passed");
    return failed != 0;
}
