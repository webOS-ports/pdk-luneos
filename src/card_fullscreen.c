// A PDK title's card full screen, as on webOS.
//
// On webOS 2.2.4 and 3.0.5 a maximized PDK card was full screen: LunaSysMgr's
// CardHostWindow::fullScreenEnabled handed the title's surface to the display
// directly (AppDirectRenderingArbitrator), with no status bar over it; the
// phones' gesture area was not on the screen at all. On LuneOS a card covers
// the whole screen, status bar and gesture area included, when its window has
// the property "LuneOS_fullscreen" set to "true" (luna-next-cardshell,
// CardWindowWrapper.qml); a flick up from the bottom edge still reaches the
// shell then.
//
// A window property is set through the window's wl_webos_shell_surface, and
// SDL2 knows only xdg_shell. luna-surfacemanager gives any surface it has an
// item for a webOS shell surface (WebOSShell::get_shell_surface), whatever its
// role, so the shim makes one for the title's surface on SDL2's own Wayland
// connection, sets the property and leaves it. All of it goes through a queue
// of its own, so SDL2's events are never dispatched here, and through
// libwayland-client found at run time, so nothing links it. It is done after a
// present, when the surface is surely mapped: for a surface with no item the
// compositor makes no shell surface, and a property set on that would be a
// protocol error that ends the title.
//
// Once a surface has a webOS shell surface, luna-surfacemanager tells it a new
// size through that (client_size_changed, WebOSSurfaceItem::changeSize), not
// through xdg_toplevel.configure: the full screen card's 720x720 on the Q25
// never reached SDL2, whose window stayed at the 720x544 of the card under the
// status bar and was stretched to the screen. So the shim listens, and hands
// the size to SDL2 (SDL_SetWindowSize), which resizes its EGL window; the GL
// presenters read the drawable's size at every present.
//
// luna-surfacemanager configures every xdg_toplevel as fullscreen, so SDL2
// flags the window SDL_WINDOW_FULLSCREEN though nobody asked it to, and for
// such a window SDL_SetWindowSize only notes the size: the window stayed at the
// 1080x2018 of the card under the status bar, stretched to 1080x2400 on a
// Pixel 6a. So that flag is taken off first, for a mode set without
// SDL_FULLSCREEN (card_fullscreen_windowed). And a later configure, sent
// with the size of old when the card is activated, puts both back: the window's
// size is compared with the card's at every present. (libdecor holds a resize
// back in the same way; pdk-run keeps SDL2 from using it.)
//
// The close of a card thrown away comes through the webOS shell surface too, and
// not through xdg_toplevel, so SDL2 never hears of it: it is handed on as the
// SDL_QUIT a title was sent on webOS. A title in the card view may present
// nothing, so the queue is looked at when it takes its events as well, not only
// after a present (card_fullscreen_poll). A window that did not take a size
// is given it again at a present only, so that a title draining its events
// does not use the tries up within one frame.
//
// SDL2 closes its Wayland connection when the title quits the video subsystem,
// and our proxies and queue are of that connection: they go first
// (card_fullscreen_video_quit), or the next look at the queue would be at a
// display that is freed.
//
// PDK_NO_FULLSCREEN, set to anything but "0", leaves the card as it is.

#include "card_fullscreen.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ------------------------------------------------- libwayland-client, by hand

struct wl_message {
    const char *name;
    const char *signature;
    const struct wl_interface **types;
};
struct wl_interface {
    const char *name;
    int version;
    int method_count;
    const struct wl_message *methods;
    int event_count;
    const struct wl_message *events;
};
struct wl_registry_listener {
    void (*global)(void *data, void *registry, uint32_t name, const char *interface, uint32_t version);
    void (*global_remove)(void *data, void *registry, uint32_t name);
};

#define WL_MARSHAL_FLAG_DESTROY (1 << 0)

static struct {
    int tried, ok;
    void *(*marshal_flags)(void *proxy, uint32_t opcode, const struct wl_interface *iface,
                           uint32_t version, uint32_t flags, ...);
    int (*add_listener)(void *proxy, void (**impl)(void), void *data);
    void *(*create_wrapper)(void *proxy);
    void (*wrapper_destroy)(void *wrapper);
    void (*set_queue)(void *proxy, void *queue);
    void (*proxy_destroy)(void *proxy);
    uint32_t (*get_version)(void *proxy);
    void *(*create_queue)(void *display);
    void (*queue_destroy)(void *queue);
    int (*roundtrip_queue)(void *display, void *queue);
    int (*dispatch_queue_pending)(void *display, void *queue);
    int (*flush)(void *display);
    const struct wl_interface *registry_iface;
    const struct wl_interface *surface_iface;
} wl;

