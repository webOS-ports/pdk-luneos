// pdk-hybridd: runs the PDK plugins of hybrid web apps for their pages.
//
// A webOS hybrid app's page holds an <object type="application/x-palm-remote">
// naming a PDK executable in the app's folder. webOS's browser started that
// executable and let the page call the functions it registered (synchronously:
// node.fn(...) returns the plugin's reply) and the plugin call the page's.
// LuneOS's web runtime has no such object, so the page's side is a script
// (hybrid.js) and the rest is this daemon, on 127.0.0.1:
//
//   POST /start            exe=<path in the app>&param=...&width=..&height=..
//                          -> {"id":"<token>"}: the plugin is started
//   GET  /events?id=<id>   an event stream: {"t":"status","v":"connected"},
//                          {"t":"ready","names":[...]},
//                          {"t":"call","fn":"..","args":[..]} (PDL_CallJS),
//                          {"t":"status","v":"disconnected"}
//   POST /call?id=<id>     fn=<name>&a=<arg>&a=... -> {"r":"<reply>"} or
//                          {"x":"<exception>"}, once the plugin has answered
//   POST /stop?id=<id>     the plugin is stopped
//
// Bodies are application/x-www-form-urlencoded, sent as text/plain so the page
// needs no CORS preflight. Which app is asking is read from the Referer, which
// a page can not set: a web app's pages are file://<appId>-webos/. A plugin is
// only started from that app's own folder, for an app whose appinfo.json says
// "plug-ins": true, and only that app can use the id it was given.
//
// The page keeps the event stream open while it lives, suspended or not. When
// the stream closes and is not opened again within a few seconds, the page is
// gone and so is the plugin. The plugin is run by pdk-run, with one end of a
// socket pair as PDL_HYBRID_FD; libpdl (pdl_js.c) speaks hybrid_wire.h on it.
//
//   pdk-hybridd [--port N] [--pdk-run PATH] [--apps DIR:DIR...] [--log-dir DIR]
//               [--call-timeout S] [--grace S] [--first-grace S]
//
// Under systemd it takes its listening socket from socket activation.

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "hybrid_wire.h"

#define DEFAULT_PORT        47391
#define MAX_CONNS           64
#define MAX_INSTANCES       32
#define MAX_PER_APP         8
#define MAX_HEADER          16384
#define MAX_BODY            WIRE_MAX_MESSAGE
#define MAX_PARAMS          64
// times, in seconds; the tests shorten them
static int call_timeout_s = 60;
static int no_page_grace_s = 5;      // the stream closed: this long to come back
static int first_page_grace_s = 30;  // started: this long to open the stream
#define KILL_GRACE_S        3       // SIGTERM, then SIGKILL
#define FORGET_AFTER_S      30      // a stopped plugin's id is kept this long
#define KEEPALIVE_S         15

static const char *pdk_run = "/opt/pdk/pdk-run";
static const char *app_roots = "/media/cryptofs/apps/usr/palm/applications:"
                               "/media/developer/apps/usr/palm/applications:"
                               "/usr/palm/applications";
static const char *log_dir = "/var/log";

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("pdk-hybridd: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static time_t now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}

// --- growable byte buffers ----------------------------------------------------
struct buf {
    char *p;
    size_t len, cap;
};

static int buf_add(struct buf *b, const void *data, size_t len)
{
    if (len > SIZE_MAX - b->len - 1)
        return -1;
    if (b->len + len + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        while (cap < b->len + len + 1) {
            if (cap > SIZE_MAX / 2)
                return -1;
            cap *= 2;
        }
        char *n = realloc(b->p, cap);
        if (!n)
            return -1;
        b->p = n;
        b->cap = cap;
    }
    memcpy(b->p + b->len, data, len);
    b->len += len;
    b->p[b->len] = '\0';
    return 0;
}

static int buf_str(struct buf *b, const char *s)
{
    return buf_add(b, s, strlen(s));
}

static int buf_printf(struct buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int buf_printf(struct buf *b, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(tmp))
        return -1;
    return buf_add(b, tmp, (size_t)n);
}

static void buf_free(struct buf *b)
{
    free(b->p);
    b->p = NULL;
    b->len = b->cap = 0;
}

// A JSON string literal for s. Bytes that are not UTF-8 become U+FFFD: a
// plugin's strings are C strings, and a page can only take Unicode.
static int json_str(struct buf *b, const char *s)
{
    if (buf_add(b, "\"", 1))
        return -1;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        const unsigned char c = *p;
        if (c == '"' || c == '\\') {
            const char e[2] = { '\\', (char)c };
            if (buf_add(b, e, 2)) return -1;
            p++;
        } else if (c < 0x20) {
            if (buf_printf(b, "\\u%04x", c)) return -1;
            p++;
        } else if (c < 0x80) {
            if (buf_add(b, p, 1)) return -1;
            p++;
        } else {
            // the length and validity of a UTF-8 sequence
            size_t n = 0;
            uint32_t cp = 0;
            if (c >= 0xc2 && c <= 0xdf) { n = 2; cp = c & 0x1fu; }
            else if (c >= 0xe0 && c <= 0xef) { n = 3; cp = c & 0x0fu; }
            else if (c >= 0xf0 && c <= 0xf4) { n = 4; cp = c & 0x07u; }
            size_t i = 1;
            for (; n && i < n; i++) {
                if ((p[i] & 0xc0u) != 0x80u)
                    break;
                cp = (cp << 6) | (p[i] & 0x3fu);
            }
            const int ok = n && i == n && !(n == 3 && cp < 0x800) && !(n == 4 && (cp < 0x10000 || cp > 0x10ffff)) &&
                           !(cp >= 0xd800 && cp <= 0xdfff);
            if (ok) {
                if (buf_add(b, p, n)) return -1;
                p += n;
            } else {
                if (buf_str(b, "\xef\xbf\xbd")) return -1;
                p++;
            }
        }
    }
    return buf_add(b, "\"", 1);
}

