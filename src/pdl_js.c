// libpdl's JavaScript bridge: a PDK plugin embedded in a web app's page (a
// "hybrid" app), as webOS ran them. The page's <object
// type="application/x-palm-remote"> starts the plugin through pdk-hybridd,
// which hands it one end of a stream socket as PDL_HYBRID_FD; the page calls
// the functions the plugin registers, and the plugin calls the page's.
//
// What each call does follows webOS 3.0.5's libpdl (see docs/hybrid.md):
//  - handlers registered with PDL_RegisterJSHandler are called at once, on
//    libpdl's own thread, and their reply goes back to the page;
//  - polling handlers (PDL_RegisterPollingJSHandler) are queued, the page gets
//    an empty reply at once, and an SDL_USEREVENT with code PDL_PENDING_JS
//    tells the plugin to run them with PDL_HandleJSCalls;
//  - nothing is registered after PDL_JSRegistrationComplete (PDL_ESTATE), and
//    nothing is called before it: that is when the page is told the plugin is
//    ready, with the names it registered.
//
// Messages (hybrid_wire.h), pdk-hybridd to the plugin:
//   call <id> <function> <arg>...
// and the plugin to pdk-hybridd:
//   ready <function>...                 registration complete
//   reply <id> <0|1 exception> <text>   the answer to a call
//   calljs <function> <arg>...          PDL_CallJS
// When pdk-hybridd goes away (the page has closed), the plugin gets SDL_QUIT.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hybrid_wire.h"

typedef int PDL_Err;
typedef int PDL_bool;
#define PDL_TRUE  1
#define PDL_FALSE 0
#define PDL_NOERROR     0
#define PDL_ECONNECTION 2
#define PDL_INVALIDINPUT 3
#define PDL_UNINIT      5
#define PDL_ESTATE      12
#define PDL_PENDING_JS  0xE120

#define SDL_QUIT_EVENT  12
#define SDL_USER_EVENT  24

#define JS_API __attribute__((visibility("default")))

struct js_handler;

struct PDL_JSParameters {
    int argc;
    char **argv;                    // argc strings: msg + 3
    char **msg;                     // the call message, one allocation (wire_next)
    char *reply;
    int exception;
    const struct js_handler *handler;
};
typedef struct PDL_JSParameters PDL_JSParameters;
typedef PDL_bool (*PDL_JSHandlerFunc)(PDL_JSParameters *params);

struct js_handler {
    char name[256];
    PDL_JSHandlerFunc func;
    int polling;
};

// SDL 1.2's SDL_Event, as much of it as is set here (SDL_UserEvent), padded to
// more than the union's size on any ABI the PDK runs on.
union sdl12_event {
    unsigned char type;
    struct {
        unsigned char type;
        int code;
        void *data1, *data2;
    } user;
    unsigned char pad[64];
};

static struct {
    pthread_once_t once;
    int fd;                         // -1: not a plugin
    pthread_mutex_t lock;           // handlers, queue, the socket's write side
    struct js_handler *handlers;
    size_t nhandlers;
    int complete;
    PDL_JSParameters **queue;       // polling calls not yet handled
    size_t nqueue, capqueue;
    int pending_event;              // a PDL_PENDING_JS event is in SDL's queue
    pthread_t reader;
} js = { PTHREAD_ONCE_INIT, -1, PTHREAD_MUTEX_INITIALIZER, NULL, 0, 0, NULL, 0, 0, 0, 0 };

static int js_debug(void)
{
    static int v = -1;
    if (v < 0)
        v = getenv("PDL_DEBUG") ? 1 : 0;
    return v;
}
#define JSDBG(...) do { if (js_debug()) { \
    fprintf(stderr, "[libpdl-js] " __VA_ARGS__); fputc('\n', stderr); } } while (0)

static void js_seterr(const char *msg)
{
    int (*seterr)(const char *, ...) = (int (*)(const char *, ...))dlsym(RTLD_DEFAULT, "SDL_SetError");
    if (seterr)
        seterr("%s", msg);
}

