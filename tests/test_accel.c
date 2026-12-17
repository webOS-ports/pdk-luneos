// Host tests for src/accel.c: sensord's stream, the joystick axes made from it,
// and a session against a stub libdbus and a socket that stands in for sensord.
//
//   make test

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "../src/accel.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// the stub libdbus (tests/dbus_stub.c)
extern int stub_bus_fails, stub_load_ok, stub_bad_reply;
extern int32_t stub_session;
extern char stub_fail_method[32], stub_log[1024];
extern int stub_exit_on_disconnect, stub_conns, stub_closed, stub_unrefs, stub_live_msgs;

// ------------------------------------------------------------- the stream

static size_t put_u32(unsigned char *p, uint32_t v)
{
    memcpy(p, &v, 4);
    return 4;
}

static size_t put_sample(unsigned char *p, float x, float y, float z)
{
    memset(p, 0xa5, 24);                    // time and padding: anything
    memcpy(p + 8, &x, 4);
    memcpy(p + 12, &y, 4);
    memcpy(p + 16, &z, 4);
    return 24;
}

// Tag, a frame of two samples, an empty frame, a frame of one.
static size_t three_samples(unsigned char *buf)
{
    size_t n = 0;
    buf[n++] = 'T';
    n += put_u32(buf + n, 2);
    n += put_sample(buf + n, 1, 2, 3);
    n += put_sample(buf + n, 4, 5, 6);
    n += put_u32(buf + n, 0);
    n += put_u32(buf + n, 1);
    n += put_sample(buf + n, -25.5f, 880, 1002);
    return n;
}

static void stream_whole(void)
{
    unsigned char buf[256];
    const size_t n = three_samples(buf);
    struct accel_stream s;
    accel_stream_init(&s);
    CHECK(accel_stream_feed(&s, buf, n) == 3);
    CHECK(s.have && !s.broken && s.left == 0 && s.npart == 0);
    CHECK(s.last.x == -25.5f && s.last.y == 880 && s.last.z == 1002);
}

static void stream_cut_anywhere(void)
{
    unsigned char buf[256];
    const size_t n = three_samples(buf);
    for (size_t cut = 0; cut <= n; cut++) {
        struct accel_stream s;
        accel_stream_init(&s);
        const unsigned got = accel_stream_feed(&s, buf, cut) + accel_stream_feed(&s, buf + cut, n - cut);
        CHECK(got == 3);
        CHECK(s.last.x == -25.5f && s.last.y == 880 && s.last.z == 1002);
    }
    // a byte at a time
    struct accel_stream s;
    accel_stream_init(&s);
    unsigned got = 0;
    for (size_t i = 0; i < n; i++) {
        got += accel_stream_feed(&s, buf + i, 1);
        if (i < 1 + 4 + 24 - 1)
            CHECK(!s.have);                 // nothing before the first sample is whole
    }
    CHECK(got == 3 && s.last.z == 1002);
}

static void stream_first_sample_then_more(void)
{
    unsigned char buf[256];
    const size_t n = three_samples(buf);
    struct accel_stream s;
    accel_stream_init(&s);
    CHECK(accel_stream_feed(&s, buf, 1 + 4 + 24) == 1);
    CHECK(s.have && s.last.x == 1 && s.last.y == 2 && s.last.z == 3 && s.left == 1);
    CHECK(accel_stream_feed(&s, buf + 29, n - 29) == 2);
    CHECK(s.last.x == -25.5f);
}

static void stream_tag_only(void)
{
    struct accel_stream s;
    accel_stream_init(&s);
    CHECK(accel_stream_feed(&s, "T", 1) == 0);
    CHECK(s.tagged && !s.have);
    CHECK(accel_stream_feed(&s, NULL, 0) == 0);
    unsigned char zero[4] = { 0 };
    CHECK(accel_stream_feed(&s, zero, 4) == 0 && !s.have && s.left == 0);
}

static void stream_absurd_count(void)
{
    unsigned char buf[64];
    size_t n = 0;
    buf[n++] = 'T';
    n += put_u32(buf + n, ACCEL_MAX_COUNT + 1);
    n += put_sample(buf + n, 1, 2, 3);
    struct accel_stream s;
    accel_stream_init(&s);
    CHECK(accel_stream_feed(&s, buf, n) == 0);
    CHECK(s.broken && !s.have);
    // the largest count it takes
    accel_stream_init(&s);
    n = 1;
    n += put_u32(buf + n, ACCEL_MAX_COUNT);
    n += put_sample(buf + n, 1, 2, 3);
    CHECK(accel_stream_feed(&s, buf, n) == 1 && !s.broken && s.left == ACCEL_MAX_COUNT - 1);
}

// --------------------------------------------------------------- the axes

