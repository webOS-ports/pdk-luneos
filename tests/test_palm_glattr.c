// Host tests for src/palm_glattr.c: Palm's SDL 1.2 GL attribute numbers, mapped
// onto the stock ones sdl12-compat knows.
//
//   make test

#include <stdio.h>

#include "../src/palm_glattr.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void)
{
    // SDL_GL_RED_SIZE (0) .. SDL_GL_ACCELERATED_VISUAL (15) are the same in both
    for (int a = 0; a <= 15; a++)
        CHECK(palm_glattr_to_sdl12(a) == a);

    // only Palm's SDL had these; the shim answers them
    CHECK(palm_glattr_to_sdl12(PALM_GL_RETAINED_BACKING) == -1);
    CHECK(palm_glattr_to_sdl12(PALM_GL_CONTEXT_MAJOR_VERSION) == -1);
    CHECK(palm_glattr_to_sdl12(PALM_GL_CONTEXT_MINOR_VERSION) == -1);

    // Palm's 19 is stock SDL 1.2's 16
    CHECK(palm_glattr_to_sdl12(PALM_GL_SWAP_CONTROL) == SDL12_GL_SWAP_CONTROL);
    CHECK(SDL12_GL_SWAP_CONTROL == 16);

    // past Palm's range, left for sdl12-compat to refuse
    CHECK(palm_glattr_to_sdl12(20) == 20);
    CHECK(palm_glattr_to_sdl12(-1) == -1);

    if (failures) {
        printf("test_palm_glattr: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_palm_glattr: all passed\n");
    return 0;
}
