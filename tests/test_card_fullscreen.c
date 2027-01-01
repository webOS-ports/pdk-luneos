// Host tests for src/card_fullscreen.c: a title's card asked for full screen
// through a wl_webos_shell_surface on SDL2's Wayland connection.
//
// SDL2's and libwayland-client's calls are stood in for here, in the test
// program itself (linked -rdynamic, so the module's dlsym finds them): they
// record every request, so that what would go to the compositor is checked,
// and on which queue.
//
//   make test

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/card_fullscreen.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// ------------------------------------------------------------ libwayland-client

struct wl_interface { const char *name; int version; int method_count; const void *methods;
                      int event_count; const void *events; };
// what the module takes from the library by name
const struct wl_interface wl_registry_interface = { "wl_registry", 1, 0, NULL, 0, NULL };
const struct wl_interface wl_surface_interface = { "wl_surface", 6, 0, NULL, 0, NULL };

enum kind { DISPLAY = 1, WRAPPER, REGISTRY, SHELL, SHELL_SURFACE, QUEUE };
struct fake {
    enum kind kind;
    void *queue;                 // the queue it is on; NULL: the default one
    void *display;
    uint32_t version;
    const void *listener;
    void *listener_data;
    int destroyed;
};
#define MAX_FAKES 64
static struct fake fakes[MAX_FAKES];
static int nfakes;

static struct fake *make(enum kind k, void *queue, void *display, uint32_t version)
{
    if (nfakes >= MAX_FAKES) {
        printf("  out of fakes\n");
        exit(2);
    }
    struct fake *f = &fakes[nfakes++];
    memset(f, 0, sizeof(*f));
    f->kind = k;
    f->queue = queue;
    f->display = display;
    f->version = version;
    return f;
}

static struct fake display_a = { DISPLAY, NULL, NULL, 1, NULL, NULL, 0 };
static struct fake display_b = { DISPLAY, NULL, NULL, 1, NULL, NULL, 0 };
static char surface_1, surface_2, surface_3;

// the globals a roundtrip announces
static int with_shell = 1;
static uint32_t shell_version_offered = 2;

// what reached the compositor
static int roundtrips, roundtrip_on_default, binds, bound_version;
static char bound_name[64];
static int shell_surfaces, properties, flushes, dispatches_on_default, dispatches;
static void *shell_surface_for;
static char prop_name[64], prop_value[64];
static int shell_surface_on_default_queue;
static int queues_made, queues_destroyed;

typedef void (*global_fn)(void *, void *, uint32_t, const char *, uint32_t);

void *wl_proxy_marshal_flags(void *proxy, uint32_t opcode, const struct wl_interface *iface,
                             uint32_t version, uint32_t flags, ...);
void *wl_proxy_marshal_flags(void *proxy, uint32_t opcode, const struct wl_interface *iface,
                             uint32_t version, uint32_t flags, ...)
{
    (void)flags;
    struct fake *p = proxy;
    va_list ap;
    va_start(ap, flags);
    void *made = NULL;
    if ((p->kind == WRAPPER || p->kind == DISPLAY) && opcode == 1) {          // get_registry
        made = make(REGISTRY, p->queue, p->display ? p->display : p, version);
    } else if (p->kind == REGISTRY && opcode == 0) {                         // bind
        uint32_t name = va_arg(ap, uint32_t);
        const char *ifname = va_arg(ap, const char *);
        uint32_t v = va_arg(ap, uint32_t);
        (void)name;
        binds++;
        bound_version = (int)v;
        snprintf(bound_name, sizeof(bound_name), "%s", ifname);
        CHECK(iface && strcmp(iface->name, "wl_webos_shell") == 0);
        made = make(SHELL, p->queue, p->display, v);
    } else if (p->kind == SHELL && opcode == 1) {                            // get_shell_surface
        (void)va_arg(ap, void *);                                            // new_id
        shell_surface_for = va_arg(ap, void *);
        shell_surfaces++;
        CHECK(iface && strcmp(iface->name, "wl_webos_shell_surface") == 0);
        if (!p->queue)
            shell_surface_on_default_queue++;
        made = make(SHELL_SURFACE, p->queue, p->display, version);
    } else if (p->kind == SHELL_SURFACE && opcode == 2) {                    // set_property
        const char *n = va_arg(ap, const char *), *v = va_arg(ap, const char *);
        snprintf(prop_name, sizeof(prop_name), "%s", n);
        snprintf(prop_value, sizeof(prop_value), "%s", v);
        properties++;
    } else {
        printf("  unexpected request %u on a proxy of kind %d\n", opcode, p->kind);
        failures++;
    }
    va_end(ap);
    return made;
}

