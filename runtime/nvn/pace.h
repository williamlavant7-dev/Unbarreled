// Frame pacing's measurements, shared by both backends (pace.c): each frame's times for Show FPS's advanced information,
// the stats line, frame generation and Dynamic resolution.
#pragma once
#include <stdbool.h>
#include <stdint.h>

void pace_frame(void);  // once per presented frame, on the presenting thread
uint64_t pace_frames_over(void);  // (stats) frames over 60 fps's budget since the last call
// any thread: a one-off stall (a load, a save commit, ...; why: what it was): the next second's frames don't count
// toward the CPU's slow frames (pace.c pace_cpu_frames)
void pace_hitch(const char *why);
// any thread: a user setting that changes the GPU's load ("resolution", "upscaler", "anti-aliasing", "FPS target"; not
// Dynamic's own steps): what was counted starts over (pace.c)
void pace_settings_changed(const char *what);
