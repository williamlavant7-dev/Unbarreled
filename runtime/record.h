// Video recording (F12): every frame the game draws and all of its sound, into an MP4 in the recordings folder
// (runtime/hle/record.c; the frames from runtime/nvn/vulkan/capture.c or runtime/nvn/capture.m, the sound from
// runtime/services/audio.c).
//
// Nothing is dropped: the recording runs on the game's own clock, one video frame per game frame. When the PC can't
// keep up (encoding, a slow GPU) the game slows down while recording instead - DKCR steps its world a fixed amount per
// frame, and Unity's clock goes by the frames too meanwhile (runtime/hle/hooks.c clock_update), so the video still plays
// at full speed and smooth. Its sound is locked to the frames recorded (the audio
// output waits for the video, and each frame for the sound before it), so the two stay in step however slow the game
// ran.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

// What recording does on this system: nothing on iOS, pictures only where FFmpeg has no video encoder built in
// (tools/linux/build_deps.sh). The menu and F12 offer only that.
#if defined(__APPLE__) && TARGET_OS_IPHONE
#define REC_AVAILABLE 0
#else
#define REC_AVAILABLE 1
#endif
#if defined(_WIN32) || (defined(__APPLE__) && !TARGET_OS_IPHONE)
#define REC_VIDEO 1
#else
#define REC_VIDEO 0
#endif
const char *rec_encoder_used(void);  // the video encoder of the recording running or the last one ("NVIDIA NVENC, H.264")
const char *rec_last_error(void);    // why the last recording couldn't start or finish ("" when it did)
void rec_fail(const char *why);      // it couldn't start: why, shown as the last error
#define REC_AUTO_MBPS_MAX 500          // the Auto bitrate at most (8K at 60 fps; the encoders stop at 800)
bool rec_error_recent(void);
void rec_pause_toggle(void);  // (Shift+F12) the recording leaves frames and sound out until it's toggled again
bool rec_paused(void);
typedef struct {
    bool running, paused;
    double seconds;        // the video's length so far
    uint64_t frames, repeats;  // frames written (repeats: the last frame again, while the game drew nothing)
    uint64_t bytes;        // written so far, all parts
    int part;              // the file being written (1 without splitting)
    double mbps;           // the average so far (not running: the last recording's)
} RecStats;
void rec_stats(RecStats *st);
// the folder videos go to (Settings > Recording, or the recordings folder next to the exe)
void rec_folder(char *buf, size_t cap);         // that happened in the last few seconds (the overlay says so)
bool rec_combo_ok(int format, int codec, int acodec, bool audio);  // the file type takes those codecs (REC_FMT_*, ...)
void rec_toggle(void);     // any thread: start, or stop, at the next game frame
bool rec_wanted(void);
bool rec_running(void);    // (the overlay's REC mark)
double rec_seconds(void);  // the recording's length so far

// render thread (capture.c, capture.m)
void rec_test_frame(void);  // each game frame: the tests' switches
// A new recording's size: the picture's shape (pw x ph in the window) at the height chosen. false: too small
bool rec_picture_size(double pw, double ph, uint32_t *w, uint32_t *h);
// hdr: {white, peak} nits - frames come as RGBA16 PQ BT.2020 (else BGRA8)
bool rec_start(uint32_t w, uint32_t h, int hz, const float *hdr);  // false: couldn't (logged; the toggle is off again)
void rec_stop(void);                             // after the last frame: the file is finished on the encoder's thread
void rec_video_wait(void);                        // before a capture: the sound so far has come in
uint64_t rec_next_frame(void);                   // the index the next captured frame gets (the audio waits for these)
void rec_frame(uint64_t index, const void *pixels, uint32_t stride);  // copied; blocks while the encoder is behind

// audio output thread (audio.c): before a block of samples plays, then the block
void rec_audio_wait(uint32_t frames, uint32_t rate);
void rec_audio(const int16_t *s, uint32_t frames, uint32_t ch, uint32_t rate);