int wl_proxy_add_listener(void *proxy, void (**impl)(void), void *data);
int wl_proxy_add_listener(void *proxy, void (**impl)(void), void *data)
{
    ((struct fake *)proxy)->listener = impl;
    ((struct fake *)proxy)->listener_data = data;
    return 0;
}

void *wl_proxy_create_wrapper(void *proxy);
void *wl_proxy_create_wrapper(void *proxy)
{
    return make(WRAPPER, NULL, proxy, 1);
}

void wl_proxy_wrapper_destroy(void *wrapper);
void wl_proxy_wrapper_destroy(void *wrapper)
{
    ((struct fake *)wrapper)->destroyed = 1;
}

void wl_proxy_set_queue(void *proxy, void *queue);
void wl_proxy_set_queue(void *proxy, void *queue)
{
    ((struct fake *)proxy)->queue = queue;
}

void wl_proxy_destroy(void *proxy);
void wl_proxy_destroy(void *proxy)
{
    ((struct fake *)proxy)->destroyed = 1;
}

uint32_t wl_proxy_get_version(void *proxy);
uint32_t wl_proxy_get_version(void *proxy)
{
    return ((struct fake *)proxy)->version;
}

void *wl_display_create_queue(void *display);
void *wl_display_create_queue(void *display)
{
    queues_made++;
    return make(QUEUE, NULL, display, 0);
}

void wl_event_queue_destroy(void *queue);
void wl_event_queue_destroy(void *queue)
{
    queues_destroyed++;
    ((struct fake *)queue)->destroyed = 1;
}

// A roundtrip on a queue: every registry on that queue hears the globals.
int wl_display_roundtrip_queue(void *display, void *queue);
int wl_display_roundtrip_queue(void *display, void *queue)
{
    roundtrips++;
    if (!queue)
        roundtrip_on_default++;
    const int n = nfakes;
    for (int i = 0; i < n; i++) {
        struct fake *f = &fakes[i];
        if (f->kind != REGISTRY || f->destroyed || f->queue != queue || f->display != display || !f->listener)
            continue;
        global_fn global;
        memcpy(&global, f->listener, sizeof(global));
        global(NULL, f, 1, "wl_compositor", 5);
        if (with_shell)
            global(NULL, f, 7, "wl_webos_shell", shell_version_offered);
        global(NULL, f, 9, "xdg_wm_base", 4);
    }
    return 0;
}

// Sizes the compositor sends a shell surface, delivered at the next dispatch
// of its queue, as libwayland does.
typedef void (*size_fn)(void *, void *, int32_t, int32_t);
static struct fake *size_to;
static int32_t size_w, size_h;

static void send_size(void *shell_surface, int32_t w, int32_t h)
{
    size_to = shell_surface;
    size_w = w;
    size_h = h;
}

// And its close, the fourth event.
static struct fake *close_to;
static int quits, other_events, poll_from_push, video_quit_from_push;

int SDL_PushEvent(void *event);
int SDL_PushEvent(void *event)
{
    uint32_t type;
    memcpy(&type, event, sizeof(type));
    if (type == 0x100)
        quits++;
    else
        other_events++;
    if (poll_from_push) {           // an event filter that takes events, or draws
        card_fullscreen_poll();
        card_fullscreen_presented();
    }
    if (video_quit_from_push)       // or one that quits SDL at the SDL_QUIT
        card_fullscreen_video_quit();
    return 1;
}

int wl_display_dispatch_queue_pending(void *display, void *queue);
int wl_display_dispatch_queue_pending(void *display, void *queue)
{
    (void)display;
    dispatches++;
    if (!queue)
        dispatches_on_default++;
    if (size_to && size_to->queue == queue && !size_to->destroyed && size_to->listener) {
        size_fn f;
        // the third event: state_changed, position_changed, client_size_changed
        memcpy(&f, (const char *)size_to->listener + 2 * sizeof(void (*)(void)), sizeof(f));
        f(size_to->listener_data, size_to, size_w, size_h);
        size_to = NULL;
    }
    if (close_to && close_to->queue == queue && !close_to->destroyed && close_to->listener) {
        void (*f)(void *, void *);
        memcpy(&f, (const char *)close_to->listener + 3 * sizeof(void (*)(void)), sizeof(f));
        f(close_to->listener_data, close_to);
        close_to = NULL;
    }
    return 0;
}