static void push_event(unsigned char type, int code)
{
    // SDL_PushEvent(SDL_Event *), called as taking void *: SDL's header is
    // the title's, not included here, and the pointer passed is the same
    int (*push)(void *) = (int (*)(void *))dlsym(RTLD_DEFAULT, "SDL_PushEvent");
    if (!push)
        return;
    union sdl12_event e;
    memset(&e, 0, sizeof(e));
    e.user.type = type;
    e.user.code = code;
    push(&e);
}

// PDL_HYBRID_FD: a whole decimal number naming an open stream socket.
static void js_init(void)
{
    const char *s = getenv("PDL_HYBRID_FD");
    if (!s || !*s)
        return;
    char *end = NULL;
    errno = 0;
    const long v = strtol(s, &end, 10);
    if (errno || !end || *end || v < 0 || v > 65535)
        return;
    struct stat st;
    if (fstat((int)v, &st) != 0 || !S_ISSOCK(st.st_mode))
        return;
    const int fl = fcntl((int)v, F_GETFD);
    if (fl < 0 || fcntl((int)v, F_SETFD, fl | FD_CLOEXEC) != 0)
        return;                     // what the plugin starts does not inherit it
    js.fd = (int)v;
    JSDBG("plugin, bridge on fd %d", js.fd);
}

static int is_plugin(void)
{
    pthread_once(&js.once, js_init);
    return js.fd >= 0;
}

// Send under the lock: replies come from the reader thread, PDL_CallJS from any.
static int js_send(const char *const *v, size_t n)
{
    pthread_mutex_lock(&js.lock);
    const int r = js.fd >= 0 ? wire_send(js.fd, v, n) : -1;
    pthread_mutex_unlock(&js.lock);
    return r;
}

static void send_reply(const char *id, int exception, const char *text)
{
    const char *m[4] = { "reply", id, exception ? "1" : "0", text ? text : "" };
    if (js_send(m, 4) != 0 && errno == EINVAL) {
        // too large for a message: the page gets an exception, not a hang
        const char *e[4] = { "reply", id, "1", "PDK plugin reply too large" };
        js_send(e, 4);
    }
}

static const struct js_handler *find_handler(const char *name)
{
    for (size_t i = 0; i < js.nhandlers; i++)
        if (strcmp(js.handlers[i].name, name) == 0)
            return &js.handlers[i];
    return NULL;
}

static void free_params(PDL_JSParameters *p)
{
    if (!p)
        return;
    free(p->msg);
    free(p->reply);
    free(p);
}

// v: call <id> <function> <arg>..., taken over by the call.
static void dispatch(char **v, size_t n)
{
    const char *id = v[1];
    const struct js_handler *h = find_handler(v[2]);
    if (!h) {
        JSDBG("call %s: no such function", v[2]);
        send_reply(id, 0, "");      // the original answered as for no reply
        free(v);
        return;
    }
    PDL_JSParameters *p = calloc(1, sizeof(*p));
    char *reply = strdup("");
    if (!p || !reply) {
        send_reply(id, 1, "PDK plugin out of memory");
        free(p);
        free(reply);
        free(v);
        return;
    }
    p->argc = (int)(n - 3);
    p->argv = v + 3;
    p->msg = v;
    p->reply = reply;
    p->handler = h;
    if (h->polling) {
        int push = 0, queued = 0;
        pthread_mutex_lock(&js.lock);
        if (js.nqueue == js.capqueue) {
            const size_t cap = js.capqueue ? js.capqueue * 2 : 8;
            PDL_JSParameters **q = realloc(js.queue, sizeof(*q) * cap);
            if (q) {
                js.queue = q;
                js.capqueue = cap;
            }
        }
        if (js.nqueue < js.capqueue) {
            js.queue[js.nqueue++] = p;
            queued = 1;
            if (!js.pending_event) {
                js.pending_event = 1;
                push = 1;
            }
        }
        pthread_mutex_unlock(&js.lock);
        if (!queued) {
            send_reply(id, 1, "PDK plugin out of memory");
            free_params(p);
            return;
        }
        if (push)
            push_event(SDL_USER_EVENT, PDL_PENDING_JS);
        send_reply(id, 0, "");      // a polling call answers at once
        return;
    }
    JSDBG("call %s (%d args)", h->name, p->argc);
    h->func(p);
    send_reply(id, p->exception, p->reply);
    free_params(p);
}

