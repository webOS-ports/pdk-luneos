// Host tests for src/titlefix.c: its checks and its write, on a page of code
// of the test's own that stands in for a title's.
//
//   make test

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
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
    struct titlefix f = { "Title", VADDR, { 0 }, 4, 1, 0xe5950020, "test", NULL };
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
    CHECK(titlefix_zero_heap("clockwork.exe"));
    CHECK(titlefix_zero_heap("Uno"));
    CHECK(!titlefix_zero_heap("uno"));
    CHECK(!titlefix_zero_heap("clockwork"));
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

// A value worked out when the title starts: written as it says, and 0 means
// no fix.
static uintptr_t s_seen_base;
static uint32_t value_from_base(uintptr_t base) { s_seen_base = base; return 0x12345678; }
static uint32_t no_value(uintptr_t base) { (void)base; return 0; }

static void value_worked_out(void)
{
    fresh_page();
    struct titlefix f = entry();
    f.value_of = value_from_base;
    CHECK(titlefix_apply(&f, 1, "Title", (uintptr_t)s_page, &s_seg, 1) == 1);
    CHECK(s_seen_base == (uintptr_t)s_page);
    CHECK(word(1) == 0x12345678);
    fresh_page();
    f.value_of = no_value;
    CHECK(titlefix_apply(&f, 1, "Title", (uintptr_t)s_page, &s_seg, 1) == 0);
    CHECK(word(1) == s_words[1]);
}

// RoboCop's apkenv: its strings, classes and objects as it makes them
static void apkenv_strings(void)
{
    char *text = strdup("com.glu.robocop");
    void *string[1] = { text };                         // NewStringUTF's
    // A class: its name's address first, here one RoboCop's apkenv had on the
    // device (a heap address, which no host's might match; it is not read).
    void **cls = malloc(4 * sizeof(void *));
    CHECK(text && cls);
    if (!text || !cls) {
        free(cls);
        free(text);
        return;
    }
    cls[0] = (void *)(uintptr_t)0x0451e968u;
    void *object[4] = { cls, NULL, (void *)(uintptr_t)0x554f424au, NULL };
    CHECK(titlefix_apkenv_is_string((void *const *)string));
    CHECK(!titlefix_apkenv_is_string((void *const *)object));
    CHECK(!titlefix_apkenv_is_string(NULL));
    void *empty[1] = { NULL };
    CHECK(!titlefix_apkenv_is_string((void *const *)empty));
    char short_text[4] = { 'a', 'b', 'c', '\0' };       // under four bytes: not text
    void *shortstr[1] = { short_text };
    CHECK(!titlefix_apkenv_is_string((void *const *)shortstr));
    char low[5] = { 'a', 'b', 'c', 0x1f, 0 }, high[5] = { 'a', 0x7f, 'c', 'd', 0 };
    void *lo[1] = { low }, *hi[1] = { high };
    CHECK(!titlefix_apkenv_is_string((void *const *)lo) && !titlefix_apkenv_is_string((void *const *)hi));
    char edge[5] = { 0x20, 'b', 'c', 0x7e, 0 };
    void *ed[1] = { edge };
    CHECK(titlefix_apkenv_is_string((void *const *)ed));
    // a string is called on as a java/lang/String of apkenv's kind; an object as itself
    void *const *as = titlefix_apkenv_object((void *const *)string);
    CHECK(as != (void *const *)string);
    CHECK(as && (uintptr_t)as[2] == 0x554f424au);
    CHECK(as && strcmp(*(const char *const *)as[0], "java/lang/String") == 0);
    // (whether as itself looks like a string depends on where the library's
    // data lies: on the device at 0xf7..., never four printable bytes; on a
    // 64-bit host its low half can be, so that is not checked here)
    CHECK(titlefix_apkenv_object((void *const *)object) == (void *const *)object);
    free(cls);
    free(text);
}

