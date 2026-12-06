// SPDX-License-Identifier: Apache-2.0
//
// Linked into the SDL shim (libSDL-1.2.so.0): a mapping asked for in huge
// pages is given in ordinary pages where the kernel has none to give.
//
// PCSX ReARMed maps the emulated machine's memory with MAP_HUGETLB. The
// kernel here has no huge pages for it (EINVAL), and the title falls back to
// ordinary pages for its first mapping only: the next two (8 MB at 0x8000000
// and 2 MB anywhere) came back MAP_FAILED, and it wrote through NULL in
// memset. So a mapping that fails with MAP_HUGETLB set is tried once more
// without it and without a huge page size; any other mapping, and any that
// succeeds, is the kernel's answer as it was.
//
// Every PDK title links SDL, ahead of libc, so these are the mmap and mmap64
// it calls (PCSX ReARMed does not link libpdl). <sys/mman.h> is left out on purpose: with
// _FILE_OFFSET_BITS=64 it renames mmap to mmap64, and each of the two
// symbols here must keep glibc's own arguments: mmap takes a long offset
// (32 bits on armv7, 64 on aarch64 and x86-64), mmap64 a 64-bit one.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define HUGE_TLB      0x40000              // MAP_HUGETLB, the same on arm, aarch64, x86
#define HUGE_SIZE     (0x3fu << 26)        // MAP_HUGE_MASK << MAP_HUGE_SHIFT
#define FAILED        ((void *)-1)         // MAP_FAILED

typedef void *(*mmap_fn)(void *, size_t, int, int, int, long);
typedef void *(*mmap64_fn)(void *, size_t, int, int, int, int64_t);

void *mmap(void *addr, size_t len, int prot, int flags, int fd, long off);
void *mmap64(void *addr, size_t len, int prot, int flags, int fd, int64_t off);

static void *next_sym(void **cache, const char *name)
{
    void *p = __atomic_load_n(cache, __ATOMIC_ACQUIRE);
    if (!p) {
        p = dlsym(RTLD_NEXT, name);
        if (p)
            __atomic_store_n(cache, p, __ATOMIC_RELEASE);
    }
    return p;
}

// flags for the retry, or 0 where there is none to make
static int retry_flags(const void *got, int flags)
{
    if (got != FAILED || !(flags & HUGE_TLB))
        return 0;
    return flags & ~(HUGE_TLB | (int)HUGE_SIZE);
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, long off)
{
    static void *cache;
    void *p = next_sym(&cache, "mmap");
    mmap_fn fn;
    memcpy(&fn, &p, sizeof(fn));
    if (!fn) {
        errno = ENOSYS;
        return FAILED;
    }
    void *got = fn(addr, len, prot, flags, fd, off);
    const int again = retry_flags(got, flags);
    return again ? fn(addr, len, prot, again, fd, off) : got;
}

void *mmap64(void *addr, size_t len, int prot, int flags, int fd, int64_t off)
{
    static void *cache;
    void *p = next_sym(&cache, "mmap64");
    mmap64_fn fn;
    memcpy(&fn, &p, sizeof(fn));
    if (!fn) {
        errno = ENOSYS;
        return FAILED;
    }
    void *got = fn(addr, len, prot, flags, fd, off);
    const int again = retry_flags(got, flags);
    return again ? fn(addr, len, prot, again, fd, off) : got;
}
