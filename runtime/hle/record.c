// Video recording (F12): runtime/record.h says how it keeps every frame. The encoder is Windows' own Media Foundation
// (H.264 + AAC in an MP4, on the GPU's video encoder where there is one): nothing more to ship, and the FFmpeg the
// movies use is a decode-only LGPL build.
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
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../hle.h"
#include "../record.h"
#include "../settings.h"

#define REC_RATE 48000          // the recording's sound: 48 kHz stereo (the game's own output)
#define REC_QFRAMES 6           // video frames waiting for the encoder before the game waits for it
#define REC_ITEMS 64            // frames and repeats waiting (in order of index)
#define REC_AUDIO (REC_RATE * 4)  // the sound waiting, in sample frames
#define REC_LEAD 3              // frames of sound allowed ahead of the frames captured
#define REC_STALL_NS 1000000000ull

static _Atomic bool want, running;
static _Atomic uint64_t v_next;           // the index the next frame gets (captured or repeated)
static _Atomic uint64_t last_capture_ns;  // (the stall rule above)
static _Atomic uint64_t last_audio_ns;    // (rec_video_wait: whether there is sound to wait for)
static int rec_hz;
static uint32_t vw, vh;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static struct { uint64_t idx; uint8_t *data; bool used; } items[REC_ITEMS];  // data NULL: the previous frame again
static uint8_t *bufs[REC_QFRAMES];
static bool buf_busy[REC_QFRAMES];
static int16_t *audio;                    // ring, stereo
static uint64_t a_in, a_out;              // sample frames handed in / written (a_in: the recording's sound position)
static bool stopping;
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
void rec_toggle(void) {
    if (!rec_available()) { LOG("[rec] video recording isn't available on this platform\n"); return; }
    bool on = !atomic_load(&want);
    atomic_store(&want, on);
    LOG("[rec] %s\n", on ? "start asked" : "stop asked");
}
// Before a frame is captured: the sound the frames before it go with has come in. The game's sound plays to the sound
// device's clock and its frames to the vsync timer's, and those drift apart (a test run without a device, timed by
// sleeps, fell 250 ms behind every 5 s): so the frames wait for the sound too, and it never has to be padded. Not
// while there's no sound coming (no output open, or none for a moment): then the frames go on alone.
void rec_video_wait(void) {
    if (!atomic_load(&running)) return;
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
    return atomic_fetch_add(&v_next, 1);
}

static bool item_add(uint64_t idx, uint8_t *data) {  // (lock held) false: no room
    for (int i = 0; i < REC_ITEMS; i++)
        if (!items[i].used) { items[i].idx = idx, items[i].data = data, items[i].used = true; return true; }
    return false;
}

