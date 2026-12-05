// Fixes for single titles whose own code fails on any device, one instruction
// word each, made when the title starts; and zeroed mallocs for the titles
// that count on them (see s_zero_heap). pdk-run preloads this library into
// the titles that have one (see the table below); in any other it does nothing.
//
// A fix is made only when every check passes: the binary has the name in the
// table, the address lies in its executable segment, and the words around it
// are exactly those of the build the fix was worked out for. Anything else, a
// later build included, leaves the title as it is.
//
//   PDK_TITLEFIX=0      make no fix
//   PDK_TITLEFIX_DEBUG=1  say what is fixed or why not

#define _GNU_SOURCE
#include <errno.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "titlefix.h"

// Action Racing 3D (ShiVa engine): SceneSoundManager::GetCurrentMusicPlaybackProgress
// reads the next music (+0x28) and divides by the length of the current one
// (+0x20). When a music starts with a crossfade from silence, the current one
// stays NULL until the fade is over, and the script's progress poll in that
// second reads through NULL: SIGSEGV at 0x2b8bb8. Reading the current music
// there instead returns 0 until it is set, as before any music, and the same
// as now after: once the fade ends, RunOneFrame sets current = next.
static const struct titlefix s_table[] = {
    {
        "ActionRacing3D", 0x2b8b94,
        { 0xe5900070, 0xebf9d6cd, 0xea00000f, 0xe5950028, 0xe3500000, 0x0a000011, 0xeb055ccd, 0xe5953020 },
        8, 3, 0xe5950020,
        "music progress during the first crossfade (ldr r0, [r5, #0x20])",
    },
};

// Titles that read memory from malloc before writing it, and found zeros on
// their TouchPad, where the heap was still fresh at that point. Dungeon Hunter:
// ObjectManager's constructor (GameAlloc, that is malloc, of 108 bytes) leaves
// its object array and count unset and flushes them at once; given a chunk
// freed by the libraries that came before it, the count was not 0 and the
// array NULL: SIGSEGV at 0x2d2cc in ObjectManager::Flush. Their mallocs are
// given zeroed, as calloc's, from the start of main on; any other title's
// are malloc's own.
static const char *const s_zero_heap[] = {
    "dungeonhunter",
};

static int s_zeroed;

int titlefix_zero_heap(const char *exe)
{
    for (size_t i = 0; i < sizeof(s_zero_heap) / sizeof(s_zero_heap[0]); i++)
        if (strcmp(exe, s_zero_heap[i]) == 0)
            return 1;
    return 0;
}

void titlefix_zero_malloc(int on)
{
    __atomic_store_n(&s_zeroed, on, __ATOMIC_RELAXED);
}

void *__libc_malloc(size_t n);
void *__libc_calloc(size_t count, size_t n);

void *titlefix_malloc(size_t n)
{
    return __atomic_load_n(&s_zeroed, __ATOMIC_RELAXED) ? __libc_calloc(1, n) : __libc_malloc(n);
}

// The host tests leave malloc to the sanitizer or valgrind that runs them,
// and call titlefix_malloc.
#ifndef TITLEFIX_NO_MALLOC
__attribute__((visibility("default"), alias("titlefix_malloc"))) void *malloc(size_t n);
#endif

static int debug(void)
{
    const char *e = getenv("PDK_TITLEFIX_DEBUG");
    return e && *e && strcmp(e, "0") != 0;
}

const char *titlefix_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

int titlefix_match(const struct titlefix *f, const char *exe, uintptr_t base,
                   const struct titlefix_seg *segs, size_t nsegs)
{
    if (!f || !exe || (f->vaddr & 3) || f->nwant > TITLEFIX_MAX_WORDS ||
        f->at >= f->nwant)                              // at < nwant: nwant > 0
        return TITLEFIX_BAD;
    if (strcmp(f->exe, exe) != 0)
        return TITLEFIX_OTHER;
    const uintptr_t first = base + f->vaddr;
    const uintptr_t end = first + 4 * (uintptr_t)f->nwant;
    if (first < base || end < first)
        return TITLEFIX_OUTSIDE;
    int inside = 0;
    for (size_t i = 0; i < nsegs; i++)
        if (first >= segs[i].start && end <= segs[i].end)
            inside = 1;
    if (!inside)
        return TITLEFIX_OUTSIDE;
    const volatile uint32_t *code = (const volatile uint32_t *)first;
    for (unsigned i = 0; i < f->nwant; i++)
        if (code[i] != f->want[i])
            return TITLEFIX_DIFFERENT;
    return TITLEFIX_OK;
}

