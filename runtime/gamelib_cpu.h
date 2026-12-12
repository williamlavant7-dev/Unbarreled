// Which game code this CPU builds and loads (issue #7). Not in gamelib.h: that header is part of the game code's
// identity (the Makefile's GAMELIB_SRCS, the build cache's headers), and a change there rebuilds every player's.
#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "platform.h"

// An x86-64 CPU without AVX2, FMA or BMI2: the game code is built for x86-64-v2 on it (runtime/gamebuild.c
// gamebuild_cflags), and its id ends in "v2", so a build for one kind of CPU is never loaded on the other (a data
// folder moved to another PC is rebuilt instead). LARECOMP_X86_64_V2=1 (test): as on such a CPU.
static inline bool gamelib_cpu_v2(void) {
#if defined(__x86_64__) && !PLAT_IOS
    const char *e = getenv("LARECOMP_X86_64_V2");
    if (e && *e && strcmp(e, "0")) return true;
    __builtin_cpu_init();
    return !(__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma") && __builtin_cpu_supports("bmi2"));
#else
    return false;
#endif
}

// The id of the library for the game files in game_dir on this CPU: gamelib_full_id_for with GAMELIB_ID, "v2" added
// on such a CPU; false when exefs/main is unreadable.
static inline bool gamelib_cpu_full_id(const char *game_dir, char *out, size_t size) {
    char id[64];
    snprintf(id, sizeof id, "%s%s", GAMELIB_ID, gamelib_cpu_v2() ? "v2" : "");
    return gamelib_full_id_for(id, game_dir, out, size);
}