// --- forms ----------------------------------------------------------------------
static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decode one x-www-form-urlencoded component in place. A %00 ends the string,
// as a C string the plugin would have been given ends there. -1 on a bad %.
static int url_decode(char *s)
{
    char *o = s;
    int cut = 0;
    for (char *i = s; *i; i++) {
        char c = *i;
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            const int h = hexval((unsigned char)i[1]), l = h < 0 ? -1 : hexval((unsigned char)i[2]);
            if (h < 0 || l < 0)
                return -1;
            c = (char)(h * 16 + l);
            i += 2;
        }
        if (c == '\0')
            cut = 1;
        if (!cut)
            *o++ = c;
    }
    *o = '\0';
    return 0;
}

struct form {
    char *key[MAX_PARAMS + 8];
    char *val[MAX_PARAMS + 8];
    size_t n;
};

// Split body (changed in place) into key/value pairs. -1 when malformed or
// too many.
static int form_parse(char *body, struct form *f)
{
    f->n = 0;
    if (!*body)
        return 0;
    for (char *save = NULL, *part = strtok_r(body, "&", &save); part; part = strtok_r(NULL, "&", &save)) {
        if (f->n >= sizeof(f->key) / sizeof(f->key[0]))
            return -1;
        char *eq = strchr(part, '=');
        if (eq)
            *eq++ = '\0';
        if (url_decode(part) || (eq && url_decode(eq)))
            return -1;
        f->key[f->n] = part;
        f->val[f->n] = eq ? eq : part + strlen(part);
        f->n++;
    }
    return 0;
}

static const char *form_get(const struct form *f, const char *key)
{
    for (size_t i = 0; i < f->n; i++)
        if (strcmp(f->key[i], key) == 0)
            return f->val[i];
    return NULL;
}

// --- connections and plugins --------------------------------------------------------
enum conn_state { C_READ, C_WRITE, C_WAIT, C_SSE };

struct inst;

struct conn {
    int fd;
    enum conn_state state;
    struct buf in, out;
    size_t out_off;
    int close_after;                // close once out is written
    struct inst *inst;              // the stream it carries, or the call it waits for
    unsigned call_id;
    time_t deadline;
    time_t last_write;
};

struct inst {
    char id[33];
    char app[256];
    pid_t pid;
    int fd;                         // the plugin's socket; -1 once it has gone
    struct wire_reader rd;
    int ready, gone, stopping;
    struct buf events;              // "data: ...\n\n" not yet sent
    struct conn *sse;
    int had_sse;
    time_t since;                   // started, or the stream closed, or gone
    time_t kill_at;                 // SIGKILL at, 0 not sent SIGTERM yet
    unsigned next_call;
};

static struct conn *conns[MAX_CONNS];
static struct inst *insts[MAX_INSTANCES];
static int listen_fd = -1;

static void conn_close(struct conn *c)
{
    for (size_t i = 0; i < MAX_CONNS; i++) {
        if (conns[i] == c)
            conns[i] = NULL;
    }
    if (c->state == C_SSE && c->inst && c->inst->sse == c) {
        c->inst->sse = NULL;
        c->inst->since = now_s();
    }
    close(c->fd);
    buf_free(&c->in);
    buf_free(&c->out);
    free(c);
}

static void queue_out(struct conn *c, const char *data, size_t len)
{
    if (buf_add(&c->out, data, len))
        c->close_after = 1, c->out.len = c->out_off;   // out of memory: drop it
}

static void http_reply(struct conn *c, int status, const char *reason, const char *json)
{
    struct buf h = { NULL, 0, 0 };
    buf_printf(&h, "HTTP/1.1 %d %s\r\n", status, reason);
    buf_str(&h, "Content-Type: application/json\r\nCache-Control: no-store\r\n"
                "Access-Control-Allow-Origin: *\r\nConnection: close\r\n");
    buf_printf(&h, "Content-Length: %zu\r\n\r\n", strlen(json));
    buf_str(&h, json);
    if (h.p)
        queue_out(c, h.p, h.len);
    buf_free(&h);
    c->state = C_WRITE;
    c->close_after = 1;
}

