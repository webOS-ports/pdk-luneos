// Stands in for Debian armel's libstdc++ in test_cxxarmel_deb: the functions
// src/cxxarmel.c gives, at the versions it gives them, as Debian's has them.
// Each counts its calls; the rethrow then rethrows, with the host's own.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <string.h>

int stub_c2, stub_d2, stub_rethrows;

void deb_c2(void *self);
void deb_d2(void *self);
void deb_rethrow(void *ep);

void deb_c2(void *self) { (void)self; stub_c2++; }
void deb_d2(void *self) { (void)self; stub_d2++; }
void deb_rethrow(void *ep)
{
    stub_rethrows++;
    void *p = dlvsym(RTLD_NEXT, "_ZSt17rethrow_exceptionNSt15__exception_ptr13exception_ptrE", "CXXABI_1.3.3");
    void (*fn)(void *);
    memcpy(&fn, &p, sizeof(fn));
    if (fn)
        fn(ep);
    __builtin_trap();
}

__asm__(".symver deb_c2,_ZNSt13__future_base12_Result_baseC2Ev@@GLIBCXX_3.4.23");
__asm__(".symver deb_d2,_ZNSt13__future_base12_Result_baseD2Ev@@GLIBCXX_3.4.23");
__asm__(".symver deb_rethrow,_ZSt17rethrow_exceptionNSt15__exception_ptr13exception_ptrE@@CXXABI_1.3.11");
