// Helper threads for work the render thread would otherwise do alone, mid-frame, while the frame waits: decoding a
// big texture on the CPU (ASTC on GPUs without it: desktop NVIDIA / AMD). The work is split into n pieces; the helpers
// and the calling thread take pieces until none are left, and the call returns when all are done. One caller at a
// time: a second caller meanwhile (or n <= 1) runs its pieces itself, in order.
#pragma once

void wp_parallel(int n, void (*fn)(void *arg, int i), void *arg);