static void http_error(struct conn *c, int status, const char *reason, const char *msg)
{
    struct buf j = { NULL, 0, 0 };
    buf_str(&j, "{\"error\":");
    json_str(&j, msg);
    buf_str(&j, "}");
    http_reply(c, status, reason, j.p ? j.p : "{}");
    buf_free(&j);
}

static struct inst *find_inst(const char *id)
{
    if (!id || strlen(id) != 32)
        return NULL;
    for (size_t i = 0; i < MAX_INSTANCES; i++)
        if (insts[i] && strcmp(insts[i]->id, id) == 0)
            return insts[i];
    return NULL;
}

// Put an event on the instance's stream, sent now if the page is there.
static void inst_event(struct inst *in, const char *json)
{
    buf_str(&in->events, "data: ");
    buf_str(&in->events, json);
    buf_str(&in->events, "\n\n");
    if (in->sse && in->events.len) {
        queue_out(in->sse, in->events.p, in->events.len);
        in->sse->last_write = now_s();
        in->events.len = 0;
    }
}

static void inst_status(struct inst *in, const char *v)
{
    struct buf j = { NULL, 0, 0 };
    buf_str(&j, "{\"t\":\"status\",\"v\":");
    json_str(&j, v);
    buf_str(&j, "}");
    if (j.p)
        inst_event(in, j.p);
    buf_free(&j);
}

static void fail_waiting(struct inst *in, unsigned call_id, const char *why)
{
    for (size_t i = 0; i < MAX_CONNS; i++) {
        struct conn *c = conns[i];
        if (c && c->state == C_WAIT && c->inst == in && (call_id == 0 || c->call_id == call_id)) {
            struct buf j = { NULL, 0, 0 };
            buf_str(&j, "{\"x\":");
            json_str(&j, why);
            buf_str(&j, "}");
            http_reply(c, 200, "OK", j.p ? j.p : "{}");
            buf_free(&j);
            c->inst = NULL;
        }
    }
}

static void inst_gone(struct inst *in)
{
    if (in->gone)
        return;
    in->gone = 1;
    in->ready = 0;
    in->since = now_s();
    if (in->fd >= 0) {
        close(in->fd);
        in->fd = -1;
    }
    fail_waiting(in, 0, "PDK plugin has gone");
    inst_status(in, "disconnected");
    logf_("%s: plugin %d gone", in->app, (int)in->pid);
}

static void inst_stop(struct inst *in)
{
    if (!in->stopping && in->pid > 0) {
        in->stopping = 1;
        kill(-in->pid, SIGTERM);
        in->kill_at = now_s() + KILL_GRACE_S;
    }
    inst_gone(in);
}

static void inst_free(struct inst *in)
{
    for (size_t i = 0; i < MAX_INSTANCES; i++)
        if (insts[i] == in)
            insts[i] = NULL;
    for (size_t i = 0; i < MAX_CONNS; i++) {
        struct conn *c = conns[i];
        if (c && c->inst == in) {
            if (c->state == C_SSE)
                c->close_after = 1, c->state = C_WRITE;
            c->inst = NULL;
        }
    }
    if (in->fd >= 0)
        close(in->fd);
    wire_reader_free(&in->rd);
    buf_free(&in->events);
    free(in);
}

// A message from a plugin.
static void plugin_message(struct inst *in, char **v, size_t n)
{
    if (n >= 1 && strcmp(v[0], "ready") == 0 && !in->ready) {
        in->ready = 1;
        struct buf j = { NULL, 0, 0 };
        buf_str(&j, "{\"t\":\"ready\",\"names\":[");
        for (size_t i = 1; i < n; i++) {
            if (i > 1) buf_str(&j, ",");
            json_str(&j, v[i]);
        }
        buf_str(&j, "]}");
        if (j.p)
            inst_event(in, j.p);
        buf_free(&j);
    } else if (n == 4 && strcmp(v[0], "reply") == 0) {
        char *end = NULL;
        const unsigned long id = strtoul(v[1], &end, 10);
        for (size_t i = 0; end && !*end && i < MAX_CONNS; i++) {
            struct conn *c = conns[i];
            if (c && c->state == C_WAIT && c->inst == in && c->call_id == id) {
                struct buf j = { NULL, 0, 0 };
                buf_str(&j, strcmp(v[2], "1") == 0 ? "{\"x\":" : "{\"r\":");
                json_str(&j, v[3]);
                buf_str(&j, "}");
                if (j.p)
                    http_reply(c, 200, "OK", j.p);
                else
                    http_error(c, 500, "Internal Server Error", "out of memory");
                buf_free(&j);
                c->inst = NULL;
            }
        }
    } else if (n >= 2 && strcmp(v[0], "calljs") == 0) {
        struct buf j = { NULL, 0, 0 };
        buf_str(&j, "{\"t\":\"call\",\"fn\":");
        json_str(&j, v[1]);
        buf_str(&j, ",\"args\":[");
        for (size_t i = 2; i < n; i++) {
            if (i > 2) buf_str(&j, ",");
            json_str(&j, v[i]);
        }
        buf_str(&j, "]}");
        if (j.p)
            inst_event(in, j.p);
        buf_free(&j);
    }
}

