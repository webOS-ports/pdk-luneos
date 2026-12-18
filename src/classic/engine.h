// Palm OS itself, in a process of its own: see engine.c.
#ifndef CLASSIC_ENGINE_H
#define CLASSIC_ENGINE_H

#include "classic_util.h"

// Run Palm OS in the calling process, drawing into fb (PALM_FB_BYTES, shared
// with the host). Returns only when it could not be started.
int classic_engine_run(const struct classic_dirs *dirs, void *fb, const char *app_id);

#endif
