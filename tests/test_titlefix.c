// Host tests for src/titlefix.c: its checks and its write, on a page of code
// of the test's own that stands in for a title's.
//
//   make test

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../src/titlefix.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define VADDR 0x100     // of the words, from the stand-in's load base

static const uint32_t s_words[4] = { 0xe5900070, 0xe5950028, 0xe3500000, 0x0a000011 };

static uint32_t *s_page;        // the stand-in's code, read and execute only
static struct titlefix_seg s_seg;

static void fresh_page(void)
{
    const long pagesz = sysconf(_SC_PAGESIZE);
    if (!s_page) {
        void *p = mmap(NULL, (size_t)pagesz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            perror("mmap");
            exit(2);
        }
        s_page = p;
    }
    if (mprotect(s_page, (size_t)pagesz, PROT_READ | PROT_WRITE) != 0) {
        perror("mprotect");
        exit(2);
    }
    memset(s_page, 0, (size_t)pagesz);
    memcpy((char *)s_page + VADDR, s_words, sizeof(s_words));
    if (mprotect(s_page, (size_t)pagesz, PROT_READ | PROT_EXEC) != 0) {
        perror("mprotect");
        exit(2);
    }
    s_seg.start = (uintptr_t)s_page;
    s_seg.end = (uintptr_t)s_page + (uintptr_t)pagesz;
}

static uint32_t word(unsigned i)
{
    return ((const volatile uint32_t *)((char *)s_page + VADDR))[i];
}

static struct titlefix entry(void)
{
    struct titlefix f = { "Title", VADDR, { 0 }, 4, 1, 0xe5950020, "test" };
    memcpy(f.want, s_words, sizeof(s_words));
    return f;
}

// The stand-in's permissions, as /proc/self/maps gives them ("r-xp").
static int page_perms(char perms[5])
{
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f)
        return -1;
    char line[512];
    int found = -1;
    while (found < 0 && fgets(line, sizeof(line), f)) {
        unsigned long lo, hi;
        char p[5];
        if (sscanf(line, "%lx-%lx %4s", &lo, &hi, p) == 3 &&
            (uintptr_t)s_page >= lo && (uintptr_t)s_page < hi) {
            memcpy(perms, p, 5);
            found = 0;
        }
    }
    fclose(f);
    return found;
}

static void fixed_when_all_match(void)
{
    fresh_page();
    const struct titlefix f = entry();
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_OK);
    CHECK(titlefix_apply(&f, 1, "Title", (uintptr_t)s_page, &s_seg, 1) == 1);
    CHECK(word(1) == 0xe5950020);
    CHECK(word(0) == s_words[0] && word(2) == s_words[2] && word(3) == s_words[3]);
    char perms[5] = "";
    CHECK(page_perms(perms) == 0 && strcmp(perms, "r-xp") == 0);   // read-only again
    // once made it is not made again: the words are no longer those of the build
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_DIFFERENT);
}

static void another_title_left_alone(void)
{
    fresh_page();
    const struct titlefix f = entry();
    CHECK(titlefix_match(&f, "Titles", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_OTHER);
    CHECK(titlefix_match(&f, "Titl", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_OTHER);
    CHECK(titlefix_apply(&f, 1, "Other", (uintptr_t)s_page, &s_seg, 1) == 0);
    CHECK(word(1) == s_words[1]);
}

static void another_build_left_alone(void)
{
    for (unsigned i = 0; i < 4; i++) {
        fresh_page();
        struct titlefix f = entry();
        f.want[i] ^= 0x10;                           // any one word differs
        CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_DIFFERENT);
        CHECK(titlefix_apply(&f, 1, "Title", (uintptr_t)s_page, &s_seg, 1) == 0);
        CHECK(word(1) == s_words[1]);
    }
}

static void outside_its_code_left_alone(void)
{
    fresh_page();
    struct titlefix f = entry();
    struct titlefix_seg short_seg = { s_seg.start, s_seg.start + VADDR + 12 };   // last word outside
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, &short_seg, 1) == TITLEFIX_OUTSIDE);
    struct titlefix_seg late_seg = { s_seg.start + VADDR + 4, s_seg.end };       // first word outside
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, &late_seg, 1) == TITLEFIX_OUTSIDE);
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, NULL, 0) == TITLEFIX_OUTSIDE);
    CHECK(titlefix_apply(&f, 1, "Title", (uintptr_t)s_page, &short_seg, 1) == 0);
    CHECK(word(1) == s_words[1]);
    // an address that wraps around is outside
    f.vaddr = UINTPTR_MAX - 11;                     // word aligned
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_OUTSIDE);
    // words that would run past the top of the address space are outside,
    // even in a segment that reaches it: nothing there is read
    struct titlefix_seg top = { UINTPTR_MAX - 15, UINTPTR_MAX };
    f.vaddr = UINTPTR_MAX - 7;
    CHECK(titlefix_match(&f, "Title", 0, &top, 1) == TITLEFIX_OUTSIDE);
    // a second segment that holds it will do
    const struct titlefix_seg two[2] = { { 0, 16 }, s_seg };
    f = entry();
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, two, 2) == TITLEFIX_OK);
}