int wl_display_flush(void *display);
int wl_display_flush(void *display)
{
    (void)display;
    flushes++;
    return 0;
}

// --------------------------------------------------------------------- SDL2

struct wminfo {
    uint8_t major, minor, patch;
    int subsystem;
    union {
        struct { void *display, *surface; } wl;
        uint8_t dummy[64];
    } info;
};

#define WINDOWS 4
static void *window_display[WINDOWS + 1];   // by id; NULL: no such window
static void *window_surface[WINDOWS + 1];
static int window_subsystem[WINDOWS + 1];
static int asked_version_ok = 1;
static char window_handle[WINDOWS + 1];

void *SDL_GetWindowFromID(uint32_t id);
void *SDL_GetWindowFromID(uint32_t id)
{
    return (id >= 1 && id <= WINDOWS && window_surface[id]) ? &window_handle[id] : NULL;
}

int SDL_GetWindowWMInfo(void *window, struct wminfo *info);
int SDL_GetWindowWMInfo(void *window, struct wminfo *info)
{
    const int id = (int)((char *)window - window_handle);
    // SDL2 fills Wayland's fields only for 2.0.15 and later
    if (info->major != 2 || (info->minor == 0 && info->patch < 15)) {
        asked_version_ok = 0;
        return 0;
    }
    info->subsystem = window_subsystem[id];
    info->info.wl.display = window_display[id];
    info->info.wl.surface = window_surface[id];
    return 1;
}

static int resizes;
static int resized_id, resized_w, resized_h;
// SDL2's window: a fullscreen one only notes a new size (SDL_SetWindowSize)
static int have_w, have_h, stubborn;
static uint32_t window_flags;
static int unfullscreens;

void SDL_SetWindowSize(void *window, int w, int h);
void SDL_SetWindowSize(void *window, int w, int h)
{
    resizes++;
    resized_id = (int)((char *)window - window_handle);
    resized_w = w;
    resized_h = h;
    if (!(window_flags & 1) && !stubborn) {
        have_w = w;
        have_h = h;
    }
}

void SDL_GetWindowSize(void *window, int *w, int *h);
void SDL_GetWindowSize(void *window, int *w, int *h)
{
    (void)window;
    *w = have_w;
    *h = have_h;
}

uint32_t SDL_GetWindowFlags(void *window);
uint32_t SDL_GetWindowFlags(void *window)
{
    (void)window;
    return window_flags;
}

int SDL_SetWindowFullscreen(void *window, uint32_t flags);
int SDL_SetWindowFullscreen(void *window, uint32_t flags)
{
    (void)window;
    CHECK(flags == 0);
    unfullscreens++;
    window_flags &= ~0x1001u;
    return 0;
}

// the shell surface made last
static void *last_shell_surface(void)
{
    for (int i = nfakes - 1; i >= 0; i--)
        if (fakes[i].kind == SHELL_SURFACE)
            return &fakes[i];
    return NULL;
}

static void open_window(int id, void *display, void *surface)
{
    window_display[id] = display;
    window_surface[id] = surface;
    window_subsystem[id] = 6;   // SDL_SYSWM_WAYLAND
}

static void close_windows(void)
{
    for (int i = 0; i <= WINDOWS; i++) {
        window_display[i] = window_surface[i] = NULL;
        window_subsystem[i] = 0;
    }
}

// ---------------------------------------------------------------------- tests

static void test_asks_once(void)
{
    open_window(1, &display_a, &surface_1);
    card_fullscreen_presented();            // no mode-set yet: nothing
    CHECK(shell_surfaces == 0 && roundtrips == 0);

    card_fullscreen_mode_set();
    card_fullscreen_presented();
    CHECK(roundtrips == 1 && roundtrip_on_default == 0);   // on a queue of its own
    CHECK(binds == 1 && strcmp(bound_name, "wl_webos_shell") == 0);
    CHECK(bound_version == 1);              // version 1 though 2 is offered
    CHECK(shell_surfaces == 1 && shell_surface_for == &surface_1);
    CHECK(shell_surface_on_default_queue == 0);
    CHECK(properties == 1);
    CHECK(strcmp(prop_name, "LuneOS_fullscreen") == 0 && strcmp(prop_value, "true") == 0);
    CHECK(flushes == 1);
    CHECK(card_fullscreen_asked() == 1);
    CHECK(asked_version_ok);

    // more presents: nothing more goes out; what came for its proxies is let
    // go, on its own queue only
    for (int i = 0; i < 10; i++)
        card_fullscreen_presented();
    CHECK(shell_surfaces == 1 && properties == 1 && roundtrips == 1);
    CHECK(dispatches >= 10 && dispatches_on_default == 0);

    // a mode-set that keeps the window: it was asked already
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    CHECK(shell_surfaces == 1 && roundtrips == 1 && binds == 1);
}

