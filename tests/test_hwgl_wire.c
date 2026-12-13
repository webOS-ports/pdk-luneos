// pdk-hwgl against messages libhwgl would never send: each must end the
// helper with status 1 (it reports and stops), never a signal, and a
// well-formed call must still be answered. The helper is started as libhwgl
// starts it, with its end of a socketpair as fd 3.
//   test_hwgl_wire <pdk-hwgl>       (EGL_PLATFORM=surfaceless for its EGL)
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "hwgl_proto.h"
#include "hwgl_gen_ops.h"

static int s_fail;
#define CHECK(name, cond)                                                       \
    do {                                                                        \
        if (cond)                                                               \
            printf("ok   %s\n", name);                                          \
        else {                                                                  \
            printf("FAIL %s\n", name);                                          \
            s_fail++;                                                           \
        }                                                                       \
    } while (0)

static const char *s_helper;

struct helper {
    pid_t pid;
    int sock;
};

static struct helper start(void)
{
    struct helper h = { -1, -1 };
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0)
        return h;
    h.pid = fork();
    if (h.pid == 0) {
        if (dup2(sv[1], 3) < 0)
            _exit(127);
        int null = open("/dev/null", O_WRONLY);
        if (null >= 0 && !getenv("TEST_HWGL_WIRE_VERBOSE"))
            dup2(null, 2);
        char *argv[] = { (char *)s_helper, NULL };
        execv(s_helper, argv);
        _exit(127);
    }
    close(sv[1]);
    h.sock = sv[0];
    return h;
}

