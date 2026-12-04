// Stands in for libc's getifaddrs behind libpdl in test_libpdl: linked after
// libpdl.so, so libpdl's RTLD_NEXT lookup finds this one. It hands out a list
// like a phone's: an interface with no address between two with one.

#include <ifaddrs.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

int stub_ifaddrs_fail;   // nonzero: fail as libc can

struct block {
    struct ifaddrs ifa[3];
    struct sockaddr_in in[2];
};

int getifaddrs(struct ifaddrs **ifap)
{
    if (stub_ifaddrs_fail) { *ifap = NULL; return -1; }
    struct block *b = calloc(1, sizeof(*b));
    if (!b) return -1;
    static char lo[] = "lo", modem[] = "ccmni0", wlan[] = "wlan0";
    b->ifa[0].ifa_name = lo;
    b->in[0].sin_family = AF_INET;
    b->ifa[0].ifa_addr = (struct sockaddr *)&b->in[0];
    b->ifa[0].ifa_next = &b->ifa[1];
    b->ifa[1].ifa_name = modem;        // no address
    b->ifa[1].ifa_next = &b->ifa[2];
    b->ifa[2].ifa_name = wlan;
    b->in[1].sin_family = AF_INET;
    b->ifa[2].ifa_addr = (struct sockaddr *)&b->in[1];
    *ifap = &b->ifa[0];
    return 0;
}

void freeifaddrs(struct ifaddrs *ifa)
{
    free(ifa);   // the whole block, as glibc does
}
