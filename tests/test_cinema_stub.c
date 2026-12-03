// Host test for src/sdl_cinema_stub.c: the stub must report success the way
// Palm's libSDL_cinema did (non-zero), and a clip it accepts must end at once
// with the SDL 1.2 SDL_USEREVENT the titles wait for.
//
//   make test

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int CIN_Init(void);
int CIN_DeInit(void);
int CIN_LoadCIN(const char *path);
int CIN_Play(void);
int CIN_Pause(void);
int CIN_Stop(void);

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// Stands in for sdl12-compat's SDL_PushEvent; the stub finds it with dlsym.
static int pushed;
static unsigned char last[64];
int SDL_PushEvent(void *event);
int SDL_PushEvent(void *event)
{
    pushed++;
    memcpy(last, event, sizeof(last));
    return 0;
}

int main(void)
{
    CHECK(CIN_Init() != 0);
    CHECK(CIN_LoadCIN("./logo.mov") != 0);
    CHECK(CIN_LoadCIN(NULL) != 0);

    pushed = 0;
    memset(last, 0xff, sizeof(last));
    CIN_Play();
    CHECK(pushed == 1);
    CHECK(last[0] == 24);            // SDL 1.2 SDL_USEREVENT
    int code;
    memcpy(&code, last + offsetof(struct { uint8_t t; int c; }, c), sizeof(code));
    CHECK(code == 0xE000);           // what Asphalt 5 tests for

    pushed = 0;
    CIN_Pause();
    CIN_Stop();
    CIN_DeInit();
    CHECK(pushed == 0);

    printf("%s (%d failed)\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
}
