// Built as libPmLogLib.so for tests/test_sysv_shm.c: a library of that name
// that gets a segment and attaches it, as Palm's does in its constructor. The
// result is looked at before shmat(), as there: shmget() is not its last call,
// so not a tail call, and the return address shmget() sees is in this library.
#include <stddef.h>
#include <sys/shm.h>

int pmlog_test_shmget(int key);

int pmlog_test_shmget(int key)
{
    const int id = shmget((key_t)key, 128, IPC_CREAT | 0666);
    if (id < 0)
        return -1;
    return shmat(id, NULL, 0) == (void *)-1 ? -2 : id;
}
