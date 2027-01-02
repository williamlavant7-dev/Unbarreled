// User settings (unbarreled.ini next to the executable's working directory), edited from the in-game menu.
#pragma once
#include <stdbool.h>

enum { ASPECT_UNLOCKED = 0, ASPECT_ORIGINAL = 1 };
enum { RES_MATCH = 0, /* 1..8 = 1x..8x */ RES_DYNAMIC = 9 /* output_scale.c's mode while dyn_res is on */, RES_Q75 = 10, RES_Q25 = 11, RES_Q50 = 12,
       RES_P720 = 13, RES_P1080 = 14, RES_P1440 = 15 /* that many lines, whatever the display (and on any GPU) */ };
// (11 was 67% of the display: unbarreled.ini "67%" now loads as RES_Q75)
enum { UPSCALE_BILINEAR = 0, UPSCALE_METALFX = 1 /* macOS */, UPSCALE_FSR1 = 2 /* Windows: AMD FSR 1 */ };
#ifdef __APPLE__
#define UPSCALE_SHARP UPSCALE_METALFX  // each OS's non-bilinear upscaler (the default)
#else
#define UPSCALE_SHARP UPSCALE_FSR1
#endif
enum { AA_OFF = 0, AA_SMAA = 1 };
// AMD FSR 1's quality modes (Windows / Linux): the game renders at a share of the window (fsr_mode_share) and FSR 1
// scales it up, Resolution and Dynamic resolution set aside (output_scale.c)
enum { FSR_OFF = 0, FSR_ULTRA_QUALITY, FSR_QUALITY, FSR_BALANCED, FSR_PERFORMANCE, N_FSR_MODES };
// the game's shadow map: none, half the Switch's size, or 1 to 4 times it (output_scale_shadow). In menu order.
enum { SHADOW_OFF = 0, SHADOW_HALF, SHADOW_DEFAULT, SHADOW_2X, SHADOW_3X, SHADOW_4X };
enum { FPS_TARGET_60 = 0, FPS_TARGET_30 = 1 };  // Dynamic resolution's FPS target (output_scale.c)
enum { AO_SWITCH = 0, AO_HIGH = 1, AO_OFF = 2 };  // the game's ambient occlusion: the Switch's size, up to twice it (output_scale_ao), or none
// (in menu order; Xbox 360, PlayStation 4 and 3: the buttons in those controllers' colours, runtime/nvn/texpatch.c)
enum { PROMPTS_AUTO = 0, PROMPTS_NINTENDO, PROMPTS_XBOX, PROMPTS_XBOX360, PROMPTS_PLAYSTATION, PROMPTS_PS4, PROMPTS_PS3,
       N_PROMPTS };
// System language served to the game (runtime/services/am.c GetDesiredLanguage, services/hid_set.c GetLanguageCode):
// the game picks its text language from it, as it would from the Switch's own system setting, and the menus follow it
// too (runtime/ui/i18n.mm). LANG_AUTO follows the host's language (macOS / Windows: the user's preferred languages;
// Linux: $LC_ALL / $LC_MESSAGES / $LANG); the rest are the codes of the languages the game has text for.
// The ones from N_GAME_LANGUAGES on (pt-BR) came with the game's 1.1.0 update: 1.0.0 has no text in them and is told
// en-US (g_game_new_languages).
enum { LANG_AUTO = 0, N_GAME_LANGUAGES = 12, N_LANGUAGES = 13 };
extern bool g_game_new_languages;  // the release being played has text in them (runtime/main.c: false for 1.0.0)
extern const char *const g_language_codes[N_LANGUAGES];  // what the game is told: "ja", "en-US", "es", ...
extern const char *const g_language_names[N_LANGUAGES];  // ("Auto", "Japanese", ..., "Spanish")
extern const char *const g_language_endonyms[N_LANGUAGES];  // each in its own language, for the menu ("日本語", "Deutsch")


