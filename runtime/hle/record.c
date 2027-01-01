// Video recording (F12): runtime/record.h says how it keeps every frame; the encoder (FFmpeg, the Recording tab's
// choices) is at the end.
//
// Frames come in from the render thread numbered (rec_next_frame when captured, rec_frame once the GPU has copied
// them out, a few frames later), the sound from the audio output thread. The encoder thread writes them in order,
// video frame i at i / hz seconds and sample n at n / 48000 - so the file is one frame per game frame and its sound
// in step with them, whatever the real time between them was.
//
// When the game draws nothing for a second (a long load, or anything that waits for its sound thread) the sound would
// wait for frames forever: the last frame is written again then, one per frame of sound, as the window shows it.
//   LARECOMP_REC_DIR=<dir>  where recordings go (default: the recordings folder next to the exe)
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../hle.h"
#include "../record.h"
#include "../settings.h"

#define REC_RATE 48000          // the recording's sound: 48 kHz stereo (the game's own output)
#define REC_QFRAMES 6           // video frames waiting for the encoder before the game waits for it (past 4K: half, 133 MB each)
#define REC_ITEMS 1024          // frames and repeats waiting (in order of index): 4 s of repeats at 240 fps
#define REC_AUDIO (REC_RATE * 4)  // the sound waiting, in sample frames
#define REC_LEAD 3              // frames of sound allowed ahead of the frames captured
#define REC_STALL_NS 1000000000ull

static _Atomic bool want, running, paused;
static _Atomic uint64_t st_written, st_repeats, st_bytes;  // (rec_stats: frames in the file(s), repeats, bytes)
static _Atomic int st_part;
static uint64_t limit_frames;  // (Stop after: the frames a recording stops at, 0 none)
static double last_mbps;       // (the last recording's average: the menu's estimate)
static _Atomic uint64_t v_next;           // the index the next frame gets (captured or repeated)
static _Atomic uint64_t last_capture_ns;  // (the stall rule above)
static _Atomic uint64_t last_audio_ns;    // (rec_video_wait: whether there is sound to wait for)
static int rec_hz;
static uint32_t vw, vh, bpp = 4;  // (bpp: 8 for HDR's RGBA16)
static float hdr_nits[2];          // (HDR: white and peak; 0 SDR)

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static struct { uint64_t idx; uint8_t *data; bool used; } items[REC_ITEMS];  // data NULL: the previous frame again
static uint8_t *bufs[REC_QFRAMES];
static bool buf_busy[REC_QFRAMES];
static int nbufs = REC_QFRAMES;
static bool leaving;                      // (the program closing)
static int16_t *audio;                    // ring, stereo
static uint64_t a_in, a_out;              // sample frames handed in / written (a_in: the recording's sound position)
static bool stopping;
static bool with_audio;  // (the Recording tab's Sound: off, nothing waits for the sound)
static pthread_t enc;
static bool enc_started;

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

bool rec_wanted(void) { return atomic_load(&want); }
bool rec_running(void) { return atomic_load(&running); }
double rec_seconds(void) { return rec_running() && rec_hz ? (double)atomic_load(&v_next) / rec_hz : 0; }
bool rec_paused(void) { return atomic_load(&running) && atomic_load(&paused); }
// Pausing leaves the frames and the sound out together: the file goes on from where it stopped, in step.
void rec_pause_toggle(void) {
    if (!atomic_load(&running)) return;
    bool p = !atomic_load(&paused);
    if (!p) atomic_store(&last_capture_ns, now_ns());  // (the pause isn't a stall)
    atomic_store(&paused, p);
    LOG("[rec] %s at %.1f s\n", p ? "paused" : "resumed", rec_seconds());
}
void rec_stats(RecStats *st) {
    memset(st, 0, sizeof *st);
    st->running = rec_running(), st->paused = rec_paused();
    st->seconds = rec_seconds();
    st->frames = atomic_load(&st_written), st->repeats = atomic_load(&st_repeats);
    st->bytes = atomic_load(&st_bytes), st->part = atomic_load(&st_part);
    double sec = rec_hz ? (double)st->frames / rec_hz : 0;
    st->mbps = st->running ? (sec > 1 ? (double)st->bytes * 8 / sec / 1e6 : 0) : last_mbps;
}
void rec_toggle(void) {
    if (!REC_AVAILABLE) { LOG("[rec] video recording isn't available on this platform\n"); return; }
    bool on = !atomic_load(&want);
    atomic_store(&want, on);
    LOG("[rec] %s\n", on ? "start asked" : "stop asked");
}
//   LARECOMP_REC_AT=<start>,<stop>  (tests) toggle the recording at those game frames, as F12 does
//   LARECOMP_REC_PAUSE_AT=<a>,<b>   (tests) pause and resume it at those game frames, as Shift+F12 does
void rec_test_frame(void) {
    static long at[2] = {-1, -1}, pause_at[2];
    static uint64_t frame;
    if (at[0] < 0) {
        const char *e = getenv("LARECOMP_REC_AT");
        at[0] = at[1] = 0;
        if (e) sscanf(e, "%ld,%ld", &at[0], &at[1]);
        if ((e = getenv("LARECOMP_REC_PAUSE_AT"))) sscanf(e, "%ld,%ld", &pause_at[0], &pause_at[1]);
    }
    frame++;
    if ((at[0] && (long)frame == at[0]) || (at[1] && (long)frame == at[1])) rec_toggle();
    if ((pause_at[0] && (long)frame == pause_at[0]) || (pause_at[1] && (long)frame == pause_at[1])) rec_pause_toggle();
}
// The height chosen in Settings > Recording (Window: the picture's size as it is), within 4K (8K with that chosen) and even
bool rec_picture_size(double pw, double ph, uint32_t *w, uint32_t *h) {
    static const double heights[N_REC_SIZES] = {0, 720, 1080, 1440, 2160, 4320};
    int rs = g_settings.rec_size >= 0 && g_settings.rec_size < N_REC_SIZES ? g_settings.rec_size : REC_SIZE_WINDOW;
    double s = heights[rs] > 0 && ph > 0 ? heights[rs] / ph : 1, most = rs == REC_SIZE_4320 ? 2 : 1;
    pw *= s, ph *= s, s = 1;
    if (pw > 3840 * most) s = 3840 * most / pw;
    if (ph * s > 2160 * most) s = 2160 * most / ph;
    *w = (uint32_t)(pw * s) & ~1u, *h = (uint32_t)(ph * s) & ~1u;
    return *w >= 16 && *h >= 16;
}
// Before a frame is captured: the sound the frames before it go with has come in. The game's sound plays to the sound
// device's clock and its frames to the vsync timer's, and those drift apart (a test run without a device, timed by
// sleeps, fell 250 ms behind every 5 s): so the frames wait for the sound too, and it never has to be padded. Not
// while there's no sound coming (no output open, or none for a moment): then the frames go on alone.
void rec_video_wait(void) {
    if (!atomic_load(&running) || !with_audio || atomic_load(&paused)) return;
    for (int i = 0; i < 1000; i++) {  // (a second at most)
        uint64_t v = atomic_load(&v_next);
        if (v < REC_LEAD || now_ns() - atomic_load(&last_audio_ns) > 250000000ull) return;
        pthread_mutex_lock(&lock);
        uint64_t a = a_in;
        pthread_mutex_unlock(&lock);
        if (a >= (v - REC_LEAD) * REC_RATE / (uint64_t)rec_hz) return;
        struct timespec ts = {0, 1000000};
        nanosleep(&ts, NULL);
    }
}

