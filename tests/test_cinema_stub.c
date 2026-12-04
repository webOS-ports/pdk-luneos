// Host test for src/sdl_cinema_stub.c: the stub must report success the way
// Palm's libSDL_cinema did (non-zero), and a clip it accepts must end straight
// after CIN_Play returns, not inside it, with the SDL 1.2 SDL_USEREVENT the
// titles wait for.
//
//   make test

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

int CIN_Init(void);
int CIN_DeInit(void);
int CIN_LoadCIN(const char *path);
int CIN_Play(void);
int CIN_Pause(void);
int CIN_Stop(void);

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// Stands in for sdl12-compat's SDL_PushEvent; the stub finds it with dlsym and
// calls it from a thread of its own.
static volatile int pushed;
static unsigned char last[64];
int SDL_PushEvent(void *event);
int SDL_PushEvent(void *event)
{
    memcpy(last, event, sizeof(last));
    __atomic_add_fetch(&pushed, 1, __ATOMIC_SEQ_CST);
    return 0;
}

static int pushed_now(void)
{
    return __atomic_load_n(&pushed, __ATOMIC_SEQ_CST);
}

// waits up to two seconds for the n-th event
static int wait_pushed(int n)
{
    const struct timespec tick = { 0, 10 * 1000000L };
    for (int i = 0; i < 200 && pushed_now() < n; i++)
        nanosleep(&tick, NULL);
    return pushed_now();
}

int main(void)
{
    CHECK(CIN_Init() != 0);
    CHECK(CIN_LoadCIN("./logo.mov") != 0);
    CHECK(CIN_LoadCIN(NULL) != 0);

    memset(last, 0xff, sizeof(last));
    CIN_Play();
    // not yet: Sandstorm empties its queue right after CIN_Play
    CHECK(pushed_now() == 0);
    CHECK(wait_pushed(1) == 1);
    CHECK(last[0] == 24);            // SDL 1.2 SDL_USEREVENT
    int code;
    memcpy(&code, last + offsetof(struct { uint8_t t; int c; }, c), sizeof(code));
    CHECK(code == 0xE000);           // what Asphalt 5 tests for

    CIN_Pause();
    CIN_Stop();
    CIN_DeInit();
    const struct timespec settle = { 0, 300 * 1000000L };
    nanosleep(&settle, NULL);
    CHECK(pushed_now() == 1);        // only CIN_Play ends a clip

    printf("%s (%d failed)\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
}
