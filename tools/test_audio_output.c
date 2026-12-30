#include "audio_output_mode.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>

int main(void) {
    unsigned n = 0;
    assert(AUDIO_OUT_STEREO == 0 && AUDIO_OUT_51 == 1 && AUDIO_OUT_NATIVE_51 == 2 && N_AUDIO_OUTS == 3); ++n;
    const int choices[] = {INT_MIN, -1, 0, 1, 2, 3, 42, INT_MAX};
    const int channels[] = {1, 2, 6, 8};
    for (unsigned i = 0; i < sizeof choices / sizeof *choices; ++i) {
        const int request = choices[i];
        int normalized = request >= 0 && request <= 2 ? request : 0;
        assert(audio_output_normalize(request) == normalized); ++n;
        for (int support = 0; support < 2; ++support) {
            int boot = normalized == 2 && !support ? 1 : normalized;
            assert(audio_output_boot_mode(request, support) == boot); ++n;
            for (int active = 0; active < 3; ++active) {
                int next = active == 2 || boot == 2 ? active : boot;
                assert(audio_output_live_mode(active, request, support) == next); ++n;
                assert(audio_output_restart_needed(active, request, support) == (active != boot && (active == 2 || boot == 2))); ++n;
                assert(audio_output_renderer_channels(active) == (active == 0 ? 2 : 6)); ++n;
                for (unsigned c = 0; c < sizeof channels / sizeof *channels; ++c) {
                    int ch = channels[c];
                    int out = audio_output_stream_channels(active, ch);
                    assert(out == (active == 1 && ch == 2 ? 6 : ch)); ++n;
                }
            }
        }
    }
    /* Preserve legacy live switch; a pending native selection keeps the last
       active legacy mode; leaving native never reinterprets its 6ch buffers. */
    int active = audio_output_boot_mode(0, true);
    active = audio_output_live_mode(active, 1, true); assert(active == 1); ++n;
    active = audio_output_live_mode(active, 2, true); assert(active == 1); ++n;
    assert(audio_output_restart_needed(active, 2, true)); ++n;
    active = audio_output_boot_mode(2, true); assert(active == 2); ++n;
    active = audio_output_live_mode(active, 0, true); assert(active == 2); ++n;
    assert(audio_output_stream_channels(active, 6) == 6); ++n;
    assert(audio_output_restart_needed(active, 0, true)); ++n;
    assert(!audio_output_restart_needed(active, 2, true)); ++n;
    assert(audio_output_boot_mode(0, true) == 0); ++n;
    assert(audio_output_boot_mode(2, false) == 1); ++n;
    puts("Audio mode tests passed.");
    printf("Checks: %u\n", n);
    return 0;
}