// Sends n words, closes the socket, and returns how the helper ended:
// its exit status, or 128 + the signal. *answered: bytes it sent back.
static int send_and_end(struct helper h, const uint32_t *w, size_t n, size_t *answered)
{
    if (answered)
        *answered = 0;
    if (h.pid < 0 || h.sock < 0)
        return -1;
    size_t off = 0, len = n * 4;
    const uint8_t *p = (const uint8_t *)w;
    while (off < len) {
        ssize_t k = write(h.sock, p + off, len - off);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            break;                  // it may already have stopped
        off += (size_t)k;
    }
    shutdown(h.sock, SHUT_WR);
    size_t got = 0;
    for (;;) {
        uint8_t b[256];
        ssize_t k = read(h.sock, b, sizeof b);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            break;
        got += (size_t)k;
    }
    if (answered)
        *answered = got;
    close(h.sock);
    int st = 0;
    while (waitpid(h.pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

// The first message is bad: the helper stops at it, answering nothing.
static void stops(const char *name, const uint32_t *w, size_t n)
{
    size_t answered = 0;
    int r = send_and_end(start(), w, n, &answered);
    char line[160];
    snprintf(line, sizeof line, "%s: stops unanswered (status %d, %zu bytes)", name, r, answered);
    CHECK(line, r == 1 && answered == 0);
}

#define WORDS(...) ((const uint32_t[]){ __VA_ARGS__ }), \
                   sizeof((const uint32_t[]){ __VA_ARGS__ }) / 4

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: test_hwgl_wire <pdk-hwgl>\n");
        return 2;
    }
    s_helper = argv[1];
    signal(SIGPIPE, SIG_IGN);

    // framing
    stops("a message shorter than its header", WORDS(HWGL_OP_E_INIT, 4));
    stops("a length not in words", WORDS(HWGL_OP_E_INIT, 10, 0));
    stops("a length over HWGL_MAX_MESSAGE", WORDS(HWGL_OP_E_INIT, HWGL_MAX_MESSAGE + 4));
    stops("an op nobody knows", WORDS(0x7fff, 8));

    // arguments past the message's end
    stops("a word missing", WORDS(HWGL_OP_E_CHOOSE_CONFIG, 8));
    stops("a blob longer than the message", WORDS(HWGL_OP_E_CHOOSE_CONFIG, 16, 64, 0x3038));

    // EGL attribute lists the helper would hand to EGL as they are
    stops("attributes with no EGL_NONE", WORDS(HWGL_OP_E_CHOOSE_CONFIG, 28, 12, 0x3024, 8, 0x3023, 1));
    stops("attributes of an even length", WORDS(HWGL_OP_E_CHOOSE_CONFIG, 24, 8, 0x3024, 8, 1));
    stops("attributes not in pairs", WORDS(HWGL_OP_E_CHOOSE_CONFIG, 24, 8, 0x3024, 0x3038, 1));
    stops("attributes a byte short of a word",
          WORDS(HWGL_OP_E_CHOOSE_CONFIG, 24, 7, 0x3024, 0x3038, 1));
    stops("eglCreateContext attributes with no EGL_NONE",
          WORDS(HWGL_OP_E_CREATE_CONTEXT, 32, 1, 0, 12, 0x3098, 2, 0x30fb));
    stops("eglCreatePbufferSurface attributes with no EGL_NONE",
          WORDS(HWGL_OP_E_CREATE_PBUFFER, 28, 1, 12, 0x3057, 64, 0x3056));

    // client indices fewer than the count says
    stops("glDrawElements with 2 indices for 6",
          WORDS(HWGL_OP_G_DRAW_ELEMENTS_DATA, 28, 4, 6, 0x1403, 4, 0x00010000));
    stops("glDrawElements with no index type",
          WORDS(HWGL_OP_G_DRAW_ELEMENTS_DATA, 28, 4, 1, 0x1406, 4, 0));
    stops("glShaderSource with more strings than sent",
          WORDS(HWGL_OP_G_SHADER_SOURCE, 24, 1, 3, 4, 0x6e69616d));

    // ids the helper would index its tables with
    stops("a context switch past the tables", WORDS(HWGL_OP_E_SWITCH, 20, 0, 0, 0xffffffffu));
    stops("a context switch a word short", WORDS(HWGL_OP_E_SWITCH, 16, 0, 0));
    stops("eglCreateImageKHR past the context table",
          WORDS(HWGL_OP_E_CREATE_IMAGE, 28, 0xffffffffu, 0x30B1, 1, 4, 0x3038));
    stops("eglCreateImageKHR attributes with no EGL_NONE",
          WORDS(HWGL_OP_E_CREATE_IMAGE, 32, 1, 0x30B1, 1, 8, 0x30BC, 0));
    stops("glEGLImageTarget of a third kind", WORDS(HWGL_OP_G_EGL_IMAGE_TARGET, 20, 2, 0x0DE1, 1));
    stops("a pending frame's surface missing", WORDS(HWGL_OP_E_PRESENT_PENDING, 8));

    // and a well-formed call is answered: eglInitialize gives ok, 1, 4 or later
    struct helper h = start();
    const uint32_t init[] = { HWGL_OP_E_INIT, 8 };
    uint32_t reply[4] = { 0 };
    int got = write(h.sock, init, sizeof init) == (ssize_t)sizeof init;
    size_t have = 0;
    while (got && have < sizeof reply) {
        ssize_t k = read(h.sock, (uint8_t *)reply + have, sizeof reply - have);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            break;
        have += (size_t)k;
    }
    CHECK("eglInitialize is answered: length, ok, version",
          have == sizeof reply && reply[0] == 16 && reply[1] == 1 && reply[2] == 1 && reply[3] >= 4);
    // a pending frame asked of a surface the helper never made: none
    const uint32_t pend[] = { HWGL_OP_E_PRESENT_PENDING, 12, 0xffffffffu };
    uint32_t pr[2] = { 0 };
    got = write(h.sock, pend, sizeof pend) == (ssize_t)sizeof pend;
    have = 0;
    while (got && have < sizeof pr) {
        ssize_t k = read(h.sock, (uint8_t *)pr + have, sizeof pr - have);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            break;
        have += (size_t)k;
    }
    CHECK("a pending frame of a surface that is not: answered, none",
          have == sizeof pr && pr[0] == 8 && pr[1] == HWGL_NULL);
    CHECK("and the helper ends with the title's connection, status 0", send_and_end(h, NULL, 0, NULL) == 0);

    printf("%s\n", s_fail ? "test_hwgl_wire: FAILED" : "test_hwgl_wire: all passed");
    return s_fail ? 1 : 0;
}
