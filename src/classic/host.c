// The card Palm OS runs in: shows its screen, gives it the pen and the keys.
// The engine is a child process (engine.c), so that its signal handlers and
// its crashes are its own. Between the two:
//
//   frame buffer   320x320 RGB565, shared memory made before the fork
//   mafb           the engine writes a byte for each change to the screen
//   macert         names of the applications it launches; read and dropped
//   mactrl         four 16-bit numbers: pen down, move and up, or a character
//   makbd          Linux input events, for keys that are held down
//
// The pipes keep the names they had on webOS, in the folder that is the
// engine's /tmp. docs/classic.md has the whole of it.

#define _GNU_SOURCE
#include "classic_util.h"
#include "engine.h"
#include "osk.h"

#include <SDL.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define DEFAULT_APP_ID "org.webosports.app.classic"

enum { PIPE_SCREEN, PIPE_CERT, PIPE_CTRL, PIPE_KEYS, PIPE_COUNT };
static const char *const pipe_name[PIPE_COUNT] = { "mafb", "macert", "mactrl", "makbd" };

// what mactrl's first number means
enum { CTRL_CHR = 1, CTRL_PEN_DOWN = 2, CTRL_PEN_UP = 3, CTRL_PEN_MOVE = 4 };
#define CMD_KEY 8               // commandKeyMask: the character is a command

#define FRAME_MS  16            // at most one frame in this time
#define SETTLE_MS 40            // and one this long after the last change
#define REPEAT_MS 100           // a button held down

static struct {
    char engine[PATH_MAX], data[PATH_MAX], card[PATH_MAX], run[PATH_MAX];
    struct classic_dirs dirs;
    int pipe[PIPE_COUNT];
    uint16_t *fb;
    pid_t child;
    Uint32 frame_event;
    atomic_int frame_pending;
    atomic_int stop;
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *screen;
    int screen_side;
    struct classic_layout layout;
    int touched;                // Palm OS had input since save()
    int pen_down;
    enum classic_button pressed;
} host;

// ---------------------------------------------------------------- folders

static int make_dirs(const char *path)
{
    char p[PATH_MAX];
    if (snprintf(p, sizeof(p), "%s", path) >= (int)sizeof(p))
        return -1;
    for (char *s = p + 1;; s++) {
        if (*s && *s != '/')
            continue;
        const char was = *s;
        *s = '\0';
        if (mkdir(p, 0755) != 0 && errno != EEXIST) {
            fprintf(stderr, "classic: %s: %s\n", p, strerror(errno));
            return -1;
        }
        if (!was)
            return 0;
        *s = was;
    }
}

static int sub_dir(const char *dir, const char *name)
{
    char p[PATH_MAX];
    if (snprintf(p, sizeof(p), "%s/%s", dir, name) >= (int)sizeof(p))
        return -1;
    return make_dirs(p);
}

static int set_dir(char *out, const char *env, const char *fallback)
{
    const char *v = env ? getenv(env) : NULL;
    return snprintf(out, PATH_MAX, "%s", v && *v ? v : fallback) < PATH_MAX ? 0 : -1;
}

// The app's own folder, which holds engine/: pdk-run says, or else it is the
// executable's.
static int app_dir(char *out)
{
    const char *v = getenv("PDK_APP_DIR");
    if (v && *v)
        return snprintf(out, PATH_MAX, "%s", v) < PATH_MAX ? 0 : -1;
    const ssize_t n = readlink("/proc/self/exe", out, PATH_MAX - 1);
    if (n <= 0)
        return -1;
    out[n] = '\0';
    char *slash = strrchr(out, '/');
    if (!slash)
        return -1;
    *slash = '\0';
    return 0;
}

