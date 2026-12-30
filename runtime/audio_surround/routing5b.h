#pragma once
// Pure dry routing arithmetic. The caller supplies verified scalar inputs.
// Output order: FL FR FC LFE SL SR. No output mutation on error.
// Internal host interface; no private DLL ABI or executable-patching API.
int route5b_hybrid(double center, double x, double projectedZ,
                   double span, double level, double* out) noexcept;