uint64_t rec_next_frame(void) {
    atomic_store(&last_capture_ns, now_ns());
    uint64_t i = atomic_fetch_add(&v_next, 1);
    if (limit_frames && i + 1 == limit_frames) {  // (Stop after: this frame is the last)
        LOG("[rec] the length limit (%d min) stops it\n", g_settings.rec_limit_min);
        atomic_store(&want, false);
    }
    return i;
}

// (lock held) false: no room. A repeat leaves REC_QFRAMES places: frames captured before it can still be on their way
// (capture.c / capture.m CAP_SLOTS), and the encoder takes them in order. With the list filled by repeats in a
// long stall, the frame it was waiting for had no place, and the game and the encoder waited for each other for good.
static bool item_add(uint64_t idx, uint8_t *data) {
    int left = data ? 0 : REC_QFRAMES;
    for (int i = 0; i < REC_ITEMS; i++)
        if (!items[i].used && left-- <= 0) { items[i].idx = idx, items[i].data = data, items[i].used = true; return true; }
    return false;
}

void rec_frame(uint64_t index, const void *pixels, uint32_t stride) {
    pthread_mutex_lock(&lock);
    int b = -1;
    for (;;) {  // (the game waits here while the encoder is behind: that's what keeps every frame)
        if (!atomic_load(&running)) { pthread_mutex_unlock(&lock); return; }
        for (int i = 0; i < nbufs && b < 0; i++) if (!buf_busy[i]) b = i;
        if (b >= 0) break;
        pthread_cond_wait(&cond, &lock);
    }
    buf_busy[b] = true;
    pthread_mutex_unlock(&lock);
    for (uint32_t y = 0; y < vh; y++) memcpy(bufs[b] + (size_t)y * vw * bpp, (const uint8_t *)pixels + (size_t)y * stride, (size_t)vw * bpp);
    pthread_mutex_lock(&lock);
    while (!item_add(index, bufs[b]) && atomic_load(&running)) pthread_cond_wait(&cond, &lock);
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
}

// Where the next sample goes: after a gap in the sound (no output, a reboot) it catches up with the frames, so what
// comes after is in step again.
static uint64_t audio_pos(uint64_t frames_done) {
    uint64_t v = frames_done * REC_RATE / (uint64_t)rec_hz;
    return a_in + REC_RATE / 4 < v ? v : a_in;
}

void rec_audio_wait(uint32_t frames, uint32_t rate) {
    if (!atomic_load(&running) || !with_audio || atomic_load(&paused)) return;
    uint64_t n = rate == REC_RATE ? frames : (uint64_t)frames * REC_RATE / (rate ? rate : REC_RATE);
    for (;;) {
        if (!atomic_load(&running) || atomic_load(&paused)) return;
        uint64_t v = atomic_load(&v_next);
        pthread_mutex_lock(&lock);
        uint64_t pos = audio_pos(v);
        pthread_mutex_unlock(&lock);
        uint64_t vt = v * REC_RATE / (uint64_t)rec_hz;
        if (pos + n <= vt + REC_LEAD * REC_RATE / (uint64_t)rec_hz || pos <= vt) return;  // (or the frames wait on it)
        extern bool ui_window_focused(void);
        bool paused = g_settings.pause_unfocused && !ui_window_focused();  // (the game is still on purpose: wait too)
        if (!paused && now_ns() - atomic_load(&last_capture_ns) > REC_STALL_NS) {
            pthread_mutex_lock(&lock);
            bool ok = atomic_load(&running) && item_add(atomic_load(&v_next), NULL);
            if (ok) atomic_fetch_add(&v_next, 1), pthread_cond_broadcast(&cond);
            pthread_mutex_unlock(&lock);
            if (ok) continue;
        }
        struct timespec ts = {0, 1000000};
        nanosleep(&ts, NULL);
    }
}

void rec_audio(const int16_t *s, uint32_t frames, uint32_t ch, uint32_t rate) {
    if (!atomic_load(&running) || !with_audio || atomic_load(&paused) || !s || !frames) return;
    if (!rate) rate = REC_RATE;
    uint64_t n = rate == REC_RATE ? frames : (uint64_t)frames * REC_RATE / rate;
    pthread_mutex_lock(&lock);
    uint64_t pos = audio_pos(atomic_load(&v_next));
    while (atomic_load(&running) && pos + n - a_out > REC_AUDIO) pthread_cond_wait(&cond, &lock);
    if (!atomic_load(&running)) { pthread_mutex_unlock(&lock); return; }
    for (; a_in < pos; a_in++) audio[(a_in % REC_AUDIO) * 2] = audio[(a_in % REC_AUDIO) * 2 + 1] = 0;  // (a gap: silence)
    for (uint64_t i = 0; i < n; i++, a_in++) {
        const int16_t *f = s + (size_t)(rate == REC_RATE ? i : i * rate / REC_RATE) * ch;
        int L, R;
        if (ch == 1) L = R = f[0];
        else if (ch >= 6) {  // (FL FR FC LFE BL BR, as the game's 5.1 mix is folded down in audio.c)
            L = (int)(f[0] + 0.707f * f[2] + 0.251f * f[3] + 0.707f * f[4]);
            R = (int)(f[1] + 0.707f * f[2] + 0.251f * f[3] + 0.707f * f[5]);
        } else L = f[0], R = f[1];
        int16_t *d = audio + (a_in % REC_AUDIO) * 2;
        d[0] = (int16_t)(L < -32768 ? -32768 : L > 32767 ? 32767 : L);
        d[1] = (int16_t)(R < -32768 ? -32768 : R > 32767 ? 32767 : R);
    }
    atomic_store(&last_audio_ns, now_ns());
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
}


// ------------------------------------------------------------------ the encoder (FFmpeg)
// The video goes to the GPU's encoder: NVIDIA's NVENC or AMD's AMF directly (their own rate controls and presets), or
// Windows' Media Foundation (any GPU's, Intel's too). Auto takes the first of those that opens for the codec. A Mac has
// one, Apple's VideoToolbox. The frames are converted to NV12 (BT.709, limited range) here, the sound from the game's 48 kHz s16 to what the sound
// encoder takes.
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#endif