static int set_up_folders(void)
{
    char app[PATH_MAX];
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (app_dir(app) != 0 ||
        snprintf(host.engine, PATH_MAX, "%s/engine/palmos", app) >= PATH_MAX ||
        snprintf(host.run, PATH_MAX, "%s/palmclassic", runtime && *runtime ? runtime : "/tmp") >= PATH_MAX ||
        set_dir(host.data, "PALM_CLASSIC_DATA", "/media/internal/palmos") != 0 ||
        set_dir(host.card, "PALM_CLASSIC_CARD", "/media/internal/ClassicApps") != 0)
        return -1;
    host.dirs = (struct classic_dirs){ host.engine, host.data, host.card, host.run };
    // Palm OS keeps its storage in datamgr. Install is where the owner puts
    // .prc and .pdb files: it imports and removes them when it starts.
    if (make_dirs(host.run) != 0 || sub_dir(host.data, "datamgr") != 0 ||
        sub_dir(host.data, "litemgr") != 0 || sub_dir(host.card, "Install") != 0)
        return -1;

    // two engines on one storage would ruin it. The lock goes with the
    // process, and is the host's alone.
    char p[PATH_MAX + 64];
    snprintf(p, sizeof(p), "%s/lock", host.data);
    const int lock = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0) {
        fprintf(stderr, "classic: %s: %s\n", p,
                errno == EWOULDBLOCK ? "Palm OS is already running" : strerror(errno));
        return -1;
    }
    snprintf(p, sizeof(p), "%s/.preferences", host.data);
    const int prefs = open(p, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (prefs >= 0) {
        // MotionApps' defaults, less the reports to its server
        static const char text[] = "appTrack=0\ncrashReports=0\nalarm=1\nsound=1\nturbo=0\n";
        if (write(prefs, text, sizeof(text) - 1) != (ssize_t)sizeof(text) - 1)
            fprintf(stderr, "classic: %s: %s\n", p, strerror(errno));
        close(prefs);
    }
    for (int i = 0; i < PIPE_COUNT; i++) {
        snprintf(p, sizeof(p), "%s/%s", host.run, pipe_name[i]);
        unlink(p);
        // read and write, so neither side waits for, or loses, the other
        if (mkfifo(p, 0600) != 0 ||
            (host.pipe[i] = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC)) < 0) {
            fprintf(stderr, "classic: %s: %s\n", p, strerror(errno));
            return -1;
        }
    }
    snprintf(p, sizeof(p), "%s/taskkalfifo", host.run);
    unlink(p);
    return 0;
}

// ---------------------------------------------------------------- engine

static int start_engine(void)
{
    host.fb = mmap(NULL, PALM_FB_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (host.fb == MAP_FAILED) {
        perror("classic: frame buffer");
        return -1;
    }
    const char *id = getenv("APP_ID");
    const pid_t parent = getpid();
    fflush(NULL);
    host.child = fork();
    if (host.child < 0) {
        perror("classic: fork");
        return -1;
    }
    if (host.child == 0) {
        // when the host dies, the signal that ends Palm OS
        prctl(PR_SET_PDEATHSIG, SIGUSR1);
        // SAM closes an app by SIGTERM to all of its processes; the engine
        // has to outlive that until the host has had it save
        signal(SIGTERM, SIG_IGN);
        signal(SIGINT, SIG_IGN);
        signal(SIGHUP, SIG_IGN);
        if (getppid() != parent)
            _exit(1);
        classic_engine_run(&host.dirs, host.fb, id && *id ? id : DEFAULT_APP_ID);
        _exit(1);
    }
    return 0;
}

// SAM starts an application that is running again by closing it first,
// unless it registered: then the launch arrives as an event on the
// registration and the card is only brought forward. Alarms need that. An
// alarm set in Palm OS is a launch of this application at its time, for when
// it is closed; with it open Palm OS would restart under whatever was on
// screen. The registration lasts as long as the call, so luna-send is left
// running with it; it is the phone's own program and is started without the
// paths and preloads pdk-run set for this process.
static void register_with_sam(void)
{
    extern char **environ;
    const char *id = getenv("APP_ID");
    char prog[] = CLASSIC_LUNA_SEND, sub[] = "-i", as[] = "-a", app[128], empty[] = "{}",
         uri[] = "luna://com.webos.service.applicationmanager/registerApp";
    snprintf(app, sizeof(app), "%s", id && *id ? id : DEFAULT_APP_ID);
    char *argv[] = { prog, sub, as, app, uri, empty, NULL };
    size_t n = 0, kept = 0;
    while (environ[n])
        n++;
    char **env = calloc(n + 1, sizeof(*env));
    if (!env)
        return;
    for (size_t i = 0; i < n; i++)
        if (strncmp(environ[i], "LD_", 3) != 0)
            env[kept++] = environ[i];
    const pid_t parent = getpid();
    fflush(NULL);
    const pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);       // it ends with us
        const int null = open("/dev/null", O_RDWR);
        if (null >= 0) {
            dup2(null, STDIN_FILENO);
            dup2(null, STDOUT_FILENO);  // an event for each launch, of no use
        }
        if (getppid() == parent)
            execve(prog, argv, env);
        _exit(127);
    }
    if (pid < 0)
        perror("classic: fork");
    free(env);
}