static void *sym(void *lib, const char *name)
{
    void *p = lib ? dlsym(lib, name) : NULL;
    return p ? p : dlsym(RTLD_DEFAULT, name);
}

#define WL_FN(field, name) do { void *s_ = sym(lib, name); memcpy(&wl.field, &s_, sizeof(s_)); \
    if (!s_) return 0; } while (0)

static int wl_found(void)
{
    if (wl.tried)
        return wl.ok;
    wl.tried = 1;
    // SDL2 has it loaded already: this only finds it
    void *lib = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_NOLOAD);
    WL_FN(marshal_flags, "wl_proxy_marshal_flags");
    WL_FN(add_listener, "wl_proxy_add_listener");
    WL_FN(create_wrapper, "wl_proxy_create_wrapper");
    WL_FN(wrapper_destroy, "wl_proxy_wrapper_destroy");
    WL_FN(set_queue, "wl_proxy_set_queue");
    WL_FN(proxy_destroy, "wl_proxy_destroy");
    WL_FN(get_version, "wl_proxy_get_version");
    WL_FN(create_queue, "wl_display_create_queue");
    WL_FN(queue_destroy, "wl_event_queue_destroy");
    WL_FN(roundtrip_queue, "wl_display_roundtrip_queue");
    WL_FN(dispatch_queue_pending, "wl_display_dispatch_queue_pending");
    WL_FN(flush, "wl_display_flush");
    wl.registry_iface = (const struct wl_interface *)sym(lib, "wl_registry_interface");
    wl.surface_iface = (const struct wl_interface *)sym(lib, "wl_surface_interface");
    wl.ok = wl.registry_iface && wl.surface_iface;
    return wl.ok;
}

// webos-shell.xml, version 1 of each: every event of the shell surface is
// described, for libwayland reads them all.
static const struct wl_interface webos_shell_surface_iface;
static const struct wl_interface *shell_types[2];
static const struct wl_message shell_requests[] = {
    { "get_system_pip", "", NULL },
    { "get_shell_surface", "no", shell_types },
};
static const struct wl_interface webos_shell_iface = {
    "wl_webos_shell", 1, 2, shell_requests, 0, NULL,
};
static const struct wl_interface *no_types[2];
static const struct wl_message shell_surface_requests[] = {
    { "set_location_hint", "u", no_types },
    { "set_state", "u", no_types },
    { "set_property", "ss", no_types },
    { "set_key_mask", "u", no_types },
};
static const struct wl_message shell_surface_events[] = {
    { "state_changed", "u", no_types },
    { "position_changed", "ii", no_types },
    { "client_size_changed", "ii", no_types },
    { "close", "", no_types },
    { "exposed", "a", no_types },
    { "state_about_to_change", "u", no_types },
};
static const struct wl_interface webos_shell_surface_iface = {
    "wl_webos_shell_surface", 1, 4, shell_surface_requests, 6, shell_surface_events,
};

#define REGISTRY_BIND             0
#define DISPLAY_GET_REGISTRY      1
#define SHELL_GET_SHELL_SURFACE   1
#define SHELL_SURFACE_SET_PROPERTY 2

// --------------------------------------------------------------- SDL2, found

// SDL_SysWMinfo as SDL2 2.0.22 and later fill it for Wayland: the version
// asked for, the subsystem, then a union of which wl's display and surface
// come first.
struct wminfo {
    uint8_t major, minor, patch;
    int subsystem;
    union {
        struct { void *display, *surface; } wl;
        uint8_t dummy[64];
    } info;
};
#define SYSWM_WAYLAND 6

static struct {
    int tried;
    void *(*window_from_id)(uint32_t);
    int (*wm_info)(void *, struct wminfo *);
    void (*set_size)(void *, int, int);
    void (*get_size)(void *, int *, int *);
    uint32_t (*get_flags)(void *);
    int (*set_fullscreen)(void *, uint32_t);
    int (*push_event)(void *);
} sdl;