static void test_new_window(void)
{
    // a mode-set makes a new window (SDL2 recreates it): that one is asked
    close_windows();
    open_window(2, &display_a, &surface_2);
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    CHECK(shell_surfaces == 2 && shell_surface_for == &surface_2 && properties == 2);
    CHECK(roundtrips == 1 && binds == 1);   // the shell is bound already
    CHECK(card_fullscreen_asked() == 2);
}

static void test_window_comes_later(void)
{
    // the mode's window is not there at the first presents
    close_windows();
    card_fullscreen_mode_set();
    for (int i = 0; i < 5; i++)
        card_fullscreen_presented();
    CHECK(shell_surfaces == 2);
    open_window(1, &display_a, &surface_3);
    card_fullscreen_presented();
    CHECK(shell_surfaces == 3 && shell_surface_for == &surface_3);
}

static void test_not_wayland(void)
{
    close_windows();
    static char x_surface;
    open_window(1, &display_a, &x_surface);
    window_subsystem[1] = 2;    // SDL_SYSWM_X11
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    CHECK(shell_surfaces == 3);
}

static void test_gives_up(void)
{
    // no window at all: it stops looking after a while
    close_windows();
    card_fullscreen_mode_set();
    for (int i = 0; i < 200; i++)
        card_fullscreen_presented();
    static char late;
    open_window(1, &display_a, &late);
    card_fullscreen_presented();
    CHECK(shell_surfaces == 3);
}

static void test_turned_off(void)
{
    close_windows();
    static char s4, s5;
    open_window(1, &display_a, &s4);
    setenv("PDK_NO_FULLSCREEN", "1", 1);
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    CHECK(shell_surfaces == 3);
    setenv("PDK_NO_FULLSCREEN", "0", 1);    // "0" is not off
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    CHECK(shell_surfaces == 4 && shell_surface_for == &s4);
    unsetenv("PDK_NO_FULLSCREEN");
    setenv("PDK_NO_FULLSCREEN", "", 1);     // nor is empty
    close_windows();
    open_window(1, &display_a, &s5);
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    CHECK(shell_surfaces == 5);
    unsetenv("PDK_NO_FULLSCREEN");
}

static void test_no_shell(void)
{
    // another display, whose compositor has no wl_webos_shell: one roundtrip,
    // nothing asked, the first display's queue let go
    close_windows();
    with_shell = 0;
    static char s6;
    open_window(1, &display_b, &s6);
    const int rt = roundtrips, made = queues_made;
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    CHECK(roundtrips == rt + 1 && queues_made == made + 1);
    CHECK(queues_destroyed >= 1);
    CHECK(shell_surfaces == 6 && properties == 6);
    // and it does not ask that compositor again
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    CHECK(roundtrips == rt + 1 && shell_surfaces == 6);
    with_shell = 1;
}

// The full screen card's size comes through the shell surface, and is handed
// to the window on that surface; not to a window that is gone or on another
// surface, and a size that makes no sense is left.
static void test_size_handed_on(void)
{
    close_windows();
    static char s7, s8;
    open_window(3, &display_a, &s7);
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    struct fake *ss = last_shell_surface();
    CHECK(ss && shell_surface_for == &s7 && ss->listener != NULL);
    CHECK(resizes == 0);
    send_size(ss, 720, 720);
    card_fullscreen_presented();
    CHECK(resizes == 1 && resized_id == 3 && resized_w == 720 && resized_h == 720);
    card_fullscreen_presented();            // once only
    CHECK(resizes == 1);
    send_size(ss, 0, 720);                  // nonsense
    card_fullscreen_presented();
    send_size(ss, 720, -1);
    card_fullscreen_presented();
    CHECK(resizes == 1);
    // the window id now has another surface: not that one
    send_size(ss, 720, 544);
    window_surface[3] = &s8;
    card_fullscreen_presented();
    CHECK(resizes == 1);
    // the window is gone
    window_surface[3] = &s7;
    send_size(ss, 720, 544);
    close_windows();
    card_fullscreen_presented();
    CHECK(resizes == 1);
    // and back
    open_window(3, &display_a, &s7);
    send_size(ss, 720, 544);
    card_fullscreen_presented();
    CHECK(resizes == 2 && resized_w == 720 && resized_h == 544);
}