static void bad_entries_refused(void)
{
    fresh_page();
    struct titlefix f = entry();
    f.at = 4;
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_BAD);
    f = entry();
    f.nwant = 0;
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_BAD);
    f = entry();
    f.nwant = TITLEFIX_MAX_WORDS + 1;
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_BAD);
    CHECK(titlefix_match(NULL, "Title", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_BAD);
    f = entry();
    CHECK(titlefix_match(&f, NULL, (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_BAD);
    f = entry();
    f.vaddr += 2;                                   // not word aligned
    CHECK(titlefix_match(&f, "Title", (uintptr_t)s_page, &s_seg, 1) == TITLEFIX_BAD);
    CHECK(titlefix_write((uintptr_t)s_page + 2, 0) == -1);      // not word aligned
    CHECK(word(1) == s_words[1]);
}

static void only_the_matching_entry(void)
{
    fresh_page();
    struct titlefix t[3] = { entry(), entry(), entry() };
    t[0].exe = "Other";
    t[1].want[0] = 0;                                // another build
    t[2].at = 3;
    t[2].value = 0xe1a00000;
    CHECK(titlefix_apply(t, 3, "Title", (uintptr_t)s_page, &s_seg, 1) == 1);
    CHECK(word(1) == s_words[1] && word(3) == 0xe1a00000);
}

static void basenames(void)
{
    CHECK(strcmp(titlefix_basename("/a/b/ActionRacing3D"), "ActionRacing3D") == 0);
    CHECK(strcmp(titlefix_basename("ActionRacing3D"), "ActionRacing3D") == 0);
    CHECK(strcmp(titlefix_basename("/a/"), "") == 0);
}

void __libc_free(void *p);
void *__libc_malloc(size_t n);

// Only the listed binaries, by their exact name.
static void zero_heap_titles(void)
{
    CHECK(titlefix_zero_heap("dungeonhunter"));
    CHECK(!titlefix_zero_heap("DungeonHunter"));
    CHECK(!titlefix_zero_heap("dungeonhunter2"));
    CHECK(!titlefix_zero_heap("ActionRacing3D"));
    CHECK(!titlefix_zero_heap(""));
}

static int all(const unsigned char *p, size_t n, unsigned char v)
{
    for (size_t i = 0; i < n; i++)
        if (p[i] != v)
            return 0;
    return 1;
}

// A chunk dirtied and freed comes back zeroed once they are on; while off,
// it is malloc's own, as dirty as malloc gives it (where malloc gives a
// freed chunk back at once, which valgrind's does not).
static void zeroed_mallocs(void)
{
    enum { N = 256 };
    unsigned char *p = __libc_malloc(N);
    CHECK(p != NULL);
    if (!p)
        return;
    memset(p, 0xab, N);
    __libc_free(p);
    unsigned char *q = __libc_malloc(N);
    const int reused = q == p && all(q + 32, N - 32, 0xab);
    if (q)
        memset(q, 0xab, N);
    __libc_free(q);

    titlefix_zero_malloc(0);
    unsigned char *off = titlefix_malloc(N);
    CHECK(off != NULL);
    if (reused)
        CHECK(off && all(off + 32, N - 32, 0xab));
    if (off)
        memset(off, 0xab, N);
    __libc_free(off);

    titlefix_zero_malloc(1);
    unsigned char *on = titlefix_malloc(N);
    CHECK(on != NULL && all(on, N, 0));
    __libc_free(on);
    unsigned char *big = titlefix_malloc(1u << 20);     // a mapping of its own
    CHECK(big != NULL && all(big, 1u << 20, 0));
    __libc_free(big);
    titlefix_zero_malloc(0);
    printf("  (malloc gives a freed chunk back at once: %s)\n", reused ? "yes" : "no");
}

static int run(const char *name, void (*fn)(void))
{
    const int before = failures;
    fn();
    printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
    return failures != before;
}

int main(void)
{
    int bad = 0;
    bad += run("fixed when name, place and words match", fixed_when_all_match);
    bad += run("another title left alone", another_title_left_alone);
    bad += run("another build left alone", another_build_left_alone);
    bad += run("an address outside its code left alone", outside_its_code_left_alone);
    bad += run("bad entries refused", bad_entries_refused);
    bad += run("only the matching entry made", only_the_matching_entry);
    bad += run("binary names", basenames);
    bad += run("zeroed mallocs for the listed titles only", zero_heap_titles);
    bad += run("zeroed mallocs are zeroed, others malloc's own", zeroed_mallocs);
    printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad != 0;
}
