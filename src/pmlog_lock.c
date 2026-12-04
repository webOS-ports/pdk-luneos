// Linked into libpdl: releases the lock Palm's libPmLogLib.so keeps when it
// cannot set up its shared memory, which on LuneOS kernels it never can.
//
// libPmLogLib (in the sysroot; every PDK title loads it, through libpdl ->
// Palm's libcurl -> libWebOsProxy) keeps its logging globals in a SysV shared
// memory segment and guards them with a named POSIX semaphore,
// /dev/shm/sem.PmLogLib, opened with a count of 1. Its constructor takes the
// semaphore with PmLogPrvLock(), then calls shmget() and shmat(). When either
// fails it logs the error and returns without PmLogPrvUnlock(). Android
// kernels have no CONFIG_SYSVIPC, so shmget() always fails with ENOSYS, and
// every PDK process holds the semaphore for as long as it runs. Any other
// process that loads libPmLogLib meanwhile blocks in sem_wait() in its own
// constructor, before main(), and shows no window. pdk-run removes a semaphore
// nobody maps before each launch, which covers titles started one after the
// other. It cannot cover a title whose launcher exec()s the real binary while
// still mapping the semaphore (Snes9x EX's s9x picks armv6/armv7/3-armv7).
//
// libPmLogLib calls PmLogPrvLock and PmLogPrvUnlock through its PLT, and
// libpdl comes before it in every title's lookup scope, so the two below are
// the ones it calls. They forward to libPmLogLib's own and count how many
// locks are held. Libraries run their constructors after those of the
// libraries they need, so release_leaked_lock() runs after libPmLogLib's. If
// that left the lock held without a shared segment (PmLogPrvGlobals() is
// NULL), it is the one leaked on the error path, and it is released here.
// Where shmget() works the constructor unlocks as it should, the count is 0,
// and nothing changes.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stddef.h>

// Exported, in place of libPmLogLib's own.
int PmLogPrvLock(void);
int PmLogPrvUnlock(void);

typedef int (*lock_fn)(void);
typedef void *(*globals_fn)(void);

// PmLogPrvLock calls not yet matched by PmLogPrvUnlock. volatile: clang (at
// -O1 and up) evaluates a constructor at compile time when it only reads the
// module's own statics, assumes they still hold their initial values - that
// nothing in the module ran before it - and drops release_leaked_lock as a
// no-op. Here libPmLogLib's constructor has called PmLogPrvLock before it runs.
static volatile int s_held;

static void *next_symbol(const char *name)
{
    return dlsym(RTLD_NEXT, name);
}

int PmLogPrvLock(void)
{
    lock_fn real = (lock_fn)next_symbol("PmLogPrvLock");
    if (!real)
        return -1;
    int r = real();
    if (r == 0)
        __atomic_add_fetch(&s_held, 1, __ATOMIC_RELAXED);
    return r;
}

int PmLogPrvUnlock(void)
{
    lock_fn real = (lock_fn)next_symbol("PmLogPrvUnlock");
    if (!real)
        return -1;
    int r = real();
    if (r == 0)
        __atomic_sub_fetch(&s_held, 1, __ATOMIC_RELAXED);
    return r;
}

__attribute__((constructor))
static void release_leaked_lock(void)
{
    if (__atomic_load_n(&s_held, __ATOMIC_RELAXED) <= 0)
        return;
    globals_fn globals = (globals_fn)next_symbol("PmLogPrvGlobals");
    if (globals && globals() == NULL)
        PmLogPrvUnlock();
}
