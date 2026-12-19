// The on-screen keyboard, over webOS's own Wayland protocol (text.xml).
//
// SDL2 asks for one through zwp_text_input_v3, which LuneOS's compositor does
// not have, so SDL_StartTextInput() shows nothing there. This talks to the
// compositor's text_model on SDL's connection. SDL reads that connection, on
// the main thread, so the events below come while SDL waits for its own.

#include "osk.h"

#include <SDL.h>
#include <SDL_syswm.h>

#include <stdint.h>
#include <string.h>
#include <wayland-client.h>

#include "text-client-protocol.h"

static struct {
    struct classic_osk_events on;
    struct wl_display *display;
    struct wl_surface *surface;
    struct wl_registry *registry;
    struct wl_seat *seat;
    struct text_model_factory *factory;
    struct text_model *model;
    uint32_t serial;
    int shown;
} osk;

static void on_commit(void *data, struct text_model *m, uint32_t serial, const char *text)
{
    (void)data;
    (void)m;
    (void)serial;
    osk.on.text(text);
}

static void on_preedit(void *data, struct text_model *m, uint32_t serial, const char *text,
                       const char *commit)
{
    (void)data;
    (void)m;
    (void)serial;
    (void)text;         // Palm OS has nowhere to show text still being composed
    (void)commit;
}

static void on_delete(void *data, struct text_model *m, uint32_t serial, int32_t index,
                      uint32_t length)
{
    (void)data;
    (void)m;
    (void)serial;
    if (index < 0)      // before the cursor: the only place Palm OS can reach
        osk.on.erase(length);
}

static void on_cursor(void *data, struct text_model *m, uint32_t serial, int32_t index,
                      int32_t anchor)
{
    (void)data;
    (void)m;
    (void)serial;
    (void)index;
    (void)anchor;
}

static void on_styling(void *data, struct text_model *m, uint32_t serial, uint32_t index,
                       uint32_t length, uint32_t style)
{
    (void)data;
    (void)m;
    (void)serial;
    (void)index;
    (void)length;
    (void)style;
}

static void on_preedit_cursor(void *data, struct text_model *m, uint32_t serial, int32_t index)
{
    (void)data;
    (void)m;
    (void)serial;
    (void)index;
}

static void on_modifiers(void *data, struct text_model *m, struct wl_array *map)
{
    (void)data;
    (void)m;
    (void)map;
}

static void on_keysym(void *data, struct text_model *m, uint32_t serial, uint32_t time,
                      uint32_t sym, uint32_t state, uint32_t modifiers)
{
    (void)data;
    (void)m;
    (void)serial;
    (void)time;
    (void)modifiers;
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED)
        osk.on.key(sym);
}

static void on_enter(void *data, struct text_model *m, struct wl_surface *surface)
{
    (void)data;
    (void)m;
    (void)surface;
}

static void on_leave(void *data, struct text_model *m)
{
    (void)data;
    (void)m;
    osk.shown = 0;
}

static void on_panel_state(void *data, struct text_model *m, uint32_t state)
{
    (void)data;
    (void)m;
    osk.shown = state != 0;     // it has a key of its own to hide it
}

static void on_panel_rect(void *data, struct text_model *m, int32_t x, int32_t y,
                          uint32_t width, uint32_t height)
{
    (void)data;
    (void)m;
    (void)x;
    (void)y;
    (void)width;
    (void)height;
}

static const struct text_model_listener model_events = {
    .commit_string = on_commit,
    .preedit_string = on_preedit,
    .delete_surrounding_text = on_delete,
    .cursor_position = on_cursor,
    .preedit_styling = on_styling,
    .preedit_cursor = on_preedit_cursor,
    .modifiers_map = on_modifiers,
    .keysym = on_keysym,
    .enter = on_enter,
    .leave = on_leave,
    .input_panel_state = on_panel_state,
    .input_panel_rect = on_panel_rect,
};

static void on_global(void *data, struct wl_registry *r, uint32_t name, const char *interface,
                      uint32_t version)
{
    (void)data;
    (void)version;
    if (!osk.seat && strcmp(interface, wl_seat_interface.name) == 0)
        osk.seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
    else if (!osk.factory && strcmp(interface, text_model_factory_interface.name) == 0)
        osk.factory = wl_registry_bind(r, name, &text_model_factory_interface, 1);
}

static void on_global_remove(void *data, struct wl_registry *r, uint32_t name)
{
    (void)data;
    (void)r;
    (void)name;
}

static const struct wl_registry_listener registry_events = {
    .global = on_global,
    .global_remove = on_global_remove,
};

int classic_osk_init(struct SDL_Window *window, const struct classic_osk_events *events)
{
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_WAYLAND)
        return -1;
    osk.on = *events;
    osk.display = info.info.wl.display;
    osk.surface = info.info.wl.surface;
    osk.registry = wl_display_get_registry(osk.display);
    if (!osk.registry)
        return -1;
    wl_registry_add_listener(osk.registry, &registry_events, NULL);
    wl_display_roundtrip(osk.display);
    if (!osk.seat || !osk.factory) {
        classic_osk_quit();
        return -1;
    }
    osk.model = text_model_factory_create_text_model(osk.factory);
    if (!osk.model) {
        classic_osk_quit();
        return -1;
    }
    text_model_add_listener(osk.model, &model_events, NULL);
    return 0;
}

void classic_osk_toggle(void)
{
    if (!osk.model)
        return;
    if (osk.shown) {
        text_model_hide_input_panel(osk.model);
        text_model_deactivate(osk.model, osk.seat);
        osk.shown = 0;
    } else {
        // no completion or correction: Palm OS gets each letter as it is
        // typed and cannot be told to take some back
        text_model_activate(osk.model, ++osk.serial, osk.seat, osk.surface);
        text_model_set_content_type(osk.model, TEXT_MODEL_CONTENT_HINT_NONE,
                                    TEXT_MODEL_CONTENT_PURPOSE_NORMAL);
        text_model_show_input_panel(osk.model);
        osk.shown = 1;
    }
    wl_display_flush(osk.display);
}

void classic_osk_quit(void)
{
    if (osk.model)
        text_model_destroy(osk.model);
    if (osk.factory)
        text_model_factory_destroy(osk.factory);
    if (osk.seat)
        wl_seat_destroy(osk.seat);
    if (osk.registry)
        wl_registry_destroy(osk.registry);
    memset(&osk, 0, sizeof(osk));
}
