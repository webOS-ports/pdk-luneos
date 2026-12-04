// libSDL_cinema stub.
//
// Palm's libSDL_cinema played back intro/cutscene video by talking to the webOS
// media service through libmedia-api (com.palm.mediad over luna-service1). None of
// that exists on LuneOS, so the real library's CIN_Init() fails.
//
// That failure is not cosmetic. NFS Undercover's midp::RuntimePalm::initRuntimePalm()
// does:
//
//     bl    CIN_Init
//     cmp   r3, #0
//     movne r2, #0        ; r2 = (result == 0)  -- a logical NOT
//     moveq r2, #1
//     cmp   r1, #0
//     beq   continue      ; result != 0 -> carry on
//     b     bail          ; result == 0 -> return early, SILENTLY
//
// Note the polarity: this API returns NON-ZERO for success, so a stub that
// helpfully returns 0 reproduces the exact failure it was meant to avoid.
//
// and the bail path skips construction of DisplayPalm further down. The MIDlet's
// Display is then never registered, midp::Display::getDisplay() returns NULL, and
// MonkeyApp::startApp() makes a virtual call through it and segfaults. A silent
// video-init failure therefore presents as a null-pointer crash much later.
//
// This stub reports a successful init so startup proceeds, accepts every clip,
// and has CIN_Play end it straight after, the way the real library signalled the
// end of a clip (see CIN_Play), so the game goes on as if its video had played.

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int verbose(void)
{
    static int v = -1;
    if (v < 0) v = getenv("PDK_CINEMA_DEBUG") ? 1 : 0;
    return v;
}

#define TRACE(...) do { if (verbose()) { \
    fprintf(stderr, "[cinema-stub] " __VA_ARGS__); fputc('\n', stderr); } } while (0)

// NON-ZERO == success (see the disassembly above). Callers abandon their entire
// startup if this returns 0.
int CIN_Init(void)
{
    TRACE("CIN_Init -> 1 (pretending video playback is available)");
    return 1;
}

int CIN_DeInit(void)
{
    TRACE("CIN_DeInit");
    return 0;
}

// Like CIN_Init, this returns NON-ZERO for success: every title checked tests the
// result against zero and plays the clip on non-zero. Shrek Kart HD, for one:
//
//     bl    CIN_LoadCIN
//     cmp   r0, #0
//     bne   play          ; CIN_Play, then SDL_WaitEvent until type 24
//                         ; (SDL_USEREVENT): the real library's end of clip
//
// The -1 this used to return therefore read as "loaded", and the title waited
// for the end of a clip that never played: a blank card (Shrek Kart, Asphalt 6,
// HAWX, Let's Golf, NFL 2010, Atlantis Sky Patrol, Brothers in Arms 2, ...).
// Refusing the clip with 0 lets most of them skip it, but takes a path the
// titles were rarely run down (Brothers in Arms 2 still stalls on it), so the
// clip is accepted and CIN_Play ends it.
int CIN_LoadCIN(const char *path)
{
    TRACE("CIN_LoadCIN(%s) -> 1 (clip accepted, ends at once)", path ? path : "(null)");
    return 1;
}

// SDL 1.2's SDL_UserEvent. The titles wait for one when a clip ends; Shrek Kart
// HD checks its type and nothing else, but Asphalt 5 also wants its code to be
// 0xE000 and takes any other SDL_USEREVENT for something else:
//
//     ldrb  r3, [sp, #4]    ; event.type
//     ...                   ; jump table: 24 (SDL_USEREVENT) ->
//     ldr   r3, [sp, #8]    ; event.user.code
//     cmp   r3, #0xE000
//     bne   next_event
//     bl    CIN_Stop        ; the clip is over
//
// With code 0 it never saw its intro end and cleared a black screen for ever.
#define SDL12_USEREVENT 24
#define CIN_END_OF_CLIP 0xE000
typedef struct {
    uint8_t type;
    int code;
    void *data1;
    void *data2;
} SDL12_UserEvent;
typedef union {
    uint8_t type;
    SDL12_UserEvent user;
    uint8_t pad[64];
} SDL12_Event;

// End the clip shortly after it starts, from a thread of its own. The real
// library played the clip and only then posted the event; a title may empty its
// queue right after CIN_Play and only then wait. Modern Combat: Sandstorm does:
//
//     bl    CIN_Play
//   1: bl   SDL_PollEvent       ; drop whatever is queued
//     cmp   r0, #0
//     bne   1b
//     ...                       ; then SDL_WaitEvent until a key, a tap or
//                               ; SDL_USEREVENT
//
// so an event posted inside CIN_Play is thrown away, and the card stays black
// until the owner taps it. sdl12-compat's SDL_PushEvent takes its queue lock
// and SDL_WaitEvent polls the queue, so posting from another thread is safe.
// SDL_PushEvent is sdl12-compat's, already loaded by the title; if it is not
// there, there is no event loop to wait in either.
#define CIN_END_DELAY_MS 100

static void *end_clip(void *unused)
{
    (void)unused;
    const struct timespec delay = { 0, CIN_END_DELAY_MS * 1000000L };
    nanosleep(&delay, NULL);

    int (*push)(void *);
    void *sym = dlsym(RTLD_DEFAULT, "SDL_PushEvent");
    memcpy(&push, &sym, sizeof(push));  // POSIX dlsym idiom, without the ISO C cast
    SDL12_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.user.type = SDL12_USEREVENT;
    ev.user.code = CIN_END_OF_CLIP;
    const int r = push ? push(&ev) : -1;
    TRACE("end of clip: posted SDL_USEREVENT (%d)", r);
    return NULL;
}

int CIN_Play(void)
{
    pthread_t t;
    pthread_attr_t attr;
    int r = pthread_attr_init(&attr);
    if (r == 0) {
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        r = pthread_create(&t, &attr, end_clip, NULL);
        pthread_attr_destroy(&attr);
    }
    if (r != 0)
        end_clip(NULL);         // no thread: post it now, as before
    TRACE("CIN_Play -> 0 (clip ends in %d ms)", r ? 0 : CIN_END_DELAY_MS);
    return 0;
}

int CIN_Pause(void)
{
    TRACE("CIN_Pause");
    return 0;
}

int CIN_Stop(void)
{
    TRACE("CIN_Stop");
    return 0;
}