static void axes_scale_and_sign(void)
{
    const struct accel_xyz half = { 500, 500, 500 };
    CHECK(accel_axis(&half, 0, 0) == 16384);
    CHECK(accel_axis(&half, 1, 0) == -16384);          // y negated, as Palm's
    CHECK(accel_axis(&half, 2, 0) == 16384);
    CHECK(accel_axis(&half, 3, 0) == 0);
    CHECK(accel_axis(&half, -1, 0) == 0);
    const struct accel_xyz flat = { -7, -144, 1004 };   // the BraX3 on a desk
    CHECK(accel_axis(&flat, 0, 0) == -229);             // -7 * 32.768 = -229.4
    CHECK(accel_axis(&flat, 1, 0) == 4718);             // 144 * 32.768 = 4718.6
    CHECK(accel_axis(&flat, 2, 0) == 32767);
}

// A reading turned with a picture turned a quarter on the card.
static void reading_turned(void)
{
    struct accel_xyz r = { 1, 2, 3 };
    accel_turn(&r, 1);                                  // top to the right
    CHECK(r.x == -2 && r.y == 1 && r.z == 3);
    r = (struct accel_xyz){ 1, 2, 3 };
    accel_turn(&r, 3);                                  // top to the left
    CHECK(r.x == 2 && r.y == -1 && r.z == 3);
    accel_turn(&r, 1);                                  // and back
    CHECK(r.x == 1 && r.y == 2 && r.z == 3);
    for (int t = -1; t <= 4; t++) {                     // anything else: as it is
        if (t == 1 || t == 3)
            continue;
        r = (struct accel_xyz){ 1, 2, 3 };
        accel_turn(&r, t);
        CHECK(r.x == 1 && r.y == 2 && r.z == 3);
    }
}

static void axes_flipped(void)
{
    const struct accel_xyz r = { 250, 250, 250 };
    CHECK(accel_axis(&r, 0, 1) == -8192 && accel_axis(&r, 1, 1) == -8192 && accel_axis(&r, 2, 1) == 8192);
    CHECK(accel_axis(&r, 0, 2) == 8192 && accel_axis(&r, 1, 2) == 8192 && accel_axis(&r, 2, 2) == 8192);
    CHECK(accel_axis(&r, 0, 4) == 8192 && accel_axis(&r, 1, 4) == -8192 && accel_axis(&r, 2, 4) == -8192);
    CHECK(accel_axis(&r, 0, 7) == -8192 && accel_axis(&r, 1, 7) == 8192 && accel_axis(&r, 2, 7) == -8192);
}

static void axes_clamped_and_truncated(void)
{
    const struct accel_xyz big = { 1000, -1000, 5000 };
    CHECK(accel_axis(&big, 0, 0) == 32767);
    CHECK(accel_axis(&big, 1, 0) == 32767);
    CHECK(accel_axis(&big, 0, 1) == -32768);
    CHECK(accel_axis(&big, 2, 4) == -32768);
    const struct accel_xyz tiny = { 0.03f, -0.04f, -0.01f };   // 0.98, -1.31, -0.33
    CHECK(accel_axis(&tiny, 0, 0) == 0);
    CHECK(accel_axis(&tiny, 1, 0) == 1);
    CHECK(accel_axis(&tiny, 2, 0) == 0);
    const struct accel_xyz odd = { NAN, INFINITY, -INFINITY };
    CHECK(accel_axis(&odd, 0, 0) == 0);
    CHECK(accel_axis(&odd, 1, 0) == -32768);
    CHECK(accel_axis(&odd, 2, 0) == -32768);
}

static void flip_letters(void)
{
    CHECK(accel_flips(NULL) == 0);
    CHECK(accel_flips("") == 0);
    CHECK(accel_flips("x") == 1 && accel_flips("Y") == 2 && accel_flips("z") == 4);
    CHECK(accel_flips("xz") == 5 && accel_flips("zyx") == 7 && accel_flips("X,Z") == 5);
    CHECK(accel_flips("abc w") == 0);
}

// ----------------------------------------------------------------- session

static char s_dir[64];
static char s_sock[128];
static int s_listen = -1;

static void stub_reset(void)
{
    stub_bus_fails = 0;
    stub_load_ok = 1;
    stub_bad_reply = 0;
    stub_session = 7;
    stub_fail_method[0] = '\0';
    stub_log[0] = '\0';
    stub_exit_on_disconnect = -1;
    stub_conns = stub_closed = stub_unrefs = 0;
}