static int sdl_found(void)
{
    if (!sdl.tried) {
        sdl.tried = 1;
        void *lib = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_NOLOAD);
        void *s = sym(lib, "SDL_GetWindowFromID");
        memcpy(&sdl.window_from_id, &s, sizeof(s));
        s = sym(lib, "SDL_GetWindowWMInfo");
        memcpy(&sdl.wm_info, &s, sizeof(s));
        s = sym(lib, "SDL_SetWindowSize");
        memcpy(&sdl.set_size, &s, sizeof(s));
        s = sym(lib, "SDL_GetWindowSize");
        memcpy(&sdl.get_size, &s, sizeof(s));
        s = sym(lib, "SDL_GetWindowFlags");
        memcpy(&sdl.get_flags, &s, sizeof(s));
        s = sym(lib, "SDL_SetWindowFullscreen");
        memcpy(&sdl.set_fullscreen, &s, sizeof(s));
        s = sym(lib, "SDL_PushEvent");
        memcpy(&sdl.push_event, &s, sizeof(s));
    }
    return sdl.window_from_id && sdl.wm_info;
}

// ------------------------------------------------------------------- the work

#define MAX_WINDOWS 8           // window ids looked at: a title has one or two
#define MAX_TRIES   120         // presents to keep looking after a mode-set
#define MAX_RESIZES 30          // times in a row a window that will not take a size is given it

#define SDL2_WINDOW_FULLSCREEN 0x1u
#define SDL2_QUIT 0x100u

static int s_pending;           // presents left to look for windows
static int s_asked;
static int s_windowed;          // the mode was set without SDL_FULLSCREEN
static void *s_display;         // where the state below belongs
static void *s_queue, *s_shell;
static int s_closed;            // the compositor asked for the card's end
static int s_busy;              // one thread at a time in here
static int s_gone;              // the video subsystem was quit while in here
static int s_no_shell;          // that display has no wl_webos_shell
// a surface asked already: its shell surface, its SDL2 window's id, and the
// size the compositor last gave it (card_w > 0 once it has), with how many more
// times the window may be given it
static struct asked {
    void *surface, *shell_surface;
    uint32_t window_id;
    int card_w, card_h, resizes;
} s_slots[MAX_WINDOWS];

static int verbose(void)
{
    return getenv("PDK_SHIM_DEBUG") != NULL;
}

static int disabled(void)
{
    const char *e = getenv("PDK_NO_FULLSCREEN");
    return e && *e && strcmp(e, "0") != 0;
}

static void on_global(void *data, void *registry, uint32_t name, const char *interface, uint32_t version)
{
    (void)data;
    if (s_shell || strcmp(interface, "wl_webos_shell") != 0 || version < 1)
        return;
    s_shell = wl.marshal_flags(registry, REGISTRY_BIND, &webos_shell_iface, 1, 0,
                               name, interface, (uint32_t)1, NULL);
}

static void on_global_remove(void *data, void *registry, uint32_t name)
{
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener registry_listener = { on_global, on_global_remove };

// wl_webos_shell_surface's events, version 1, in order
struct shell_surface_listener {
    void (*state_changed)(void *data, void *ss, uint32_t state);
    void (*position_changed)(void *data, void *ss, int32_t x, int32_t y);
    void (*client_size_changed)(void *data, void *ss, int32_t w, int32_t h);
    void (*close)(void *data, void *ss);
    void (*exposed)(void *data, void *ss, void *rectangles);
    void (*state_about_to_change)(void *data, void *ss, uint32_t state);
};

static void ss_state(void *data, void *ss, uint32_t state)
{
    (void)data; (void)ss; (void)state;
}

static void ss_position(void *data, void *ss, int32_t x, int32_t y)
{
    (void)data; (void)ss; (void)x; (void)y;
}

static void ss_size(void *data, void *ss, int32_t w, int32_t h)
{
    (void)ss;
    struct asked *a = data;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384)
        return;
    a->card_w = w;
    a->card_h = h;
    a->resizes = MAX_RESIZES;
}

static void ss_close(void *data, void *ss)
{
    (void)data; (void)ss;
    s_closed = 1;
}

static void ss_exposed(void *data, void *ss, void *rectangles)
{
    (void)data; (void)ss; (void)rectangles;
}