static void *reader_main(void *arg)
{
    (void)arg;
    struct wire_reader r = { NULL, 0, 0 };
    for (;;) {
        char **v = NULL;
        size_t n = 0;
        const int got = wire_next(&r, &v, &n);
        if (got < 0)
            break;
        if (got == 1) {
            if (n >= 3 && strcmp(v[0], "call") == 0)
                dispatch(v, n);
            else
                free(v);
            continue;
        }
        const int f = wire_fill(js.fd, &r);
        if (f <= 0 && !(f < 0 && errno == EAGAIN))
            break;
    }
    wire_reader_free(&r);
    JSDBG("bridge closed: quitting");
    push_event(SDL_QUIT_EVENT, 0);
    return NULL;
}

static PDL_Err add_handler(const char *name, PDL_JSHandlerFunc f, int polling)
{
    if (!name || !f || strlen(name) >= sizeof(js.handlers[0].name))
        return PDL_INVALIDINPUT;
    pthread_once(&js.once, js_init);
    pthread_mutex_lock(&js.lock);
    if (js.complete) {
        pthread_mutex_unlock(&js.lock);
        js_seterr("JS handlers can not be registered after PDL_JSRegistrationComplete");
        return PDL_ESTATE;
    }
    for (size_t i = 0; i < js.nhandlers; i++) {
        if (strcmp(js.handlers[i].name, name) == 0) {   // registered again: replaced
            js.handlers[i].func = f;
            js.handlers[i].polling = polling;
            pthread_mutex_unlock(&js.lock);
            return PDL_NOERROR;
        }
    }
    struct js_handler *h = realloc(js.handlers, sizeof(*h) * (js.nhandlers + 1));
    if (!h) {
        pthread_mutex_unlock(&js.lock);
        return PDL_INVALIDINPUT;
    }
    js.handlers = h;
    memset(&h[js.nhandlers], 0, sizeof(*h));
    snprintf(h[js.nhandlers].name, sizeof(h[0].name), "%s", name);
    h[js.nhandlers].func = f;
    h[js.nhandlers].polling = polling;
    js.nhandlers++;
    pthread_mutex_unlock(&js.lock);
    return PDL_NOERROR;
}

JS_API PDL_Err PDL_RegisterJSHandler(const char *functionName, PDL_JSHandlerFunc function)
{
    return add_handler(functionName, function, 0);
}

JS_API PDL_Err PDL_RegisterPollingJSHandler(const char *functionName, PDL_JSHandlerFunc function)
{
    return add_handler(functionName, function, 1);
}

JS_API PDL_Err PDL_JSRegistrationComplete(void)
{
    if (!is_plugin()) {
        js_seterr("not running as a plugin");
        return PDL_ECONNECTION;
    }
    pthread_mutex_lock(&js.lock);
    if (js.complete) {
        pthread_mutex_unlock(&js.lock);
        return PDL_NOERROR;
    }
    js.complete = 1;
    const size_t n = js.nhandlers;
    const char **m = malloc(sizeof(char *) * (n + 1));
    if (!m) {
        js.complete = 0;
        pthread_mutex_unlock(&js.lock);
        return PDL_ECONNECTION;
    }
    m[0] = "ready";
    for (size_t i = 0; i < n; i++)
        m[i + 1] = js.handlers[i].name;
    const int sent = wire_send(js.fd, m, n + 1);
    free(m);
    if (sent != 0 || pthread_create(&js.reader, NULL, reader_main, NULL) != 0) {
        js.complete = 0;
        pthread_mutex_unlock(&js.lock);
        js_seterr("the plugin's page is not connected");
        return PDL_ECONNECTION;
    }
    pthread_detach(js.reader);
    pthread_mutex_unlock(&js.lock);
    JSDBG("registration complete, %zu functions", n);
    return PDL_NOERROR;
}