enum { AUDIO_OUT_STEREO, AUDIO_OUT_51, N_AUDIO_OUTS };
enum { REC_SIZE_WINDOW, REC_SIZE_720, REC_SIZE_1080, REC_SIZE_1440, REC_SIZE_2160, REC_SIZE_4320, N_REC_SIZES };
enum { REC_CODEC_H264, REC_CODEC_HEVC, REC_CODEC_AV1, N_REC_CODECS };
enum { REC_ENC_AUTO, REC_ENC_NVENC, REC_ENC_AMF, REC_ENC_MF, N_REC_ENCS };
enum { REC_RC_CQ, REC_RC_VBR, REC_RC_CBR, N_REC_RCS };
enum { REC_PRESET_FASTEST, REC_PRESET_FAST, REC_PRESET_BALANCED, REC_PRESET_QUALITY, REC_PRESET_BEST, N_REC_PRESETS };
enum { REC_FMT_MP4, REC_FMT_MKV, REC_FMT_MOV, REC_FMT_PNG, N_REC_FMTS };
enum { REC_ACODEC_AAC, REC_ACODEC_OPUS, REC_ACODEC_FLAC, REC_ACODEC_PCM, N_REC_ACODECS };
enum { FPS_OFF, FPS_TOP_LEFT, FPS_TOP_RIGHT, FPS_BOTTOM_LEFT, FPS_BOTTOM_RIGHT, N_FPS_CORNERS };