static void sensord_up(void)
{
    s_listen = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", s_sock);
    unlink(s_sock);
    if (s_listen < 0 || bind(s_listen, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(s_listen, 4) != 0) {
        perror("sensord stand-in");
        exit(2);
    }
}

static void sensord_down(void)
{
    if (s_listen >= 0)
        close(s_listen);
    s_listen = -1;
    unlink(s_sock);
}

// The client the session made, and the session id it wrote.
static int sensord_accept(int32_t *session)
{
    const int fd = accept(s_listen, NULL, NULL);
    if (fd < 0)
        return -1;
    if (read(fd, session, sizeof(*session)) != (ssize_t)sizeof(*session)) {
        close(fd);
        return -1;
    }
    return fd;
}

static void send_all(int fd, const void *p, size_t n)
{
    CHECK(write(fd, p, n) == (ssize_t)n);
}

static void session_reads_sensord(void)
{
    stub_reset();
    sensord_up();
    CHECK(accel_open() == 0);
    CHECK(strcmp(stub_log, "loadPlugin(accelerometersensor) requestSensor(accelerometersensor,pid) "
                           "start(7) setInterval(7,20)") == 0);
    CHECK(stub_exit_on_disconnect == 0);
    int32_t session = -1;
    const int fd = sensord_accept(&session);
    CHECK(fd >= 0 && session == 7);
    struct accel_xyz r = { 9, 9, 9 };
    CHECK(accel_read(&r) == 0);                         // nothing came yet
    CHECK(r.x == 9);
    unsigned char buf[256];
    const size_t n = three_samples(buf);
    send_all(fd, buf, 20);                              // tag, count, part of a sample
    CHECK(accel_read(&r) == 0);
    send_all(fd, buf + 20, n - 20);
    CHECK(accel_read(&r) == 1 && r.x == -25.5f && r.y == 880 && r.z == 1002);
    // a newer one replaces it
    size_t m = put_u32(buf, 1);
    m += put_sample(buf + m, 10, 20, 30);
    send_all(fd, buf, m);
    CHECK(accel_read(&r) == 1 && r.x == 10 && r.z == 30);
    CHECK(accel_open() == 0 && stub_conns == 1);        // one session only
    stub_log[0] = '\0';
    accel_close();
    CHECK(strcmp(stub_log, "stop(7) releaseSensor(accelerometersensor,7,pid)") == 0);
    CHECK(stub_closed == 1 && stub_unrefs == 1 && stub_live_msgs == 0);
    CHECK(read(fd, buf, sizeof(buf)) == 0);             // its end of the socket is closed
    CHECK(accel_read(&r) == 0);
    close(fd);
    // opened again after a close: a new session
    stub_reset();
    stub_session = 8;
    CHECK(accel_open() == 0 && stub_conns == 1);
    const int fd2 = sensord_accept(&session);
    CHECK(fd2 >= 0 && session == 8);
    accel_close();
    if (fd2 >= 0)
        close(fd2);
    sensord_down();
}

static void sensord_closing_levels_it(void)
{
    stub_reset();
    sensord_up();
    CHECK(accel_open() == 0);
    int32_t session;
    const int fd = sensord_accept(&session);
    unsigned char buf[256];
    send_all(fd, buf, three_samples(buf));
    struct accel_xyz r;
    CHECK(accel_read(&r) == 1);
    close(fd);
    CHECK(accel_read(&r) == 0);                         // level again, not the last tilt
    CHECK(accel_read(&r) == 0);
    accel_close();
    sensord_down();
}

static void absurd_stream_levels_it(void)
{
    stub_reset();
    sensord_up();
    CHECK(accel_open() == 0);
    int32_t session;
    const int fd = sensord_accept(&session);
    unsigned char buf[256];
    size_t n = three_samples(buf);
    n += put_u32(buf + n, 0xffffffffu);
    send_all(fd, buf, n);
    struct accel_xyz r;
    CHECK(accel_read(&r) == 0);
    accel_close();
    close(fd);
    sensord_down();
}

// Each way a session cannot be had: refused, nothing left open, axes level.
static void refused(const char *why, int expect_release)
{
    const int before = failures;
    struct accel_xyz r;
    CHECK(accel_open() == -1);
    CHECK(accel_read(&r) == 0);
    CHECK(stub_live_msgs == 0);
    if (stub_conns)
        CHECK(stub_closed == 1 && stub_unrefs == 1);
    CHECK((strstr(stub_log, "releaseSensor(accelerometersensor,7,pid)") != NULL) == expect_release);
    if (failures != before)
        printf("  (%s: %s)\n", why, stub_log);
    accel_close();
}

static void sessions_refused(void)
{
    stub_reset();
    sensord_up();
    setenv("PDK_ACCEL", "0", 1);
    refused("PDK_ACCEL=0", 0);
    CHECK(stub_log[0] == '\0' && stub_conns == 0);
    unsetenv("PDK_ACCEL");

    stub_reset();
    stub_bus_fails = 1;
    refused("no bus", 0);
    CHECK(stub_log[0] == '\0');

    stub_reset();
    stub_load_ok = 0;
    refused("no plugin", 0);
    CHECK(strcmp(stub_log, "loadPlugin(accelerometersensor)") == 0);

    stub_reset();
    strcpy(stub_fail_method, "loadPlugin");
    refused("loadPlugin fails", 0);

    stub_reset();
    strcpy(stub_fail_method, "requestSensor");
    refused("requestSensor fails", 0);

    stub_reset();
    stub_bad_reply = 1;
    refused("replies without values", 0);

    stub_reset();
    stub_session = -1;
    refused("no session", 0);

    stub_reset();
    strcpy(stub_fail_method, "start");
    refused("start fails", 1);
    int32_t session;
    const int fd = sensord_accept(&session);            // it had connected: now closed
    char c;
    CHECK(fd >= 0 && read(fd, &c, 1) == 0);
    if (fd >= 0)
        close(fd);

    sensord_down();
    stub_reset();
    refused("no sensord socket", 1);

    // setInterval refused still reads at sensord's own rate
    sensord_up();
    stub_reset();
    strcpy(stub_fail_method, "setInterval");
    CHECK(accel_open() == 0);
    accel_close();
    const int fd2 = sensord_accept(&session);
    if (fd2 >= 0)
        close(fd2);
    sensord_down();
}

static void socket_path_too_long(void)
{
    char longpath[200];
    memset(longpath, 'a', sizeof(longpath) - 1);
    longpath[sizeof(longpath) - 1] = '\0';
    stub_reset();
    setenv("SENSORFW_SOCKET_PATH", longpath, 1);
    refused("socket path too long", 1);

    // one whose first 107 bytes, all a socket address holds, are a socket that
    // listens: refused, not connected to the wrong one
    char prefix[101];
    snprintf(prefix, sizeof(prefix), "%s/%0*d", s_dir, (int)(sizeof(prefix) - 2 - strlen(s_dir)), 0);
    char run[128], cut[128];
    snprintf(run, sizeof(run), "%s/run", prefix);
    snprintf(cut, sizeof(cut), "%s/run/se", prefix);                // 100 + 7 bytes
    CHECK(strlen(cut) == 107);
    CHECK(mkdir(prefix, 0700) == 0 && mkdir(run, 0700) == 0);
    const int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, cut, strlen(cut) + 1);
    CHECK(lfd >= 0 && bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) == 0 && listen(lfd, 4) == 0);
    stub_reset();
    setenv("SENSORFW_SOCKET_PATH", prefix, 1);
    refused("socket path cut to a listening one", 1);
    if (lfd >= 0)
        close(lfd);
    unlink(cut);
    rmdir(run);
    rmdir(prefix);
    setenv("SENSORFW_SOCKET_PATH", s_dir, 1);
}