static void *const *s_called_on;
static void *s_called_env, *s_called_method, *s_called_args;
static void *apkenv_stub(void *env, void *const *obj, void *method, void *args)
{
    s_called_on = obj;
    s_called_env = env;
    s_called_method = method;
    s_called_args = args;
    return (void *)0x1234;
}

// RoboCop's entry, on a stand-in with its words where its apkenv has them:
// the literal comes to name titlefix_apkenv_call from the add's pc, which
// calls its CallObjectMethodA; another build is left alone.
#define APKENV_SPAN 0x6f000u
static void apkenv_entry(void)
{
    size_t n = 0;
    const struct titlefix *table = titlefix_table(&n), *e = NULL;
    for (size_t i = 0; i < n; i++)
        if (strcmp(table[i].exe, "apkenv") == 0)
            e = &table[i];
    CHECK(e != NULL);
    if (!e)
        return;
    char *map = mmap(NULL, APKENV_SPAN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(map != MAP_FAILED);
    if (map == MAP_FAILED)
        return;
    static const uint32_t head[4] = { 0xe92d40f0, 0xe59fe110, 0xe24dd024, 0xe08fe00e };
    const uintptr_t base = (uintptr_t)map;
    const struct titlefix_seg seg = { base, base + APKENV_SPAN };
    for (int build = 0; build < 2; build++) {
        memcpy(map + e->vaddr, e->want, 4 * (size_t)e->nwant);
        memcpy(map + 0x6e438, head, sizeof(head));
        if (build == 1)
            map[0x6e438 + 4] ^= 1;                      // another apkenv: its function not there
        CHECK(mprotect(map, APKENV_SPAN, PROT_READ | PROT_EXEC) == 0);
        titlefix_apkenv_set_next(NULL);
        const int made = titlefix_apply(e, 1, "apkenv", base, &seg, 1);
        const uint32_t lit = *(const volatile uint32_t *)(map + 0x6649c);
        if (build == 0) {
            CHECK(made == 1);
            titlefix_apkenv_fn ours = titlefix_apkenv_call;
            uintptr_t want_to;
            memcpy(&want_to, &ours, sizeof(want_to));
            CHECK((uint32_t)(base + 0x662f8 + lit) == (uint32_t)want_to);
            titlefix_apkenv_fn next = titlefix_apkenv_next();
            uintptr_t next_at;
            memcpy(&next_at, &next, sizeof(next_at));
            CHECK(next_at == base + 0x6e438);
        } else {
            CHECK(made == 0);
            CHECK(lit == 0x00008140);
            CHECK(titlefix_apkenv_next() == NULL);
        }
        CHECK(mprotect(map, APKENV_SPAN, PROT_READ | PROT_WRITE) == 0);
    }
    munmap(map, APKENV_SPAN);
    // what titlefix_apkenv_call passes on: env, method and args as they came,
    // a string as java/lang/String, any other object as itself
    titlefix_apkenv_set_next(apkenv_stub);
    char text[] = "com.glu.robocop";
    void *string[1] = { text };
    int env, method, args;
    CHECK(titlefix_apkenv_call(&env, (void *const *)string, &method, &args) == (void *)0x1234);
    CHECK(s_called_env == &env && s_called_method == &method && s_called_args == &args);
    CHECK(s_called_on == titlefix_apkenv_object((void *const *)string) && s_called_on != (void *const *)string);
    void *other[4] = { NULL, NULL, NULL, NULL };
    titlefix_apkenv_call(&env, (void *const *)other, &method, &args);
    CHECK(s_called_on == (void *const *)other);
    titlefix_apkenv_set_next(NULL);
}

// FIFA 10's entry, on a stand-in with its words where its binary has them:
// PTask::Prime's "add r0, r0, #16" becomes an add of 4 MB to the same
// register, the rest as it was; another build is left alone.
#define FIFA_SPAN 0x255000u
#define FIFA_ADD 0x254980u
static uint32_t arm_add_imm(uint32_t insn)      // the immediate of an ARM data-processing insn
{
    const uint32_t rot = 2 * ((insn >> 8) & 0xf), imm = insn & 0xff;
    return rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
}
static void fifa_entry(void)
{
    size_t n = 0;
    const struct titlefix *table = titlefix_table(&n), *e = NULL;
    for (size_t i = 0; i < n; i++)
        if (strcmp(table[i].exe, "fifa") == 0)
            e = &table[i];
    CHECK(e != NULL);
    if (!e)
        return;
    char *map = mmap(NULL, FIFA_SPAN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(map != MAP_FAILED);
    if (map == MAP_FAILED)
        return;
    const uintptr_t base = (uintptr_t)map;
    const struct titlefix_seg seg = { base, base + FIFA_SPAN };
    for (int build = 0; build < 2; build++) {
        memcpy(map + e->vaddr, e->want, 4 * (size_t)e->nwant);
        if (build == 1)
            map[e->vaddr + (uintptr_t)4 * 7] ^= 1;      // another build: its call elsewhere
        CHECK(mprotect(map, FIFA_SPAN, PROT_READ | PROT_EXEC) == 0);
        const int made = titlefix_apply(e, 1, "fifa", base, &seg, 1);
        const volatile uint32_t *w = (const volatile uint32_t *)(map + e->vaddr);
        const uint32_t add = *(const volatile uint32_t *)(map + FIFA_ADD);
        if (build == 0) {
            CHECK(made == 1);
            // add (opcode 0100, no S), r0 to r0, of 4 MB
            CHECK((add & 0xfff00000u) == 0xe2800000u && ((add >> 12) & 0xf) == 0 && ((add >> 16) & 0xf) == 0);
            CHECK(arm_add_imm(add) == 0x400000u);
            CHECK(arm_add_imm(0xe2800010u) == 16);      // what it was
        } else {
            CHECK(made == 0);
            CHECK(add == 0xe2800010u);
        }
        for (int i = 0; i < 8; i++)
            if (e->vaddr + (uintptr_t)4 * (uintptr_t)i != FIFA_ADD)
                CHECK(w[i] == (e->want[i] ^ (build == 1 && i == 7 ? 1u : 0u)));
        CHECK(mprotect(map, FIFA_SPAN, PROT_READ | PROT_WRITE) == 0);
    }
    munmap(map, FIFA_SPAN);
}

// UNO: setApplicationPath's new char[i + 1] made new char[i + 2]; any other
// build, or a binary of another name, left alone.
#define UNO_SPAN 0x120000u
#define UNO_ADD 0x11b0c4u
static void uno_entry(void)
{
    size_t n = 0;
    const struct titlefix *table = titlefix_table(&n), *e = NULL;
    for (size_t i = 0; i < n; i++)
        if (strcmp(table[i].exe, "Uno") == 0)
            e = &table[i];
    CHECK(e != NULL);
    if (!e)
        return;
    CHECK(e->vaddr + (uintptr_t)4 * e->at == UNO_ADD);
    char *map = mmap(NULL, UNO_SPAN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(map != MAP_FAILED);
    if (map == MAP_FAILED)
        return;
    const uintptr_t base = (uintptr_t)map;
    const struct titlefix_seg seg = { base, base + UNO_SPAN };
    for (int build = 0; build < 3; build++) {
        memcpy(map + e->vaddr, e->want, 4 * (size_t)e->nwant);
        if (build == 1)
            map[e->vaddr + (uintptr_t)4 * 2] ^= 1;      // another build: compares with another byte
        CHECK(mprotect(map, UNO_SPAN, PROT_READ | PROT_EXEC) == 0);
        const int made = titlefix_apply(e, 1, build == 2 ? "uno" : "Uno", base, &seg, 1);
        const uint32_t add = *(const volatile uint32_t *)(map + UNO_ADD);
        if (build == 0) {
            CHECK(made == 1);
            // add (opcode 0100, no S), r3 to r3, of 2
            CHECK((add & 0xfff00000u) == 0xe2800000u && ((add >> 12) & 0xf) == 3 && ((add >> 16) & 0xf) == 3);
            CHECK(arm_add_imm(add) == 2);
            CHECK(arm_add_imm(0xe2833001u) == 1);       // what it was
        } else {
            CHECK(made == 0);
            CHECK(add == 0xe2833001u);
        }
        CHECK(mprotect(map, UNO_SPAN, PROT_READ | PROT_WRITE) == 0);
    }
    munmap(map, UNO_SPAN);
}

static int run(const char *name, void (*fn)(void))
{
    const int before = failures;
    fn();
    printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
    return failures != before;
}

// apkenv's streams: buffers on 128 bytes, so the bits bionic's ferror (0x40)
// and feof (0x20) macros read are 0 in any glibc FILE; other programs' as
// glibc makes them. The stream and its buffer are read through glibc's own
// FILE fields, as the macros do on the device.
#define ALIGNED(p) ((((uintptr_t)(p)) & 127) == 0)

static int s_tmpdir_ok;
static char s_tmpdir[64];

static const char *tmp_file(void)
{
    static char path[96];
    if (!s_tmpdir_ok) {
        // under the build's own folder, not /tmp
        strcpy(s_tmpdir, "test_titlefix.stdio.XXXXXX");
        if (!mkdtemp(s_tmpdir)) {
            perror("mkdtemp");
            exit(2);
        }
        s_tmpdir_ok = 1;
    }
    snprintf(path, sizeof(path), "%s/f", s_tmpdir);
    return path;
}

static void bionic_stdio_wanted(void)
{
    CHECK(titlefix_bionic_stdio_wanted("apkenv"));
    CHECK(!titlefix_bionic_stdio_wanted("apkenv2"));
    CHECK(!titlefix_bionic_stdio_wanted("Uno"));
    CHECK(!titlefix_bionic_stdio_wanted(NULL));
}

static void bionic_stdio_streams(void)
{
    const char *path = tmp_file();
    FILE *w = fopen(path, "w");
    CHECK(w != NULL);
    if (!w)
        return;
    for (int i = 0; i < 40000; i++)
        fputc('a' + i % 26, w);
    CHECK(fclose(w) == 0);

    char buf[300];
    for (int round = 0; round < 64; round++) {
        // other allocations in between, so the buffer would land anywhere
        void *spacer = malloc(8u * (size_t)(round + 1));
        titlefix_bionic_stdio(1);
        FILE *f = fopen(path, "r");
        CHECK(f != NULL);
        if (!f) {
            free(spacer);
            break;
        }
        CHECK(titlefix_bionic_stdio_streams() == 1);
        CHECK(fread(buf, 1, sizeof(buf), f) == sizeof(buf));
        CHECK(ALIGNED(f->_IO_buf_base) && ALIGNED(f->_IO_read_base));
        CHECK(!ferror(f) && !feof(f));
        CHECK(buf[0] == 'a' && buf[27] == 'b');
        // past the end: feof set by glibc, the buffer still on 128 bytes
        CHECK(fseek(f, -10, SEEK_END) == 0);
        CHECK(fread(buf, 1, sizeof(buf), f) == 10);
        CHECK(feof(f) && ALIGNED(f->_IO_read_base));
        // freopen keeps the stream's buffer
        f = freopen(path, "r", f);
        CHECK(f != NULL);
        if (f) {
            CHECK(titlefix_bionic_stdio_streams() == 1);
            CHECK(fread(buf, 1, 16, f) == 16);
            CHECK(ALIGNED(f->_IO_read_base));
            CHECK(fclose(f) == 0);
        }
        CHECK(titlefix_bionic_stdio_streams() == 0);
        free(spacer);
    }

    titlefix_bionic_stdio(1);
    FILE *t = tmpfile();
    CHECK(t != NULL);
    if (t) {
        CHECK(titlefix_bionic_stdio_streams() == 1);
        CHECK(fputs("x", t) >= 0 && fflush(t) == 0);
        CHECK(ALIGNED(t->_IO_buf_base));
        CHECK(fseek(t, 0, SEEK_SET) == 0);
        CHECK(fgetc(t) == 'x');
        CHECK(fclose(t) == 0);
    }
    CHECK(titlefix_bionic_stdio_streams() == 0);
    titlefix_bionic_stdio(0);
}

static void bionic_stdio_fdopen(void)
{
    const char *path = tmp_file();
    titlefix_bionic_stdio(1);
    FILE *a = fopen(path, "r");
    CHECK(a != NULL);
    if (!a)
        return;
    const int fd = dup(fileno(a));
    CHECK(fd >= 0);
    FILE *f = fd >= 0 ? fdopen(fd, "r") : NULL;
    CHECK(f != NULL);
    if (f) {
        CHECK(titlefix_bionic_stdio_streams() == 2);
        CHECK(fgetc(f) == 'a');
        CHECK(ALIGNED(f->_IO_read_base));
        CHECK(fclose(f) == 0);
    }
    CHECK(fclose(a) == 0);
    CHECK(titlefix_bionic_stdio_streams() == 0);
    titlefix_bionic_stdio(0);
}

// Not in apkenv: glibc's buffers, none of ours.
static void bionic_stdio_off(void)
{
    const char *path = tmp_file();
    titlefix_bionic_stdio(0);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    FILE *t = tmpfile();
    CHECK(t != NULL);
    CHECK(titlefix_bionic_stdio_streams() == 0);
    if (f) {
        CHECK(fgetc(f) == 'a');
        CHECK(fclose(f) == 0);
    }
    if (t)
        CHECK(fclose(t) == 0);
    unlink(path);
    rmdir(s_tmpdir);
    s_tmpdir_ok = 0;
}

// Started under the name apkenv, as by the next test: the library has its
// streams aligned from the start, before any test turns that on.
static int as_apkenv(const char *self)
{
    FILE *f = fopen(self, "r");
    if (!f)
        return 3;
    const int ok = titlefix_bionic_stdio_streams() == 1 && fgetc(f) != EOF && ALIGNED(f->_IO_read_base);
    fclose(f);
    return ok && titlefix_bionic_stdio_streams() == 0 ? 0 : 4;
}

static void apkenv_named(void)
{
    char dir[64] = "test_titlefix.name.XXXXXX", link_[96], self[512];
    CHECK(mkdtemp(dir) != NULL);
    const ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    CHECK(n > 0);
    if (n <= 0)
        return;
    self[n] = '\0';
    snprintf(link_, sizeof(link_), "%s/apkenv", dir);
    CHECK(symlink(self, link_) == 0);
    const pid_t pid = fork();
    if (pid == 0) {
        execl(link_, link_, (char *)NULL);
        _exit(5);
    }
    int st = -1;
    CHECK(pid > 0 && waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    unlink(link_);
    rmdir(dir);
}

int main(int argc, char **argv)
{
    (void)argc;
    if (strcmp(titlefix_basename(argv[0]), "apkenv") == 0)
        return as_apkenv(argv[0]);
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
    bad += run("a value worked out when the title starts", value_worked_out);
    bad += run("RoboCop's apkenv: its strings told from its objects", apkenv_strings);
    bad += run("RoboCop's apkenv: its JNIEnv given our call, which calls its own", apkenv_entry);
    bad += run("FIFA 10: its task's stack 4 MB larger", fifa_entry);
    bad += run("UNO: room for its application path's NUL", uno_entry);
    bad += run("bionic stdio for apkenv only", bionic_stdio_wanted);
    bad += run("apkenv's streams: buffers on 128 bytes, read and reopened", bionic_stdio_streams);
    bad += run("apkenv's streams: fdopen too", bionic_stdio_fdopen);
    bad += run("other programs' streams: glibc's buffers", bionic_stdio_off);
    bad += run("started as apkenv: aligned from the start", apkenv_named);
    printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad != 0;
}
