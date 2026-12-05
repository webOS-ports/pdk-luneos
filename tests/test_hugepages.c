// Host test for src/hugepages.c (linked into the SDL shim): a mapping asked
// for in huge pages, refused by a kernel that has none, is given in ordinary
// pages; any other mapping keeps the kernel's answer. tests/mmap_stub.c plays
// the kernel, linked after the library under test.
//
//   make test

#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// The stub refuses huge pages as this kernel does; PCSX ReARMed's second and
// third mappings asked for them with no fallback of their own.
extern int stub_mmap_watch, stub_mmap_calls, stub_mmap_flags[4], stub_mmap_huge_ok;

static void huge_pages_fall_back(void)
{
    const size_t len = 1u << 20;
    const int huge = MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | (21 << MAP_HUGE_SHIFT);

    stub_mmap_watch = 1;
    stub_mmap_calls = 0;
    void *m = mmap(NULL, len, PROT_READ | PROT_WRITE, huge, -1, 0);
    CHECK(m != MAP_FAILED);
    CHECK(stub_mmap_calls == 2);
    CHECK(stub_mmap_flags[1] == (MAP_PRIVATE | MAP_ANONYMOUS));   // no huge page size either
    if (m != MAP_FAILED) { memset(m, 1, len); munmap(m, len); }

    stub_mmap_calls = 0;
    m = mmap64(NULL, len, PROT_READ | PROT_WRITE, huge, -1, 0);
    CHECK(m != MAP_FAILED);
    CHECK(stub_mmap_calls == 2 && stub_mmap_flags[1] == (MAP_PRIVATE | MAP_ANONYMOUS));
    if (m != MAP_FAILED) munmap(m, len);

    // the kernel's answer stands for any other mapping, failed or not
    stub_mmap_calls = 0;
    errno = 0;
    m = mmap(NULL, len, PROT_READ, MAP_SHARED, -1, 0);           // no file: EBADF
    CHECK(m == MAP_FAILED && errno == EBADF && stub_mmap_calls == 1);
    stub_mmap_calls = 0;
    m = mmap64(NULL, len, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(m != MAP_FAILED && stub_mmap_calls == 1);
    if (m != MAP_FAILED) munmap(m, len);
    // where the kernel has huge pages, they are taken at the first asking
    stub_mmap_huge_ok = 1;
    stub_mmap_calls = 0;
    m = mmap(NULL, len, PROT_READ | PROT_WRITE, huge, -1, 0);
    CHECK(m != MAP_FAILED && stub_mmap_calls == 1);
    if (m != MAP_FAILED) munmap(m, len);
    stub_mmap_huge_ok = 0;
    stub_mmap_watch = 0;
}

int main(void)
{
    huge_pages_fall_back();
    printf("%s a huge page mapping falls back to ordinary pages\n", failures ? "FAIL" : "ok  ");
    printf(failures ? "1 failed\n" : "all passed\n");
    return failures ? 1 : 0;
}