static void send_chr(int chr);

static int engine_gone(int options)
{
    if (host.child <= 0)
        return 1;
    int status = 0;
    const pid_t r = waitpid(host.child, &status, options);
    if (r == 0 || (r < 0 && errno == EINTR))
        return 0;
    if (r > 0 && WIFSIGNALED(status))
        fprintf(stderr, "classic: Palm OS stopped on signal %d\n", WTERMSIG(status));
    else if (r > 0 && !atomic_load(&host.stop))
        fprintf(stderr, "classic: Palm OS ended by itself, status %d\n", WEXITSTATUS(status));
    host.child = -1;
    return 1;
}

// When the newest of Palm OS's databases was written.
static int64_t last_write(void)
{
    char dir[PATH_MAX + 32];
    int64_t newest = 0;
    snprintf(dir, sizeof(dir), "%s/datamgr/PALM_DM", host.data);
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    const int fd = dirfd(d);
    const struct dirent *e;
    while (fd >= 0 && (e = readdir(d))) {
        struct stat st;
        if (fstatat(fd, e->d_name, &st, 0) == 0) {
            const int64_t t = (int64_t)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec;
            if (t > newest)
                newest = t;
        }
    }
    closedir(d);
    return newest;
}

// Palm OS writes what an application changed when one leaves it, not before:
// a memo just typed is only in its memory, and an engine that stopped then
// left a database Memos called an "incompatible version". So leave it, for the
// launcher, as the front end on webOS did. (Its power key writes too, but with
// no power to turn off Palm OS then redraws without end.) In the launcher the
// same key goes on to the next category, so it is sent only after input.
static void save(void)
{
    if (!host.touched)
        return;
    send_chr(classic_button_chr(BTN_HOME));
    host.touched = 0;
}

static void stop_engine(void)
{
    if (engine_gone(WNOHANG))
        return;
    // written within 60 ms on a BraX3; done when nothing has been for a while
    save();
    int64_t seen = last_write();
    for (int still = 0, waited = 0; still < 500 && waited < 2500; still += 50, waited += 50) {
        SDL_Delay(50);
        const int64_t now = last_write();
        if (now != seen)
            still = 0;
        seen = now;
    }
    if (engine_gone(WNOHANG))
        return;
    kill(host.child, SIGUSR1);
    for (int i = 0; i < 100; i++) {
        if (engine_gone(WNOHANG))
            return;
        SDL_Delay(20);
    }
    kill(host.child, SIGKILL);
    while (!engine_gone(0))
        ;
}

static void ask_for_frame(void)
{
    if (atomic_exchange(&host.frame_pending, 1))
        return;
    SDL_Event e;
    SDL_zero(e);
    e.type = host.frame_event;
    if (SDL_PushEvent(&e) != 1)
        atomic_store(&host.frame_pending, 0);
}