static char rec_path[1024];
static int open_result;  // 0 opening, 1 open, -1 failed
static char enc_used[96], last_error[160];
const char *rec_encoder_used(void) { return enc_used; }
const char *rec_last_error(void) { return last_error; }
static _Atomic uint64_t error_ns;  // (when it went wrong: the overlay shows why for a few seconds)
bool rec_error_recent(void) { uint64_t t = atomic_load(&error_ns); return t && now_ns() - t < 5000000000ull; }

static AVFormatContext *oc;
static AVCodecContext *vc, *ac;
static AVStream *vst, *ast;
static struct SwsContext *sws;
static SwrContext *swr;
static AVAudioFifo *fifo;
static AVFrame *vf, *af;
static AVPacket *pkt;
static int64_t a_pts;  // sound samples encoded, at ac->sample_rate
static bool have_frame;
// Splitting (Settings > Recording): each part is a file of its own, its video from frame v_base and its sound from
// sample a_base - the frames and sound in step at that cut, as in one file.
static uint64_t v_base, a_base;
static char rec_base[1024];   // the path without the part number and extension
static uint64_t parts_bytes;  // (the parts finished)
// Image sequence (File type PNG): the folder rec_base, a picture a frame (seq_frames written) and the sound as audio.wav
static bool seq;
static uint64_t seq_bytes;

static const char *const fmt_names[N_REC_FMTS] = {"mp4", "matroska", "mov", "wav"};
static const char *const fmt_ext[N_REC_FMTS] = {"mp4", "mkv", "mov", "png"};
static const enum AVCodecID vcodec_ids[N_REC_CODECS] = {AV_CODEC_ID_H264, AV_CODEC_ID_HEVC, AV_CODEC_ID_AV1};
static const enum AVCodecID acodec_ids[N_REC_ACODECS] = {AV_CODEC_ID_AAC, AV_CODEC_ID_OPUS, AV_CODEC_ID_FLAC, AV_CODEC_ID_PCM_S16LE};
static const char *const acodec_names[N_REC_ACODECS] = {"aac", "opus", "flac", "pcm_s16le"};
#ifdef __APPLE__
#define N_VENC 1
#define THIS_PC "this Mac"
static const char *const venc_names[N_REC_CODECS][N_VENC] = {{"h264_videotoolbox"}, {"hevc_videotoolbox"}, {""}};
static const char *const venc_titles[N_VENC] = {"Apple VideoToolbox"};
#else
#define N_VENC 3
#define THIS_PC "this PC"
// [codec][NVENC, AMF, Media Foundation]
static const char *const venc_names[N_REC_CODECS][N_VENC] = {{"h264_nvenc", "h264_amf", "h264_mf"},
                                                        {"hevc_nvenc", "hevc_amf", "hevc_mf"},
                                                        {"av1_nvenc", "av1_amf", "av1_mf"}};
static const char *const venc_titles[N_VENC] = {"NVIDIA NVENC", "AMD AMF", "Media Foundation"};
#endif
static const char *const codec_titles[N_REC_CODECS] = {"H.264", "HEVC", "AV1"};
// The codec the video gets: the chosen one, but no GPU's H.264 encoder goes past 4096 pixels a side.
static bool big(void) { return vw > 4096 || vh > 4096; }
static int rec_codec_used(void) {
    int c = g_settings.rec_codec < 0 || g_settings.rec_codec >= N_REC_CODECS ? 0 : g_settings.rec_codec;
#ifdef __APPLE__
    if (c == REC_CODEC_AV1) c = REC_CODEC_HEVC;  // (no Mac encodes AV1: a settings file from elsewhere)
#endif
    return c == REC_CODEC_H264 && big() ? REC_CODEC_HEVC : c;
}
static const char *const acodec_titles[N_REC_ACODECS] = {"AAC", "Opus", "FLAC", "PCM"};

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// Whether the file type takes that codec (the menu greys out what it doesn't: AV1 in MOV, PCM in MP4, ...)
bool rec_combo_ok(int format, int codec, int acodec, bool audio) {
    if (format == REC_FMT_PNG) return true;  // (pictures, and the sound as PCM)
    const AVOutputFormat *f = av_guess_format(fmt_names[clampi(format, 0, N_REC_FMTS - 1)], NULL, NULL);
    if (!f) return false;
    if (avformat_query_codec(f, vcodec_ids[clampi(codec, 0, N_REC_CODECS - 1)], FF_COMPLIANCE_NORMAL) != 1) return false;
    return !audio || avformat_query_codec(f, acodec_ids[clampi(acodec, 0, N_REC_ACODECS - 1)], FF_COMPLIANCE_NORMAL) == 1;
}

