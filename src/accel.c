// The device's accelerometer for webOS titles, which read it as SDL joystick 0.
//
// sensorfw (sensord) owns the sensor. A client asks it for a session over D-Bus
// (com.nokia.SensorService: loadPlugin, requestSensor, then start on the
// sensor's own object), and the samples come on /run/sensord.sock once the
// session's id is written there. libdbus is loaded when a title opens the
// joystick, so a title that never does pays nothing, and a machine without
// sensord or libdbus keeps the level reading of before.
//
// The socket is read without blocking whenever the title asks for an axis: the
// newest sample is the reading, as Palm's SDL polled the HAL for each frame.
//
//   PDK_ACCEL=0          no sensor, level as before
//   PDK_ACCEL_FLIP=xyz   negate those joystick axes (letters, any of them)

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "accel.h"

// --------------------------------------------------------------- the stream

void accel_stream_init(struct accel_stream *s)
{
    memset(s, 0, sizeof(*s));
}

static uint32_t get_u32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));               // sensord's own byte order, which is ours
    return v;
}

static float get_float(const unsigned char *p)
{
    float v;
    memcpy(&v, p, sizeof(v));
    return v;
}

unsigned accel_stream_feed(struct accel_stream *s, const void *data, size_t n)
{
    const unsigned char *p = data;
    unsigned samples = 0;
    if (!s->tagged && n > 0) {
        s->tagged = 1;
        p++;
        n--;
    }
    while (n > 0 && !s->broken) {
        const size_t want = s->left ? ACCEL_SAMPLE_SIZE : 4;
        size_t take = want - s->npart;
        if (take > n)
            take = n;
        memcpy(s->part + s->npart, p, take);
        s->npart += take;
        p += take;
        n -= take;
        if (s->npart < want)
            break;
        s->npart = 0;
        if (!s->left) {
            const uint32_t count = get_u32(s->part);
            if (count > ACCEL_MAX_COUNT)
                s->broken = 1;
            else
                s->left = count;
            continue;
        }
        s->last.x = get_float(s->part + 8);
        s->last.y = get_float(s->part + 12);
        s->last.z = get_float(s->part + 16);
        s->have = 1;
        s->left--;
        samples++;
    }
    return samples;
}

// ----------------------------------------------------------------- the axes

unsigned accel_flips(const char *spec)
{
    unsigned flips = 0;
    for (const char *c = spec; c && *c; c++) {
        if (*c == 'x' || *c == 'X')
            flips |= 1u;
        else if (*c == 'y' || *c == 'Y')
            flips |= 2u;
        else if (*c == 'z' || *c == 'Z')
            flips |= 4u;
    }
    return flips;
}

short accel_axis(const struct accel_xyz *r, int axis, unsigned flips)
{
    float mg;
    switch (axis) {
    case 0: mg = r->x; break;
    case 1: mg = -r->y; break;
    case 2: mg = r->z; break;
    default: return 0;
    }
    if (flips & (1u << axis))
        mg = -mg;
    if (!(mg == mg))                        // NaN
        return 0;
    const float v = mg * 32768.0f / 1000.0f;
    if (v >= 32767.0f)
        return 32767;
    if (v <= -32768.0f)
        return -32768;
    return (short)v;                        // toward zero, as Palm's
}

void accel_turn(struct accel_xyz *r, int turn)
{
    // sensorfw's x runs to the device's right and y up. Top to the right, the
    // picture's up is the device's right and its right the device's down; top
    // to the left, its up is the device's left and its right the device's up.
    const float x = r->x, y = r->y;
    if (turn == 1) {
        r->x = -y;
        r->y = x;
    } else if (turn == 3) {
        r->x = y;
        r->y = -x;
    }
}

// ------------------------------------------------------------------ D-Bus

#ifndef ACCEL_DBUS_LIB
#define ACCEL_DBUS_LIB      "libdbus-1.so.3"   // the tests give their stub's path
#endif
#define DBUS_BUS_SYSTEM     1
#define DBUS_TYPE_INVALID   0
#define DBUS_TYPE_BOOLEAN   'b'
#define DBUS_TYPE_INT32     'i'
#define DBUS_TYPE_INT64     'x'
#define DBUS_TYPE_STRING    's'
#define CALL_TIMEOUT_MS     2000

#define SERVICE     "com.nokia.SensorService"
#define MANAGER     "/SensorManager"
#define MANAGER_IF  "local.SensorManager"
#define SENSOR      "accelerometersensor"
#define SENSOR_PATH "/SensorManager/accelerometersensor"
#define SENSOR_IF   "local.AccelerometerSensor"
#define SOCKET_PATH "/run/sensord.sock"
#define INTERVAL_MS 20