// Reads what the engine writes, so that it never waits, and turns it into
// frames: one at once, at most one each FRAME_MS, and a last one when the
// screen has been still for SETTLE_MS.
static int watch_engine(void *unused)
{
    (void)unused;
    char buf[4096];
    int changed = 0;
    while (!atomic_load(&host.stop)) {
        struct pollfd p[2] = {
            { .fd = host.pipe[PIPE_SCREEN], .events = POLLIN },
            { .fd = host.pipe[PIPE_CERT], .events = POLLIN },
        };
        const int n = poll(p, 2, changed ? SETTLE_MS : 500);
        if (n > 0 && p[1].revents)
            while (read(p[1].fd, buf, sizeof(buf)) > 0)
                ;
        if (n > 0 && p[0].revents) {
            while (read(p[0].fd, buf, sizeof(buf)) > 0)
                ;
            changed = 1;
            ask_for_frame();
            SDL_Delay(FRAME_MS);
        } else if (n == 0 && changed) {
            changed = 0;
            ask_for_frame();
        } else if (n == 0 && engine_gone(WNOHANG)) {
            SDL_Event e;
            SDL_zero(e);
            e.type = SDL_QUIT;
            SDL_PushEvent(&e);
            return 0;
        }
    }
    return 0;
}

// ---------------------------------------------------------------- input

static void send_ctrl(int what, int a, int b, int c)
{
    const int16_t m[4] = { (int16_t)what, (int16_t)a, (int16_t)b, (int16_t)c };
    host.touched = 1;
    if (write(host.pipe[PIPE_CTRL], m, sizeof(m)) != (ssize_t)sizeof(m))
        fprintf(stderr, "classic: Palm OS is not reading its input\n");
}

static void send_chr(int chr)
{
    send_ctrl(CTRL_CHR, chr, 0, chr > 0xff ? CMD_KEY : 0);
}

// state: 1 pressed, 2 still held, 0 released
static void send_key(int code, int state)
{
    // struct input_event of a 32-bit kernel interface
    struct { uint32_t sec, usec; uint16_t type, code; int32_t value; } ev = {
        0, 0, 1 /* EV_KEY */, (uint16_t)code, state,
    };
    host.touched = 1;
    if (write(host.pipe[PIPE_KEYS], &ev, sizeof(ev)) != (ssize_t)sizeof(ev))
        fprintf(stderr, "classic: Palm OS is not reading its keys\n");
}

static void press(enum classic_button b)
{
    host.pressed = b;
    if (classic_button_key(b))
        send_key(classic_button_key(b), 1);
    else if (classic_button_chr(b))
        send_chr(classic_button_chr(b));
    else if (b == BTN_KEYBOARD)
        classic_osk_toggle();
    ask_for_frame();
}

static void release(void)
{
    if (classic_button_key(host.pressed))
        send_key(classic_button_key(host.pressed), 0);
    host.pressed = BTN_NONE;
    ask_for_frame();
}

// window coordinates to those the card is drawn in
static void to_card(int *x, int *y)
{
    int ww = 0, wh = 0, cw = 0, ch = 0;
    SDL_GetWindowSize(host.window, &ww, &wh);
    if (ww > 0 && wh > 0 && SDL_GetRendererOutputSize(host.renderer, &cw, &ch) == 0) {
        *x = *x * cw / ww;
        *y = *y * ch / wh;
    }
}

// Touches come as the left mouse button (SDL_HINT_TOUCH_MOUSE_EVENTS).
static void pointer(Uint32 type, int x, int y)
{
    int px, py;
    to_card(&x, &y);
    const int on_screen = classic_pen(&host.layout, x, y, &px, &py);
    if (type == SDL_MOUSEBUTTONDOWN) {
        const enum classic_button b = classic_button_at(&host.layout, x, y);
        if (on_screen) {
            host.pen_down = 1;
            send_ctrl(CTRL_PEN_DOWN, 0, px, py);
        } else if (b != BTN_NONE) {
            press(b);
        }
    } else if (type == SDL_MOUSEMOTION) {
        if (host.pen_down)
            send_ctrl(CTRL_PEN_MOVE, 0, px, py);
    } else {
        if (host.pen_down)
            send_ctrl(CTRL_PEN_UP, 0, px, py);
        host.pen_down = 0;
        if (host.pressed != BTN_NONE)
            release();
    }
}

static int key_button(SDL_Keycode k)
{
    switch (k) {
    case SDLK_UP:       return BTN_UP;
    case SDLK_DOWN:     return BTN_DOWN;
    case SDLK_LEFT:     return BTN_LEFT;
    case SDLK_RIGHT:    return BTN_RIGHT;
    case SDLK_SELECT:   return BTN_SELECT;
    case SDLK_F1:       return BTN_HARD1;
    case SDLK_F2:       return BTN_HARD2;
    case SDLK_F3:       return BTN_HARD3;
    case SDLK_F4:       return BTN_HARD4;
    case SDLK_MENU:     return BTN_MENU;
    case SDLK_AC_HOME:
    case SDLK_ESCAPE:   return BTN_HOME;
    default:            return BTN_NONE;
    }
}