static bool open_video(int which, int codec) {
    const AVCodec *c = avcodec_find_encoder_by_name(venc_names[codec][which]);
    if (!c) return false;
    vc = avcodec_alloc_context3(c);
    vc->width = (int)vw, vc->height = (int)vh;
    vc->time_base = (AVRational){1, rec_hz};
    vc->framerate = (AVRational){rec_hz, 1};
    vc->pix_fmt = hdr_nits[0] ? AV_PIX_FMT_P010LE : AV_PIX_FMT_NV12;
    vc->gop_size = rec_hz * 2;  // (a keyframe every 2 s: editors and players seek well)
    if (hdr_nits[0]) vc->color_primaries = AVCOL_PRI_BT2020, vc->color_trc = AVCOL_TRC_SMPTE2084, vc->colorspace = AVCOL_SPC_BT2020_NCL;
    else vc->color_primaries = AVCOL_PRI_BT709, vc->color_trc = AVCOL_TRC_BT709, vc->colorspace = AVCOL_SPC_BT709;
    vc->color_range = AVCOL_RANGE_MPEG;
    if (oc->oformat->flags & AVFMT_GLOBALHEADER) vc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    int rc = clampi(g_settings.rec_rc, 0, N_REC_RCS - 1), cq = clampi(g_settings.rec_cq, 1, 51);
    int preset = clampi(g_settings.rec_preset, 0, N_REC_PRESETS - 1);
    int64_t bps = g_settings.rec_mbps > 0 ? (int64_t)g_settings.rec_mbps * 1000000 : (int64_t)((double)vw * vh * rec_hz * 0.25);
    if (g_settings.rec_mbps <= 0 && bps > REC_AUTO_MBPS_MAX * 1000000ll) bps = REC_AUTO_MBPS_MAX * 1000000ll;
    if (rc != REC_RC_CQ) {
        vc->bit_rate = bps;
        vc->rc_max_rate = rc == REC_RC_CBR ? bps : bps * 3 / 2;
        vc->rc_buffer_size = (int)(rc == REC_RC_CBR ? bps : bps * 2);
    }
    AVDictionary *o = NULL;
    char v[16];
    if (hdr_nits[0] && codec == REC_CODEC_HEVC) av_dict_set(&o, "profile", "main10", 0);
#ifdef __APPLE__
    (void)v, (void)preset;
    if (rc == REC_RC_CQ) {  // VideoToolbox's quality goes 0..100, higher better (CQ 1 -> 100, 51 -> 1), Apple chips only
        vc->flags |= AV_CODEC_FLAG_QSCALE;
        vc->global_quality = clampi(100 - (cq - 1) * 2, 1, 100) * FF_QP2LAMBDA;
    } else if (rc == REC_RC_CBR) {
        av_dict_set(&o, "constant_bit_rate", "1", 0);
        vc->rc_max_rate = 0, vc->rc_buffer_size = 0;  // (a limit of its own: not both)
    }
#else
    if (which == 0) {  // NVENC: presets p1 (fastest) .. p7 (best); CQ is its VBR with a target quality and no bitrate
        static const char *const p[N_REC_PRESETS] = {"p1", "p3", "p4", "p6", "p7"};
        av_dict_set(&o, "preset", p[preset], 0);
        av_dict_set(&o, "tune", "hq", 0);
        av_dict_set(&o, "rc", rc == REC_RC_CBR ? "cbr" : "vbr", 0);
        if (rc == REC_RC_CQ) {
            snprintf(v, sizeof v, "%d", cq);
            av_dict_set(&o, "cq", v, 0);
            vc->bit_rate = 0;
            // Without a peak of its own the driver holds it to what the picture size's lowest level allows, whatever the
            // quality level: 8K at 60 fps came out at 97 Mbit/s with CQ 20 and CQ 10 alike (167 and 519 with this;
            // RTX 3060). 1.5 bits a pixel, and the 800 Mbit/s the encoders stop at.
            int64_t peak = (int64_t)((double)vw * vh * rec_hz * 1.5);
            vc->rc_max_rate = peak < 800000000ll ? peak : 800000000ll;
            vc->rc_buffer_size = (int)(vc->rc_max_rate * 2);
        }
    } else if (which == 1) {  // AMF: speed / balanced / quality; CQ as constant QP (AV1's QP runs 0..255)
        static const char *const q[N_REC_PRESETS] = {"speed", "speed", "balanced", "quality", "quality"};
        av_dict_set(&o, "quality", q[preset], 0);
        av_dict_set(&o, "rc", rc == REC_RC_CQ ? "cqp" : rc == REC_RC_CBR ? "cbr" : "vbr_peak", 0);
        if (rc == REC_RC_CQ) {
            snprintf(v, sizeof v, "%d", codec == REC_CODEC_AV1 ? cq * 5 : cq);
            av_dict_set(&o, "qp_i", v, 0), av_dict_set(&o, "qp_p", v, 0), av_dict_set(&o, "qp_b", v, 0);
        }
    } else {  // Media Foundation: its quality mode takes 0..100 (CQ 1 -> 100, 51 -> 0); no presets
        av_dict_set(&o, "rate_control", rc == REC_RC_CQ ? "quality" : rc == REC_RC_CBR ? "cbr" : "u_vbr", 0);
        if (rc == REC_RC_CQ) {
            snprintf(v, sizeof v, "%d", clampi(100 - (cq - 1) * 2, 0, 100));
            av_dict_set(&o, "quality", v, 0);
        }
    }
#endif
    int r = avcodec_open2(vc, c, &o);
    av_dict_free(&o);
    if (r < 0) {
        char e[128];
        av_strerror(r, e, sizeof e);
        LOG("[rec] %s didn't open: %s\n", venc_names[codec][which], e);
        avcodec_free_context(&vc);
        return false;
    }
    snprintf(enc_used, sizeof enc_used, "%s, %s%s", venc_titles[which], codec_titles[codec], hdr_nits[0] ? " HDR" : "");
    return true;
}

static bool open_audio(void) {
    int acodec = seq ? REC_ACODEC_PCM : clampi(g_settings.rec_acodec, 0, N_REC_ACODECS - 1);  // (a WAV next to pictures)
    const AVCodec *c = avcodec_find_encoder_by_name(acodec_names[acodec]);
    if (!c) { snprintf(last_error, sizeof last_error, "No %s encoder", acodec_titles[acodec]); return false; }
    ac = avcodec_alloc_context3(c);
    // (Opus is 48 kHz only)
    ac->sample_rate = acodec == REC_ACODEC_OPUS || g_settings.rec_arate != 44100 ? 48000 : 44100;
    av_channel_layout_default(&ac->ch_layout, 2);
    const enum AVSampleFormat *fmts = NULL;
    int n = 0;
    avcodec_get_supported_config(NULL, c, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, (const void **)&fmts, &n);
    ac->sample_fmt = fmts && n > 0 ? fmts[0] : AV_SAMPLE_FMT_S16;
    for (int i = 0; fmts && i < n; i++) if (fmts[i] == AV_SAMPLE_FMT_S16) ac->sample_fmt = AV_SAMPLE_FMT_S16;  // (FLAC, PCM: as the game's)
    if (acodec == REC_ACODEC_AAC || acodec == REC_ACODEC_OPUS) ac->bit_rate = (int64_t)g_settings.rec_akbps * 1000;
    ac->time_base = (AVRational){1, ac->sample_rate};
    ac->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;  // (FFmpeg's own Opus encoder)
    if (oc->oformat->flags & AVFMT_GLOBALHEADER) ac->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (avcodec_open2(ac, c, NULL) < 0) {
        snprintf(last_error, sizeof last_error, "The %s sound encoder didn't open", acodec_titles[acodec]);
        avcodec_free_context(&ac);
        return false;
    }
    AVChannelLayout st = AV_CHANNEL_LAYOUT_STEREO;
    if (swr_alloc_set_opts2(&swr, &ac->ch_layout, ac->sample_fmt, ac->sample_rate, &st, AV_SAMPLE_FMT_S16, REC_RATE, 0, NULL) < 0 ||
        swr_init(swr) < 0)
        return false;
    fifo = av_audio_fifo_alloc(ac->sample_fmt, 2, 4096);
    af = av_frame_alloc();
    a_pts = 0;
    return fifo && af;
}

static void write_picture(void) {  // (an image sequence's frame: pkt holds its PNG)
    char path[1100];
    snprintf(path, sizeof path, "%s/%06lld.png", rec_base, (long long)pkt->pts);
    FILE *f = NULL;
#ifdef _WIN32
    wchar_t w[1100];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1100)) f = _wfopen(w, L"wb");
#else
    f = fopen(path, "wb");
#endif
    if (f) fwrite(pkt->data, 1, (size_t)pkt->size, f), fclose(f);
    seq_bytes += (uint64_t)pkt->size;
    av_packet_unref(pkt);
}

static void write_packets(AVCodecContext *ctx, AVStream *st) {
    while (avcodec_receive_packet(ctx, pkt) == 0) {
        if (!st) { write_picture(); continue; }
        av_packet_rescale_ts(pkt, ctx->time_base, st->time_base);
        pkt->stream_index = st->index;
        av_interleaved_write_frame(oc, pkt);
    }
}