static int run(const char *name, void (*fn)(void))
{
    const int before = failures;
    fn();
    printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
    return failures != before;
}

int main(void)
{
    // sensord's socket under a directory of the test's own
    snprintf(s_dir, sizeof(s_dir), "accel-test.XXXXXX");
    if (!mkdtemp(s_dir)) {
        perror("mkdtemp");
        return 2;
    }
    char run_dir[96];
    snprintf(run_dir, sizeof(run_dir), "%s/run", s_dir);
    if (mkdir(run_dir, 0700) != 0) {
        perror("mkdir");
        return 2;
    }
    snprintf(s_sock, sizeof(s_sock), "%s/sensord.sock", run_dir);
    setenv("SENSORFW_SOCKET_PATH", s_dir, 1);
    unsetenv("PDK_ACCEL");

    int bad = 0;
    bad += run("a whole stream", stream_whole);
    bad += run("a stream cut anywhere", stream_cut_anywhere);
    bad += run("the first sample, then more", stream_first_sample_then_more);
    bad += run("the tag alone, an empty frame", stream_tag_only);
    bad += run("a count no sensord sends", stream_absurd_count);
    bad += run("axes scaled as Palm's, y negated", axes_scale_and_sign);
    bad += run("axes flipped", axes_flipped);
    bad += run("a reading turned with the picture", reading_turned);
    bad += run("axes clamped and truncated", axes_clamped_and_truncated);
    bad += run("flip letters", flip_letters);
    bad += run("a session reads sensord", session_reads_sensord);
    bad += run("sensord closing the stream levels the axes", sensord_closing_levels_it);
    bad += run("a broken stream levels the axes", absurd_stream_levels_it);
    bad += run("sessions refused leave nothing open", sessions_refused);
    bad += run("a socket path too long", socket_path_too_long);

    rmdir(run_dir);
    rmdir(s_dir);
    printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad != 0;
}