static void key(const SDL_KeyboardEvent *e)
{
    const int down = e->type == SDL_KEYDOWN;
    const int b = key_button(e->keysym.sym);
    if (classic_button_key((enum classic_button)b)) {
        send_key(classic_button_key((enum classic_button)b), down ? (e->repeat ? 2 : 1) : 0);
    } else if (down && b != BTN_NONE) {
        if (!e->repeat)
            send_chr(classic_button_chr((enum classic_button)b));
    } else if (down) {
        // the keys that type nothing SDL would give as text
        if (e->keysym.sym == SDLK_RETURN || e->keysym.sym == SDLK_KP_ENTER)
            send_chr('\n');
        else if (e->keysym.sym == SDLK_BACKSPACE)
            send_chr('\b');
        else if (e->keysym.sym == SDLK_TAB)
            send_chr('\t');
    }
}

static void type_text(const char *s)
{
    int chr;
    while ((chr = classic_next_chr(&s)) != 0)
        if (chr >= ' ' || chr == '\n')
            send_chr(chr);
}

// The on-screen keyboard's keys that are no text.
static void osk_key(unsigned keysym)
{
    switch (keysym) {
    case 0xff08: send_chr('\b'); break;     // XKB_KEY_BackSpace
    case 0xff09: send_chr('\t'); break;     // XKB_KEY_Tab
    case 0xff0d: send_chr('\n'); break;     // XKB_KEY_Return
    default:
        if (keysym >= ' ' && keysym <= 0xff)    // Latin 1 is its own keysym
            send_chr((int)keysym);
        break;
    }
}

static void osk_erase(unsigned chars)
{
    for (unsigned i = 0; i < chars && i < 64; i++)
        send_chr('\b');
}

// ---------------------------------------------------------------- drawing

static void draw_button(enum classic_button b)
{
    const struct classic_rect *r = &host.layout.button[b];
    const uint16_t *icon = classic_icon(b);
    if (r->w <= 0 || !icon)
        return;
    if (b == host.pressed) {
        const SDL_Rect lit = { r->x, r->y, r->w, r->h };
        SDL_SetRenderDrawColor(host.renderer, 70, 70, 80, 255);
        SDL_RenderFillRect(host.renderer, &lit);
    }
    SDL_SetRenderDrawColor(host.renderer, 200, 200, 210, 255);
    int dot = (r->w < r->h ? r->w : r->h) / 2 / 16;
    if (dot < 1)
        dot = 1;
    const int x0 = r->x + (r->w - 16 * dot) / 2, y0 = r->y + (r->h - 16 * dot) / 2;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int n = 0;          // a run of dots as one rectangle
            while (x + n < 16 && (icon[y] & (0x8000u >> (x + n))))
                n++;
            if (n) {
                const SDL_Rect run = { x0 + x * dot, y0 + y * dot, n * dot, dot };
                SDL_RenderFillRect(host.renderer, &run);
                x += n;
            }
        }
}

static void draw(void)
{
    int w = 0, h = 0;
    atomic_store(&host.frame_pending, 0);   // before reading the screen
    if (SDL_GetRendererOutputSize(host.renderer, &w, &h) != 0 ||
        classic_layout(w, h, &host.layout) != 0)
        return;
    const struct classic_rect *s = &host.layout.screen;
    if (!host.screen || host.screen_side != s->w) {
        if (host.screen)
            SDL_DestroyTexture(host.screen);
        host.screen = SDL_CreateTexture(host.renderer, SDL_PIXELFORMAT_ARGB8888,
                                        SDL_TEXTUREACCESS_STREAMING, s->w, s->h);
        host.screen_side = s->w;
        if (!host.screen) {
            fprintf(stderr, "classic: %s\n", SDL_GetError());
            return;
        }
    }
    void *pixels;
    int pitch;
    if (SDL_LockTexture(host.screen, NULL, &pixels, &pitch) == 0) {
        classic_scale(host.fb, pixels, s->w, pitch / 4);
        SDL_UnlockTexture(host.screen);
    }
    SDL_SetRenderDrawColor(host.renderer, 24, 24, 28, 255);
    SDL_RenderFillRect(host.renderer, NULL);
    const SDL_Rect at = { s->x, s->y, s->w, s->h };
    SDL_RenderCopy(host.renderer, host.screen, NULL, &at);
    for (int b = 0; b < BTN_COUNT; b++)
        draw_button((enum classic_button)b);
    SDL_RenderPresent(host.renderer);
}