void rec_frame(uint64_t index, const void *bgra, uint32_t stride) {
    pthread_mutex_lock(&lock);
    int b = -1;
    for (;;) {  // (the game waits here while the encoder is behind: that's what keeps every frame)
        if (!atomic_load(&running)) { pthread_mutex_unlock(&lock); return; }
        for (int i = 0; i < REC_QFRAMES && b < 0; i++) if (!buf_busy[i]) b = i;
        if (b >= 0) break;
        pthread_cond_wait(&cond, &lock);
    }
    buf_busy[b] = true;
    pthread_mutex_unlock(&lock);
    for (uint32_t y = 0; y < vh; y++) memcpy(bufs[b] + (size_t)y * vw * 4, (const uint8_t *)bgra + (size_t)y * stride, (size_t)vw * 4);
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
    if (!atomic_load(&running)) return;
    uint64_t n = rate == REC_RATE ? frames : (uint64_t)frames * REC_RATE / (rate ? rate : REC_RATE);
    for (;;) {
        if (!atomic_load(&running)) return;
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
    if (!atomic_load(&running) || !s || !frames) return;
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

#ifdef _WIN32
#define COBJMACROS
#include <initguid.h>
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>

bool rec_available(void) { return true; }

static IMFSinkWriter *writer;
static DWORD vs_idx, as_idx;
static wchar_t rec_path[MAX_PATH];
static int open_result;  // 0 opening, 1 open, -1 failed

static int64_t vtime(uint64_t i) { return (int64_t)(i * 10000000ull / (uint64_t)rec_hz); }
static int64_t atime(uint64_t n) { return (int64_t)(n * 10000000ull / REC_RATE); }

static bool rec_open(void) {
    HRESULT hr;
    IMFAttributes *at = NULL;
    IMFMediaType *t = NULL;
#define TRY(x, what) do { hr = (x); if (FAILED(hr)) { LOG("[rec] %s failed: 0x%08lx\n", what, (unsigned long)hr); goto fail; } } while (0)
    TRY(MFCreateAttributes(&at, 2), "attributes");
    IMFAttributes_SetUINT32(at, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);  // (the GPU's encoder when there is one)
    // (throttling off: rec_write_video waits for the encoder itself - the sink writer's own wait can hold the video
    // for sound this one thread hasn't written yet)
    IMFAttributes_SetUINT32(at, &MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    TRY(MFCreateSinkWriterFromURL(rec_path, NULL, at, &writer), "creating the file");
    // video: H.264 High from top-down BGRA, at 0.12 / 0.25 / 0.5 bits a pixel by Settings > Video > Recording > Quality
    // (Normal: 31 Mbit/s at 1080p60), within 200 Mbit/s (H.264 level 5.2's limit is 240)
    TRY(MFCreateMediaType(&t), "video type");
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
    static const double bpp[N_REC_QS] = {0.12, 0.25, 0.5};
    int q = g_settings.rec_quality >= 0 && g_settings.rec_quality < N_REC_QS ? g_settings.rec_quality : REC_Q_NORMAL;
    uint64_t bps = (uint64_t)((double)vw * vh * rec_hz * bpp[q]);
    IMFMediaType_SetUINT32(t, &MF_MT_AVG_BITRATE, (UINT32)(bps > 200000000 ? 200000000 : bps));
    LOG("[rec] %.0f Mbit/s\n", (bps > 200000000 ? 200000000 : bps) / 1e6);
    IMFMediaType_SetUINT32(t, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT32(t, &MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_SIZE, (uint64_t)vw << 32 | vh);
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_RATE, (uint64_t)(uint32_t)rec_hz << 32 | 1);
    IMFMediaType_SetUINT64(t, &MF_MT_PIXEL_ASPECT_RATIO, 1ull << 32 | 1);
    TRY(IMFSinkWriter_AddStream(writer, t, &vs_idx), "adding the video");
    IMFMediaType_Release(t), t = NULL;
    TRY(MFCreateMediaType(&t), "video input type");
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
    IMFMediaType_SetUINT32(t, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT32(t, &MF_MT_DEFAULT_STRIDE, vw * 4);  // (positive: top-down; RGB is bottom-up without it)
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_SIZE, (uint64_t)vw << 32 | vh);
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_RATE, (uint64_t)(uint32_t)rec_hz << 32 | 1);
    IMFMediaType_SetUINT64(t, &MF_MT_PIXEL_ASPECT_RATIO, 1ull << 32 | 1);
    TRY(IMFSinkWriter_SetInputMediaType(writer, vs_idx, t, NULL), "the video encoder");
    IMFMediaType_Release(t), t = NULL;
    // sound: AAC 192 kbit/s from 16-bit stereo (the AAC encoder takes 16-bit PCM only)
    TRY(MFCreateMediaType(&t), "audio type");
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFAudioFormat_AAC);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, REC_RATE);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, 2);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000);
    TRY(IMFSinkWriter_AddStream(writer, t, &as_idx), "adding the sound");
    IMFMediaType_Release(t), t = NULL;
    TRY(MFCreateMediaType(&t), "audio input type");
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, REC_RATE);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, 2);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, REC_RATE * 4);
    TRY(IMFSinkWriter_SetInputMediaType(writer, as_idx, t, NULL), "the sound encoder");
    IMFMediaType_Release(t), t = NULL;
    TRY(IMFSinkWriter_BeginWriting(writer), "starting the file");
    IMFAttributes_Release(at);
    return true;
fail:
    if (t) IMFMediaType_Release(t);
    if (at) IMFAttributes_Release(at);
    if (writer) IMFSinkWriter_Release(writer), writer = NULL;
    return false;
#undef TRY
}

