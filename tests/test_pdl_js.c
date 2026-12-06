// Host tests for src/pdl_js.c, libpdl's JavaScript bridge, and the messages
// of src/hybrid_wire.c. Each case runs in a child of its own (the bridge is
// set up once per process); the test is pdk-hybridd, on the other end of a
// socket pair, and SDL (SDL_PushEvent, SDL_SetError: linked -rdynamic).
//
//   make test

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>

#include "../src/hybrid_wire.h"

typedef int PDL_Err;
typedef int PDL_bool;
typedef struct PDL_JSParameters PDL_JSParameters;
typedef PDL_bool (*PDL_JSHandlerFunc)(PDL_JSParameters *);
PDL_Err PDL_RegisterJSHandler(const char *, PDL_JSHandlerFunc);
PDL_Err PDL_RegisterPollingJSHandler(const char *, PDL_JSHandlerFunc);
PDL_Err PDL_JSRegistrationComplete(void);
int PDL_HandleJSCalls(void);
const char *PDL_GetJSFunctionName(PDL_JSParameters *);
PDL_bool PDL_IsPoller(PDL_JSParameters *);
int PDL_GetNumJSParams(PDL_JSParameters *);
const char *PDL_GetJSParamString(PDL_JSParameters *, int);
int PDL_GetJSParamInt(PDL_JSParameters *, int);
double PDL_GetJSParamDouble(PDL_JSParameters *, int);
PDL_Err PDL_JSReply(PDL_JSParameters *, const char *);
PDL_Err PDL_JSException(PDL_JSParameters *, const char *);
PDL_Err PDL_CallJS(const char *, const char **, int);
PDL_bool PDL_IsPlugin(void);

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// --- SDL, as the plugin's process has it -----------------------------------
static pthread_mutex_t ev_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ev_cond = PTHREAD_COND_INITIALIZER;
static int ev_user, ev_quit, ev_other, ev_code;

int SDL_PushEvent(void *event)
{
    const unsigned char type = *(const unsigned char *)event;
    int code = 0;
    memcpy(&code, (const char *)event + sizeof(int), sizeof(code)); // user.code, after the padded type
    pthread_mutex_lock(&ev_lock);
    if (type == 24) { ev_user++; ev_code = code; }
    else if (type == 12) ev_quit++;
    else ev_other++;
    pthread_cond_broadcast(&ev_cond);
    pthread_mutex_unlock(&ev_lock);
    return 0;
}

static char last_error[256];
int SDL_SetError(const char *fmt, ...)
{
    (void)fmt;
    snprintf(last_error, sizeof(last_error), "set");
    return -1;
}

static int wait_quit(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += 5;
    pthread_mutex_lock(&ev_lock);
    while (!ev_quit) {
        if (pthread_cond_timedwait(&ev_cond, &ev_lock, &t) == ETIMEDOUT)
            break;
    }
    const int q = ev_quit;
    pthread_mutex_unlock(&ev_lock);
    return q;
}

// --- the daemon's side -------------------------------------------------------
static int daemon_fd = -1;
static struct wire_reader daemon_in;

static char **expect(size_t *n)
{
    for (;;) {
        char **v = NULL;
        const int got = wire_next(&daemon_in, &v, n);
        if (got == 1) return v;
        if (got < 0) return NULL;
        if (wire_fill(daemon_fd, &daemon_in) <= 0) return NULL;
    }
}

static void send_msg(const char *const *v, size_t n)
{
    CHECK(wire_send(daemon_fd, v, n) == 0);
}

// A call and the reply it gets: 1 with exc and text set.
static int call(const char *id, const char *fn, const char **args, size_t nargs, int *exc, char *text, size_t cap)
{
    const char *m[16] = { "call", id, fn };
    for (size_t i = 0; i < nargs && i < 13; i++) m[3 + i] = args[i];
    send_msg(m, 3 + nargs);
    size_t n = 0;
    char **r = expect(&n);
    int ok = r && n == 4 && strcmp(r[0], "reply") == 0 && strcmp(r[1], id) == 0;
    if (ok) {
        *exc = strcmp(r[2], "1") == 0;
        snprintf(text, cap, "%s", r[3]);
    }
    free(r);
    return ok;
}