static bool rec_open(void) {
    int format = clampi(g_settings.rec_format, 0, N_REC_FMTS - 1), codec = rec_codec_used();
    last_error[0] = enc_used[0] = 0;
    if (!rec_combo_ok(format, codec, g_settings.rec_acodec, g_settings.rec_audio)) {
        snprintf(last_error, sizeof last_error, "That file type can't hold %s%s%s", codec_titles[codec],
                 g_settings.rec_audio ? " with " : "", g_settings.rec_audio ? acodec_titles[clampi(g_settings.rec_acodec, 0, N_REC_ACODECS - 1)] : "");
        return false;
    }
    if (hdr_nits[0] && codec == REC_CODEC_H264) {
        snprintf(last_error, sizeof last_error, "HDR needs H.265 or AV1");
        return false;
    }
    if (seq) {  // pictures: FFmpeg's PNG encoder (frame threads: a core a picture), each packet a file
        const AVCodec *c = avcodec_find_encoder(AV_CODEC_ID_PNG);
        if (!c) { snprintf(last_error, sizeof last_error, "No PNG encoder"); return false; }
        vc = avcodec_alloc_context3(c);
        vc->width = (int)vw, vc->height = (int)vh, vc->pix_fmt = AV_PIX_FMT_RGB24;
        vc->time_base = (AVRational){1, rec_hz};
        vc->thread_count = 0;
        vc->compression_level = 3;  // (zlib's: fast, a little bigger)
        if (avcodec_open2(vc, c, NULL) < 0) { snprintf(last_error, sizeof last_error, "The PNG encoder didn't open"); return false; }
        snprintf(enc_used, sizeof enc_used, "PNG pictures");
    }
    if ((!seq || with_audio) && (avformat_alloc_output_context2(&oc, NULL, fmt_names[format], rec_path) < 0 || !oc)) return false;
#ifdef __APPLE__
    int enc = REC_ENC_AUTO;  // (only one)
#else
    int enc = clampi(g_settings.rec_encoder, 0, N_REC_ENCS - 1);
#endif
    bool ok = seq;
    for (int i = 0; i < (hdr_nits[0] && N_VENC > 2 ? 2 : N_VENC) && !ok; i++)  // (HDR: FFmpeg's Media Foundation encoders take no 10-bit)
        if (enc == REC_ENC_AUTO || enc == i + 1) ok = open_video(i, codec);
    if (!ok) {
        if (hdr_nits[0] && enc == REC_ENC_MF) snprintf(last_error, sizeof last_error, "HDR needs the NVIDIA or AMD encoder");
        else if (big()) snprintf(last_error, sizeof last_error, N_VENC == 1 ? "This Mac can't record %s%s at 8K" : "This graphics card can't record %s%s at 8K", codec_titles[codec], hdr_nits[0] ? " HDR" : "");
        else snprintf(last_error, sizeof last_error, "No %s%s encoder works on " THIS_PC "%s", codec_titles[codec], hdr_nits[0] ? " HDR" : "",
                      enc == REC_ENC_AUTO ? "" : " with that encoder");
        return false;
    }
    if (!seq) {
        vst = avformat_new_stream(oc, NULL);
        avcodec_parameters_from_context(vst->codecpar, vc);
        vst->time_base = vc->time_base;
        vst->avg_frame_rate = vc->framerate;
#ifdef __APPLE__
        // (QuickTime and the Finder play HEVC only under this tag; FFmpeg writes hev1)
        if (codec == REC_CODEC_HEVC && format != REC_FMT_MKV) vst->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
#endif
        if (hdr_nits[0]) {  // the display the video was made for (BT.2020, D65, the peak) and its light levels: players
            // and YouTube read them from the file
            size_t sz;
            AVMasteringDisplayMetadata *md = av_mastering_display_metadata_alloc_size(&sz);
            if (md) {
                static const double prim[3][2] = {{0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}};
                for (int i = 0; i < 3; i++) md->display_primaries[i][0] = av_d2q(prim[i][0], 50000), md->display_primaries[i][1] = av_d2q(prim[i][1], 50000);
                md->white_point[0] = av_d2q(0.3127, 50000), md->white_point[1] = av_d2q(0.3290, 50000);
                md->max_luminance = av_d2q(hdr_nits[1], 10000), md->min_luminance = av_d2q(0.0001, 10000);
                md->has_primaries = md->has_luminance = 1;
                if (!av_packet_side_data_add(&vst->codecpar->coded_side_data, &vst->codecpar->nb_coded_side_data,
                                             AV_PKT_DATA_MASTERING_DISPLAY_METADATA, md, sz, 0))
                    av_free(md);
            }
            AVContentLightMetadata *cl = av_content_light_metadata_alloc(&sz);
            if (cl) {
                cl->MaxCLL = (unsigned)hdr_nits[1], cl->MaxFALL = (unsigned)hdr_nits[0];
                if (!av_packet_side_data_add(&vst->codecpar->coded_side_data, &vst->codecpar->nb_coded_side_data,
                                             AV_PKT_DATA_CONTENT_LIGHT_LEVEL, cl, sz, 0))
                    av_free(cl);
            }
        }
    }
    if (with_audio) {
        if (!open_audio()) { if (!last_error[0]) snprintf(last_error, sizeof last_error, "The sound encoder didn't open"); return false; }
        ast = avformat_new_stream(oc, NULL);
        avcodec_parameters_from_context(ast->codecpar, ac);
        ast->time_base = ac->time_base;
    }
    if (oc) {
        if (avio_open(&oc->pb, rec_path, AVIO_FLAG_WRITE) < 0) { snprintf(last_error, sizeof last_error, "Couldn't create the file"); return false; }
        if (avformat_write_header(oc, NULL) < 0) { snprintf(last_error, sizeof last_error, "Couldn't start the file"); return false; }
    }
    pkt = av_packet_alloc();
    if (!pkt) return false;
    if (vf) return true;  // (a new part: the picture goes on)
    sws = sws_alloc_context();
    if (!sws) return false;
    av_opt_set_int(sws, "srcw", vw, 0), av_opt_set_int(sws, "srch", vh, 0);
    av_opt_set_int(sws, "dstw", vw, 0), av_opt_set_int(sws, "dsth", vh, 0);
    av_opt_set_int(sws, "src_format", hdr_nits[0] ? AV_PIX_FMT_RGBA64LE : AV_PIX_FMT_BGRA, 0);
    av_opt_set_int(sws, "dst_format", vc->pix_fmt, 0);
    av_opt_set_int(sws, "sws_flags", SWS_BILINEAR, 0);
    if (big()) av_opt_set_int(sws, "threads", 4, 0);  // (one thread takes longer than a 60 fps frame over an 8K picture)
    if (sws_init_context(sws, NULL, NULL) < 0) return false;
    // RGB (full range) to BT.709 (HDR: BT.2020) limited range, as the stream says
    int cs = hdr_nits[0] ? SWS_CS_BT2020 : SWS_CS_ITU709;
    if (!seq) sws_setColorspaceDetails(sws, sws_getCoefficients(cs), 1, sws_getCoefficients(cs), 0, 0, 1 << 16, 1 << 16);
    vf = av_frame_alloc();
    if (!vf) return false;
    vf->format = vc->pix_fmt, vf->width = (int)vw, vf->height = (int)vh;
    vf->color_primaries = vc->color_primaries, vf->color_trc = vc->color_trc, vf->colorspace = vc->colorspace;
    vf->color_range = vc->color_range;
    have_frame = false;
    return av_frame_get_buffer(vf, 0) >= 0;
}