static int size_from(const char *env, int fallback)
{
    const char *v = getenv(env);
    const long n = v ? strtol(v, NULL, 10) : 0;
    return n >= 160 && n <= 16384 ? (int)n : fallback;
}

static int open_window(void)
{
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    // The sysroot's GL is GLES alone. Left to itself SDL looks for desktop GL
    // for any Wayland window, and fails ("EGL not initialized").
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
    if (SDL_Init(SDL_INIT_VIDEO) != 0 ||
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES) != 0 ||
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2) != 0 ||
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0) != 0)
        return -1;
    host.frame_event = SDL_RegisterEvents(1);
    if (host.frame_event == (Uint32)-1)
        return -1;
    host.window = SDL_CreateWindow("Classic", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                   size_from("PDK_SCREEN_WIDTH", 480), size_from("PDK_SCREEN_HEIGHT", 800),
                                   SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!host.window)
        return -1;
    host.renderer = SDL_CreateRenderer(host.window, -1, 0);
    if (!host.renderer)
        host.renderer = SDL_CreateRenderer(host.window, -1, SDL_RENDERER_SOFTWARE);
    if (!host.renderer)
        return -1;
    SDL_StartTextInput();       // what a keyboard of the phone's own types
    const struct classic_osk_events osk = { type_text, osk_key, osk_erase };
    if (classic_osk_init(host.window, &osk) != 0)
        fprintf(stderr, "classic: no on-screen keyboard here\n");
    return 0;
}

int main(int argc, char **argv)
{
    (void)argc;         // an alarm starts us with launch parameters; Palm OS
    (void)argv;         // finds the alarm due by itself
    host.pressed = BTN_NONE;
    signal(SIGPIPE, SIG_IGN);
    // both before SDL, so the children have none of SDL's threads or files
    if (set_up_folders() != 0 || start_engine() != 0)
        return 1;
    register_with_sam();
    int result = 0;
    SDL_Thread *watcher = NULL;
    if (open_window() != 0 || !(watcher = SDL_CreateThread(watch_engine, "engine", NULL))) {
        fprintf(stderr, "classic: %s\n", SDL_GetError());
        result = 1;
    }
    ask_for_frame();
    for (int running = result == 0; running;) {
        SDL_Event e;
        if (!SDL_WaitEventTimeout(&e, host.pressed != BTN_NONE ? REPEAT_MS : 1000)) {
            if (classic_button_key(host.pressed))
                send_key(classic_button_key(host.pressed), 2);
            continue;
        }
        if (e.type == host.frame_event) {
            draw();
            continue;
        }
        switch (e.type) {
        case SDL_QUIT:
            running = 0;
            break;
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                if (host.pressed != BTN_NONE)
                    release();
                save();         // the card may be thrown away next
            }
            ask_for_frame();
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            if (e.button.button == SDL_BUTTON_LEFT)
                pointer(e.type, e.button.x, e.button.y);
            break;
        case SDL_MOUSEMOTION:
            pointer(e.type, e.motion.x, e.motion.y);
            break;
        case SDL_KEYDOWN:
        case SDL_KEYUP:
            key(&e.key);
            break;
        case SDL_TEXTINPUT:
            type_text(e.text.text);
            break;
        default:
            break;
        }
    }
    atomic_store(&host.stop, 1);
    if (watcher)
        SDL_WaitThread(watcher, NULL);
    stop_engine();
    classic_osk_quit();
    SDL_Quit();
    return result;
}
