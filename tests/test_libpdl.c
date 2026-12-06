// Host tests for src/libpdl.c: PDL_GetCallingPath gives the application
// directory with a trailing slash, as games append to it directly, and
// PDL_NotifyMusicPlaying calls luna-send when the music starts, not on every
// call. libpdl caches the directory, so each case runs in a child of its own.
// This program stands in for access() and system() (it is linked -rdynamic),
// so luna-send is never run: the calls are counted.
//
//   make test

#define _GNU_SOURCE
#include <dlfcn.h>
#include <ifaddrs.h>
#include <sys/socket.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

int PDL_GetCallingPath(char *buffer, int bufferLen);
int PDL_NotifyMusicPlaying(int MusicPlaying);
#define PDL_NOERROR          0
#define PDL_EOTHER          (-1)
#define PDL_INVALIDPARAMETER (-5)
#define PDL_BUFFERTOOSMALL  (-6)

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static char appdir[4096];

static int pause_calls;

int access(const char *path, int mode)
{
    if (strcmp(path, "/usr/bin/luna-send") == 0) return 0;
    int (*real)(const char *, int) = (int (*)(const char *, int))dlsym(RTLD_NEXT, "access");
    return real(path, mode);
}

int system(const char *cmd)
{
    if (cmd && strstr(cmd, "luna-send") && strstr(cmd, "pauseAllMediaPlayback")) pause_calls++;
    return 0;
}

// PDK_APP_DIR as given, then the path PDL_GetCallingPath should return
static void path_case(const char *env, const char *want)
{
    setenv("PDK_APP_DIR", env, 1);
    char buf[4096];
    memset(buf, 'x', sizeof(buf));
    CHECK(PDL_GetCallingPath(buf, (int)sizeof(buf)) == PDL_NOERROR);
    CHECK(strcmp(buf, want) == 0);
    if (strcmp(buf, want) != 0) printf("  got \"%s\", want \"%s\"\n", buf, want);
}

static void slash_added(void)
{
    char want[4200];
    snprintf(want, sizeof(want), "%s/", appdir);
    path_case(appdir, want);
}

static void slash_not_doubled(void)
{
    char env[4200];
    snprintf(env, sizeof(env), "%s/", appdir);
    path_case(env, env);
}

static void buffer_exact_and_short(void)
{
    setenv("PDK_APP_DIR", appdir, 1);
    size_t len = strlen(appdir) + 1;  // with the slash
    char buf[4200];
    CHECK(PDL_GetCallingPath(buf, (int)len + 1) == PDL_NOERROR);
    CHECK(strlen(buf) == len && buf[len - 1] == '/');
    CHECK(PDL_GetCallingPath(buf, (int)len) == PDL_BUFFERTOOSMALL);
    CHECK(strlen(buf) == len - 1);  // truncated, still terminated
    CHECK(PDL_GetCallingPath(buf, 0) == PDL_INVALIDPARAMETER);
    CHECK(PDL_GetCallingPath(NULL, 10) == PDL_INVALIDPARAMETER);
}

static void no_app_dir(void)
{
    // neither PDK_APP_DIR nor a directory above this program has appinfo.json
    unsetenv("PDK_APP_DIR");
    char buf[64] = "untouched";
    CHECK(PDL_GetCallingPath(buf, (int)sizeof(buf)) == PDL_EOTHER);
}

static void music_on_start_only(void)
{
    CHECK(PDL_NotifyMusicPlaying(0) == PDL_NOERROR);
    CHECK(pause_calls == 0);
    for (int i = 0; i < 100; i++) CHECK(PDL_NotifyMusicPlaying(1) == PDL_NOERROR);
    CHECK(pause_calls == 1);
    PDL_NotifyMusicPlaying(0);
    PDL_NotifyMusicPlaying(0);
    CHECK(pause_calls == 1);
    PDL_NotifyMusicPlaying(1);
    PDL_NotifyMusicPlaying(5);  // any true value
    CHECK(pause_calls == 2);
}

// The stub's list has an interface with no address between two with one; a
// title reads every entry's sa_family.
extern int stub_ifaddrs_fail;

static void every_interface_has_an_address(void)
{
    struct ifaddrs *list = NULL;
    CHECK(getifaddrs(&list) == 0);
    int n = 0, inet = 0;
    for (const struct ifaddrs *i = list; i; i = i->ifa_next, n++) {
        CHECK(i->ifa_addr != NULL);
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET) inet++;
    }
    CHECK(n == 3 && inet == 2);
    CHECK(list && list->ifa_next && list->ifa_next->ifa_addr &&
          list->ifa_next->ifa_addr->sa_family == AF_UNSPEC);
    freeifaddrs(list);
    stub_ifaddrs_fail = 1;
    list = (struct ifaddrs *)&list;
    CHECK(getifaddrs(&list) == -1 && list == NULL);  // a failure passes through
}

static int run(const char *name, void (*fn)(void))
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) { fn(); fflush(stdout); _exit(failures ? 1 : 0); }
    int st = 0;
    waitpid(p, &st, 0);
    int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    (void)argc;
    // an application directory next to this program: build/pdltest/app
    snprintf(appdir, sizeof(appdir), "%s", argv[0]);
    char *s = strrchr(appdir, '/');
    if (s) *s = '\0'; else snprintf(appdir, sizeof(appdir), ".");
    char cwd[4096];
    if (appdir[0] != '/' && getcwd(cwd, sizeof(cwd))) {
        char rel[4096];
        snprintf(rel, sizeof(rel), "%s", appdir);
        snprintf(appdir, sizeof(appdir), "%s/%s", cwd, rel);
    }
    strncat(appdir, "/pdltest/app", sizeof(appdir) - strlen(appdir) - 1);
    char probe[4200];
    snprintf(probe, sizeof(probe), "%s/appinfo.json", appdir);
    FILE *f = fopen(probe, "w");
    if (!f) { printf("cannot create %s\n", probe); return 1; }
    fputs("{\"id\":\"org.test.pdl\"}\n", f);
    fclose(f);

    int bad = 0;
    bad += run("calling path ends with a slash", slash_added);
    bad += run("a slash already there is not doubled", slash_not_doubled);
    bad += run("buffer sizes", buffer_exact_and_short);
    bad += run("no application directory", no_app_dir);
    bad += run("music start tells the system once", music_on_start_only);
    bad += run("an interface without an address gets one", every_interface_has_an_address);
    printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad ? 1 : 0;
}