static const struct shell_surface_listener shell_surface_listener = {
    ss_state, ss_position, ss_size, ss_close, ss_exposed, ss_state,
};

// Forget a display's state: its proxies go with it, never used again.
static void forget_display(void)
{
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (s_slots[i].shell_surface)
            wl.proxy_destroy(s_slots[i].shell_surface);
        memset(&s_slots[i], 0, sizeof(s_slots[i]));
    }
    if (s_shell)
        wl.proxy_destroy(s_shell);
    if (s_queue)
        wl.queue_destroy(s_queue);
    s_shell = s_queue = NULL;
    s_no_shell = 0;
    s_display = NULL;
}

// wl_webos_shell on this display, bound on a queue of our own; NULL if none.
static void *shell_on(void *display)
{
    if (display != s_display) {
        forget_display();
        s_display = display;
    }
    if (s_shell || s_no_shell)
        return s_shell;
    s_queue = wl.create_queue(display);
    void *wrapper = s_queue ? wl.create_wrapper(display) : NULL;
    if (!wrapper) {
        s_no_shell = 1;
        return NULL;
    }
    wl.set_queue(wrapper, s_queue);
    void *registry = wl.marshal_flags(wrapper, DISPLAY_GET_REGISTRY, wl.registry_iface,
                                      wl.get_version(wrapper), 0, NULL);
    wl.wrapper_destroy(wrapper);
    if (registry) {
        wl.add_listener(registry, (void (**)(void))&registry_listener, NULL);
        (void)wl.roundtrip_queue(display, s_queue);
        wl.proxy_destroy(registry);
    }
    if (!s_shell) {
        s_no_shell = 1;
        if (verbose())
            (void)fprintf(stderr, "[sdlshim] no wl_webos_shell: the card stays as it is\n");
    }
    return s_shell;
}

static struct asked *asked_for(const void *surface)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (s_slots[i].surface == surface)
            return &s_slots[i];
    return NULL;
}

// A slot for a new surface: a free one, or else the first (its window is long
// gone), whose shell surface goes.
static struct asked *new_slot(void)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (!s_slots[i].surface)
            return &s_slots[i];
    if (s_slots[0].shell_surface)
        wl.proxy_destroy(s_slots[0].shell_surface);
    memset(&s_slots[0], 0, sizeof(s_slots[0]));
    return &s_slots[0];
}

static int ask(void *display, void *surface, uint32_t window_id)
{
    void *shell = shell_on(display);
    if (!shell)
        return 0;
    void *shell_surface = wl.marshal_flags(shell, SHELL_GET_SHELL_SURFACE, &webos_shell_surface_iface,
                                           wl.get_version(shell), 0, NULL, surface);
    if (!shell_surface)
        return 0;
    struct asked *a = new_slot();
    a->surface = surface;
    a->shell_surface = shell_surface;
    a->window_id = window_id;
    wl.add_listener(shell_surface, (void (**)(void))&shell_surface_listener, a);
    wl.marshal_flags(shell_surface, SHELL_SURFACE_SET_PROPERTY, NULL, wl.get_version(shell_surface), 0,
                     "LuneOS_fullscreen", "true");
    (void)wl.flush(display);
    s_asked++;
    if (verbose())
        (void)fprintf(stderr, "[sdlshim] card asked for full screen (LuneOS_fullscreen)\n");
    return 1;
}

void card_fullscreen_mode_set(void)
{
    if (!disabled())
        s_pending = MAX_TRIES;
}

void card_fullscreen_windowed(int windowed)
{
    s_windowed = windowed;
}