typedef struct {
    int aspect;          // ASPECT_*: unlocked = fill the window (wider/taller views), original = 16:9 with bars
    bool fullscreen;
    bool vsync;          // On: no tearing (Vulkan mailbox / FIFO, Metal display sync); Off: images shown at once (immediate)
    // HDR output (Vulkan, not on touch screens: runtime/nvn/vulkan/device.c). On when the game starts: the game's own
    // highlights, which its 8-bit window images clip to white, shown brighter on an HDR display
    bool hdr;
    int hdr_peak;         // HDR: the display's peak brightness in nits (highlights roll off into it); 0 Auto: the display's
    int hdr_paper_white;  // HDR: white in nits (the HUD, the menus, the game up to its own white); 0 Auto: the desktop's
    int frame_rate;      // 60 (the game's own) or 120: the game's vsync and frame step (runtime/hle/vi.c rt_frame_hz)
    int rec_size;        // video recording (F12, runtime/record.h): REC_SIZE_*, the video's height (Window: the picture's own)
    // video recording (the Recording tab; read when a recording starts)
    int rec_codec;       // REC_CODEC_*
    int rec_encoder;     // REC_ENC_*: Auto takes the first that opens of NVENC, AMF, Media Foundation
    int rec_rc;          // REC_RC_*: constant quality (rec_cq) or a bitrate (rec_mbps)
    int rec_cq;          // constant quality: 1..51, lower is sharper (NVENC's CQ, AMF's QP, MF's quality scaled)
    int rec_mbps;        // VBR / CBR: Mbit/s, 0 Auto (0.25 bits a pixel: about 31 at 1080p60)
    int rec_preset;      // REC_PRESET_*: speed against quality
    int rec_format;      // REC_FMT_*: the file type (PNG: a folder of pictures and the sound as a WAV)
    bool rec_hdr;        // HDR video (10-bit, BT.2020 PQ) while the game draws in HDR (Settings > Video > HDR)
    bool rec_audio;      // the game's sound in the video
    int rec_acodec;      // REC_ACODEC_*
    int rec_akbps;       // AAC / Opus: kbit/s
    int rec_arate;       // the sound's sample rate: 48000 (the game's own) or 44100
    char rec_dir[1024];  // where videos go ("": the recordings folder next to the exe)
    char rec_name[128];  // the file name: {date} {time} {codec} {res} {fps} filled in ("": the default)
    int rec_split_min;   // a new file every so many minutes of video (0: never)
    int rec_split_mb;    // a new file at that size (0: never)
    int rec_limit_min;   // the recording stops after so many minutes of video (0: never)
    int display;         // the screen the window opens on (and goes fullscreen on): 0 the main one, N the Nth (1-based)
    int aniso;           // texture filtering: 0 the game's own, 1..4 at least 2x / 4x / 8x / 16x anisotropic
    int res_mode;        // RES_MATCH, 1..4 (N x the Switch's 1080p), RES_DYNAMIC, RES_Q75/50/25 (share of the display), RES_P720/1080/1440
    bool res_auto;       // never chosen: the default for this GPU (settings_resolve_defaults); saved as "auto"
    bool dyn_res;        // Dynamic resolution (its own toggle since 2026-11-12, was res_mode RES_DYNAMIC): up to the
                         // display's resolution, res_mode set aside while it's on (output_scale.c)
    int upscaler;        // UPSCALE_*: how a lower internal resolution reaches the window (MetalFX: macOS, FSR 1: Windows)
    bool upscaler_auto;  // never chosen: the default for this GPU (settings_resolve_defaults); saved as "auto"
    int antialias;       // AA_*: anti-aliasing of the game image before it is scaled to the window
    int fsr_mode;        // FSR_*: AMD FSR 1's quality mode (FSR_OFF: Resolution / Dynamic and the Upscaler decide)
    int fsr_sharpness;   // FSR 1's sharpen (RCAS), percent: 0 none, 100 the most (fsr_rcas_con)
    int ao_quality;      // AO_*: the resolution of the game's ambient occlusion
    int shadow_quality;  // SHADOW_*: the resolution of the game's shadow map
    int fps_target;      // FPS_TARGET_*: always 60 in the game (30 is slow motion there); 30 only in tools/test_dynres.c
    int dyn_min;         // Dynamic resolution's lowest render height in lines: 360, 540 or 720
    float volume;        // master volume, 1 = 100%
    int audio_out;       // AUDIO_OUT_*: speaker layout of the game's sound (runtime/services/audio.c)
    bool reverb;         // room reverb effect
    bool movie_audio;
    bool audio_low_latency;  // smaller audio buffers: the game's (services/fs.c data_patch), the device's and the queue (services/audio.c)
    char mods_off[2048]; // mod folders turned off in the Mods tab, "|" between them (services/fs.c mods_find)
    bool all_shaders;    // Prepare all shaders: every program in the game files, not only the recorded ones (shader_prep.c)
    bool frame_interp;   // Frame Generation: extra images between the game's frames (runtime/nvn/interp.c)
    bool metal_hud;      // macOS: Apple's Metal Performance HUD over the game (runtime/nvn/metal.m metal_hud_apply)
    int show_fps;        // FPS_*: the frame rate counter's corner (FPS_OFF: none)
    int fps_corner;      // FPS_* (not off): the corner Show FPS goes back to when turned on (the menu's Position row)
    bool fps_advanced;   // Show advanced information: the frame rate counter as a developer overlay (menu.mm perf_overlay)
    bool hide_hud;       // the game's HUD in a level drawn invisible (runtime/hle/hud.c)
    bool blue_letters;   // Mirror Mode's KONG letters with blue tiles (runtime/nvn/texpatch.c)
    int input_display;   // FPS_*: the input display's corner (FPS_OFF: none; runtime/ui/input_display.mm)
    int input_corner;    // FPS_* (not off): the corner Input display goes back to when turned on
    bool input_display_rec;  // the input display in F12's videos too
    bool rumble;         // controller vibration from the game (runtime/hle/input.c)
    int rumble_strength; // its intensity, percent (25 / 50 / 75 / 100)
    bool controller_light; // the controller's light bar (runtime/led.h, hle/input.c)
    bool motion;         // Motion controls: the controller's motion sensor reaches the game, which then sees a pair of
                         // Joy-Con (the controller it offers motion controls with: runtime/hle/motion.c)
    bool bg_input;       // controllers keep working while the window isn't in front (SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS)
    bool pause_unfocused; // the game stops while its window isn't in front (runtime/hle/vi.c)
    bool mute_unfocused;  // the game's sound is muted while its window isn't in front (runtime/services/audio.c apply_gain)
    bool remember_window; // the window opens at the size it was closed at (runtime/paths.c rt_window_remember)
    int window_w, window_h; // that size, in points (0: none saved yet)
    int language;        // LANG_AUTO or an index into g_language_codes: the game's text language
    int prompts;         // PROMPTS_*: button glyphs in our menus and the game's (runtime/nvn/texpatch.c; auto = follow the controller SDL reports)
    // Button layout "Xbox / PlayStation": on Xbox / PlayStation pads the game's A and B swap (A on the bottom button; X / Y
    // keep the Switch's positions), and our menus confirm with the bottom button (runtime/ui/pad_nav.mm)
    bool face_by_label;
                         // positions (bottom = A, right = B, left = X, top = Y): runtime/hle/bindings.c bind_pad_host
    bool aspect_asked;   // the start screen's one-time "authentic 16:9 or unlocked?" question was answered
    bool menu_tip_seen;  // the start screen's one-time "how to open the menu" note was shown (first PLAY ever)
    bool onedrive_kept;  // the start screen's OneDrive warning (Windows) was answered with Keep here
    int screen_filter;        // 0 Off, 1 Game Boy, 2 Game Boy Color, 3 Grayscale (runtime/nvn/screen_filter.h)
    int brightness;           // the game picture's brightness, percent (50..150, 100: as the game draws it): a gamma
                              // curve in the present (runtime/nvn/screen_filter.h)
    // cheats (the Cheats tab, runtime/ui/cheats.mm), applied every frame in play (runtime/hle/cheats.c)
    bool cheat_invincible;  // the game's own invincibility switch: hits don't take hearts (pits still do)
    bool cheat_lives;       // red balloons (lives) kept at the most the game allows
    bool cheat_coins;       // banana coins kept at the most the game allows
    bool cheat_items;       // Cranky's items kept at the most the game allows
    bool cheat_crash_guard; // the game's own infinite crash guard switch: a crash guard without buying one
    bool cheat_diddy;       // the DK Barrel's charge kept in levels: its button calls Diddy any time
    bool cheat_extras;      // the game's own unlock-all-extras switch (not saved: off locks them again)
    bool cheat_levels;      // every world and level on the world map, and the paths to them, open whenever it's there
    bool cheat_rambi;       // DK rides Rambi from the start of every level and he comes back after a hit (the levels
                            // get him as the game starts: runtime/hle/rambi_levels.c)
    bool cheat_super;       // DK and Diddy wear Super Kong's silver skin (the Super Guide's skin, given as a player is made)
    int cheat_speed;        // game speed, percent of normal (Unity's time scale)
    // touch screens (runtime/ui/mobile/touch_controls.mm)
    int touch_mode;      // 0 Auto (while no controller is connected), 1 Always, 2 Off
    bool touch_stick_fixed;  // the touch stick stays in its place (else its base comes to the thumb)
    bool touch_dpad;  // the on-screen stick drawn and read as an 8-way D-pad (mobile/touch_controls.mm)
    bool touch_edit_button;  // the on-screen button (top, beside the menu's) that opens the layout editor
    bool touch_hide_xy_hud;  // the game's own X / Y item HUD hidden while the on-screen controls are shown
    float touch_opacity; // 0.15 .. 1
    float touch_size;    // 0.6 .. 1.6 (1 = the default layout)
    // the layout editor (touch_controls.mm): per control, moved (its place: share of the screen), size (x), hidden;
    // saved as touch_ctl_<name> = x, y, size, hidden
#define TOUCH_NCTL 14
    bool touch_moved[TOUCH_NCTL];
    float touch_pos[TOUCH_NCTL][2];
    float touch_scale[TOUCH_NCTL];
    bool touch_hidden[TOUCH_NCTL];
    // the game release to play when there are game files of two (game_addresses/versions.h key, "": the main game
    // folder's): read at start (runtime/main.c game_dir_for_version), chosen in General > Game version
    char game_version[24];
} Settings;

