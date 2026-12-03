// Host tests for the GL setup src/sdl_webos_shim.c does in SDL_SetVideoMode:
// which OpenGL ES profile it asks SDL2 for, and which renderer, for GL titles
// and for titles that draw into a software surface. The shim is linked as a
// library in front of tests/sdl2_stub.c, as it sits in front of sdl12-compat
// and SDL2 on a device. Each case runs in its own process, since the shim keeps
// its state in statics and the environment.
//
//   make test

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// the shim's
struct SDL_Surface;
struct SDL_Surface *SDL_SetVideoMode(int w, int h, int bpp, uint32_t flags);
// the stub's
extern int stub_attr[32];
extern int stub_attr_calls;
extern char stub_render_driver[32];
extern uint32_t stub_mode_flags;
extern int stub_mode_calls;
void stub_reset(void);

#define SDL_OPENGL 0x00000002u
#define PROFILE_MASK 21
#define MAJOR 17
#define MINOR 18
#define PROFILE_ES 0x0004

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void set_video_mode(uint32_t flags)
{
    stub_reset();
    // the panel size, so the shim does not ask SDL2 for it
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    CHECK(SDL_SetVideoMode(720, 1612, 32, flags) != NULL);
    CHECK(stub_mode_calls == 1);
}

static void software_surface_gets_gles2_and_its_renderer(void)
{
    unsetenv("SDL_RENDER_DRIVER");
    set_video_mode(0);
    CHECK(stub_attr[PROFILE_MASK] == PROFILE_ES);
    CHECK(stub_attr[MAJOR] == 2);
    CHECK(stub_attr[MINOR] == 0);
    CHECK(strcmp(stub_render_driver, "opengles2") == 0);
    CHECK(!(stub_mode_flags & SDL_OPENGL));
}

static void renderer_from_pdk_env_is_kept(void)
{
    setenv("SDL_RENDER_DRIVER", "software", 1);
    set_video_mode(0);
    CHECK(strcmp(stub_render_driver, "software") == 0);
    CHECK(stub_attr[PROFILE_MASK] == PROFILE_ES);
}

static void no_gles_leaves_sdl2_alone(void)
{
    unsetenv("SDL_RENDER_DRIVER");
    setenv("PDK_NO_GLES", "1", 1);
    set_video_mode(0);
    CHECK(stub_attr_calls == 0);
    CHECK(stub_render_driver[0] == 0);
}

static void gl_title_gets_its_profile_but_no_renderer(void)
{
    unsetenv("SDL_RENDER_DRIVER");
    setenv("PDK_GLES_VERSION", "1", 1);
    set_video_mode(SDL_OPENGL);
    CHECK(stub_attr[PROFILE_MASK] == PROFILE_ES);
    CHECK(stub_attr[MAJOR] == 1);
    CHECK(stub_attr[MINOR] == 1);
    CHECK(stub_render_driver[0] == 0);
    CHECK(stub_mode_flags & SDL_OPENGL);
}

static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    if (pid == 0) {
        test();
        fflush(stdout);
        _exit(failures ? 1 : 0);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("FAIL %s\n", name);
        return 1;
    }
    printf("ok   %s\n", name);
    return 0;
}

int main(void)
{
    int failed = 0;
    failed += run("software surface gets GLES 2 and its renderer",
                  software_surface_gets_gles2_and_its_renderer);
    failed += run("a renderer from pdk.env is kept", renderer_from_pdk_env_is_kept);
    failed += run("PDK_NO_GLES leaves SDL2 alone", no_gles_leaves_sdl2_alone);
    failed += run("a GL title gets its profile but no renderer",
                  gl_title_gets_its_profile_but_no_renderer);
    printf("%s\n", failed ? "FAILED" : "all passed");
    return failed != 0;
}
