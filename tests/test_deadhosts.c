// Host test for src/deadhosts.c (linked into the SDL shim): a host whose
// title's server is gone fails to resolve in each resolver a title uses, at
// once; any other name goes to the resolver. tests/resolver_stub.c plays the
// resolvers, linked after the library under test.
//
//   make test

#define _GNU_SOURCE
#include <netdb.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

extern int stub_resolves;
extern char stub_last_name[64];

typedef void (*ares_host_cb)(void *arg, int status, int timeouts, struct hostent *host);
void ares_gethostbyname(void *channel, const char *name, int family, ares_host_cb cb, void *arg);

struct answer { int calls, status; struct hostent *host; };

static void got(void *arg, int status, int timeouts, struct hostent *host)
{
    struct answer *a = arg;
    (void)timeouts;
    a->calls++;
    a->status = status;
    a->host = host;
}

// Make a Scene's and Chained's hosts, as their titles spell them and otherwise
static void dead_hosts_fail(void)
{
    const char *names[] = { "www.innivo.com", "alphapolygon.com", "WWW.Innivo.COM", "alphapolygon.com." };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        stub_resolves = 0;
        struct addrinfo *ai = (struct addrinfo *)&ai;
        CHECK(getaddrinfo(names[i], "80", NULL, &ai) == EAI_NONAME);
        CHECK(ai == NULL);
        h_errno = 0;
        CHECK(gethostbyname(names[i]) == NULL);
        CHECK(h_errno == HOST_NOT_FOUND);
        struct answer a = { 0, -1, (struct hostent *)&a };
        ares_gethostbyname(NULL, names[i], AF_INET, got, &a);
        CHECK(a.calls == 1 && a.status == 4 && a.host == NULL);   // ARES_ENOTFOUND, at once
        CHECK(stub_resolves == 0);
        if (failures)
            printf("  for %s\n", names[i]);
    }
}

// other names, the dead ones' neighbours among them, are the resolver's
static void other_hosts_resolve(void)
{
    const char *names[] = { "innivo.com", "makeascene.innivo.com", "www.innivo.co", "www.alphapolygon.com",
                            "alphapolygon.com.au", "example.org", "" };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        stub_resolves = 0;
        struct addrinfo *ai = NULL;
        CHECK(getaddrinfo(names[i], "80", NULL, &ai) == 0 && ai != NULL);
        if (ai)
            freeaddrinfo(ai);
        CHECK(strcmp(stub_last_name, names[i]) == 0);
        CHECK(gethostbyname(names[i]) != NULL);
        struct answer a = { 0, -1, NULL };
        ares_gethostbyname(NULL, names[i], AF_INET, got, &a);
        CHECK(a.calls == 1 && a.status == 0 && a.host != NULL);
        CHECK(stub_resolves == 3);
        if (failures)
            printf("  for %s\n", names[i]);
    }
    // a lookup with no name (a service only) is the resolver's too
    stub_resolves = 0;
    struct addrinfo hints = { .ai_flags = AI_PASSIVE };
    struct addrinfo *ai = NULL;
    CHECK(getaddrinfo(NULL, "80", &hints, &ai) == 0);
    if (ai)
        freeaddrinfo(ai);
    CHECK(stub_resolves == 1);
}

static int run(const char *name, void (*fn)(void))
{
    failures = 0;
    fn();
    printf("%s %s\n", failures ? "FAIL" : "ok  ", name);
    return failures ? 1 : 0;
}

int main(void)
{
    int bad = 0;
    bad += run("a dead title server's host fails in getaddrinfo, gethostbyname and c-ares", dead_hosts_fail);
    bad += run("any other host goes to the resolver", other_hosts_resolve);
    printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad ? 1 : 0;
}