// luna-surfacemanager's configure makes SDL2 flag the window fullscreen, and
// SDL2 then only notes a size: the flag goes first. A configure that comes
// later with the old size is put right at the next present. A window whose mode
// was asked for full screen keeps its flag, and one that never takes the size
// is not given it for ever.
static void test_fullscreen_window(void)
{
    close_windows();
    static char s9;
    open_window(4, &display_a, &s9);
    card_fullscreen_mode_set();
    card_fullscreen_windowed(1);
    card_fullscreen_presented();
    struct fake *ss = last_shell_surface();
    window_flags = 0x1001;                  // SDL_WINDOW_FULLSCREEN_DESKTOP
    have_w = 1080;
    have_h = 2018;
    send_size(ss, 1080, 2400);
    int before = resizes;
    card_fullscreen_presented();
    CHECK(unfullscreens == 1 && have_w == 1080 && have_h == 2400);
    CHECK(resizes == before + 1);
    for (int i = 0; i < 100; i++)
        card_fullscreen_presented();
    CHECK(resizes == before + 1 && unfullscreens == 1);

    window_flags = 0x1001;                  // the card is activated
    have_h = 2018;
    card_fullscreen_presented();
    CHECK(unfullscreens == 2 && have_h == 2400 && resizes == before + 2);

    for (int i = 0; i < 40; i++) {          // and again and again
        window_flags = 0x1001;
        have_h = 2018;
        card_fullscreen_presented();
        CHECK(have_h == 2400);
        card_fullscreen_presented();
    }
    have_w = 912;                           // only the width is off
    card_fullscreen_presented();
    CHECK(have_w == 1080 && have_h == 2400);
    CHECK(unfullscreens == 42);             // not for a window without the flag

    card_fullscreen_windowed(0);            // SDL_FULLSCREEN asked for
    window_flags = 0x1001;
    send_size(ss, 2400, 1080);
    before = resizes;
    for (int i = 0; i < 200; i++)
        card_fullscreen_presented();
    CHECK(unfullscreens == 42 && window_flags == 0x1001);
    CHECK(resizes > before && resizes <= before + 30);

    card_fullscreen_windowed(1);            // a window that takes no size
    window_flags = 0;
    stubborn = 1;
    send_size(ss, 1080, 2400);
    have_h = 2018;
    before = resizes;
    for (int i = 0; i < 200; i++)
        card_fullscreen_presented();
    CHECK(resizes > before && resizes <= before + 30);
    stubborn = 0;
}

// The card is thrown away while the title presents nothing: it hears of it when
// it next takes its events, once.
static void test_closed(void)
{
    close_windows();
    static char s10;
    open_window(1, &display_a, &s10);
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    struct fake *ss = last_shell_surface();
    CHECK(shell_surface_for == &s10 && quits == 0);
    card_fullscreen_poll();
    CHECK(quits == 0);
    close_to = ss;
    card_fullscreen_poll();
    CHECK(quits == 1);
    card_fullscreen_poll();
    card_fullscreen_presented();
    CHECK(quits == 1);
    close_to = ss;                          // or at a present, whichever is first
    card_fullscreen_presented();
    CHECK(quits == 2);
    poll_from_push = 1;                     // called again from the push
    close_to = ss;
    card_fullscreen_poll();
    CHECK(quits == 3);
    poll_from_push = 0;
    CHECK(other_events == 0 && dispatches_on_default == 0);
}

// The card turned with the tablet while the title waits for input.
static void test_size_while_waiting(void)
{
    struct fake *ss = last_shell_surface();
    window_flags = 0;
    send_size(ss, 2048, 1536);
    const int before = resizes;
    card_fullscreen_poll();
    CHECK(resizes == before + 1 && resized_w == 2048 && resized_h == 1536);
    card_fullscreen_poll();
    CHECK(resizes == before + 1);
}