static bool write_sample(DWORD stream, IMFMediaBuffer *mb, int64_t t, int64_t d) {
    IMFSample *s = NULL;
    HRESULT hr = MFCreateSample(&s);
    if (SUCCEEDED(hr)) hr = IMFSample_AddBuffer(s, mb);
    if (SUCCEEDED(hr)) hr = IMFSample_SetSampleTime(s, t);
    if (SUCCEEDED(hr)) hr = IMFSample_SetSampleDuration(s, d);
    if (SUCCEEDED(hr)) hr = IMFSinkWriter_WriteSample(writer, stream, s);
    if (s) IMFSample_Release(s);
    if (FAILED(hr)) LOG("[rec] writing a %s sample failed: 0x%08lx\n", stream == vs_idx ? "video" : "sound", (unsigned long)hr);
    return SUCCEEDED(hr);
}

static IMFMediaBuffer *last_frame;  // (a repeat writes it again)
static bool rec_write_video(uint64_t i, const uint8_t *data) {
    if (data) {
        IMFMediaBuffer *mb = NULL;
        BYTE *p;
        DWORD size = vw * vh * 4;
        if (FAILED(MFCreateMemoryBuffer(size, &mb))) return false;
        IMFMediaBuffer_Lock(mb, &p, NULL, NULL);
        memcpy(p, data, size);
        IMFMediaBuffer_Unlock(mb);
        IMFMediaBuffer_SetCurrentLength(mb, size);
        if (last_frame) IMFMediaBuffer_Release(last_frame);
        last_frame = mb;
    }
    if (!last_frame) return true;  // (a repeat before the first frame: nothing to show yet)
    static int slow = -1;  // LARECOMP_REC_SLOW=<ms>: (tests) each frame takes that much longer to encode - a slow PC
    if (slow < 0) slow = getenv("LARECOMP_REC_SLOW") ? atoi(getenv("LARECOMP_REC_SLOW")) : 0;
    if (slow > 0) Sleep((DWORD)slow);
    if (!write_sample(vs_idx, last_frame, vtime(i), vtime(i + 1) - vtime(i))) return false;
    // The encoder's own pace: no more than a few frames waiting in it (memory), so the game waits for it through
    // rec_frame instead.
    for (int n = 0; n < 10000; n++) {
        MF_SINK_WRITER_STATISTICS st = {.cb = sizeof st};
        if (FAILED(IMFSinkWriter_GetStatistics(writer, vs_idx, &st)) || st.qwNumSamplesReceived < st.qwNumSamplesEncoded + 8) break;
        Sleep(1);
    }
    return true;
}

static bool rec_write_audio(uint64_t from, uint64_t n) {  // (lock not held: the ring's [from, from + n) is ours)
    IMFMediaBuffer *mb = NULL;
    BYTE *p;
    if (FAILED(MFCreateMemoryBuffer((DWORD)n * 4, &mb))) return false;
    IMFMediaBuffer_Lock(mb, &p, NULL, NULL);
    for (uint64_t i = 0; i < n; i++) memcpy(p + i * 4, audio + ((from + i) % REC_AUDIO) * 2, 4);
    IMFMediaBuffer_Unlock(mb);
    IMFMediaBuffer_SetCurrentLength(mb, (DWORD)n * 4);
    bool ok = write_sample(as_idx, mb, atime(from), atime(from + n) - atime(from));
    IMFMediaBuffer_Release(mb);
    return ok;
}