static void become_plugin(void)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { perror("socketpair"); exit(2); }
    daemon_fd = sv[0];
    char s[16];
    snprintf(s, sizeof(s), "%d", sv[1]);
    setenv("PDL_HYBRID_FD", s, 1);
}

// --- handlers ----------------------------------------------------------------
static PDL_bool h_echo(PDL_JSParameters *p)
{
    char out[512] = "";
    size_t at = (size_t)snprintf(out, sizeof(out), "%s:%d:", PDL_GetJSFunctionName(p), PDL_GetNumJSParams(p));
    for (int i = 0; i < PDL_GetNumJSParams(p) && at < sizeof(out); i++)
        at += (size_t)snprintf(out + at, sizeof(out) - at, "%s%s", i ? "|" : "", PDL_GetJSParamString(p, i));
    CHECK(!PDL_IsPoller(p));
    CHECK(strcmp(PDL_GetJSParamString(p, -1), "") == 0);
    CHECK(strcmp(PDL_GetJSParamString(p, PDL_GetNumJSParams(p)), "") == 0);
    CHECK(PDL_JSReply(p, out) == 0);
    return 1;
}

static PDL_bool h_numbers(PDL_JSParameters *p)
{
    char out[64];
    snprintf(out, sizeof(out), "%d,%.2f,%d,%.1f", PDL_GetJSParamInt(p, 0), PDL_GetJSParamDouble(p, 1),
             PDL_GetJSParamInt(p, 9), PDL_GetJSParamDouble(p, -1));
    PDL_JSReply(p, out);
    return 1;
}

// replies with as many 'r' as its first parameter says
static PDL_bool h_sized(PDL_JSParameters *p)
{
    const size_t n = (size_t)strtoul(PDL_GetJSParamString(p, 0), NULL, 10);
    char *r = malloc(n + 1);
    CHECK(r);
    memset(r, 'r', n);
    r[n] = '\0';
    CHECK(PDL_JSReply(p, r) == 0);
    free(r);
    return 1;
}

static PDL_bool h_boom(PDL_JSParameters *p)
{
    CHECK(PDL_JSException(p, "bad thing") == 0);
    return 1;
}

static PDL_bool h_silent(PDL_JSParameters *p) { (void)p; return 1; }

static PDL_bool h_first(PDL_JSParameters *p) { PDL_JSReply(p, "first"); return 1; }
static PDL_bool h_second(PDL_JSParameters *p) { PDL_JSReply(p, "second"); return 1; }

static int polled;
static char polled_args[256];
static PDL_bool h_poll(PDL_JSParameters *p)
{
    polled++;
    CHECK(PDL_IsPoller(p));
    CHECK(PDL_JSReply(p, "late") == 12);    // PDL_ESTATE
    size_t at = strlen(polled_args);
    snprintf(polled_args + at, sizeof(polled_args) - at, "%s%s", at ? "," : "", PDL_GetJSParamString(p, 0));
    return 1;
}

// --- cases ---------------------------------------------------------------------
static void not_a_plugin(void)
{
    unsetenv("PDL_HYBRID_FD");
    CHECK(!PDL_IsPlugin());
    CHECK(PDL_RegisterJSHandler("echo", h_echo) == 0);
    CHECK(PDL_JSRegistrationComplete() == 2);       // PDL_ECONNECTION
    const char *a[1] = { "x" };
    CHECK(PDL_CallJS("f", a, 1) == 2);
    CHECK(PDL_HandleJSCalls() == 0);
}