static void plugin_readable(struct inst *in)
{
    const int got = wire_fill(in->fd, &in->rd);
    if (got < 0 && errno == EAGAIN)
        return;
    for (;;) {
        char **v = NULL;
        size_t n = 0;
        const int r = wire_next(&in->rd, &v, &n);
        if (r == 1) {
            plugin_message(in, v, n);
            free(v);
            continue;
        }
        if (r < 0) {
            logf_("%s: malformed message from the plugin", in->app);
            inst_stop(in);
            return;
        }
        break;
    }
    if (got <= 0)
        inst_gone(in);
}

// --- who is asking, and what may be started ------------------------------------
// The app id from a Referer of file://<appId>-webos/..., or NULL.
static int referer_app(const char *ref, char *app, size_t cap)
{
    static const char pre[] = "file://";
    if (!ref || strncmp(ref, pre, sizeof(pre) - 1) != 0)
        return -1;
    const char *s = ref + sizeof(pre) - 1;
    const char *slash = strchr(s, '/');
    if (!slash)
        return -1;
    static const char suf[] = "-webos";
    const size_t len = (size_t)(slash - s);
    if (len <= sizeof(suf) - 1 || strncmp(slash - (sizeof(suf) - 1), suf, sizeof(suf) - 1) != 0)
        return -1;
    const size_t idlen = len - (sizeof(suf) - 1);
    if (idlen >= cap)
        return -1;
    for (size_t i = 0; i < idlen; i++) {
        const unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '.' || c == '-' || c == '_'))
            return -1;
    }
    if (s[0] == '.' || s[0] == '-')
        return -1;
    memcpy(app, s, idlen);
    app[idlen] = '\0';
    return 0;
}

// The app's folder, if the app is installed and declares plug-ins.
static int app_dir(const char *app, char *dir, size_t cap)
{
    char roots[PATH_MAX];
    snprintf(roots, sizeof(roots), "%s", app_roots);
    for (char *save = NULL, *r = strtok_r(roots, ":", &save); r; r = strtok_r(NULL, ":", &save)) {
        char d[PATH_MAX], info[PATH_MAX];
        if (snprintf(d, sizeof(d), "%s/%s", r, app) >= (int)sizeof(d))
            continue;
        if (snprintf(info, sizeof(info), "%s/appinfo.json", d) >= (int)sizeof(info))
            continue;
        FILE *f = fopen(info, "r");
        if (!f)
            continue;
        char text[65536];
        const size_t got = fread(text, 1, sizeof(text) - 1, f);
        fclose(f);
        text[got] = '\0';
        // "plug-ins": true (or "true", as some packages wrote it)
        const char *k = strstr(text, "\"plug-ins\"");
        int yes = 0;
        if (k) {
            k += strlen("\"plug-ins\"");
            while (isspace((unsigned char)*k)) k++;
            if (*k == ':') {
                k++;
                while (isspace((unsigned char)*k)) k++;
                yes = strncmp(k, "true", 4) == 0 || strncmp(k, "\"true\"", 6) == 0;
            }
        }
        if (!yes)
            return -1;
        if (!realpath(d, dir) || strlen(dir) >= cap)
            return -1;
        return 0;
    }
    return -1;
}

// exe, relative to the app's folder, a regular file inside it.
static int exe_ok(const char *dir, const char *exe, char *path, size_t cap)
{
    if (!exe || !*exe || exe[0] == '/' || strlen(exe) >= 1024)
        return -1;
    char p[PATH_MAX], real[PATH_MAX];
    if (snprintf(p, sizeof(p), "%s/%s", dir, exe) >= (int)sizeof(p))
        return -1;
    if (!realpath(p, real))
        return -1;
    const size_t dl = strlen(dir);
    if (strncmp(real, dir, dl) != 0 || real[dl] != '/')
        return -1;
    struct stat st;
    if (stat(real, &st) != 0 || !S_ISREG(st.st_mode) || strlen(real) >= cap)
        return -1;
    snprintf(path, cap, "%s", real);
    return 0;
}

