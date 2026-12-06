// Stands in for the resolvers behind src/deadhosts.c in test_deadhosts:
// linked after it, so its RTLD_NEXT lookups find these. Every name resolves
// (to 192.0.2.1 for getaddrinfo), and each call is counted with its name.

#define _GNU_SOURCE
#include <netdb.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>

int stub_resolves;
char stub_last_name[64];

static void seen(const char *name)
{
    stub_resolves++;
    strncpy(stub_last_name, name ? name : "", sizeof(stub_last_name) - 1);
}

int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                struct addrinfo **res)
{
    (void)service;
    (void)hints;
    seen(node);
    struct addrinfo *ai = calloc(1, sizeof(*ai) + sizeof(struct sockaddr_in));
    if (!ai)
        return EAI_MEMORY;
    struct sockaddr_in *sa = (struct sockaddr_in *)(ai + 1);
    sa->sin_family = AF_INET;
    sa->sin_addr.s_addr = htonl(0xc0000201u);
    ai->ai_family = AF_INET;
    ai->ai_addr = (struct sockaddr *)sa;
    ai->ai_addrlen = sizeof(*sa);
    *res = ai;
    return 0;
}

void freeaddrinfo(struct addrinfo *ai)
{
    free(ai);
}

// whole, as a resolver's is: the sanitizers' interceptors read all of it
static char stub_addr[4] = { (char)192, 0, 2, 1 };
static char *stub_aliases[] = { NULL };
static char *stub_addrs[] = { stub_addr, NULL };
static struct hostent stub_host = { .h_name = "stub", .h_aliases = stub_aliases, .h_addrtype = AF_INET,
                                    .h_length = 4, .h_addr_list = stub_addrs };

struct hostent *gethostbyname(const char *name)
{
    seen(name);
    return &stub_host;
}

typedef void (*ares_host_cb)(void *arg, int status, int timeouts, struct hostent *host);

void ares_gethostbyname(void *channel, const char *name, int family, ares_host_cb cb, void *arg)
{
    (void)channel;
    (void)family;
    seen(name);
    cb(arg, 0, 0, &stub_host);
}