static void close_file(void) {  // (also after a failed open: whatever was made)
    if (oc && oc->pb) avio_closep(&oc->pb);
    avformat_free_context(oc), oc = NULL;
    avcodec_free_context(&vc);
    avcodec_free_context(&ac);
    swr_free(&swr);
    if (fifo) av_audio_fifo_free(fifo), fifo = NULL;
    av_frame_free(&af);
    av_packet_free(&pkt);
    vst = ast = NULL;
}

static void rec_close(void) {
    close_file();
    sws_freeContext(sws), sws = NULL;
    av_frame_free(&vf);
}

static void keep_buffer(void *opaque, uint8_t *data) { (void)opaque, (void)data; }  // (bufs: ours)

static bool rec_write_video(uint64_t i, const uint8_t *data) {
    if (data) {
        if (av_frame_make_writable(vf) < 0) return false;
        if (big()) {  // (its threads work on whole frames only)
            AVFrame *in = av_frame_alloc();
            if (!in) return false;
            in->width = (int)vw, in->height = (int)vh, in->format = hdr_nits[0] ? AV_PIX_FMT_RGBA64LE : AV_PIX_FMT_BGRA;
            in->data[0] = (uint8_t *)data, in->linesize[0] = (int)(vw * bpp);
            in->buf[0] = av_buffer_create((uint8_t *)data, (size_t)vw * vh * bpp, keep_buffer, NULL, AV_BUFFER_FLAG_READONLY);
            int r = in->buf[0] ? sws_scale_frame(sws, vf, in) : -1;
            av_frame_free(&in);
            if (r < 0) return false;
        } else {
            const uint8_t *src[1] = {data};
            int stride[1] = {(int)(vw * bpp)};
            sws_scale(sws, src, stride, 0, (int)vh, vf->data, vf->linesize);
        }
        have_frame = true;
    } else if (!have_frame) return true;  // (a repeat before the first frame: nothing to show yet)
    else if (av_frame_make_writable(vf) < 0) return false;  // (a repeat: the last picture again, the encoder may hold it)
    static int slow = -1;  // LARECOMP_REC_SLOW=<ms>: (tests) each frame takes that much longer to encode - a slow PC
    if (slow < 0) slow = getenv("LARECOMP_REC_SLOW") ? atoi(getenv("LARECOMP_REC_SLOW")) : 0;
    if (slow > 0) {
        struct timespec ts = {slow / 1000, (long)(slow % 1000) * 1000000};
        nanosleep(&ts, NULL);
    }
    vf->pts = (int64_t)(i - v_base);
    if (avcodec_send_frame(vc, vf) < 0) return false;
    write_packets(vc, vst);
    return true;
}

static bool encode_fifo(bool flush) {  // whole frames from the FIFO (flush: the rest too, the last frame short or padded)
    int fs = ac->frame_size > 0 ? ac->frame_size : 1024;
    while (av_audio_fifo_size(fifo) >= fs || (flush && av_audio_fifo_size(fifo) > 0)) {
        int n = av_audio_fifo_size(fifo) < fs ? av_audio_fifo_size(fifo) : fs;
        int alloc = (ac->codec->capabilities & AV_CODEC_CAP_SMALL_LAST_FRAME) || ac->frame_size == 0 ? n : fs;
        av_frame_unref(af);
        af->nb_samples = alloc, af->format = ac->sample_fmt, af->sample_rate = ac->sample_rate;
        av_channel_layout_copy(&af->ch_layout, &ac->ch_layout);
        if (av_frame_get_buffer(af, 0) < 0) return false;
        if (alloc > n) av_samples_set_silence(af->data, n, alloc - n, 2, ac->sample_fmt);
        av_audio_fifo_read(fifo, (void **)af->data, n);
        af->pts = a_pts;
        a_pts += alloc;
        if (avcodec_send_frame(ac, af) < 0) return false;
        write_packets(ac, ast);
    }
    return true;
}

static bool rec_write_audio(uint64_t from, uint64_t n) {  // (lock not held: the ring's [from, from + n) is ours)
    if (from < a_base) {  // (sound for a part already closed, come in late - there was none to wait for at the cut)
        if (from + n <= a_base) return true;
        n -= a_base - from, from = a_base;
    }
    static int16_t in[4800 * 2];
    for (uint64_t i = 0; i < n; i++) memcpy(in + i * 2, audio + ((from + i) % REC_AUDIO) * 2, 4);
    int cap = swr_get_out_samples(swr, (int)n);
    uint8_t **out = NULL;
    if (av_samples_alloc_array_and_samples(&out, NULL, 2, cap, ac->sample_fmt, 0) < 0) return false;
    const uint8_t *src[1] = {(const uint8_t *)in};
    int got = swr_convert(swr, out, cap, src, (int)n);
    if (got > 0) av_audio_fifo_write(fifo, (void **)out, got);
    av_freep(&out[0]);
    av_freep(&out);
    return got >= 0 && encode_fifo(false);
}

static void rec_finish(void) {
    if (vc) avcodec_send_frame(vc, NULL), write_packets(vc, vst);
    if (ac) {
        int cap = swr_get_out_samples(swr, 0);  // (the resampler's last samples)
        if (cap > 0) {
            uint8_t **out = NULL;
            if (av_samples_alloc_array_and_samples(&out, NULL, 2, cap, ac->sample_fmt, 0) >= 0) {
                int got = swr_convert(swr, out, cap, NULL, 0);
                if (got > 0) av_audio_fifo_write(fifo, (void **)out, got);
                av_freep(&out[0]);
                av_freep(&out);
            }
        }
        encode_fifo(true);
        avcodec_send_frame(ac, NULL), write_packets(ac, ast);
    }
    if (oc) av_write_trailer(oc);
}

static void bytes_now(void) { atomic_store(&st_bytes, parts_bytes + seq_bytes + (oc && oc->pb ? (uint64_t)avio_tell(oc->pb) : 0)); }

static void part_path(int part) {  // (0: not split)
    const char *ext = fmt_ext[clampi(g_settings.rec_format, 0, N_REC_FMTS - 1)];
    if (part) snprintf(rec_path, sizeof rec_path, "%s part %d.%s", rec_base, part, ext);
    else snprintf(rec_path, sizeof rec_path, "%s.%s", rec_base, ext);
}

static bool file_exists(const char *path) {  // (UTF-8: the folder may have any name)
#ifdef _WIN32
    wchar_t w[1024];
    return MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024) && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat sb;
    return stat(path, &sb) == 0;
#endif
}