static int new_id(char out[33])
{
    unsigned char r[16];
    size_t got = 0;
    while (got < sizeof(r)) {
        const ssize_t n = getrandom(r + got, sizeof(r) - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        got += (size_t)n;
    }
    for (size_t i = 0; i < sizeof(r); i++)
        snprintf(out + 2 * i, 3, "%02x", r[i]);
    return 0;
}

static void log_name(char *out, size_t cap, const char *app)
{
    snprintf(out, cap, "%s/pdk-hybrid-%s.log", log_dir, app);
}

// Start the plugin: pdk-run <dir> <exe relative to dir> <params...>, in a
// session of its own, with its end of the socket pair as PDL_HYBRID_FD.
static struct inst *spawn(const char *app, const char *dir, const char *exe, const struct form *f)
{
    size_t slot = MAX_INSTANCES, per_app = 0;
    for (size_t i = 0; i < MAX_INSTANCES; i++) {
        if (!insts[i]) {
            if (slot == MAX_INSTANCES) slot = i;
        } else if (strcmp(insts[i]->app, app) == 0 && !insts[i]->gone) {
            per_app++;
        }
    }
    if (slot == MAX_INSTANCES || per_app >= MAX_PER_APP) {
        errno = EAGAIN;
        return NULL;
    }
    struct inst *in = calloc(1, sizeof(*in));
    if (!in)
        return NULL;
    in->fd = -1;
    if (new_id(in->id) != 0) {
        free(in);
        return NULL;
    }
    snprintf(in->app, sizeof(in->app), "%s", app);
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
        free(in);
        return NULL;
    }
    const char *argv[MAX_PARAMS + 4];
    size_t argc = 0;
    argv[argc++] = pdk_run;
    argv[argc++] = dir;
    argv[argc++] = exe;
    for (size_t i = 0; i < f->n && argc < MAX_PARAMS + 3; i++)
        if (strcmp(f->key[i], "param") == 0)
            argv[argc++] = f->val[i];
    argv[argc] = NULL;
    char logpath[PATH_MAX];
    log_name(logpath, sizeof(logpath), app);
    const char *w = form_get(f, "width"), *h = form_get(f, "height");

    const pid_t pid = fork();
    if (pid < 0) {
        close(sv[0]);
        close(sv[1]);
        free(in);
        return NULL;
    }
    if (pid == 0) {
        setsid();
        signal(SIGPIPE, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        const int fl = fcntl(sv[1], F_GETFD);
        if (fl < 0 || fcntl(sv[1], F_SETFD, fl & ~FD_CLOEXEC) != 0)
            _exit(126);
        char fdnum[16];
        snprintf(fdnum, sizeof(fdnum), "%d", sv[1]);
        setenv("PDL_HYBRID_FD", fdnum, 1);
        setenv("PDK_HYBRID", "1", 1);
        // the object's size on the page, for the SDL shim
        if (w && strlen(w) < 8) setenv("PDK_HYBRID_WIDTH", w, 1);
        if (h && strlen(h) < 8) setenv("PDK_HYBRID_HEIGHT", h, 1);
        const int null = open("/dev/null", O_RDONLY | O_CLOEXEC);
        const int log = open(logpath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (null >= 0) dup2(null, 0);
        if (log >= 0) {
            dup2(log, 1);
            dup2(log, 2);
        }
        execv(pdk_run, (char *const *)argv);
        _exit(127);
    }
    close(sv[1]);
    in->fd = sv[0];
    fcntl(in->fd, F_SETFL, fcntl(in->fd, F_GETFL) | O_NONBLOCK);
    in->pid = pid;
    in->since = now_s();
    insts[slot] = in;
    inst_status(in, "connected");
    logf_("%s: started %s as %d", app, exe, (int)pid);
    return in;
}

// --- requests ---------------------------------------------------------------------
struct request {
    char method[8];
    char path[600];
    char query_id[40];
    char referer[512];
    char *body;
};

static void handle_start(struct conn *c, struct request *rq, const char *app)
{
    struct form f;
    if (form_parse(rq->body, &f) != 0) {
        http_error(c, 400, "Bad Request", "malformed form");
        return;
    }
    char dir[PATH_MAX], exe[PATH_MAX];
    if (app_dir(app, dir, sizeof(dir)) != 0) {
        http_error(c, 403, "Forbidden", "not an installed app with plug-ins");
        return;
    }
    const char *e = form_get(&f, "exe");
    if (exe_ok(dir, e, exe, sizeof(exe)) != 0) {
        http_error(c, 404, "Not Found", "no such plugin in the app");
        return;
    }
    struct inst *in = spawn(app, dir, exe + strlen(dir) + 1, &f);
    if (!in) {
        http_error(c, 503, "Service Unavailable", "the plugin could not be started");
        return;
    }
    char json[64];
    snprintf(json, sizeof(json), "{\"id\":\"%s\"}", in->id);
    http_reply(c, 200, "OK", json);
}

static void handle_events(struct conn *c, struct inst *in)
{
    if (in->sse && in->sse != c) {          // a new stream replaces the old one
        struct conn *old = in->sse;
        in->sse = NULL;
        old->inst = NULL;
        old->state = C_WRITE;
        old->close_after = 1;
    }
    static const char head[] = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                               "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n\r\n"
                               "retry: 1000\n\n";
    queue_out(c, head, sizeof(head) - 1);
    c->state = C_SSE;
    c->inst = in;
    c->last_write = now_s();
    in->sse = c;
    in->had_sse = 1;
    if (in->events.len) {
        queue_out(c, in->events.p, in->events.len);
        in->events.len = 0;
    }
}

static void handle_call(struct conn *c, struct request *rq, struct inst *in)
{
    struct form f;
    if (form_parse(rq->body, &f) != 0) {
        http_error(c, 400, "Bad Request", "malformed form");
        return;
    }
    const char *fn = form_get(&f, "fn");
    if (!fn) {
        http_error(c, 400, "Bad Request", "no function");
        return;
    }
    if (!in->ready || in->gone || in->fd < 0) {
        http_reply(c, 200, "OK", in->gone ? "{\"x\":\"PDK plugin has gone\"}" : "{\"x\":\"plugin not ready\"}");
        return;
    }
    const char *m[MAX_PARAMS + 8];
    char idtxt[16];
    const unsigned id = ++in->next_call ? in->next_call : ++in->next_call;
    snprintf(idtxt, sizeof(idtxt), "%u", id);
    size_t n = 0;
    m[n++] = "call";
    m[n++] = idtxt;
    m[n++] = fn;
    for (size_t i = 0; i < f.n && n < sizeof(m) / sizeof(m[0]); i++)
        if (strcmp(f.key[i], "a") == 0)
            m[n++] = f.val[i];
    // the plugin's socket is non-blocking for reading; a call is written whole
    const int fl = fcntl(in->fd, F_GETFL);
    fcntl(in->fd, F_SETFL, fl & ~O_NONBLOCK);
    const int sent = wire_send(in->fd, m, n);
    fcntl(in->fd, F_SETFL, fl);
    if (sent != 0) {
        http_reply(c, 200, "OK", "{\"x\":\"PDK plugin has gone\"}");
        inst_gone(in);
        return;
    }
    c->state = C_WAIT;
    c->inst = in;
    c->call_id = id;
    c->deadline = now_s() + call_timeout_s;
}

// Parse what c has read: 1 handled, 0 need more, -1 bad (closed).
static int handle_request(struct conn *c)
{
    char *end = strstr(c->in.p ? c->in.p : "", "\r\n\r\n");
    if (!end) {
        if (c->in.len > MAX_HEADER) {
            http_error(c, 431, "Request Header Fields Too Large", "headers too large");
            return 1;
        }
        return 0;
    }
    const size_t head_len = (size_t)(end - c->in.p) + 4;
    if (head_len > MAX_HEADER) {
        http_error(c, 431, "Request Header Fields Too Large", "headers too large");
        return 1;
    }
    // the headers are cut up on a copy: the body may not all be here yet, and
    // then this is parsed again when it is
    char head[MAX_HEADER + 1];
    memcpy(head, c->in.p, head_len);
    head[head_len] = '\0';
    char *hend = head + (end - c->in.p);
    struct request rq;
    memset(&rq, 0, sizeof(rq));
    size_t content_length = 0;
    // request line; head ends in "\r\n\r\n", so every line has its end
    char *eol = strstr(head, "\r\n");
    if (!eol) {
        http_error(c, 400, "Bad Request", "bad request line");
        return 1;
    }
    *eol = '\0';
    char target[600];
    if (sscanf(head, "%7s %599s", rq.method, target) != 2) {
        http_error(c, 400, "Bad Request", "bad request line");
        return 1;
    }
    for (char *h = eol + 2; h < hend;) {
        char *e2 = strstr(h, "\r\n");
        if (!e2)
            break;
        *e2 = '\0';
        char *colon = strchr(h, ':');
        if (colon) {
            *colon = '\0';
            char *v = colon + 1;
            while (*v == ' ' || *v == '\t') v++;
            if (strcasecmp(h, "Content-Length") == 0) {
                char *ce = NULL;
                errno = 0;
                const unsigned long long cl = strtoull(v, &ce, 10);
                if (errno || !ce || *ce || cl > MAX_BODY) {
                    http_error(c, 413, "Payload Too Large", "body too large");
                    return 1;
                }
                content_length = (size_t)cl;
            } else if (strcasecmp(h, "Referer") == 0) {
                snprintf(rq.referer, sizeof(rq.referer), "%s", v);
            } else if (strcasecmp(h, "Transfer-Encoding") == 0) {
                http_error(c, 501, "Not Implemented", "chunked bodies are not taken");
                return 1;
            }
        }
        h = e2 + 2;
    }
    if (c->in.len - head_len < content_length)
        return 0;
    rq.body = c->in.p + head_len;
    rq.body[content_length] = '\0';
    // path and ?id=
    char *q = strchr(target, '?');
    if (q) {
        *q++ = '\0';
        for (char *save = NULL, *kv = strtok_r(q, "&", &save); kv; kv = strtok_r(NULL, "&", &save))
            if (strncmp(kv, "id=", 3) == 0)
                snprintf(rq.query_id, sizeof(rq.query_id), "%s", kv + 3);
    }
    snprintf(rq.path, sizeof(rq.path), "%s", target);

    if (strcmp(rq.method, "OPTIONS") == 0) {
        static const char pre[] = "HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\n"
                                  "Access-Control-Allow-Methods: GET, POST\r\n"
                                  "Access-Control-Allow-Headers: content-type\r\n"
                                  "Access-Control-Allow-Private-Network: true\r\n"
                                  "Access-Control-Max-Age: 86400\r\nContent-Length: 0\r\n"
                                  "Connection: close\r\n\r\n";
        queue_out(c, pre, sizeof(pre) - 1);
        c->state = C_WRITE;
        c->close_after = 1;
        return 1;
    }
    char app[256];
    if (referer_app(rq.referer, app, sizeof(app)) != 0) {
        http_error(c, 403, "Forbidden", "not a web app's page");
        return 1;
    }
    if (strcmp(rq.path, "/start") == 0 && strcmp(rq.method, "POST") == 0) {
        handle_start(c, &rq, app);
        return 1;
    }
    struct inst *in = find_inst(rq.query_id);
    if (!in || strcmp(in->app, app) != 0) {
        http_error(c, 404, "Not Found", "no such plugin");
        return 1;
    }
    if (strcmp(rq.path, "/events") == 0 && strcmp(rq.method, "GET") == 0)
        handle_events(c, in);
    else if (strcmp(rq.path, "/call") == 0 && strcmp(rq.method, "POST") == 0)
        handle_call(c, &rq, in);
    else if (strcmp(rq.path, "/stop") == 0 && strcmp(rq.method, "POST") == 0) {
        inst_stop(in);
        http_reply(c, 200, "OK", "{}");
    } else
        http_error(c, 404, "Not Found", "no such request");
    return 1;
}

// --- the loop ----------------------------------------------------------------------
static void accept_conn(void)
{
    for (;;) {
        const int fd = accept4(listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0)
            return;
        size_t slot = MAX_CONNS;
        for (size_t i = 0; i < MAX_CONNS; i++)
            if (!conns[i]) { slot = i; break; }
        struct conn *c = slot < MAX_CONNS ? calloc(1, sizeof(*c)) : NULL;
        if (!c) {
            close(fd);
            continue;
        }
        c->fd = fd;
        c->state = C_READ;
        conns[slot] = c;
    }
}

static void conn_readable(struct conn *c)
{
    char tmp[16384];
    const ssize_t n = read(c->fd, tmp, sizeof(tmp));
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
        return;
    if (n <= 0) {                           // closed: a page gone, a call given up
        conn_close(c);
        return;
    }
    if (c->state != C_READ)                 // nothing more is read once answered
        return;
    if (c->in.len + (size_t)n > MAX_HEADER + MAX_BODY || buf_add(&c->in, tmp, (size_t)n)) {
        conn_close(c);
        return;
    }
    handle_request(c);
}

static void conn_writable(struct conn *c)
{
    while (c->out_off < c->out.len) {
        const ssize_t n = send(c->fd, c->out.p + c->out_off, c->out.len - c->out_off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR)
                return;
            conn_close(c);
            return;
        }
        c->out_off += (size_t)n;
    }
    c->out.len = c->out_off = 0;
    if (c->close_after && c->state != C_SSE)
        conn_close(c);
}

static void timers(void)
{
    const time_t t = now_s();
    for (size_t i = 0; i < MAX_CONNS; i++) {
        struct conn *c = conns[i];
        if (!c)
            continue;
        if (c->state == C_WAIT && t >= c->deadline) {
            http_reply(c, 200, "OK", "{\"x\":\"PDK plugin did not answer\"}");
            c->inst = NULL;
        } else if (c->state == C_SSE && t - c->last_write >= KEEPALIVE_S) {
            queue_out(c, ": k\n\n", 5);
            c->last_write = t;
        }
    }
    for (size_t i = 0; i < MAX_INSTANCES; i++) {
        struct inst *in = insts[i];
        if (!in)
            continue;
        if (!in->gone && !in->sse) {
            const time_t grace = in->had_sse ? no_page_grace_s : first_page_grace_s;
            if (t - in->since >= grace) {
                logf_("%s: its page has gone, stopping plugin %d", in->app, (int)in->pid);
                inst_stop(in);
            }
        }
        if (in->stopping && in->kill_at && t >= in->kill_at && in->pid > 0) {
            kill(-in->pid, SIGKILL);
            in->kill_at = 0;
        }
        if (in->gone && in->pid <= 0 && !in->sse && t - in->since >= FORGET_AFTER_S)
            inst_free(in);
    }
}

static void reap(void)
{
    for (;;) {
        int st = 0;
        const pid_t p = waitpid(-1, &st, WNOHANG);
        if (p <= 0)
            return;
        for (size_t i = 0; i < MAX_INSTANCES; i++) {
            struct inst *in = insts[i];
            if (in && in->pid == p) {
                in->pid = 0;
                in->kill_at = 0;
                inst_gone(in);
            }
        }
    }
}

static volatile sig_atomic_t quit;
static void on_term(int s) { (void)s; quit = 1; }

// A whole decimal number from lo to hi, or -1.
static long whole(const char *s, long lo, long hi)
{
    if (!s || !*s)
        return -1;
    char *end = NULL;
    errno = 0;
    const long v = strtol(s, &end, 10);
    return errno || *end || v < lo || v > hi ? -1 : v;
}

static int open_listener(int port)
{
    const char *lp = getenv("LISTEN_PID"), *lf = getenv("LISTEN_FDS");
    if (whole(lf, 1, 1) == 1 && whole(lp, 1, LONG_MAX) == (long)getpid()) {
        unsetenv("LISTEN_PID");
        unsetenv("LISTEN_FDS");
        unsetenv("LISTEN_FDNAMES");
        const int fd = 3;
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        return fd;
    }
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(fd, 16) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int main(int argc, char **argv)
{
    int port = DEFAULT_PORT;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) port = (int)whole(argv[++i], 1, 65535);
        else if (strcmp(argv[i], "--pdk-run") == 0 && i + 1 < argc) pdk_run = argv[++i];
        else if (strcmp(argv[i], "--apps") == 0 && i + 1 < argc) app_roots = argv[++i];
        else if (strcmp(argv[i], "--log-dir") == 0 && i + 1 < argc) log_dir = argv[++i];
        else if (strcmp(argv[i], "--call-timeout") == 0 && i + 1 < argc) call_timeout_s = (int)whole(argv[++i], 1, 3600);
        else if (strcmp(argv[i], "--grace") == 0 && i + 1 < argc) no_page_grace_s = (int)whole(argv[++i], 1, 3600);
        else if (strcmp(argv[i], "--first-grace") == 0 && i + 1 < argc) first_page_grace_s = (int)whole(argv[++i], 1, 3600);
        else {
            fprintf(stderr, "usage: pdk-hybridd [--port N] [--pdk-run PATH] [--apps DIR:DIR] [--log-dir DIR]\n");
            return 2;
        }
    }
    if (port <= 0 || call_timeout_s <= 0 || no_page_grace_s <= 0 || first_page_grace_s <= 0) {
        fprintf(stderr, "pdk-hybridd: bad port or time\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    listen_fd = open_listener(port);
    if (listen_fd < 0) {
        logf_("can not listen on 127.0.0.1:%d: %s", port, strerror(errno));
        return 1;
    }
    logf_("listening");
    struct pollfd pf[1 + MAX_CONNS + MAX_INSTANCES];
    void *who[1 + MAX_CONNS + MAX_INSTANCES];
    int kind[1 + MAX_CONNS + MAX_INSTANCES];
    while (!quit) {
        nfds_t n = 0;
        pf[n] = (struct pollfd){ listen_fd, POLLIN, 0 };
        who[n] = NULL;
        kind[n++] = 0;
        for (size_t i = 0; i < MAX_CONNS; i++) {
            struct conn *c = conns[i];
            if (!c) continue;
            short ev = POLLIN;
            if (c->out_off < c->out.len) ev |= POLLOUT;
            pf[n] = (struct pollfd){ c->fd, ev, 0 };
            who[n] = c;
            kind[n++] = 1;
        }
        for (size_t i = 0; i < MAX_INSTANCES; i++) {
            struct inst *in = insts[i];
            if (!in || in->fd < 0) continue;
            pf[n] = (struct pollfd){ in->fd, POLLIN, 0 };
            who[n] = in;
            kind[n++] = 2;
        }
        const int r = poll(pf, n, 500);
        if (r < 0 && errno != EINTR)
            break;
        for (nfds_t i = 0; r > 0 && i < n; i++) {
            if (!pf[i].revents)
                continue;
            if (kind[i] == 0) {
                accept_conn();
            } else if (kind[i] == 1) {
                struct conn *c = who[i];
                // still there? an earlier event in this round may have closed it
                int live = 0;
                for (size_t k = 0; k < MAX_CONNS; k++) live |= conns[k] == c;
                if (!live) continue;
                if (pf[i].revents & POLLOUT) {
                    conn_writable(c);
                    live = 0;
                    for (size_t k = 0; k < MAX_CONNS; k++) live |= conns[k] == c;
                    if (!live) continue;
                }
                if (pf[i].revents & (POLLIN | POLLHUP | POLLERR))
                    conn_readable(c);
            } else {
                struct inst *in = who[i];
                int live = 0;
                for (size_t k = 0; k < MAX_INSTANCES; k++) live |= insts[k] == in;
                if (live && in->fd >= 0)
                    plugin_readable(in);
            }
        }
        // replies made this round go out without waiting for the next poll
        for (size_t i = 0; i < MAX_CONNS; i++)
            if (conns[i] && conns[i]->out_off < conns[i]->out.len)
                conn_writable(conns[i]);
        reap();
        timers();
    }
    for (size_t i = 0; i < MAX_INSTANCES; i++)
        if (insts[i] && insts[i]->pid > 0)
            kill(-insts[i]->pid, SIGTERM);
    logf_("stopped");
    return 0;
}
