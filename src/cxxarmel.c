// SPDX-License-Identifier: Apache-2.0
//
// libcxxarmel.so: the libstdc++ symbols Debian armel's libraries ask for at
// versions an armv7 libstdc++ does not give them.
//
// A process has one libstdc++.so.6, whichever is found first. A title that
// brings its own and puts it first (KOReader: webos-launcher sets
// LD_LIBRARY_PATH to koreader/libs, whose libstdc++ is GCC 14's, built for
// armv7) has that one under the PDK's Mesa as well, and Mesa's swrast fails to
// load: Debian's libLLVM-15 asks for std::__future_base::_Result_base's
// constructor, destructor and typeinfo at GLIBCXX_3.4.23, and for
// std::rethrow_exception at CXXABI_1.3.11. Those are the versions libstdc++
// gives them on a target without lock-free atomics, as Debian armel is built;
// on armv7 they have been there since GLIBCXX_3.4.15 and CXXABI_1.3.3, the same
// functions under the older versions. EGL then finds no driver, and KOReader
// no screen ("EGL not initialized").
//
// Here each is given at the version asked for. The functions call the loaded
// libstdc++'s own: at the same version if it has one (Debian's), else at the
// older one. The typeinfo is a copy, whose name is the type's: libstdc++
// compares types by name.
//
// pdk-run preloads this for the titles that bring a libstdc++ of their own.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stddef.h>
#include <string.h>

// What the loaded libstdc++ has of a name: at the version asked for, as
// Debian's has it, or at the armv7 one.
static void *libstdcxx_sym(void **cache, const char *name, const char *ver, const char *armv7_ver)
{
    void *p = __atomic_load_n(cache, __ATOMIC_ACQUIRE);
    if (!p) {
        p = dlvsym(RTLD_NEXT, name, ver);
        if (!p)
            p = dlvsym(RTLD_NEXT, name, armv7_ver);
        if (p)
            __atomic_store_n(cache, p, __ATOMIC_RELEASE);
    }
    return p;
}

#define RESULT_BASE_C2 "_ZNSt13__future_base12_Result_baseC2Ev"
#define RESULT_BASE_D2 "_ZNSt13__future_base12_Result_baseD2Ev"
#define RETHROW        "_ZSt17rethrow_exceptionNSt15__exception_ptr13exception_ptrE"

void cxxarmel_result_base_c2(void *self);
void cxxarmel_result_base_d2(void *self);
void cxxarmel_rethrow_exception(void *ep);

// std::__future_base::_Result_base::_Result_base()
void cxxarmel_result_base_c2(void *self)
{
    static void *cache;
    void *p = libstdcxx_sym(&cache, RESULT_BASE_C2, "GLIBCXX_3.4.23", "GLIBCXX_3.4.15");
    void (*fn)(void *);
    memcpy(&fn, &p, sizeof(fn));
    if (!fn)
        __builtin_trap();               // no libstdc++ under a C++ library
    fn(self);
}

// std::__future_base::_Result_base::~_Result_base()
void cxxarmel_result_base_d2(void *self)
{
    static void *cache;
    void *p = libstdcxx_sym(&cache, RESULT_BASE_D2, "GLIBCXX_3.4.23", "GLIBCXX_3.4.15");
    void (*fn)(void *);
    memcpy(&fn, &p, sizeof(fn));
    if (!fn)
        __builtin_trap();
    fn(self);
}

// std::rethrow_exception(std::exception_ptr): the exception_ptr is one pointer,
// passed by value, which the ABI passes as a pointer to a copy; this passes
// that on. It does not return.
void cxxarmel_rethrow_exception(void *ep)
{
    static void *cache;
    void *p = libstdcxx_sym(&cache, RETHROW, "CXXABI_1.3.11", "CXXABI_1.3.3");
    void (*fn)(void *);
    memcpy(&fn, &p, sizeof(fn));
    if (fn)
        fn(ep);
    __builtin_trap();
}

// typeinfo for std::__future_base::_Result_base: a class with no base, as
// libstdc++'s is (__cxxabiv1::__class_type_info: its vtable past the offset to
// top and the typeinfo pointer, then the name)
extern const void *_ZTVN10__cxxabiv117__class_type_infoE[];
const struct {
    const void *vtable;
    const char *name;
} cxxarmel_result_base_ti = { &_ZTVN10__cxxabiv117__class_type_infoE[2], "NSt13__future_base12_Result_baseE" };

__asm__(".symver cxxarmel_result_base_c2," RESULT_BASE_C2 "@@GLIBCXX_3.4.23");
__asm__(".symver cxxarmel_result_base_d2," RESULT_BASE_D2 "@@GLIBCXX_3.4.23");
__asm__(".symver cxxarmel_rethrow_exception," RETHROW "@@CXXABI_1.3.11");
__asm__(".symver cxxarmel_result_base_ti,_ZTINSt13__future_base12_Result_baseE@@GLIBCXX_3.4.23");
