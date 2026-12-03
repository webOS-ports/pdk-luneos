// palm_glattr - Palm's numbering of the SDL 1.2 GL attributes.
//
// Palm's SDL 1.2 added SDL_GL_RETAINED_BACKING (16), SDL_GL_CONTEXT_MAJOR_VERSION
// (17) and SDL_GL_CONTEXT_MINOR_VERSION (18) after SDL_GL_ACCELERATED_VISUAL, and
// so moved SDL_GL_SWAP_CONTROL from 16 to 19. PDK titles were built against
// Palm's headers; sdl12-compat knows the stock numbering, and refuses 17 and up.
#ifndef PALM_GLATTR_H
#define PALM_GLATTR_H

#define PALM_GL_RETAINED_BACKING        16
#define PALM_GL_CONTEXT_MAJOR_VERSION   17
#define PALM_GL_CONTEXT_MINOR_VERSION   18
#define PALM_GL_SWAP_CONTROL            19

#define SDL12_GL_SWAP_CONTROL           16

// The stock SDL 1.2 attribute for a Palm one, or -1 for one that only Palm's SDL
// had (retained backing, the context version), which the shim answers itself.
int palm_glattr_to_sdl12(int attr);

#endif