JS_API int PDL_HandleJSCalls(void)
{
    if (!is_plugin())
        return 0;
    pthread_mutex_lock(&js.lock);
    PDL_JSParameters **q = js.queue;
    const size_t n = js.nqueue;
    js.queue = NULL;
    js.nqueue = js.capqueue = 0;
    js.pending_event = 0;
    pthread_mutex_unlock(&js.lock);
    for (size_t i = 0; i < n; i++) {
        PDL_JSParameters *p = q[i];
        p->handler->func(p);
        free_params(p);
    }
    free(q);
    return (int)n;
}

JS_API const char *PDL_GetJSFunctionName(PDL_JSParameters *parms)
{
    if (!parms || !parms->handler) {
        js_seterr("no JS parameters");
        return NULL;
    }
    return parms->handler->name;
}

JS_API PDL_bool PDL_IsPoller(PDL_JSParameters *parms)
{
    return parms && parms->handler && parms->handler->polling ? PDL_TRUE : PDL_FALSE;
}

JS_API int PDL_GetNumJSParams(PDL_JSParameters *parms)
{
    return parms ? parms->argc : 0;
}

JS_API const char *PDL_GetJSParamString(PDL_JSParameters *parms, int paramNum)
{
    if (!parms || paramNum < 0 || paramNum >= parms->argc)
        return "";
    return parms->argv[paramNum];
}

JS_API int PDL_GetJSParamInt(PDL_JSParameters *parms, int paramNum)
{
    if (!parms || paramNum < 0 || paramNum >= parms->argc)
        return 0;
    return (int)strtol(parms->argv[paramNum], NULL, 10);
}

JS_API double PDL_GetJSParamDouble(PDL_JSParameters *parms, int paramNum)
{
    if (!parms || paramNum < 0 || paramNum >= parms->argc)
        return 0.0;
    return strtod(parms->argv[paramNum], NULL);
}

JS_API PDL_Err PDL_JSReply(PDL_JSParameters *parms, const char *reply)
{
    if (!parms || !parms->handler)
        return PDL_INVALIDINPUT;
    if (parms->handler->polling) {
        js_seterr("a polling JS handler can not reply");
        return PDL_ESTATE;
    }
    char *copy = strdup(reply ? reply : "");
    if (!copy)
        return PDL_INVALIDINPUT;
    free(parms->reply);
    parms->reply = copy;
    parms->exception = 0;
    return PDL_NOERROR;
}

JS_API PDL_Err PDL_JSException(PDL_JSParameters *parms, const char *reply)
{
    const PDL_Err e = PDL_JSReply(parms, reply);
    if (e == PDL_NOERROR)
        parms->exception = 1;
    return e;
}

JS_API PDL_Err PDL_CallJS(const char *functionName, const char **params, int numParams)
{
    if (!is_plugin()) {
        js_seterr("not running as a plugin");
        return PDL_ECONNECTION;
    }
    pthread_mutex_lock(&js.lock);
    const int complete = js.complete;
    pthread_mutex_unlock(&js.lock);
    if (!complete) {
        js_seterr("PDL_JSRegistrationComplete has not been called");
        return PDL_UNINIT;
    }
    if (!functionName || numParams < 0 || (numParams > 0 && !params) ||
        (size_t)numParams > WIRE_MAX_STRINGS - 2)
        return PDL_INVALIDINPUT;
    const char **m = malloc(sizeof(char *) * ((size_t)numParams + 2));
    if (!m)
        return PDL_ECONNECTION;
    m[0] = "calljs";
    m[1] = functionName;
    for (int i = 0; i < numParams; i++)
        m[i + 2] = params[i] ? params[i] : "";
    const int sent = js_send(m, (size_t)numParams + 2);
    free(m);
    if (sent != 0) {
        js_seterr("the plugin's page is not connected");
        return PDL_ECONNECTION;
    }
    return PDL_NOERROR;
}

JS_API PDL_bool PDL_IsPlugin(void)
{
    return is_plugin() ? PDL_TRUE : PDL_FALSE;
}
