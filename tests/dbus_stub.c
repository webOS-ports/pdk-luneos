// Stands in for libdbus-1 in the tests of src/accel.c: the few calls it makes,
// each method call written down, and the replies sensord would give.

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct dbus_error {
    const char *name, *message;
    unsigned bits;
    void *padding;
};

struct msg {
    char method[32];
    int is_reply;
    int has_value;
    char type;
    int64_t value;
};

// Set by the tests.
int stub_bus_fails;                     // no system bus
int stub_load_ok = 1;                   // what loadPlugin answers
int32_t stub_session = 7;               // what requestSensor answers
char stub_fail_method[32];              // this method has no reply
int stub_bad_reply;                     // replies carry no value

// Read by the tests.
char stub_log[1024];                    // "loadPlugin(accelerometersensor) requestSensor(..." ...
int stub_exit_on_disconnect = -1;
int stub_conns, stub_closed, stub_unrefs;
int stub_live_msgs;                     // made and not yet unreferenced

static char s_conn;

static void log_add(const char *text)
{
    const size_t used = strlen(stub_log);
    snprintf(stub_log + used, sizeof(stub_log) - used, "%s%s", used ? " " : "", text);
}

void *dbus_bus_get_private(int bus, struct dbus_error *err)
{
    if (bus != 1 || stub_bus_fails) {
        err->name = "org.freedesktop.DBus.Error.NoServer";
        err->message = "no bus";
        return NULL;
    }
    stub_conns++;
    return &s_conn;
}

void dbus_connection_set_exit_on_disconnect(void *conn, unsigned v)
{
    if (conn == &s_conn)
        stub_exit_on_disconnect = (int)v;
}

void dbus_connection_close(void *conn) { if (conn == &s_conn) stub_closed++; }
void dbus_connection_unref(void *conn) { if (conn == &s_conn) stub_unrefs++; }

void *dbus_message_new_method_call(const char *dest, const char *path, const char *iface,
                                   const char *method)
{
    if (strcmp(dest, "com.nokia.SensorService") != 0)
        return NULL;
    struct msg *m = calloc(1, sizeof(*m));
    if (!m)
        return NULL;
    snprintf(m->method, sizeof(m->method), "%s", method);
    stub_live_msgs++;
    (void)path;                         // the call is written down by dbus_message_append_args
    (void)iface;
    return m;
}

unsigned dbus_message_append_args(void *msg, int type, ...)
{
    struct msg *m = msg;
    char text[256];
    int n = snprintf(text, sizeof(text), "%s(", m->method);
    va_list ap;
    va_start(ap, type);
    for (int first = 1; type != 0; type = va_arg(ap, int), first = 0) {
        const void *arg = va_arg(ap, const void *);
        const char *sep = first ? "" : ",";
        if (type == 's')
            n += snprintf(text + n, sizeof(text) - (size_t)n, "%s%s", sep, *(const char *const *)arg);
        else if (type == 'i')
            n += snprintf(text + n, sizeof(text) - (size_t)n, "%s%d", sep, *(const int32_t *)arg);
        else if (type == 'x')
            n += snprintf(text + n, sizeof(text) - (size_t)n, "%spid%s", sep,
                          *(const int64_t *)arg > 0 ? "" : "?");
        else
            n += snprintf(text + n, sizeof(text) - (size_t)n, "%s?", sep);
    }
    va_end(ap);
    snprintf(text + n, sizeof(text) - (size_t)n, ")");
    log_add(text);
    return 1;
}

void *dbus_connection_send_with_reply_and_block(void *conn, void *msg, int timeout,
                                                struct dbus_error *err)
{
    const struct msg *call = msg;
    if (conn != &s_conn || timeout <= 0 || strcmp(call->method, stub_fail_method) == 0) {
        err->name = "org.freedesktop.DBus.Error.Failed";
        err->message = "stub failure";
        return NULL;
    }
    struct msg *r = calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    stub_live_msgs++;
    r->is_reply = 1;
    snprintf(r->method, sizeof(r->method), "%s", call->method);
    if (strcmp(call->method, "loadPlugin") == 0 || strcmp(call->method, "releaseSensor") == 0) {
        r->has_value = 1;
        r->type = 'b';
        r->value = strcmp(call->method, "loadPlugin") == 0 ? stub_load_ok : 1;
    } else if (strcmp(call->method, "requestSensor") == 0) {
        r->has_value = 1;
        r->type = 'i';
        r->value = stub_session;
    }
    return r;
}

unsigned dbus_message_get_args(void *msg, struct dbus_error *err, int type, ...)
{
    const struct msg *r = msg;
    va_list ap;
    va_start(ap, type);
    void *out = va_arg(ap, void *);
    const int end = va_arg(ap, int);
    va_end(ap);
    if (!r->is_reply || !r->has_value || stub_bad_reply || r->type != type || end != 0) {
        err->name = "org.freedesktop.DBus.Error.InvalidArgs";
        err->message = "stub: no such value";
        return 0;
    }
    if (type == 'b') {
        const uint32_t v = (uint32_t)r->value;
        memcpy(out, &v, sizeof(v));
    } else {
        const int32_t v = (int32_t)r->value;
        memcpy(out, &v, sizeof(v));
    }
    return 1;
}

void dbus_message_unref(void *msg)
{
    if (msg) {
        stub_live_msgs--;
        free(msg);
    }
}

void dbus_error_init(struct dbus_error *err) { memset(err, 0, sizeof(*err)); }
void dbus_error_free(struct dbus_error *err) { memset(err, 0, sizeof(*err)); }
