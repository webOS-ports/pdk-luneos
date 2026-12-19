// Linked into the host for make test-classic-host: plays the owner. SDL's
// dummy video driver has no input, so a thread pushes the events a phone
// would give, then asks the host to quit as SAM does, with SIGTERM.

#include <SDL.h>
#include "classic_util.h"
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static void push(SDL_Event *e)
{
    SDL_PushEvent(e);
    SDL_Delay(30);
}

static void mouse(Uint32 type, int x, int y)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = type;
    if (type == SDL_MOUSEMOTION) {
        e.motion.x = x;
        e.motion.y = y;
    } else {
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = x;
        e.button.y = y;
    }
    push(&e);
}

static void key(Uint32 type, SDL_Keycode sym)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = type;
    e.key.keysym.sym = sym;
    push(&e);
}

static void window(Uint8 what)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_WINDOWEVENT;
    e.window.event = what;
    push(&e);
}

static int play(void *unused)
{
    (void)unused;
    for (int i = 0; i < 200 && !SDL_WasInit(SDL_INIT_VIDEO); i++)
        usleep(10000);
    SDL_Delay(400);                     // the window, and the engine's first frame
    // the card the test asks for (PDK_SCREEN_WIDTH x PDK_SCREEN_HEIGHT)
    struct classic_layout l;
    if (classic_layout(480, 800, &l) != 0)
        return 0;
    const struct classic_rect *s = &l.screen;
    // the pen on Palm OS's screen: down at its (160, 80), a stroke, up
    mouse(SDL_MOUSEBUTTONDOWN, s->x + s->w / 2, s->y + s->h / 4);
    mouse(SDL_MOUSEMOTION, s->x + s->w * 9 / 16, s->y + s->h * 5 / 16);
    mouse(SDL_MOUSEBUTTONUP, s->x + s->w * 5 / 8, s->y + s->h * 3 / 8);
    mouse(SDL_MOUSEMOTION, s->x + 10, s->y + 10);   // no pen down: nothing is sent
    // each button the card shows, pressed and let go; one hard key held
    for (int b = 0; b < BTN_COUNT; b++) {
        const struct classic_rect *r = &l.button[b];
        if (r->w == 0 || b == BTN_HOME)             // Home is for the end
            continue;
        mouse(SDL_MOUSEBUTTONDOWN, r->x + r->w / 2, r->y + r->h / 2);
        if (b == BTN_HARD2)
            SDL_Delay(700);                         // long enough to repeat
        mouse(SDL_MOUSEBUTTONUP, r->x + r->w / 2, r->y + r->h / 2);
    }
    // a keyboard: text, the keys that are no text, a hard key
    SDL_Event t;
    SDL_zero(t);
    t.type = SDL_TEXTINPUT;
    SDL_strlcpy(t.text.text, "h\xc3\xa9\xe2\x82\xac\xe4\xb8\x96!", sizeof(t.text.text));
    push(&t);
    key(SDL_KEYDOWN, SDLK_RETURN);
    key(SDL_KEYUP, SDLK_RETURN);
    key(SDL_KEYDOWN, SDLK_BACKSPACE);
    key(SDL_KEYDOWN, SDLK_TAB);
    key(SDL_KEYDOWN, SDLK_F3);
    key(SDL_KEYUP, SDLK_F3);
    key(SDL_KEYDOWN, SDLK_ESCAPE);
    key(SDL_KEYDOWN, SDLK_x);           // text comes as SDL_TEXTINPUT, not from here
    window(SDL_WINDOWEVENT_SIZE_CHANGED);
    SDL_Delay(200);
    // typed once more, so that there is something to save, and the card is left
    SDL_strlcpy(t.text.text, "ok", sizeof(t.text.text));
    push(&t);
    window(SDL_WINDOWEVENT_FOCUS_LOST);
    window(SDL_WINDOWEVENT_FOCUS_LOST); // nothing new: no second Home
    // back in the card, something more is typed, and SAM closes the app: it
    // sends SIGTERM to each of its processes, the engine as well
    SDL_strlcpy(t.text.text, "z", sizeof(t.text.text));
    push(&t);
    SDL_Delay(300);
    char path[64];
    SDL_snprintf(path, sizeof(path), "/proc/self/task/%d/children", (int)getpid());
    FILE *f = fopen(path, "r");
    int child = 0, sent = 0;
    while (f && fscanf(f, "%d", &child) == 1)
        sent += kill(child, SIGTERM) == 0;
    if (f)
        fclose(f);
    if (!sent)
        fprintf(stderr, "poke: found no engine to send SIGTERM\n");
    SDL_Delay(100);
    kill(getpid(), SIGTERM);
    return 0;
}

// The host forks the engine before it starts SDL, from one thread; the owner
// arrives after that.
static void forked(void)
{
    static int once;
    if (!once++)
        SDL_DetachThread(SDL_CreateThread(play, "poke", NULL));
}

__attribute__((constructor)) static void start(void)
{
    pthread_atfork(NULL, forked, NULL);
}