static uint64_t finish_file(void) {  // the file closed whole; its size
    rec_finish();
    uint64_t size = oc && oc->pb ? (uint64_t)avio_size(oc->pb) : 0;
    close_file();
    return size;
}

// A new file from frame `next` (the lock not held): the finished part is closed as a whole file, the next one opened
// with the same settings.
static bool split_at(uint64_t next) {
    parts_bytes += finish_file();
    int part = atomic_load(&st_part) + 1;
    part_path(part);
    v_base = next, a_base = next * REC_RATE / (uint64_t)rec_hz;
    if (!rec_open()) {
        LOG("[rec] part %d didn't open: %s\n", part, last_error);
        close_file();
        return false;
    }
    atomic_store(&st_part, part);
    LOG("[rec] part %d from %.1f s\n", part, (double)next / rec_hz);
    return true;
}

//   LARECOMP_REC_SPLIT=<frames>  (tests) a new file every so many frames, as Split every does in minutes
static bool split_due(uint64_t next) {
    if (seq) return false;  // (pictures: one folder)
    static long test = -1;
    if (test < 0) test = getenv("LARECOMP_REC_SPLIT") ? atol(getenv("LARECOMP_REC_SPLIT")) : 0;
    uint64_t frames = test > 0 ? (uint64_t)test : (uint64_t)g_settings.rec_split_min * 60 * (uint64_t)rec_hz;
    if (frames && next - v_base >= frames) return true;
    return g_settings.rec_split_mb && atomic_load(&st_bytes) - parts_bytes >= (uint64_t)g_settings.rec_split_mb << 20;
}

static void *enc_thread(void *arg) {
    (void)arg;
    bool ok = rec_open();
    if (!ok) {
        if (!last_error[0]) snprintf(last_error, sizeof last_error, "The recording couldn't start");
        LOG("[rec] couldn't start: %s\n", last_error);
        atomic_store(&error_ns, now_ns());
        rec_close();
        remove(rec_path);  // (an empty file, if it got that far)
    }
    pthread_mutex_lock(&lock);
    open_result = ok ? 1 : -1;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    if (!ok) return NULL;
    uint64_t next = 0, written = 0;
    bool failed = false;
    int split_waits = 0;
    pthread_mutex_lock(&lock);
    for (;;) {
        int it = -1;
        for (int i = 0; i < REC_ITEMS; i++) if (items[i].used && items[i].idx == next) { it = i; break; }
        bool split = it >= 0 && !stopping && !failed && next > v_base && split_due(next);
        // the sound up to the end of the next frame first (or all of it, with no frame waiting / at the end; at a
        // split, up to the cut)
        uint64_t upto = split ? next * REC_RATE / (uint64_t)rec_hz
                        : it >= 0 && !stopping ? (next + 1) * REC_RATE / (uint64_t)rec_hz : a_in;
        if (split && a_out < upto && a_in < upto && with_audio && split_waits < 50 &&
            now_ns() - atomic_load(&last_audio_ns) < 250000000ull) {  // (the sound up to the cut is still coming)
            split_waits++;
            pthread_mutex_unlock(&lock);
            struct timespec ts = {0, 10000000};
            nanosleep(&ts, NULL);
            pthread_mutex_lock(&lock);
            continue;
        }
        if (a_out < a_in && a_out < upto) {
            uint64_t from = a_out, n = (upto < a_in ? upto : a_in) - from;
            if (n > 4800) n = 4800;
            pthread_mutex_unlock(&lock);
            if (!failed && ac && !rec_write_audio(from, n)) failed = true;
            bytes_now();
            pthread_mutex_lock(&lock);
            a_out = from + n;
            pthread_cond_broadcast(&cond);
            continue;
        }
        if (split) {
            pthread_mutex_unlock(&lock);
            if (!split_at(next)) failed = true, atomic_store(&want, false);  // (the recording stops: last_error says why)
            bytes_now();
            pthread_mutex_lock(&lock);
            split_waits = 0;
            continue;
        }
        if (it >= 0) {
            uint8_t *data = items[it].data;
            pthread_mutex_unlock(&lock);
            if (!failed && !rec_write_video(next, data)) failed = true;
            bytes_now();
            pthread_mutex_lock(&lock);
            items[it].used = false;
            for (int b = 0; b < REC_QFRAMES; b++) if (data && bufs[b] == data) buf_busy[b] = false;
            next++, written++;
            atomic_store(&st_written, written);
            if (!data) atomic_fetch_add(&st_repeats, 1);
            pthread_cond_broadcast(&cond);
            continue;
        }
        if (stopping) {
            bool left = false;  // (frames still coming from the render thread's last copies come in before stopping)
            for (int i = 0; i < REC_ITEMS; i++) left |= items[i].used;
            if (!left) break;
            next++;  // (a frame never handed in: a capture cut short by the stop)
            continue;
        }
        pthread_cond_wait(&cond, &lock);
    }
    pthread_mutex_unlock(&lock);
    uint64_t total = parts_bytes + finish_file() + seq_bytes;
    rec_close();
    atomic_store(&st_bytes, total);
    if (!leaving) for (int b = 0; b < REC_QFRAMES; b++) free(bufs[b]), bufs[b] = NULL;  // (hundreds of MB from 4K on)
    if (written > (uint64_t)rec_hz) last_mbps = (double)total * 8 / ((double)written / rec_hz) / 1e6;
    // (the file's name only: the user's name is in the path, and logs are posted with issues)
    const char *shown = seq ? rec_base : rec_path;  // (pictures: the folder)
    const char *name = strrchr(shown, '/');
    const char *name2 = strrchr(shown, '\\');
    if (name2 > name) name = name2;
    LOG("[rec] finished %s: %llu frames (%.1f s, %llu repeated), sound %.1f s, %.1f MB in %d file%s, %s%s\n",
        name ? name + 1 : shown, (unsigned long long)written, (double)written / rec_hz,
        (unsigned long long)atomic_load(&st_repeats), (double)a_out / REC_RATE, (double)total / 1e6,
        atomic_load(&st_part) ? atomic_load(&st_part) : 1, atomic_load(&st_part) > 1 ? "s" : "", enc_used,
        failed ? " - writing failed part way" : "");
    if (failed) snprintf(last_error, sizeof last_error, "Writing the video failed part way"), atomic_store(&error_ns, now_ns());
    return NULL;
}

void rec_folder(char *dir, size_t cap) {
    const char *env = getenv("LARECOMP_REC_DIR");
    if (env || g_settings.rec_dir[0]) { snprintf(dir, cap, "%s", env ? env : g_settings.rec_dir); return; }
    // (the recordings folder next to the exe, with the saves and settings)
#ifdef _WIN32
    wchar_t w[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, w, MAX_PATH);
    wchar_t *slash = n && n < MAX_PATH ? wcsrchr(w, L'\\') : NULL;
    if (slash) slash[1] = 0;
    if (!slash || !WideCharToMultiByte(CP_UTF8, 0, w, -1, dir, (int)cap - 16, NULL, NULL)) { snprintf(dir, cap, "recordings"); return; }
    strcat(dir, "recordings");
#elif defined(__APPLE__)
    // (the data folder is one the Finder hides: videos go where a Mac's do)
    const char *home = getenv("HOME");
    if (home && *home) snprintf(dir, cap, "%s/Movies/Unbarreled", home);
    else snprintf(dir, cap, "recordings");
#else
    snprintf(dir, cap, "recordings");
#endif
}

