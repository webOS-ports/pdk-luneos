// One-word fixes to single titles' own code, and zeroed mallocs for the
// titles that count on them; see titlefix.c.
#ifndef TITLEFIX_H
#define TITLEFIX_H

#include <stddef.h>
#include <stdint.h>

#define TITLEFIX_MAX_WORDS 8

struct titlefix {
    const char *exe;                    // the binary's file name
    uintptr_t vaddr;                    // of want[0], from the binary's load base
    uint32_t want[TITLEFIX_MAX_WORDS];  // the words there in the build it is for
    unsigned nwant;
    unsigned at;                        // the word in want that changes
    uint32_t value;                     // and what it becomes
    const char *why;
    // Instead of value, when set: what the word becomes, worked out from the
    // load base when the title starts (a branch to code of ours); 0: no fix.
    uint32_t (*value_of)(uintptr_t base);
};

struct titlefix_seg {
    uintptr_t start, end;               // an executable segment, end exclusive
};

enum {
    TITLEFIX_OK,
    TITLEFIX_OTHER,                     // another title
    TITLEFIX_OUTSIDE,                   // not in an executable segment
    TITLEFIX_DIFFERENT,                 // another build of the title
    TITLEFIX_BAD,                       // the entry itself is wrong
};

const char *titlefix_basename(const char *path);
int titlefix_match(const struct titlefix *f, const char *exe, uintptr_t base,
                   const struct titlefix_seg *segs, size_t nsegs);
int titlefix_write(uintptr_t addr, uint32_t value);
int titlefix_apply(const struct titlefix *table, size_t n, const char *exe, uintptr_t base,
                   const struct titlefix_seg *segs, size_t nsegs);

// RoboCop's apkenv: an object of its fake JNI that is one of its strings
// (a block whose first word points at the text), and the object a call on
// one is made on instead (a java/lang/String of apkenv's own kind).
int titlefix_apkenv_is_string(void *const *obj);
void *const *titlefix_apkenv_object(void *const *obj);

// Its CallObjectMethodA as titlefix_apkenv_call calls it (set by the fix), and
// what its JNIEnv gets instead; the table of fixes. For the tests.
typedef void *(*titlefix_apkenv_fn)(void *env, void *const *obj, void *method, void *args);
void *titlefix_apkenv_call(void *env, void *const *obj, void *method, void *args);
titlefix_apkenv_fn titlefix_apkenv_next(void);
void titlefix_apkenv_set_next(titlefix_apkenv_fn fn);
const struct titlefix *titlefix_table(size_t *n);

// Whether a binary of that name gets zeroed mallocs; turn them on or off; and
// malloc as the title gets it.
int titlefix_zero_heap(const char *exe);
void titlefix_zero_malloc(int on);
void *titlefix_malloc(size_t n);

// Whether a binary of that name gets stdio buffers bionic's macros can read
// (apkenv); turn that on or off.
int titlefix_bionic_stdio_wanted(const char *exe);
void titlefix_bionic_stdio(int on);
size_t titlefix_bionic_stdio_streams(void);

#endif