// libdbus's DBusError: two strings and bits; room to spare for the rest.
struct dbus_error {
    const char *name, *message;
    unsigned bits;
    void *padding;
    void *spare[4];
};

static struct {
    void *(*bus_get_private)(int, struct dbus_error *);
    void (*set_exit_on_disconnect)(void *, unsigned);
    void (*connection_close)(void *);
    void (*connection_unref)(void *);
    void *(*new_method_call)(const char *, const char *, const char *, const char *);
    unsigned (*append_args)(void *, int, ...);
    void *(*send_with_reply_and_block)(void *, void *, int, struct dbus_error *);
    unsigned (*get_args)(void *, struct dbus_error *, int, ...);
    void (*message_unref)(void *);
    void (*error_init)(struct dbus_error *);
    void (*error_free)(struct dbus_error *);
} D;

static int verbose(void)
{
    const char *e = getenv("PDK_SHIM_DEBUG");
    return e && *e && strcmp(e, "0") != 0;
}

#define TRACE(...) do { if (verbose()) { \
    fprintf(stderr, "[accel] " __VA_ARGS__); fputc('\n', stderr); } } while (0)

static int load_dbus(void)
{
    static int loaded = -1;
    if (loaded >= 0)
        return loaded;
    loaded = 0;
    void *h = dlopen(ACCEL_DBUS_LIB, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        TRACE("no libdbus: %s", dlerror());
        return 0;
    }
    struct { void *dst; const char *name; } syms[] = {
        { &D.bus_get_private, "dbus_bus_get_private" },
        { &D.set_exit_on_disconnect, "dbus_connection_set_exit_on_disconnect" },
        { &D.connection_close, "dbus_connection_close" },
        { &D.connection_unref, "dbus_connection_unref" },
        { &D.new_method_call, "dbus_message_new_method_call" },
        { &D.append_args, "dbus_message_append_args" },
        { &D.send_with_reply_and_block, "dbus_connection_send_with_reply_and_block" },
        { &D.get_args, "dbus_message_get_args" },
        { &D.message_unref, "dbus_message_unref" },
        { &D.error_init, "dbus_error_init" },
        { &D.error_free, "dbus_error_free" },
    };
    for (size_t i = 0; i < sizeof(syms) / sizeof(syms[0]); i++) {
        void *f = dlsym(h, syms[i].name);
        if (!f) {
            TRACE("libdbus has no %s", syms[i].name);
            dlclose(h);
            return 0;
        }
        memcpy(syms[i].dst, &f, sizeof(f));
    }
    loaded = 1;
    return 1;
}

// A method call with up to two arguments in and one out (out_type 0: none).
// Returns 0 when the reply came and its value was read.
static int call(void *conn, const char *path, const char *iface, const char *method,
                int t1, const void *a1, int t2, const void *a2, int t3, const void *a3,
                int out_type, void *out)
{
    void *msg = D.new_method_call(SERVICE, path, iface, method);
    if (!msg)
        return -1;
    if (!D.append_args(msg, t1, a1, t2, a2, t3, a3, DBUS_TYPE_INVALID)) {
        D.message_unref(msg);
        return -1;
    }
    struct dbus_error err;
    D.error_init(&err);
    void *reply = D.send_with_reply_and_block(conn, msg, CALL_TIMEOUT_MS, &err);
    D.message_unref(msg);
    if (!reply) {
        TRACE("%s: %s", method, err.message ? err.message : "no reply");
        D.error_free(&err);
        return -1;
    }
    int ok = 1;
    if (out_type != DBUS_TYPE_INVALID) {
        ok = (int)D.get_args(reply, &err, out_type, out, DBUS_TYPE_INVALID);
        if (!ok)
            TRACE("%s: %s", method, err.message ? err.message : "bad reply");
    }
    D.message_unref(reply);
    D.error_free(&err);
    return ok ? 0 : -1;
}

// ---------------------------------------------------------------- session

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static void *s_conn;
static int32_t s_session = -1;
static int64_t s_pid;
static int s_fd = -1;
static int s_tried;
static struct accel_stream s_stream;

static const char *s_sensor = SENSOR;