static void *enc_thread(void *arg) {
    (void)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool ok = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE)) && rec_open();
    pthread_mutex_lock(&lock);
    open_result = ok ? 1 : -1;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    if (!ok) { MFShutdown(); CoUninitialize(); return NULL; }
    uint64_t next = 0, written = 0;
    bool failed = false;
    pthread_mutex_lock(&lock);
    for (;;) {
        int it = -1;
        for (int i = 0; i < REC_ITEMS; i++) if (items[i].used && items[i].idx == next) { it = i; break; }
        // the sound up to the next frame's time first (or all of it, with no frame waiting / at the end)
        uint64_t upto = it >= 0 && !stopping ? next * REC_RATE / (uint64_t)rec_hz + REC_RATE / 60 : a_in;
        if (a_out < a_in && a_out < upto) {
            uint64_t from = a_out, n = (upto < a_in ? upto : a_in) - from;
            if (n > 4800) n = 4800;
            pthread_mutex_unlock(&lock);
            if (!failed && !rec_write_audio(from, n)) failed = true;
            pthread_mutex_lock(&lock);
            a_out = from + n;
            pthread_cond_broadcast(&cond);
            continue;
        }
        if (it >= 0) {
            uint8_t *data = items[it].data;
            pthread_mutex_unlock(&lock);
            if (!failed && !rec_write_video(next, data)) failed = true;
            pthread_mutex_lock(&lock);
            items[it].used = false;
            for (int b = 0; b < REC_QFRAMES; b++) if (data && bufs[b] == data) buf_busy[b] = false;
            next++, written++;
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
    HRESULT hr = IMFSinkWriter_Finalize(writer);
    IMFSinkWriter_Release(writer), writer = NULL;
    if (last_frame) IMFMediaBuffer_Release(last_frame), last_frame = NULL;
    MFShutdown();
    CoUninitialize();
    char path[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, rec_path, -1, path, sizeof path, NULL, NULL);
    // (the folder only: the user's name is in the path, and logs are posted with issues)
    const char *name = strrchr(path, '\\');
    LOG("[rec] finished %s: %llu frames (%.1f s), sound %.1f s%s%s\n", name ? name + 1 : path, (unsigned long long)written,
        (double)written / rec_hz, (double)a_out / REC_RATE, failed ? " - writing failed part way" : "",
        FAILED(hr) ? " - finishing the file failed" : "");
    return NULL;
}

static bool rec_make_path(void) {
    wchar_t dir[MAX_PATH];
    const char *env = getenv("LARECOMP_REC_DIR");
    if (env) MultiByteToWideChar(CP_UTF8, 0, env, -1, dir, MAX_PATH);
    else {  // (the recordings folder next to the exe, with the saves and settings)
        DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
        wchar_t *slash = n && n < MAX_PATH ? wcsrchr(dir, L'\\') : NULL;
        if (!slash) return false;
        wcscpy(slash + 1, L"recordings");
    }
    CreateDirectoryW(dir, NULL);
    SYSTEMTIME t;
    GetLocalTime(&t);
    _snwprintf(rec_path, MAX_PATH, L"%ls\\Unbarreled %04d-%02d-%02d %02d-%02d-%02d.mp4", dir, t.wYear, t.wMonth, t.wDay,
               t.wHour, t.wMinute, t.wSecond);
    return true;
}

// The game closed while recording: the file is finished with what the encoder has (an MP4 without its end can't be
// played at all).
static void rec_at_exit(void) {
    if (!enc_started) return;
    rec_stop();
    pthread_join(enc, NULL), enc_started = false;
}

bool rec_start(uint32_t w, uint32_t h, int hz) {
    static bool exit_hook;
    if (!exit_hook) exit_hook = true, atexit(rec_at_exit);
    if (enc_started) pthread_join(enc, NULL), enc_started = false;  // (the last file finished first)
    if (!rec_make_path()) { LOG("[rec] no recordings folder\n"); atomic_store(&want, false); return false; }
    vw = w, vh = h, rec_hz = hz;
    for (int b = 0; b < REC_QFRAMES; b++) { free(bufs[b]); bufs[b] = malloc((size_t)w * h * 4); buf_busy[b] = false; }
    if (!audio) audio = malloc((size_t)REC_AUDIO * 4);
    memset(items, 0, sizeof items);
    a_in = a_out = 0;
    stopping = false;
    atomic_store(&v_next, 0);
    atomic_store(&last_capture_ns, now_ns());
    atomic_store(&last_audio_ns, 0);
    open_result = 0;
    pthread_create(&enc, NULL, enc_thread, NULL);
    enc_started = true;
    pthread_mutex_lock(&lock);
    while (!open_result) pthread_cond_wait(&cond, &lock);
    bool ok = open_result > 0;
    if (ok) atomic_store(&running, true);
    pthread_mutex_unlock(&lock);
    if (!ok) { pthread_join(enc, NULL); enc_started = false; atomic_store(&want, false); return false; }
    LOG("[rec] recording %ux%u at %d fps\n", w, h, hz);
    return true;
}

void rec_stop(void) {
    pthread_mutex_lock(&lock);
    atomic_store(&running, false);
    stopping = true;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    atomic_store(&want, false);
}

#else
bool rec_available(void) { return false; }
bool rec_start(uint32_t w, uint32_t h, int hz) { (void)w, (void)h, (void)hz; atomic_store(&want, false); return false; }
void rec_stop(void) { atomic_store(&want, false); }
#endif
