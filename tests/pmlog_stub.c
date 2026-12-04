// Stands in for Palm's libPmLogLib.so in test_pmlog_lock: built as
// libPmLogLib.so and linked behind src/pmlog_lock.c, as libpdl sits in front of
// the real one. Its constructor does what the real one does with its lock in
// the case PMLOG_STUB_MODE names, and it counts what reached it.
//
//   shm-fails      lock, then return without unlocking (shmget fails: ENOSYS)
//   ok             lock, map the segment, unlock
//   before-lock    fail before taking the lock (ftok fails); nothing held
//   segment-held   lock and map the segment, leave it locked (not a path the
//                  real one has; the segment says the lock is not a leak)
//   lock-fails     the lock fails (sem_wait() returns -1), then shmget fails;
//                  nothing held
//   balanced       lock and unlock (a log call), then fail before the lock

#include <stdlib.h>
#include <string.h>

int stub_depth;         // locks held now
int stub_locks;         // PmLogPrvLock calls that reached the stub
int stub_unlocks;
static int segment;
static void *globals;   // what PmLogPrvGlobals returns: the mapped segment or NULL

void *PmLogPrvGlobals(void)
{
    return globals;
}

static int lock_fails;

int PmLogPrvLock(void)
{
    stub_locks++;
    if (lock_fails)
        return 1;       // what libPmLogLib's returns after logging the error
    stub_depth++;
    return 0;
}

int PmLogPrvUnlock(void)
{
    stub_unlocks++;
    if (stub_depth == 0)
        return 1;       // sem_post on a free semaphore: the count would pass 1
    stub_depth--;
    return 0;
}

// Like the real constructor, this calls PmLogPrvLock and PmLogPrvUnlock through
// the PLT (the Makefile builds it with -fsemantic-interposition), so the calls
// reach pmlog_lock.c's, which come first in the lookup scope.
__attribute__((constructor))
static void stub_init(void)
{
    const char *mode = getenv("PMLOG_STUB_MODE");
    if (!mode || strcmp(mode, "before-lock") == 0)
        return;
    lock_fails = strcmp(mode, "lock-fails") == 0;
    if (strcmp(mode, "balanced") == 0) {
        PmLogPrvLock();
        PmLogPrvUnlock();
        return;
    }
    PmLogPrvLock();
    if (strcmp(mode, "lock-fails") == 0) {
        lock_fails = 0;
        return;
    }
    if (strcmp(mode, "shm-fails") == 0)
        return;
    globals = &segment;
    if (strcmp(mode, "ok") == 0)
        PmLogPrvUnlock();
}
