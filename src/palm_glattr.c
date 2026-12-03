// palm_glattr - Palm's numbering of the SDL 1.2 GL attributes; see palm_glattr.h.
#include "palm_glattr.h"

int palm_glattr_to_sdl12(int attr)
{
    switch (attr) {
    case PALM_GL_RETAINED_BACKING:
    case PALM_GL_CONTEXT_MAJOR_VERSION:
    case PALM_GL_CONTEXT_MINOR_VERSION:
        return -1;
    case PALM_GL_SWAP_CONTROL:
        return SDL12_GL_SWAP_CONTROL;
    default:
        return attr;
    }
}