// Hand each size the compositor gave on to the window still on that surface,
// until the window has it. Between presents only a size that has just come is
// handed on: whether the window took it is looked at after a present.
static void resize_windows(int presented)
{
    for (int i = 0; i < MAX_WINDOWS; i++) {
        struct asked *a = &s_slots[i];
        if (a->card_w <= 0 || a->resizes <= 0)
            continue;
        if (!presented && a->resizes < MAX_RESIZES)
            continue;
        const int w = a->card_w, h = a->card_h;
        void *window = sdl.window_from_id ? sdl.window_from_id(a->window_id) : NULL;
        if (window && sdl.get_size && a->resizes < MAX_RESIZES) {
            int have_w = 0, have_h = 0;
            sdl.get_size(window, &have_w, &have_h);
            if (have_w == w && have_h == h) {
                a->resizes = MAX_RESIZES - 1;   // it took the size: count afresh
                continue;
            }
        }
        a->resizes = sdl.get_size ? a->resizes - 1 : 0;
        struct wminfo info;
        memset(&info, 0, sizeof(info));
        info.major = 2;
        info.minor = 0;
        info.patch = 22;
        if (!window || !sdl.set_size || sdl.wm_info(window, &info) != 1 ||
            info.subsystem != SYSWM_WAYLAND || info.info.wl.surface != a->surface)
            continue;           // that window is gone
        if (s_windowed && sdl.get_flags && sdl.set_fullscreen &&
            (sdl.get_flags(window) & SDL2_WINDOW_FULLSCREEN))
            (void)sdl.set_fullscreen(window, 0);
        sdl.set_size(window, w, h);
        if (verbose())
            (void)fprintf(stderr, "[sdlshim] card is %dx%d: window resized\n", w, h);
    }
}

// What came for our proxies.
static void take_events(int presented)
{
    if (!s_queue || !s_display)
        return;
    (void)wl.dispatch_queue_pending(s_display, s_queue);
    resize_windows(presented);
    if (s_closed) {
        s_closed = 0;
        // SDL2's SDL_Event is 56 bytes: the type, then the time it fills in
        _Alignas(8) unsigned char event[128] = { 0 };
        const uint32_t type = SDL2_QUIT;
        memcpy(event, &type, sizeof(type));
        if (sdl.push_event)
            (void)sdl.push_event(event);
        if (verbose())
            (void)fprintf(stderr, "[sdlshim] card closed: SDL_QUIT\n");
    }
}

// A title may present on one thread and take its events on another, and either
// may be called again from in here, by an event filter of the title's.
static int enter(void)
{
    return !__atomic_exchange_n(&s_busy, 1, __ATOMIC_ACQUIRE);
}

// The display's state, let go of without a call to libwayland: for a display
// that may be closed already.
static void abandon_display(void)
{
    memset(s_slots, 0, sizeof(s_slots));
    s_shell = s_queue = NULL;
    s_no_shell = 0;
    s_display = NULL;
}

static void leave(void)
{
    if (__atomic_exchange_n(&s_gone, 0, __ATOMIC_ACQ_REL)) {
        abandon_display();
        s_pending = 0;
        s_closed = 0;
    }
    __atomic_store_n(&s_busy, 0, __ATOMIC_RELEASE);
}

void card_fullscreen_poll(void)
{
    if (enter()) {
        take_events(0);
        leave();
    }
}

void card_fullscreen_video_quit(void)
{
    if (enter()) {
        if (s_display)
            forget_display();
        s_pending = 0;
        s_closed = 0;
        leave();
    } else {
        // from in here, by an event filter of the title's, or while another
        // thread is: that one lets go when it leaves, and touches no proxy
        // after the call that brought us here
        __atomic_store_n(&s_gone, 1, __ATOMIC_RELEASE);
    }
}

static void presented(void)
{
    take_events(1);
    if (__atomic_load_n(&s_gone, __ATOMIC_ACQUIRE) || s_pending <= 0)
        return;
    s_pending--;
    if (!sdl_found() || !wl_found()) {
        s_pending = 0;
        return;
    }
    shell_types[0] = &webos_shell_surface_iface;
    shell_types[1] = wl.surface_iface;
    int found = 0;
    for (uint32_t id = 1; id <= MAX_WINDOWS; id++) {
        void *window = sdl.window_from_id(id);
        if (!window)
            continue;
        struct wminfo info;
        memset(&info, 0, sizeof(info));
        info.major = 2;
        info.minor = 0;
        info.patch = 22;
        if (sdl.wm_info(window, &info) != 1 || info.subsystem != SYSWM_WAYLAND ||
            !info.info.wl.display || !info.info.wl.surface)
            continue;
        found = 1;
        if (!asked_for(info.info.wl.surface) && !ask(info.info.wl.display, info.info.wl.surface, id) &&
            s_no_shell) {
            s_pending = 0;      // a compositor without it: nothing more to try
            return;
        }
    }
    if (found)
        s_pending = 0;
}

void card_fullscreen_presented(void)
{
    if (enter()) {
        presented();
        leave();
    }
}

int card_fullscreen_asked(void)
{
    return s_asked;
}