// Frame Generation is hidden for now: no menu row, and a saved "on" is kept but not used (interp_wanted). In testing
// with it on, the end of a busy level uploaded 3-5 GB every 2 s and dropped to 36-56 fps (about 1 run in 3, both game
// versions), and on 1.0.0 the GPU import of a heap chunk in use was refused twice (Diddy's body went undrawn). Neither
// cause is found yet. LARECOMP_INTERP=on still turns it on for testing.
#define FRAME_GENERATION_SHOWN 0

enum { N_SCREEN_FILTERS = 4 };
extern const char *const g_screen_filters[N_SCREEN_FILTERS];  // (the menu's names)
extern const char *const g_audio_outs[N_AUDIO_OUTS];  // (the menu's names: Stereo, 5.1)

extern Settings g_settings;
// The FPS target in effect: Dynamic resolution's own (user 2026-11-12) - with a resolution of the player's choosing
// the frame pacer decides (pace.c), as at 60
static inline int settings_fps_target(void) { return g_settings.dyn_res ? g_settings.fps_target : FPS_TARGET_60; }

const char *touch_control_name(int i);  // the on-screen controls' ini names (touch_ctl_<name>), "" past TOUCH_NCTL

void settings_load(void);
void settings_save(void);
// A mod folder (its name in mods/) turned off in the Mods tab; on / off sets it (saved by the caller)
bool settings_mod_off(const char *name);
void settings_mod_set(const char *name, bool on);
// The folders in mods/ (services/fs.c), in name order: romfs - it has a romfs folder (only then it's used); files - in it
typedef struct { char name[256]; bool romfs; int files; } FsMod;
int fs_mods_list(FsMod *out, int max);
// the mods the running game uses ("|" between them; "" before the game opened its files or with none)
const char *fs_mods_used(void);
// FSR 1's quality mode's render size, as a share of the window's on each side (AMD's 1.3x / 1.5x / 1.7x / 2x); 0: off
double fsr_mode_share(int mode);
// RCAS's sharpness constant for fsr_sharpness: exp2(-stops), from 0 stops (the strongest) at 100% to 2 stops at 1%
// (AMD's default, 0.2 stops, is 90%); 0% gives 0: no sharpening
float fsr_rcas_con(void);
// At device init: the defaults that depend on the GPU. integrated (Vulkan: an integrated GPU; never on macOS): plain
// bilinear upscaling instead of the sharp upscaler, whose pass at the window's size costs as much as the game's frame
// there (UHD 770: FSR 1 + SMAA 8 ms of GPU per frame at 1080p, 20 ms at 4K), and Dynamic resolution instead of Match
// display. A player's own choice is kept. Anti-aliasing is off by default everywhere. LARECOMP_INTEGRATED=0/1 (test):
// treat the GPU as dedicated / integrated.
void settings_resolve_defaults(bool integrated);
extern int g_default_upscaler;  // UPSCALE_*: what the menu shows as the default
extern int g_default_res_mode;  // RES_*: likewise
// An integrated GPU (as settings_resolve_defaults was told): the fixed 1x renders 1280x720 there, what the game itself
// picked on such a GPU (runtime/nvn/output_scale.c)
extern bool g_gpu_integrated;
// The language code to serve the game ("es", "en-US", ...): the setting, or the host locale for LANG_AUTO (en-US for a
// language of the menus only)
const char *settings_language(void);
// runtime/services/am.c: settings_language() as the game is told it (noting the first of a boot), and the one it was
// told this boot (NULL: not asked yet). The game keeps that one until it starts again.
const char *rt_tell_game_language(void);
const char *rt_boot_language(void);
// The menus' language code: the setting's, or the host locale's (pt-BR too, which the game itself doesn't have)
const char *settings_menu_language(void);
// That code's name for the menu ("Spanish")
const char *settings_language_name(void);