// A window that takes no size, in a title that takes many events between two
// presents: the tries are for presents, and are not used up by the events.
static void test_tries_are_for_presents(void)
{
    struct fake *ss = last_shell_surface();
    window_flags = 0;
    stubborn = 1;
    have_w = 720;
    have_h = 544;
    send_size(ss, 720, 720);
    int before = resizes;
    for (int i = 0; i < 200; i++)
        card_fullscreen_poll();
    CHECK(resizes == before + 1);           // handed on once, when it came
    for (int i = 0; i < 5; i++) {
        card_fullscreen_presented();
        for (int j = 0; j < 50; j++)
            card_fullscreen_poll();
    }
    CHECK(resizes == before + 6);           // and once more at each present
    stubborn = 0;
    card_fullscreen_presented();
    CHECK(have_w == 720 && have_h == 720);
    before = resizes;
    for (int i = 0; i < 50; i++) {
        card_fullscreen_poll();
        card_fullscreen_presented();
    }
    CHECK(resizes == before);
}

static int destroyed_fakes(void)
{
    int n = 0;
    for (int i = 0; i < nfakes; i++)
        n += fakes[i].destroyed;
    return n;
}

// The title quits SDL's video: what was made on that connection goes while it
// is open, and nothing is looked at on it afterwards. A mode set later starts
// afresh, on the connection of then.
static void test_video_quit(void)
{
    struct fake *ss = last_shell_surface();
    struct fake *queue = ss->queue;
    CHECK(queue && !ss->destroyed && !queue->destroyed);
    const int asked = card_fullscreen_asked();
    card_fullscreen_video_quit();
    CHECK(ss->destroyed && queue->destroyed);
    close_windows();
    int before = dispatches;
    const int gone = destroyed_fakes();
    close_to = ss;                          // nothing hears it any more
    for (int i = 0; i < 5; i++) {
        card_fullscreen_poll();
        card_fullscreen_presented();
    }
    card_fullscreen_video_quit();           // SDL_Quit after SDL_QuitSubSystem
    CHECK(dispatches == before && destroyed_fakes() == gone && quits == 3);
    close_to = NULL;

    static char s11, s12;                   // video again, on a new connection
    const int trips = roundtrips, made = queues_made;
    open_window(1, &display_b, &s11);
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    struct fake *ss2 = last_shell_surface();
    CHECK(ss2 != ss && shell_surface_for == &s11 && ss2->display == &display_b);
    CHECK(roundtrips == trips + 1 && queues_made == made + 1);
    CHECK(card_fullscreen_asked() == asked + 1);

    // quit from inside, by a filter that is given the SDL_QUIT: the connection
    // may be closed by the time we are back, so no call is made on it
    struct fake *queue2 = ss2->queue;
    video_quit_from_push = 1;
    close_to = ss2;
    before = dispatches;
    const int gone2 = destroyed_fakes();
    card_fullscreen_poll();
    video_quit_from_push = 0;
    CHECK(quits == 4 && dispatches == before + 1);
    close_windows();
    close_to = ss2;
    for (int i = 0; i < 5; i++) {
        card_fullscreen_poll();
        card_fullscreen_presented();
    }
    CHECK(dispatches == before + 1 && quits == 4);
    CHECK(destroyed_fakes() == gone2 && !ss2->destroyed && !queue2->destroyed);
    close_to = NULL;

    open_window(2, &display_a, &s12);       // and video once more
    card_fullscreen_mode_set();
    card_fullscreen_presented();
    CHECK(shell_surface_for == &s12 && card_fullscreen_asked() == asked + 2);
    CHECK(last_shell_surface() != ss2 && dispatches_on_default == 0);

    card_fullscreen_mode_set();             // quit with a mode-set pending
    card_fullscreen_video_quit();
    close_windows();
    const int surfaces = shell_surfaces;
    static char s13;
    open_window(3, &display_b, &s13);       // a window nobody set a mode for
    card_fullscreen_presented();
    CHECK(shell_surfaces == surfaces);
    close_windows();
}

int main(void)
{
    card_fullscreen_poll();                 // before any window: nothing
    card_fullscreen_video_quit();
    CHECK(dispatches == 0);
    test_asks_once();
    test_new_window();
    test_window_comes_later();
    test_not_wayland();
    test_gives_up();
    test_turned_off();
    test_size_handed_on();
    test_no_shell();
    test_fullscreen_window();
    test_closed();
    test_size_while_waiting();
    test_tries_are_for_presents();
    test_video_quit();
    printf("test_card_fullscreen: %s (%d failed)\n", failures ? "FAILED" : "ok", failures);
    return failures ? 1 : 0;
}
