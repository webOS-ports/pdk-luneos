// Host test for src/cxxarmel.c (libcxxarmel.so): libstdc++'s
// std::__future_base::_Result_base and std::rethrow_exception at the versions
// Debian armel's libraries ask for them.
//
// test_cxxarmel has the library ahead of the host's libstdc++, which has these
// only at the older versions, as an armv7 one has (KOReader's): each must be
// that libstdc++'s own. test_cxxarmel_deb (-DDEBIAN) has tests/cxxarmel_stub.c
// between them, as Debian's libstdc++, with them at the same versions: each
// must be the stub's.
//
//   make test

#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include <exception>
#include <typeinfo>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    std::printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define C2 "_ZNSt13__future_base12_Result_baseC2Ev"
#define D2 "_ZNSt13__future_base12_Result_baseD2Ev"
#define TI "_ZTINSt13__future_base12_Result_baseE"
#define RETHROW "_ZSt17rethrow_exceptionNSt15__exception_ptr13exception_ptrE"

#ifdef DEBIAN
extern "C" int stub_c2, stub_d2, stub_rethrows;
#endif

template <typename T> static T fn(const char *name, const char *ver)
{
    void *p = dlvsym(RTLD_DEFAULT, name, ver);
    T f;
    std::memcpy(&f, &p, sizeof(f));
    return f;
}

static bool cxxarmel_gives(const char *name, const char *ver)
{
    void *p = dlvsym(RTLD_DEFAULT, name, ver);
    Dl_info info;
    return p && dladdr(p, &info) && info.dli_fname && std::strstr(info.dli_fname, "libcxxarmel.so");
}

// The _Result_base made and unmade with these, against the same with the
// host's: the object as it leaves each (its vtable pointer, at least).
static void result_base(void)
{
    typedef void (*ctor)(void *);
    ctor c2 = fn<ctor>(C2, "GLIBCXX_3.4.23"), d2 = fn<ctor>(D2, "GLIBCXX_3.4.23");
    CHECK(c2 && d2);
    CHECK(cxxarmel_gives(C2, "GLIBCXX_3.4.23") && cxxarmel_gives(D2, "GLIBCXX_3.4.23"));
    if (!c2 || !d2)
        return;
    alignas(16) unsigned char ours[64], host[64];
    std::memset(ours, 0xaa, sizeof(ours));
    std::memset(host, 0xaa, sizeof(host));
    c2(ours);
#ifdef DEBIAN
    CHECK(stub_c2 == 1);
    CHECK(std::memcmp(ours, host, sizeof(ours)) == 0);     // the stub's, which leaves it
    d2(ours);
    CHECK(stub_d2 == 1);
#else
    ctor host_c2 = fn<ctor>(C2, "GLIBCXX_3.4.15"), host_d2 = fn<ctor>(D2, "GLIBCXX_3.4.15");
    CHECK(host_c2 && host_d2);
    if (!host_c2 || !host_d2)
        return;
    host_c2(host);
    CHECK(std::memcmp(ours, host, sizeof(ours)) == 0);
    CHECK(std::memcmp(ours, "\xaa\xaa\xaa\xaa", 4) != 0);  // a vtable pointer went in
    d2(ours);
    host_d2(host);
    CHECK(std::memcmp(ours, host, sizeof(ours)) == 0);
#endif
}

// An exception_ptr rethrown with this is caught as what it holds.
static void rethrow(void)
{
    // as a caller passes it: a std::exception_ptr (not trivially copyable) by a
    // pointer to the caller's copy, which is what libcxxarmel takes it as
    typedef void (*rethrow_fn)(void *);
    rethrow_fn r = fn<rethrow_fn>(RETHROW, "CXXABI_1.3.11");
    CHECK(r != nullptr);
    CHECK(cxxarmel_gives(RETHROW, "CXXABI_1.3.11"));
    if (!r)
        return;
    int caught = 0;
    try {
        std::exception_ptr copy = std::make_exception_ptr(42);
        r(&copy);
    } catch (int v) {
        caught = v;
    }
    CHECK(caught == 42);
#ifdef DEBIAN
    CHECK(stub_rethrows == 1);
#endif
}

// The typeinfo is the type's, to libstdc++: equal to the host's, its name the
// same, and its virtual calls __class_type_info's (a catch of one by the other).
static void typeinfo(void)
{
    const std::type_info *ours = static_cast<const std::type_info *>(dlvsym(RTLD_DEFAULT, TI, "GLIBCXX_3.4.23"));
    const std::type_info *host = static_cast<const std::type_info *>(dlvsym(RTLD_DEFAULT, TI, "GLIBCXX_3.4.15"));
    CHECK(ours && host && ours != host);
    CHECK(cxxarmel_gives(TI, "GLIBCXX_3.4.23"));
    if (!ours || !host)
        return;
    CHECK(*ours == *host);
    CHECK(std::strcmp(ours->name(), host->name()) == 0);
    CHECK(!ours->__is_pointer_p() && !ours->__is_function_p());
    char obj;
    void *p = &obj;
    CHECK(ours->__do_catch(host, &p, 1));
    CHECK(host->__do_catch(ours, &p, 1));
    CHECK(!ours->__do_catch(&typeid(int), &p, 1));
}

static int run(const char *name, void (*test)(void))
{
    failures = 0;
    test();
    std::printf("%s %s\n", failures ? "FAIL" : "ok  ", name);
    return failures ? 1 : 0;
}

int main()
{
    int bad = 0;
#ifdef DEBIAN
    std::printf("with Debian's libstdc++ (a stub) under it:\n");
#else
    std::printf("with an armv7 libstdc++ under it:\n");
#endif
    bad += run("_Result_base's constructor and destructor at GLIBCXX_3.4.23", result_base);
    bad += run("rethrow_exception at CXXABI_1.3.11", rethrow);
    bad += run("_Result_base's typeinfo at GLIBCXX_3.4.23", typeinfo);
    std::printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad ? 1 : 0;
}
