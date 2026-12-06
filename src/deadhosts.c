// SPDX-License-Identifier: Apache-2.0
//
// Linked into the SDL shim (libSDL-1.2.so.0): a host whose title's server is
// gone fails to resolve, as it would with no network.
//
// A title offline takes the path its makers gave it for that. A title whose
// host still answers, with something else, does not:
//  - Make a Scene asks www.innivo.com for appData.xml and promoButtData.xml.
//    The server answers with a 24-byte "301 - Moved Permanently", NME hands
//    the game that text, the game finds no element in it and wrote through
//    NULL (haxe.xml.Fast; hxcpp then exits 0, as if it had quit).
//  - Chained asks alphapolygon.com for its high scores, whose address takes
//    no connection and answers nothing: the game waits about two minutes on a
//    white screen before its menu.
// Each such title's lookup fails here, in each resolver it uses: libc's
// getaddrinfo and gethostbyname, and c-ares's ares_gethostbyname, which
// Palm's libcurl (NME's URLLoader) resolves with. Any other name is the
// resolver's to answer, as it was.
//
// Every PDK title links SDL, ahead of libc and of libcurl's c-ares.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <netdb.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>

#define ARES_ENOTFOUND 4                   // c-ares's, the same since 1.0
#define ARES_ENOTIMP   5

static const char *const dead_hosts[] = {
    "www.innivo.com",                      // Make a Scene
    "alphapolygon.com",                    // Chained
};

typedef void (*ares_host_cb)(void *arg, int status, int timeouts, struct hostent *host);

int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                struct addrinfo **res);
struct hostent *gethostbyname(const char *name);
void ares_gethostbyname(void *channel, const char *name, int family, ares_host_cb cb, void *arg);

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

// a dead host, in any case, with or without the root's trailing dot
static int dead(const char *name)
{
    if (!name)
        return 0;
    size_t n = strlen(name);
    if (n > 0 && name[n - 1] == '.')
        n--;
    for (size_t i = 0; i < sizeof(dead_hosts) / sizeof(dead_hosts[0]); i++)
        if (strlen(dead_hosts[i]) == n && strncasecmp(name, dead_hosts[i], n) == 0)
            return 1;
    return 0;
}

int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                struct addrinfo **res)
{
    static void *cache;
    if (dead(node)) {
        if (res)
            *res = NULL;
        return EAI_NONAME;
    }
    void *p = next_sym(&cache, "getaddrinfo");
    int (*fn)(const char *, const char *, const struct addrinfo *, struct addrinfo **);
    memcpy(&fn, &p, sizeof(fn));
    return fn ? fn(node, service, hints, res) : EAI_FAIL;
}

struct hostent *gethostbyname(const char *name)
{
    static void *cache;
    if (dead(name)) {
        h_errno = HOST_NOT_FOUND;
        return NULL;
    }
    void *p = next_sym(&cache, "gethostbyname");
    struct hostent *(*fn)(const char *);
    memcpy(&fn, &p, sizeof(fn));
    if (!fn) {
        h_errno = NO_RECOVERY;
        return NULL;
    }
    return fn(name);
}

// c-ares answers through the callback, also at once (a name in /etc/hosts)
void ares_gethostbyname(void *channel, const char *name, int family, ares_host_cb cb, void *arg)
{
    static void *cache;
    if (dead(name)) {
        if (cb)
            cb(arg, ARES_ENOTFOUND, 0, NULL);
        return;
    }
    void *p = next_sym(&cache, "ares_gethostbyname");
    void (*fn)(void *, const char *, int, ares_host_cb, void *);
    memcpy(&fn, &p, sizeof(fn));
    if (fn)
        fn(channel, name, family, cb, arg);
    else if (cb)
        cb(arg, ARES_ENOTIMP, 0, NULL);
}