static void bad_fd_values(void)
{
    // each in a process of its own: the value is read once
    const char *bad[] = { "", "abc", "3x", "-1", "99999", "1 " };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        pid_t pid = fork();
        if (pid == 0) {
            setenv("PDL_HYBRID_FD", bad[i], 1);
            _exit(PDL_IsPlugin() ? 1 : 0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    // an open fd that is not a socket
    pid_t pid = fork();
    if (pid == 0) {
        int p[2];
        if (pipe(p) != 0) _exit(3);
        char s[16];
        snprintf(s, sizeof(s), "%d", p[0]);
        setenv("PDL_HYBRID_FD", s, 1);
        _exit(PDL_IsPlugin() ? 1 : 0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

static void the_socket_is_not_inherited(void)
{
    become_plugin();
    CHECK(PDL_IsPlugin());
    const int fd = atoi(getenv("PDL_HYBRID_FD"));
    CHECK((fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0);
}

static void registration(void)
{
    become_plugin();
    CHECK(PDL_IsPlugin());
    CHECK(PDL_CallJS("early", NULL, 0) == 5);       // PDL_UNINIT: not complete yet
    CHECK(PDL_RegisterJSHandler("echo", h_echo) == 0);
    CHECK(PDL_RegisterJSHandler("again", h_first) == 0);
    CHECK(PDL_RegisterPollingJSHandler("poll", h_poll) == 0);
    CHECK(PDL_RegisterJSHandler("again", h_second) == 0);  // replaced, not added
    CHECK(PDL_RegisterJSHandler(NULL, h_echo) == 3);
    CHECK(PDL_RegisterJSHandler("x", NULL) == 3);
    char longname[300];
    memset(longname, 'a', sizeof(longname) - 1);
    longname[sizeof(longname) - 1] = '\0';
    CHECK(PDL_RegisterJSHandler(longname, h_echo) == 3);
    CHECK(PDL_JSRegistrationComplete() == 0);
    size_t n = 0;
    char **r = expect(&n);
    CHECK(r && n == 4 && strcmp(r[0], "ready") == 0 && strcmp(r[1], "echo") == 0 &&
          strcmp(r[2], "again") == 0 && strcmp(r[3], "poll") == 0);
    free(r);
    CHECK(PDL_RegisterJSHandler("late", h_echo) == 12);    // PDL_ESTATE
    CHECK(PDL_RegisterPollingJSHandler("late", h_poll) == 12);
    CHECK(PDL_JSRegistrationComplete() == 0);       // again: nothing sent
    int exc = 0;
    char text[256];
    CHECK(call("1", "again", NULL, 0, &exc, text, sizeof(text)) && !exc && strcmp(text, "second") == 0);
    CHECK(call("2", "late", NULL, 0, &exc, text, sizeof(text)) && !exc && strcmp(text, "") == 0);
}

static void immediate_calls(void)
{
    become_plugin();
    PDL_RegisterJSHandler("echo", h_echo);
    PDL_RegisterJSHandler("numbers", h_numbers);
    PDL_RegisterJSHandler("boom", h_boom);
    PDL_RegisterJSHandler("silent", h_silent);
    CHECK(PDL_JSRegistrationComplete() == 0);
    size_t n = 0;
    free(expect(&n));
    int exc = 0;
    char text[512];
    const char *ab[] = { "a", "b c" };
    CHECK(call("7", "echo", ab, 2, &exc, text, sizeof(text)) && !exc && strcmp(text, "echo:2:a|b c") == 0);
    CHECK(call("8", "echo", NULL, 0, &exc, text, sizeof(text)) && !exc && strcmp(text, "echo:0:") == 0);
    const char *e[] = { "" };
    CHECK(call("9", "echo", e, 1, &exc, text, sizeof(text)) && !exc && strcmp(text, "echo:1:") == 0);
    const char *num[] = { "-42", "2.5" };
    CHECK(call("10", "numbers", num, 2, &exc, text, sizeof(text)) && !exc && strcmp(text, "-42,2.50,0,0.0") == 0);
    const char *junk[] = { "x", "y" };
    CHECK(call("11", "numbers", junk, 2, &exc, text, sizeof(text)) && !exc && strcmp(text, "0,0.00,0,0.0") == 0);
    // decimal, as the original's strtol(.., 10): no octal, no hex
    const char *oct[] = { "010", "1e1" };
    CHECK(call("16", "numbers", oct, 2, &exc, text, sizeof(text)) && !exc && strcmp(text, "10,10.00,0,0.0") == 0);
    const char *hex[] = { "0x10", "-0.5" };
    CHECK(call("17", "numbers", hex, 2, &exc, text, sizeof(text)) && !exc && strcmp(text, "0,-0.50,0,0.0") == 0);
    CHECK(call("12", "boom", NULL, 0, &exc, text, sizeof(text)) && exc && strcmp(text, "bad thing") == 0);
    CHECK(call("13", "silent", NULL, 0, &exc, text, sizeof(text)) && !exc && strcmp(text, "") == 0);
    CHECK(call("14", "nosuch", NULL, 0, &exc, text, sizeof(text)) && !exc && strcmp(text, "") == 0);
    // a message that is not a call is ignored; the next call still answers
    const char *odd[] = { "hello", "x" };
    send_msg(odd, 2);
    CHECK(call("15", "echo", NULL, 0, &exc, text, sizeof(text)) && !exc && strcmp(text, "echo:0:") == 0);
}

static void polling_calls(void)
{
    become_plugin();
    PDL_RegisterPollingJSHandler("poll", h_poll);
    CHECK(PDL_JSRegistrationComplete() == 0);
    size_t n = 0;
    free(expect(&n));
    int exc = 1;
    char text[64];
    const char *a1[] = { "one" }, *a2[] = { "two" }, *a3[] = { "three" };
    CHECK(call("1", "poll", a1, 1, &exc, text, sizeof(text)) && !exc && strcmp(text, "") == 0);
    CHECK(call("2", "poll", a2, 1, &exc, text, sizeof(text)) && !exc);
    pthread_mutex_lock(&ev_lock);
    CHECK(ev_user == 1 && ev_code == 0xE120);       // one event for both
    pthread_mutex_unlock(&ev_lock);
    CHECK(polled == 0);                             // not before PDL_HandleJSCalls
    CHECK(PDL_HandleJSCalls() == 2);
    CHECK(polled == 2 && strcmp(polled_args, "one,two") == 0);
    CHECK(PDL_HandleJSCalls() == 0);
    CHECK(call("3", "poll", a3, 1, &exc, text, sizeof(text)) && !exc);
    pthread_mutex_lock(&ev_lock);
    CHECK(ev_user == 2);                            // handled, so a new event
    pthread_mutex_unlock(&ev_lock);
    CHECK(PDL_HandleJSCalls() == 1 && strcmp(polled_args, "one,two,three") == 0);
}

static void calls_into_javascript(void)
{
    become_plugin();
    PDL_RegisterJSHandler("echo", h_echo);
    CHECK(PDL_JSRegistrationComplete() == 0);
    size_t n = 0;
    free(expect(&n));
    const char *p[] = { "x", NULL, "z" };
    CHECK(PDL_CallJS("cb", p, 3) == 0);
    char **r = expect(&n);
    CHECK(r && n == 5 && strcmp(r[0], "calljs") == 0 && strcmp(r[1], "cb") == 0 &&
          strcmp(r[2], "x") == 0 && strcmp(r[3], "") == 0 && strcmp(r[4], "z") == 0);
    free(r);
    CHECK(PDL_CallJS("none", NULL, 0) == 0);
    r = expect(&n);
    CHECK(r && n == 2 && strcmp(r[1], "none") == 0);
    free(r);
    CHECK(PDL_CallJS(NULL, NULL, 0) == 3);
    CHECK(PDL_CallJS("f", NULL, 1) == 3);
    CHECK(PDL_CallJS("f", p, -1) == 3);
}

static void page_gone_quits(void)
{
    become_plugin();
    PDL_RegisterJSHandler("echo", h_echo);
    CHECK(PDL_JSRegistrationComplete() == 0);
    size_t n = 0;
    free(expect(&n));
    close(daemon_fd);
    CHECK(wait_quit() == 1);
    const char *p[] = { "x" };
    CHECK(PDL_CallJS("cb", p, 1) == 2);             // nobody to call
}

static void broken_stream_quits(void)
{
    become_plugin();
    PDL_RegisterJSHandler("echo", h_echo);
    CHECK(PDL_JSRegistrationComplete() == 0);
    size_t n = 0;
    free(expect(&n));
    const unsigned char junk[8] = { 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0 };   // far too long
    CHECK(write(daemon_fd, junk, sizeof(junk)) == (ssize_t)sizeof(junk));
    CHECK(wait_quit() == 1);
}

// The reply to a call, its text's length and how it starts.
static int sized_call(const char *id, const char *size, int *exc, size_t *len, char *head, size_t cap)
{
    const char *m[] = { "call", id, "sized", size };
    send_msg(m, 4);
    size_t n = 0;
    char **r = expect(&n);
    const int ok = r && n == 4 && strcmp(r[0], "reply") == 0 && strcmp(r[1], id) == 0;
    if (ok) {
        *exc = strcmp(r[2], "1") == 0;
        *len = strlen(r[3]);
        snprintf(head, cap, "%s", r[3]);
    }
    free(r);
    return ok;
}

static void big_reply_is_an_exception(void)
{
    become_plugin();
    PDL_RegisterJSHandler("sized", h_sized);
    CHECK(PDL_JSRegistrationComplete() == 0);
    size_t n = 0;
    free(expect(&n));
    int exc = 1;
    size_t len = 0;
    char head[64];
    // a reply within the limit gets through whole
    CHECK(sized_call("1", "200000", &exc, &len, head, sizeof(head)) && !exc && len == 200000 && head[0] == 'r');
    // one past it (a message of 16 MiB) is the page's exception, not a hang
    CHECK(sized_call("2", "16777216", &exc, &len, head, sizeof(head)) && exc &&
          strcmp(head, "PDK plugin reply too large") == 0);
    // and the bridge goes on
    CHECK(sized_call("3", "5", &exc, &len, head, sizeof(head)) && !exc && strcmp(head, "rrrrr") == 0);
}

// --- the wire format ---------------------------------------------------------
static void wire_round_trip(void)
{
    const char *v[] = { "call", "", "x y", "\xc3\xa9t\xc3\xa9" };
    size_t len = 0;
    unsigned char *b = wire_encode(v, 4, &len);
    CHECK(b && len == 8 + 4 * 4 + 4 + 0 + 3 + 5);
    struct wire_reader r = { NULL, 0, 0 };
    char **out = NULL;
    size_t n = 0;
    // fed a byte at a time: nothing until the last byte
    for (size_t i = 0; i < len; i++) {
        CHECK(wire_feed(&r, b + i, 1) == 0);
        const int got = wire_next(&r, &out, &n);
        if (i + 1 < len) CHECK(got == 0);
        else CHECK(got == 1);
    }
    CHECK(out && n == 4 && out[4] == NULL);
    for (size_t i = 0; out && i < 4; i++) CHECK(strcmp(out[i], v[i]) == 0);
    free(out);
    CHECK(r.len == 0);
    // two messages in one feed, and an empty one
    size_t l2 = 0;
    unsigned char *e = wire_encode(NULL, 0, &l2);
    CHECK(e && l2 == 8);
    CHECK(wire_feed(&r, b, len) == 0 && wire_feed(&r, e, l2) == 0);
    CHECK(wire_next(&r, &out, &n) == 1 && n == 4);
    free(out);
    CHECK(wire_next(&r, &out, &n) == 1 && n == 0 && out[0] == NULL);
    free(out);
    CHECK(wire_next(&r, &out, &n) == 0);
    free(b);
    free(e);
    wire_reader_free(&r);
}

static int malformed(const unsigned char *bytes, size_t len)
{
    struct wire_reader r = { NULL, 0, 0 };
    wire_feed(&r, bytes, len);
    char **out = NULL;
    size_t n = 0;
    const int got = wire_next(&r, &out, &n);
    if (got == 1) free(out);
    wire_reader_free(&r);
    return got;
}

static void wire_refuses_garbage(void)
{
    // size under the count's 4 bytes
    const unsigned char tiny[] = { 3, 0, 0, 0, 0, 0, 0 };
    CHECK(malformed(tiny, sizeof(tiny)) == -1);
    // size over the limit
    const unsigned char huge[] = { 0, 0, 0, 0x7f };
    CHECK(malformed(huge, sizeof(huge)) == -1);
    // a count the size can not hold
    const unsigned char count[] = { 8, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0 };
    CHECK(malformed(count, sizeof(count)) == -1);
    // a string longer than the message
    const unsigned char longstr[] = { 9, 0, 0, 0, 1, 0, 0, 0, 5, 0, 0, 0, 'a' };
    CHECK(malformed(longstr, sizeof(longstr)) == -1);
    // a NUL in a string
    const unsigned char nul[] = { 10, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 'a', 0 };
    CHECK(malformed(nul, sizeof(nul)) == -1);
    // bytes left over after the strings
    const unsigned char extra[] = { 10, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 'a', 'b' };
    CHECK(malformed(extra, sizeof(extra)) == -1);
    // too many strings
    const unsigned char many[] = { 4, 0, 0, 0, 0xff, 0xff, 0, 0 };
    CHECK(malformed(many, sizeof(many)) == -1);
    // not yet whole
    const unsigned char part[] = { 9, 0, 0, 0, 1, 0, 0, 0, 1 };
    CHECK(malformed(part, sizeof(part)) == 0);
    // encode refuses what it can not carry
    size_t len = 0;
    const char *nullstr[] = { "a", NULL };
    CHECK(wire_encode(nullstr, 2, &len) == NULL);
    CHECK(wire_encode(NULL, 1, &len) == NULL);
    CHECK(wire_encode(nullstr, 1, NULL) == NULL);
    // the size limit, at its edge: a message of one string is 4 + 4 + 4 + s
    char *big = malloc(WIRE_MAX_MESSAGE + 1);
    CHECK(big);
    const size_t fits = WIRE_MAX_MESSAGE - 8;
    const size_t edges[] = { fits, fits + 1, WIRE_MAX_MESSAGE - 4, WIRE_MAX_MESSAGE - 2, WIRE_MAX_MESSAGE };
    for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
        memset(big, 'z', edges[i]);
        big[edges[i]] = '\0';
        const char *one[] = { big };
        unsigned char *m = wire_encode(one, 1, &len);
        CHECK((m != NULL) == (edges[i] == fits));
        if (m) {
            // what is encoded, the reader takes
            struct wire_reader r = { NULL, 0, 0 };
            CHECK(wire_feed(&r, m, len) == 0);
            char **v = NULL;
            size_t n = 0;
            CHECK(wire_next(&r, &v, &n) == 1 && n == 1 && strlen(v[0]) == fits);
            free(v);
            wire_reader_free(&r);
        }
        free(m);
    }
    free(big);
}

static void wire_send_to_a_closed_peer(void)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    close(sv[1]);
    const char *v[] = { "x" };
    CHECK(wire_send(sv[0], v, 1) == -1 && errno == EPIPE);      // and no SIGPIPE
    close(sv[0]);
}

struct test { const char *name; void (*fn)(void); };

int main(void)
{
    const struct test tests[] = {
        { "not a plugin: registration fails, nothing to call", not_a_plugin },
        { "PDL_HYBRID_FD that is not a socket number: not a plugin", bad_fd_values },
        { "the bridge socket is not inherited by what the plugin runs", the_socket_is_not_inherited },
        { "registration: ready with the names, nothing added after", registration },
        { "immediate handlers reply, throw, or say nothing", immediate_calls },
        { "polling handlers: answered at once, run by PDL_HandleJSCalls", polling_calls },
        { "PDL_CallJS reaches the page", calls_into_javascript },
        { "the page gone: SDL_QUIT", page_gone_quits },
        { "a broken stream: SDL_QUIT", broken_stream_quits },
        { "a large reply gets through, one too large is an exception", big_reply_is_an_exception },
        { "wire: round trip, byte by byte", wire_round_trip },
        { "wire: malformed messages refused", wire_refuses_garbage },
        { "wire: sending to a closed peer fails without SIGPIPE", wire_send_to_a_closed_peer },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            failures = 0;
            alarm(30);              // a case that hangs fails, as SIGALRM
            tests[i].fn();
            fflush(stdout);
            _exit(failures ? 1 : 0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        const int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
        printf("%s %s%s\n", ok ? "ok  " : "FAIL", tests[i].name,
               WIFSIGNALED(st) && WTERMSIG(st) == SIGALRM ? " (timed out)" : "");
        bad += !ok;
    }
    printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad ? 1 : 0;
}