// The file name from Settings > Recording's, its {fields} filled in and what a file name can't hold taken out
static void make_name(char *out, size_t cap) {
    time_t now = time(NULL);
    struct tm t;
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    static const char *const codecs[N_REC_CODECS] = {"H264", "HEVC", "AV1"};
    char date[16], tm_[16], res[24], fps[8];
    snprintf(date, sizeof date, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    snprintf(tm_, sizeof tm_, "%02d-%02d-%02d", t.tm_hour, t.tm_min, t.tm_sec);
    snprintf(res, sizeof res, "%ux%u", vw, vh);
    snprintf(fps, sizeof fps, "%d", rec_hz);
    const char *tpl = g_settings.rec_name[0] ? g_settings.rec_name : "Unbarreled {date} {time}";
    size_t o = 0;
    for (const char *p = tpl; *p && o + 1 < cap;) {
        const char *put = NULL;
        size_t skip = 0;
        if (*p == '{') {
            static const char *const keys[] = {"{date}", "{time}", "{res}", "{fps}", "{codec}"};
            const char *vals[] = {date, tm_, res, fps, codecs[rec_codec_used()]};
            for (int k = 0; k < 5 && !put; k++)
                if (!strncmp(p, keys[k], strlen(keys[k]))) put = vals[k], skip = strlen(keys[k]);
        }
        if (put) {
            for (; *put && o + 1 < cap; put++) out[o++] = *put;
            p += skip;
            continue;
        }
        char c = *p++;
        out[o++] = strchr("\\/:*?\"<>|", c) || (unsigned char)c < 0x20 ? '-' : c;
    }
    out[o] = 0;
    while (o && (out[o - 1] == ' ' || out[o - 1] == '.')) out[--o] = 0;  // (Windows drops them: the name would change)
    if (!o) snprintf(out, cap, "Unbarreled %s %s", date, tm_);
}

static bool rec_make_path(void) {
    char dir[900], name[256];
    rec_folder(dir, sizeof dir);
#ifdef _WIN32
    wchar_t wd[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, dir, -1, wd, MAX_PATH);
    CreateDirectoryW(wd, NULL);
#else
    mkdir(dir, 0755);
#endif
    make_name(name, sizeof name);
    bool split = !seq && (g_settings.rec_split_min || g_settings.rec_split_mb || getenv("LARECOMP_REC_SPLIT"));
    for (int n = 1; n < 1000; n++) {  // (a name already there - the same template within a second: " (2)" ...)
        if (n == 1) snprintf(rec_base, sizeof rec_base, "%s/%s", dir, name);
        else snprintf(rec_base, sizeof rec_base, "%s/%s (%d)", dir, name, n);
        part_path(split ? 1 : 0);
        if (!file_exists(seq ? rec_base : rec_path)) break;
    }
    atomic_store(&st_part, split ? 1 : 0);
    if (seq) {  // (a folder of pictures, the sound in it as audio.wav)
#ifdef _WIN32
        wchar_t wb[1024];
        if (!MultiByteToWideChar(CP_UTF8, 0, rec_base, -1, wb, 1024) || !CreateDirectoryW(wb, NULL)) return false;
#else
        if (mkdir(rec_base, 0755) != 0) return false;
#endif
        snprintf(rec_path, sizeof rec_path, "%s/audio.wav", rec_base);
    }
    return true;
}

// The game closed while recording: the file is finished with what the encoder has (an MP4 without its end can't be
// played at all).
static void rec_at_exit(void) {
    if (!enc_started) return;
    leaving = true;
    rec_stop();
    pthread_join(enc, NULL), enc_started = false;
}

void rec_fail(const char *why) {
    snprintf(last_error, sizeof last_error, "%s", why);
    atomic_store(&error_ns, now_ns()), atomic_store(&want, false);
}

bool rec_start(uint32_t w, uint32_t h, int hz, const float *hdr) {
    static bool exit_hook;
    if (!exit_hook) exit_hook = true, atexit(rec_at_exit);
    if (enc_started) pthread_join(enc, NULL), enc_started = false;  // (the last file finished first)
    vw = w, vh = h, rec_hz = hz;
    with_audio = g_settings.rec_audio;
    seq = g_settings.rec_format == REC_FMT_PNG, seq_bytes = 0;
    bpp = hdr ? 8 : 4;
    hdr_nits[0] = hdr ? hdr[0] : 0, hdr_nits[1] = hdr ? hdr[1] : 0;
    if (!rec_make_path()) {
        snprintf(last_error, sizeof last_error, "No recordings folder");
        atomic_store(&error_ns, now_ns()), atomic_store(&want, false);
        return false;
    }
    v_base = a_base = parts_bytes = 0;
    atomic_store(&st_written, 0), atomic_store(&st_repeats, 0), atomic_store(&st_bytes, 0);
    atomic_store(&paused, false);
    limit_frames = (uint64_t)g_settings.rec_limit_min * 60 * (uint64_t)hz;
    nbufs = big() ? REC_QFRAMES / 2 : REC_QFRAMES;
    bool room = true;
    for (int b = 0; b < REC_QFRAMES; b++) {
        free(bufs[b]), bufs[b] = b < nbufs ? malloc((size_t)w * h * bpp) : NULL, buf_busy[b] = false;
        room &= b >= nbufs || bufs[b];
    }
    if (!room) { rec_fail("Not enough memory for that size"); return false; }
    if (!audio) audio = malloc((size_t)REC_AUDIO * 4);
    memset(items, 0, sizeof items);
    a_in = a_out = 0;
    stopping = false;
    atomic_store(&v_next, 0);
    atomic_store(&last_audio_ns, 0);
    open_result = 0;
    pthread_create(&enc, NULL, enc_thread, NULL);
    enc_started = true;
    pthread_mutex_lock(&lock);
    while (!open_result) pthread_cond_wait(&cond, &lock);
    bool ok = open_result > 0;
    // (the stall rule counts from now: opening the encoder can take over a second - NVENC's 10-bit HEVC does)
    if (ok) atomic_store(&last_capture_ns, now_ns()), atomic_store(&running, true);
    pthread_mutex_unlock(&lock);
    if (!ok) { pthread_join(enc, NULL); enc_started = false; atomic_store(&want, false); return false; }
    LOG("[rec] recording %ux%u at %d fps: %s\n", w, h, hz, enc_used);
    return true;
}

void rec_stop(void) {
    pthread_mutex_lock(&lock);
    atomic_store(&running, false);
    atomic_store(&paused, false);
    stopping = true;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    atomic_store(&want, false);
}
