// Stands in for the kernel's answer to huge page mappings behind libpdl in
// test_libpdl: linked after libpdl.so, so libpdl's RTLD_NEXT lookups of mmap
// and mmap64 find these. MAP_HUGETLB fails with EINVAL, as on a kernel with
// no huge pages; anything else goes on to libc. While watching, each call's
// flags are kept.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

int stub_mmap_watch;      // nonzero: count and keep the flags
int stub_mmap_calls;
int stub_mmap_flags[4];
int stub_mmap_huge_ok;    // nonzero: huge pages given (as ordinary ones, here)

static void seen(int flags)
{
    if (!stub_mmap_watch) return;
    if (stub_mmap_calls < 4) stub_mmap_flags[stub_mmap_calls] = flags;
    stub_mmap_calls++;
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    seen(flags);
    if ((flags & MAP_HUGETLB) && !stub_mmap_huge_ok) { errno = EINVAL; return MAP_FAILED; }
    flags &= ~(MAP_HUGETLB | (int)(0x3fu << MAP_HUGE_SHIFT));
    void *(*fn)(void *, size_t, int, int, int, off_t);
    void *p = dlsym(RTLD_NEXT, "mmap");
    memcpy(&fn, &p, sizeof(fn));
    return fn ? fn(addr, len, prot, flags, fd, off) : MAP_FAILED;
}

void *mmap64(void *addr, size_t len, int prot, int flags, int fd, int64_t off)
{
    seen(flags);
    if ((flags & MAP_HUGETLB) && !stub_mmap_huge_ok) { errno = EINVAL; return MAP_FAILED; }
    flags &= ~(MAP_HUGETLB | (int)(0x3fu << MAP_HUGE_SHIFT));
    void *(*fn)(void *, size_t, int, int, int, int64_t);
    void *p = dlsym(RTLD_NEXT, "mmap64");
    memcpy(&fn, &p, sizeof(fn));
    return fn ? fn(addr, len, prot, flags, fd, off) : MAP_FAILED;
}