static int connect_socket(int32_t session)
{
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    const char *prefix = getenv("SENSORFW_SOCKET_PATH");   // as sensorfw's own client
    if (snprintf(path, sizeof(path), "%s%s", prefix ? prefix : "", SOCKET_PATH) >= (int)sizeof(path))
        return -1;
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, path, strlen(path) + 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 ||
        write(fd, &session, sizeof(session)) != (ssize_t)sizeof(session) ||
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) != 0) {
        TRACE("%s: %s", path, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static void end_session(void)
{
    if (s_session >= 0) {
        const char *sensor = s_sensor;
        uint32_t released = 0;
        call(s_conn, SENSOR_PATH, SENSOR_IF, "stop", DBUS_TYPE_INT32, &s_session,
             DBUS_TYPE_INVALID, NULL, DBUS_TYPE_INVALID, NULL, DBUS_TYPE_INVALID, NULL);
        call(s_conn, MANAGER, MANAGER_IF, "releaseSensor", DBUS_TYPE_STRING, &sensor,
             DBUS_TYPE_INT32, &s_session, DBUS_TYPE_INT64, &s_pid, DBUS_TYPE_BOOLEAN, &released);
    }
    s_session = -1;
    if (s_fd >= 0)
        close(s_fd);
    s_fd = -1;
    accel_stream_init(&s_stream);           // no reading left from it
    if (s_conn) {
        D.connection_close(s_conn);
        D.connection_unref(s_conn);
    }
    s_conn = NULL;
}

static int start_session(void)
{
    if (!load_dbus())
        return -1;
    struct dbus_error err;
    D.error_init(&err);
    s_conn = D.bus_get_private(DBUS_BUS_SYSTEM, &err);
    if (!s_conn) {
        TRACE("system bus: %s", err.message ? err.message : "?");
        D.error_free(&err);
        return -1;
    }
    D.error_free(&err);
    D.set_exit_on_disconnect(s_conn, 0);    // a lost bus must not end the title

    const char *sensor = s_sensor;
    uint32_t loaded = 0;
    s_pid = (int64_t)getpid();
    int32_t session = -1;
    if (call(s_conn, MANAGER, MANAGER_IF, "loadPlugin", DBUS_TYPE_STRING, &sensor,
             DBUS_TYPE_INVALID, NULL, DBUS_TYPE_INVALID, NULL, DBUS_TYPE_BOOLEAN, &loaded) != 0 || !loaded ||
        call(s_conn, MANAGER, MANAGER_IF, "requestSensor", DBUS_TYPE_STRING, &sensor,
             DBUS_TYPE_INT64, &s_pid, DBUS_TYPE_INVALID, NULL, DBUS_TYPE_INT32, &session) != 0 ||
        session < 0) {
        TRACE("no accelerometer session");
        end_session();
        return -1;
    }
    s_session = session;
    accel_stream_init(&s_stream);
    s_fd = connect_socket(session);
    const int32_t interval = INTERVAL_MS;
    if (s_fd < 0 ||
        call(s_conn, SENSOR_PATH, SENSOR_IF, "start", DBUS_TYPE_INT32, &s_session,
             DBUS_TYPE_INVALID, NULL, DBUS_TYPE_INVALID, NULL, DBUS_TYPE_INVALID, NULL) != 0) {
        end_session();
        return -1;
    }
    call(s_conn, SENSOR_PATH, SENSOR_IF, "setInterval", DBUS_TYPE_INT32, &s_session,
         DBUS_TYPE_INT32, &interval, DBUS_TYPE_INVALID, NULL, DBUS_TYPE_INVALID, NULL);
    TRACE("accelerometer session %d", (int)session);
    return 0;
}

int accel_open(void)
{
    const char *e = getenv("PDK_ACCEL");
    if (e && strcmp(e, "0") == 0)
        return -1;
    pthread_mutex_lock(&s_lock);
    if (!s_tried) {
        s_tried = 1;
        start_session();
    }
    const int ok = s_fd >= 0 ? 0 : -1;
    pthread_mutex_unlock(&s_lock);
    return ok;
}

// What the socket holds now, without waiting. A closed socket ends the
// readings: the axes go back to level rather than keep a stale tilt.
static void drain(void)
{
    unsigned char buf[ACCEL_SAMPLE_SIZE * 32];
    while (s_fd >= 0) {
        const ssize_t got = read(s_fd, buf, sizeof(buf));
        if (got > 0) {
            accel_stream_feed(&s_stream, buf, (size_t)got);
            continue;
        }
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        TRACE("sensord closed the stream");
        close(s_fd);
        s_fd = -1;
        s_stream.have = 0;
    }
}

int accel_read(struct accel_xyz *out)
{
    pthread_mutex_lock(&s_lock);
    drain();
    const int have = s_stream.have && !s_stream.broken;
    if (have)
        *out = s_stream.last;
    pthread_mutex_unlock(&s_lock);
    return have;
}

void accel_close(void)
{
    pthread_mutex_lock(&s_lock);
    if (s_conn)
        end_session();
    s_tried = 0;
    pthread_mutex_unlock(&s_lock);
}