// The page stays executable while the word changes, as in vfpvec_preload.c.
int titlefix_write(uintptr_t addr, uint32_t value)
{
    const long pagesz = sysconf(_SC_PAGESIZE);
    if (pagesz <= 0 || (addr & 3))
        return -1;
    const uintptr_t page = addr & ~(uintptr_t)(pagesz - 1);
    if (mprotect((void *)page, (size_t)pagesz, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return -1;
    *(volatile uint32_t *)addr = value;
    if (mprotect((void *)page, (size_t)pagesz, PROT_READ | PROT_EXEC) != 0)
        perror("[titlefix] mprotect (page left writable)");
    __builtin___clear_cache((char *)addr, (char *)addr + 4);
    return 0;
}

int titlefix_apply(const struct titlefix *table, size_t n, const char *exe, uintptr_t base,
                   const struct titlefix_seg *segs, size_t nsegs)
{
    int made = 0;
    for (size_t i = 0; i < n; i++) {
        const int m = titlefix_match(&table[i], exe, base, segs, nsegs);
        if (m == TITLEFIX_OTHER)
            continue;
        if (m != TITLEFIX_OK) {
            if (debug())
                fprintf(stderr, "[titlefix] %s: not fixed (%s)\n", table[i].why,
                        m == TITLEFIX_DIFFERENT ? "another build" :
                        m == TITLEFIX_OUTSIDE ? "not in its code" : "bad entry");
            continue;
        }
        const uintptr_t addr = base + table[i].vaddr + 4 * (uintptr_t)table[i].at;
        if (titlefix_write(addr, table[i].value) != 0) {
            perror("[titlefix] mprotect");
            continue;
        }
        made++;
        if (debug())
            fprintf(stderr, "[titlefix] %s: fixed at 0x%lx\n", table[i].why, (unsigned long)addr);
    }
    return made;
}

#define MAX_SEGS 8

struct main_object {
    uintptr_t base;
    struct titlefix_seg segs[MAX_SEGS];
    size_t nsegs;
};

// The first object dl_iterate_phdr reports is the program itself.
static int main_object(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    struct main_object *m = data;
    m->base = info->dlpi_addr;
    for (int i = 0; i < info->dlpi_phnum && m->nsegs < MAX_SEGS; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_X))
            continue;
        m->segs[m->nsegs].start = info->dlpi_addr + ph->p_vaddr;
        m->segs[m->nsegs].end = info->dlpi_addr + ph->p_vaddr + ph->p_filesz;
        m->nsegs++;
    }
    return 1;
}

__attribute__((constructor))
static void titlefix_init(void)
{
    const char *env = getenv("PDK_TITLEFIX");
    if (env && strcmp(env, "0") == 0)
        return;
    char path[512];
    const ssize_t len = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (len <= 0)
        return;
    path[len] = '\0';
    struct main_object m = { 0 };
    dl_iterate_phdr(main_object, &m);
    // Started as "loader ./game", /proc/self/exe is the loader; the loader then
    // gives the game's path as the program's name.
    const char *exe = titlefix_basename(path);
    const char *name = titlefix_basename(program_invocation_name);
    const size_t n = sizeof(s_table) / sizeof(s_table[0]);
    titlefix_apply(s_table, n, exe, m.base, m.segs, m.nsegs);
    if (strcmp(name, exe) != 0)
        titlefix_apply(s_table, n, name, m.base, m.segs, m.nsegs);
    if (titlefix_zero_heap(exe) || titlefix_zero_heap(name)) {
        titlefix_zero_malloc(1);
        if (debug())
            fprintf(stderr, "[titlefix] %s: mallocs zeroed\n", name);
    }
}
