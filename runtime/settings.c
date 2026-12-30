#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include "platform.h"  // (PLAT_TOUCH, before the blocks below)
#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

#include "hle.h"
#include "i18n_mark.h"
#include "input_bind.h"

#define SETTINGS_FILE settings_file()

// LARECOMP_SETTINGS=<path>: another settings file (test runs never touch the player's unbarreled.ini). A data folder
// from before a rename has dkcrrecomp.ini (DKCR Recomp) or larecomp.ini (LAS Recomp): it becomes unbarreled.ini the first
// time the settings are read.
static const char *settings_file(void) {
    const char *e = getenv("LARECOMP_SETTINGS");
    if (e && *e) return e;
    static bool moved;
    if (!moved) {
        moved = true;
        FILE *f = fopen("unbarreled.ini", "r");
        if (f) fclose(f);
        else if (rename("dkcrrecomp.ini", "unbarreled.ini") != 0) rename("larecomp.ini", "unbarreled.ini");
    }
    return "unbarreled.ini";
}

const char *const g_screen_filters[N_SCREEN_FILTERS] = {LN("Off"), LN("Game Boy"), LN("Game Boy Color"),
                                                        LN("Grayscale")};
static const char *const k_screen_filter_keys[N_SCREEN_FILTERS] = {"off", "gameboy", "gameboy_color", "grayscale"};  // (else: off)
const char *const g_audio_outs[N_AUDIO_OUTS] = {LN("2.0"), LN("5.1 (upmix)"), LN("5.1 (native)")};
static const char *const k_audio_out_keys[N_AUDIO_OUTS] = {"stereo", "5.1", "5.1_native"};  // (else: stereo)
static const char *const k_prompt_names[N_PROMPTS] = {"auto", "nintendo", "xbox", "xbox360", "playstation", "ps4", "ps3"};

// the on-screen controls' ini names (touch_ctl_<name>; runtime/ui/mobile/touch_controls.mm's order)
const char *touch_control_name(int i) {
    static const char *const names[TOUCH_NCTL] = {"stick", "a", "b", "x", "y", "l", "r", "zl", "zr", "plus", "minus", "menu", "start", "edit"};
    return i >= 0 && i < TOUCH_NCTL ? names[i] : "";
}

Settings g_settings = {
    .aspect = ASPECT_UNLOCKED,
    .dyn_min = 540,
    .fullscreen = false,
    .vsync = true,
    .frame_rate = 60,
    .rec_cq = 20, .rec_preset = REC_PRESET_BALANCED, .rec_audio = true, .rec_akbps = 192, .rec_arate = 48000,
    .volume = 1.0f,
    .reverb = true,
    .movie_audio = true,
    .rumble = true,
    .rumble_strength = 100,
    .controller_light = true,
    .show_fps = FPS_OFF,
    .fps_corner = FPS_TOP_LEFT,
    .input_display = FPS_OFF,
    .input_corner = FPS_BOTTOM_LEFT,
    .input_display_rec = true,
    .touch_opacity = 0.6f,
    .touch_edit_button = true,
    .touch_hide_xy_hud = true,  // (the on-screen X / Y show the items)
    .touch_size = 1.0f,
    .fsr_sharpness = 90,  // (AMD's default sharpness: fsr_rcas_con)
    .upscaler = UPSCALE_SHARP,  // (MetalFX on macOS, AMD FSR 1 on Windows)
    .upscaler_auto = true,
    .cheat_speed = 100,
    .brightness = 100,
    .shadow_quality = SHADOW_DEFAULT,
    .res_auto = true,
#ifndef __APPLE__
    .bg_input = true,  // (as before the setting; on macOS it needs Input Monitoring permission, so Off there)
#endif
};

// The game's own text languages: its RomFS carries these per region (regionUS/USen|USes|USfr, regionEU/EUen|EUes|...,
// regionJP/JPja, regionKR/KRkr, regionTW/TWch, regionCN/CNch), and the game picks one from the system language it
// reads back (runtime/services/am.c), exactly as it does on the console. Codes as the Switch reports them, except for
// the Chinese ones: the game only recognizes zh-Hans / zh-Hant and falls back to Japanese when told zh-CN / zh-TW.
// Then the ones 1.1.0 added (N_GAME_LANGUAGES on, Brazilian Portuguese): 1.0.0 has no text in them, so its text stays
// English there.
const char *const g_language_codes[N_LANGUAGES] = {"auto", "ja", "en-US", "es", "fr", "de", "it", "nl", "ru", "ko",
                                                   "zh-Hans", "zh-Hant", "pt-BR"};
const char *const g_language_names[N_LANGUAGES] = {"Auto", "Japanese", "English", "Spanish", "French", "German",
                                                   "Italian", "Dutch", "Russian", "Korean", "Chinese (Simplified)",
                                                   "Chinese (Traditional)", "Portuguese (Brazil)"};
const char *const g_language_endonyms[N_LANGUAGES] = {"Auto", "日本語", "English", "Español", "Français", "Deutsch",
                                                      "Italiano", "Nederlands", "Русский", "한국어", "简体中文", "繁體中文",
                                                      "Português (Brasil)"};

// A locale name ("es_ES.UTF-8", "zh-Hans-CN", "ja-JP", "zh_TW") -> one of the game's codes, NULL for none of its
// languages.
static const char *match_locale(const char *e) {
    if (!e || !*e || !strcmp(e, "C") || !strcmp(e, "POSIX")) return NULL;
    if (!strncmp(e, "zh", 2) && (!e[2] || strchr("_-.@", e[2]))) {
        char locale[64];
        snprintf(locale, sizeof locale, "%s", e);
        locale[strcspn(locale, ".@")] = 0;
        for (char *p = locale; *p; ++p) *p = (char)tolower((unsigned char)*p);
        bool traditional = false;
        char *next;
        for (char *part = strtok_r(locale, "_-", &next); part; part = strtok_r(NULL, "_-", &next)) {
            // An explicit script takes precedence over the region, e.g. zh-Hans-HK.
            if (!strcmp(part, "hant")) return "zh-Hant";
            if (!strcmp(part, "hans")) return "zh-Hans";
            if (!strcmp(part, "tw") || !strcmp(part, "hk") || !strcmp(part, "mo")) traditional = true;
        }
        return traditional ? "zh-Hant" : "zh-Hans";
    }
    char l[8] = {0};
    size_t n = 0;
    for (const char *p = e; *p && !strchr(".@_-", *p) && n < sizeof l - 1; p++) l[n++] = (char)tolower((unsigned char)*p);
    static const struct { const char *loc, *code; } map[] = {{"ja", "ja"}, {"ko", "ko"}, {"ru", "ru"}, {"nl", "nl"},
                                                             {"de", "de"}, {"it", "it"}, {"fr", "fr"}, {"es", "es"},
                                                             {"en", "en-US"}, {"pt", "pt-BR"}};
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (!strcmp(l, map[i].loc)) return map[i].code;
    return NULL;
}

// LANG_AUTO: the host's own language, en-US when it is none of the menus'. Linux: the locale variables
// (LANG=es_ES.UTF-8 -> es); macOS / Windows: the first of the user's preferred languages that the game has (apps get
// no locale variables there).
static const char *host_language(void) {
    static const char *lang;
    if (lang) return lang;
#if defined(__APPLE__)
    CFArrayRef prefs = CFLocaleCopyPreferredLanguages();
    for (CFIndex i = 0; prefs && i < CFArrayGetCount(prefs) && !lang; i++) {
        char buf[64];
        if (CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(prefs, i), buf, sizeof buf, kCFStringEncodingUTF8))
            lang = match_locale(buf);
    }
    if (prefs) CFRelease(prefs);
#elif defined(_WIN32)
    ULONG count = 0, len = 0;
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, NULL, &len) && len) {
        WCHAR *w = (WCHAR *)calloc(len, sizeof *w);
        if (w && GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, w, &len))
            for (WCHAR *p = w; *p && !lang; p += wcslen(p) + 1) {
                char buf[64];
                if (WideCharToMultiByte(CP_UTF8, 0, p, -1, buf, sizeof buf, NULL, NULL)) lang = match_locale(buf);
            }
        free(w);
    }
#else
    const char *e = getenv("LC_ALL");
    if (!e || !*e) e = getenv("LC_MESSAGES");
    if (!e || !*e) e = getenv("LANG");
    lang = match_locale(e);
#endif
    if (!lang) lang = "en-US";
    return lang;
}

const char *settings_menu_language(void) {
    int i = g_settings.language;
    return i > LANG_AUTO && i < N_LANGUAGES ? g_language_codes[i] : host_language();
}

bool g_game_new_languages = true;

const char *settings_language(void) {
    const char *c = settings_menu_language();
    for (int i = N_GAME_LANGUAGES; i < N_LANGUAGES && !g_game_new_languages; i++)
        if (!strcmp(c, g_language_codes[i])) return "en-US";  // (1.0.0: no text in it)
    return c;
}

const char *settings_language_name(void) {
    const char *c = settings_menu_language();
    for (int i = 0; i < N_LANGUAGES; i++)
        if (!strcmp(c, g_language_codes[i])) return g_language_names[i];
    return "English";
}

int g_default_upscaler = UPSCALE_SHARP;

double fsr_mode_share(int mode) {
#ifdef __APPLE__
    (void)mode;
    return 0;  // (macOS upscales with MetalFX: the Upscaler row)
#endif
    static const double share[N_FSR_MODES] = {0, 1 / 1.3, 1 / 1.5, 1 / 1.7, 1 / 2.0};
    return mode > FSR_OFF && mode < N_FSR_MODES ? share[mode] : 0;
}

float fsr_rcas_con(void) {
    int p = g_settings.fsr_sharpness;
    return p <= 0 ? 0.0f : exp2f(-(100 - (p > 100 ? 100 : p)) / 50.0f);
}
int g_default_res_mode = RES_MATCH;
bool g_gpu_integrated;

static const char *res_name(int m) {
    static char n[8];
    if (m >= 1 && m <= 8) { snprintf(n, sizeof n, "%dx", m); return n; }
    return m == RES_Q75 ? "75%" : m == RES_Q50 ? "50%" : m == RES_Q25 ? "25%" : m == RES_P720 ? "720p" :
           m == RES_P1080 ? "1080p" : m == RES_P1440 ? "1440p" : "match";
}

void settings_resolve_defaults(bool integrated) {
    const char *e = getenv("LARECOMP_INTEGRATED");
    if (e && *e) integrated = atoi(e) != 0;
    g_gpu_integrated = integrated;
    g_default_upscaler = integrated ? UPSCALE_BILINEAR : UPSCALE_SHARP;
    g_default_res_mode = RES_MATCH;  // (Dynamic is not a default until it is reliable: user 2026-10-18)
    if (g_settings.upscaler_auto) g_settings.upscaler = g_default_upscaler;
    if (g_settings.res_auto) g_settings.res_mode = g_default_res_mode;
    LOG("[settings] %s GPU: upscaler %s (%s), resolution %s (%s)%s, anti-aliasing %s\n", integrated ? "integrated" : "discrete / other",
        g_settings.upscaler == UPSCALE_BILINEAR ? "bilinear" : g_settings.upscaler == UPSCALE_FSR1 ? "fsr1" : "metalfx",
        g_settings.upscaler_auto ? "default" : "chosen", res_name(g_settings.res_mode), g_settings.res_auto ? "default" : "chosen",
        g_settings.dyn_res ? ", dynamic" : "", g_settings.antialias == AA_SMAA ? "smaa" : "off");
}

/* Active format is chosen before the guest opens audio. The requested
 * menu value can differ until the next boot. Legacy stereo/upmix stays live. */
static atomic_int audio_active = AUDIO_OUT_STEREO;
static atomic_bool audio_native_available, audio_suspended;

void settings_audio_suspend(void) { atomic_store(&audio_suspended, true); }
bool settings_audio_suspended(void) { return atomic_load(&audio_suspended); }

void settings_audio_begin(bool native_supported) {
    atomic_store(&audio_active, audio_output_boot_mode(g_settings.audio_out, native_supported));
    atomic_store(&audio_suspended, false);
    atomic_store(&audio_native_available, native_supported);
    if (g_settings.audio_out == AUDIO_OUT_NATIVE_51 && !native_supported)
        LOG("[audio] Native 5.1 unavailable; using 5.1 upmix for this boot\n");
}

int settings_audio_active(void) { return atomic_load(&audio_active); }
bool settings_audio_native_available(void) { return atomic_load(&audio_native_available); }

void settings_audio_select(int mode) {
    g_settings.audio_out = audio_output_normalize(mode);
    atomic_store(&audio_active, audio_output_live_mode(settings_audio_active(), g_settings.audio_out,
                                                       settings_audio_native_available()));
    LOG("[audio] output selected=%d active=%d restart=%d\n", g_settings.audio_out,
        settings_audio_active(), settings_audio_restart_required());
}

bool settings_audio_restart_required(void) {
    return audio_output_restart_needed(settings_audio_active(), g_settings.audio_out,
                                        settings_audio_native_available());
}

void settings_load(void) {
    static bool loaded;
    if (loaded) return;
    loaded = true;
    FILE *f = fopen(SETTINGS_FILE, "r");
    if (!f) return;
    char line[1200];  // (room for long values: mods_off)
    bool tip_key = false, aspect_key = false;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char key[64];
        char val[1100] = {0};
        int fields = sscanf(line, " %63[^= ] = %1099[^\n]", key, val);
        if (fields < 1) continue;
        if (fields != 2) continue;
        if (!strcmp(key, "aspect")) g_settings.aspect = !strcmp(val, "original") ? ASPECT_ORIGINAL : ASPECT_UNLOCKED;
        else if (!strcmp(key, "fullscreen")) g_settings.fullscreen = atoi(val) != 0;
        else if (!strcmp(key, "volume")) g_settings.volume = (float)atof(val);
        else if (!strcmp(key, "audio_output")) {
            g_settings.audio_out = AUDIO_OUT_STEREO;
            for (int i = 0; i < N_AUDIO_OUTS; i++) if (!strcmp(val, k_audio_out_keys[i])) g_settings.audio_out = i;
        }
        else if (!strcmp(key, "reverb")) g_settings.reverb = atoi(val) != 0;
        else if (!strcmp(key, "movie_audio")) g_settings.movie_audio = atoi(val) != 0;
        else if (!strcmp(key, "audio_low_latency")) g_settings.audio_low_latency = atoi(val) != 0;
        else if (!strcmp(key, "mods_off")) snprintf(g_settings.mods_off, sizeof g_settings.mods_off, "%s", val);
        else if (!strcmp(key, "game_version")) snprintf(g_settings.game_version, sizeof g_settings.game_version, "%s", val);
        else if (!strcmp(key, "show_fps")) {  // (older files: 0 / 1, and 1 was the top right)
            static const char *const corners[] = {"off", "top_left", "top_right", "bottom_left", "bottom_right"};
            g_settings.show_fps = atoi(val) ? FPS_TOP_RIGHT : FPS_OFF;
            for (int i = 0; i < N_FPS_CORNERS; i++)
                if (!strcmp(val, corners[i])) g_settings.show_fps = i;
        }
        else if (!strcmp(key, "fps_advanced")) g_settings.fps_advanced = atoi(val) != 0;
        else if (!strcmp(key, "hide_hud")) g_settings.hide_hud = atoi(val) != 0;
        else if (!strcmp(key, "input_display") || !strcmp(key, "input_corner")) {
            static const char *const corners[] = {"off", "top_left", "top_right", "bottom_left", "bottom_right"};
            bool display = !strcmp(key, "input_display");
            for (int i = display ? 0 : 1; i < N_FPS_CORNERS; i++)
                if (!strcmp(val, corners[i])) *(display ? &g_settings.input_display : &g_settings.input_corner) = i;
        }
        else if (!strcmp(key, "input_display_rec")) g_settings.input_display_rec = atoi(val) != 0;
        else if (!strcmp(key, "fps_corner")) {
            static const char *const corners[] = {"off", "top_left", "top_right", "bottom_left", "bottom_right"};
            for (int i = 1; i < N_FPS_CORNERS; i++)
                if (!strcmp(val, corners[i])) g_settings.fps_corner = i;
        }
        else if (!strcmp(key, "frame_interp")) g_settings.frame_interp = atoi(val) != 0;
        else if (!strcmp(key, "metal_hud")) g_settings.metal_hud = atoi(val) != 0;
        else if (!strcmp(key, "resolution")) {  // (auto: never chosen, the GPU's default)
            int n = atoi(val);
            g_settings.res_auto = !strcmp(val, "auto");
            if (g_settings.res_auto) { g_settings.res_mode = g_default_res_mode; continue; }
            // ("dynamic": older files, when Dynamic was one of these - its toggle now, over Match display)
            if (!strcmp(val, "dynamic")) { g_settings.dyn_res = true, g_settings.res_mode = RES_MATCH; continue; }
            g_settings.res_mode = (!strcmp(val, "75%") || !strcmp(val, "67%")) ? RES_Q75 :
                                  !strcmp(val, "50%") ? RES_Q50 : !strcmp(val, "25%") ? RES_Q25 :
                                  !strcmp(val, "720p") ? RES_P720 : !strcmp(val, "1080p") ? RES_P1080 :
                                  !strcmp(val, "1440p") ? RES_P1440 :
                                  (n >= 1 && n <= 4) ? n : n > 4 ? 4 : RES_MATCH;  // (5x-8x were removed)
        }
        else if (!strcmp(key, "upscaler")) {  // (metalfx / fsr1: this OS's; auto: never chosen, the GPU's default)
            g_settings.upscaler_auto = !strcmp(val, "auto");
            if (!g_settings.upscaler_auto) g_settings.upscaler = !strcmp(val, "bilinear") ? UPSCALE_BILINEAR : UPSCALE_SHARP;
            else g_settings.upscaler = g_default_upscaler;
        }
        else if (!strcmp(key, "antialias")) g_settings.antialias = !strcmp(val, "off") ? AA_OFF : AA_SMAA;  // ("fxaa": SMAA now)
        else if (!strcmp(key, "fsr")) {
            static const char *const m[] = {"off", "ultra_quality", "quality", "balanced", "performance"};
            g_settings.fsr_mode = FSR_OFF;
            for (int i = 0; i < N_FSR_MODES; i++)
                if (!strcmp(val, m[i])) g_settings.fsr_mode = i;
        }
        else if (!strcmp(key, "fsr_sharpness")) {
            int v = atoi(val);
            g_settings.fsr_sharpness = v < 0 ? 0 : v > 100 ? 100 : v;
        }
        else if (!strcmp(key, "shadows"))  // ("high": test builds of #602 before 3x and 4x, the same as 2x)
            g_settings.shadow_quality = !strcmp(val, "2x") || !strcmp(val, "high") ? SHADOW_2X
                                      : !strcmp(val, "3x") ? SHADOW_3X : !strcmp(val, "4x") ? SHADOW_4X : !strcmp(val, "off") ? SHADOW_OFF
                                      : !strcmp(val, "0.5x") ? SHADOW_HALF : SHADOW_DEFAULT;
        else if (!strcmp(key, "dynamic_resolution")) g_settings.dyn_res = atoi(val) != 0;
        else if (!strcmp(key, "dynamic_min")) {
            int m = atoi(val);  // (anything else, the old 25 / 50 / 75%: 540)
            g_settings.dyn_min = m == 360 || m == 720 ? m : 540;
        }
        // ("mixed", LAS Recomp's "30 outdoors, 60 indoors": 60, as it always was in DKCR)
        else if (!strcmp(key, "fps_target")) g_settings.fps_target = !strcmp(val, "30") ? FPS_TARGET_30 : FPS_TARGET_60;
        else if (!strcmp(key, "ambient_occlusion")) g_settings.ao_quality = !strcmp(val, "high") ? AO_HIGH : !strcmp(val, "off") ? AO_OFF : AO_SWITCH;
        else if (!strcmp(key, "touch_controls")) g_settings.touch_mode = !strcmp(val, "always") ? 1 : !strcmp(val, "off") ? 2 : 0;
        else if (!strcmp(key, "touch_opacity")) g_settings.touch_opacity = (float)atof(val);
        else if (!strcmp(key, "touch_stick_fixed")) g_settings.touch_stick_fixed = atoi(val) != 0;
        else if (!strcmp(key, "touch_edit_button")) g_settings.touch_edit_button = atoi(val) != 0;
        else if (!strcmp(key, "touch_hide_xy_hud")) g_settings.touch_hide_xy_hud = atoi(val) != 0;
        else if (!strcmp(key, "touch_dpad")) g_settings.touch_dpad = atoi(val) != 0;
        else if (!strcmp(key, "touch_size")) g_settings.touch_size = (float)atof(val);
        else if (!strncmp(key, "touch_ctl_", 10)) {  // (the layout editor: x, y, size, hidden)
            for (int i = 0; i < TOUCH_NCTL; i++) {
                if (strcmp(key + 10, touch_control_name(i))) continue;
                float x = -1, y = -1, s = 1;
                int hid = 0;
                if (sscanf(val, "%f , %f , %f , %d", &x, &y, &s, &hid) >= 3) {
                    g_settings.touch_moved[i] = x >= 0 && y >= 0;
                    g_settings.touch_pos[i][0] = x, g_settings.touch_pos[i][1] = y;
                    g_settings.touch_scale[i] = s, g_settings.touch_hidden[i] = hid != 0;
                }
            }
        }
        else if (!strcmp(key, "rumble")) g_settings.rumble = atoi(val) != 0;
        else if (!strcmp(key, "rumble_strength")) g_settings.rumble_strength = atoi(val);
        else if (!strcmp(key, "controller_light")) g_settings.controller_light = atoi(val) != 0;
        else if (!strcmp(key, "cheat_invincible")) g_settings.cheat_invincible = atoi(val) != 0;
        else if (!strcmp(key, "cheat_lives")) g_settings.cheat_lives = atoi(val) != 0;
        else if (!strcmp(key, "cheat_coins")) g_settings.cheat_coins = atoi(val) != 0;
        else if (!strcmp(key, "cheat_items")) g_settings.cheat_items = atoi(val) != 0;
        else if (!strcmp(key, "cheat_crash_guard")) g_settings.cheat_crash_guard = atoi(val) != 0;
        else if (!strcmp(key, "cheat_diddy")) g_settings.cheat_diddy = atoi(val) != 0;
        else if (!strcmp(key, "cheat_extras")) g_settings.cheat_extras = atoi(val) != 0;
        else if (!strcmp(key, "cheat_levels")) g_settings.cheat_levels = atoi(val) != 0;
        else if (!strcmp(key, "cheat_rambi")) g_settings.cheat_rambi = atoi(val) != 0;
        else if (!strcmp(key, "cheat_speed")) {
            int v = atoi(val);
            if (v >= 25 && v <= 400) g_settings.cheat_speed = v;
        }
        else if (!strcmp(key, "background_input")) g_settings.bg_input = atoi(val) != 0;
        else if (!strcmp(key, "motion_controls")) g_settings.motion = atoi(val) != 0;
        else if (!strcmp(key, "pause_unfocused")) g_settings.pause_unfocused = atoi(val) != 0;
        else if (!strcmp(key, "mute_unfocused")) g_settings.mute_unfocused = atoi(val) != 0;
        else if (!strcmp(key, "remember_window")) g_settings.remember_window = atoi(val) != 0;
        else if (!strcmp(key, "vsync")) g_settings.vsync = atoi(val) != 0;
        else if (!strcmp(key, "hdr")) g_settings.hdr = atoi(val) != 0;
        else if (!strcmp(key, "hdr_peak")) {
            int v = atoi(val);
            if (v == 0 || (v >= 100 && v <= 10000)) g_settings.hdr_peak = v;
        }
        else if (!strcmp(key, "hdr_paper_white")) {
            int v = atoi(val);
            if (v == 0 || (v >= 80 && v <= 1000)) g_settings.hdr_paper_white = v;
        }
        else if (!strcmp(key, "frame_rate")) g_settings.frame_rate = atoi(val) == 120 ? 120 : 60;
        else if (!strcmp(key, "recording_size")) { int v = atoi(val); if (v >= 0 && v < N_REC_SIZES) g_settings.rec_size = v; }
        else if (!strncmp(key, "recording_", 10)) {  // (the Recording tab: out-of-range values keep the default)
            int v = atoi(val);
            const char *k = key + 10;
            if (!strcmp(k, "codec") && v >= 0 && v < N_REC_CODECS) g_settings.rec_codec = v;
            else if (!strcmp(k, "encoder") && v >= 0 && v < N_REC_ENCS) g_settings.rec_encoder = v;
            else if (!strcmp(k, "rate_control") && v >= 0 && v < N_REC_RCS) g_settings.rec_rc = v;
            else if (!strcmp(k, "cq") && v >= 1 && v <= 51) g_settings.rec_cq = v;
            else if (!strcmp(k, "mbps") && v >= 0 && v <= 300) g_settings.rec_mbps = v;
            else if (!strcmp(k, "preset") && v >= 0 && v < N_REC_PRESETS) g_settings.rec_preset = v;
            else if (!strcmp(k, "format") && v >= 0 && v < N_REC_FMTS) g_settings.rec_format = v;
            else if (!strcmp(k, "audio")) g_settings.rec_audio = v != 0;
            else if (!strcmp(k, "hdr")) g_settings.rec_hdr = v != 0;
            else if (!strcmp(k, "audio_codec") && v >= 0 && v < N_REC_ACODECS) g_settings.rec_acodec = v;
            else if (!strcmp(k, "audio_kbps") && (v == 128 || v == 192 || v == 256 || v == 320)) g_settings.rec_akbps = v;
            else if (!strcmp(k, "audio_rate") && (v == 48000 || v == 44100)) g_settings.rec_arate = v;
            else if (!strcmp(k, "folder")) snprintf(g_settings.rec_dir, sizeof g_settings.rec_dir, "%s", val);
            else if (!strcmp(k, "name")) snprintf(g_settings.rec_name, sizeof g_settings.rec_name, "%s", val);
            else if (!strcmp(k, "split_minutes") && v >= 0 && v <= 600) g_settings.rec_split_min = v;
            else if (!strcmp(k, "split_mb") && v >= 0 && v <= 65536) g_settings.rec_split_mb = v;
            else if (!strcmp(k, "stop_after_minutes") && v >= 0 && v <= 600) g_settings.rec_limit_min = v;
        }
        else if (!strcmp(key, "display")) g_settings.display = atoi(val) > 0 ? atoi(val) : 0;
        else if (!strcmp(key, "anisotropic")) g_settings.aniso = atoi(val) == 16 ? 4 : atoi(val) == 8 ? 3 : atoi(val) == 4 ? 2 :
                                                                 atoi(val) == 2 ? 1 : 0;
        else if (!strcmp(key, "window_size")) sscanf(val, "%dx%d", &g_settings.window_w, &g_settings.window_h);
        else if (!strcmp(key, "prompts")) {
            g_settings.prompts = PROMPTS_AUTO;
            for (int i = 0; i < N_PROMPTS; i++) if (!strcmp(val, k_prompt_names[i])) g_settings.prompts = i;
        }
        else if (!strcmp(key, "face_buttons_by_label")) g_settings.face_by_label = atoi(val) != 0;
        else if (!strcmp(key, "language")) {  // ("auto" or one of the game's codes; anything else: auto)
            // (zh-CN / zh-TW: what a settings file from before this wrote; the game reads zh-Hans / zh-Hant)
            const char *v = !strcmp(val, "zh-CN") ? "zh-Hans" : !strcmp(val, "zh-TW") ? "zh-Hant" : val;
            g_settings.language = LANG_AUTO;
            for (int i = 1; i < N_LANGUAGES; i++)
                if (!strcmp(v, g_language_codes[i])) g_settings.language = i;
        }
        else if (!strcmp(key, "menu_tip_seen")) g_settings.menu_tip_seen = atoi(val) != 0, tip_key = true;
        else if (!strcmp(key, "aspect_asked")) g_settings.aspect_asked = atoi(val) != 0, aspect_key = true;
        else if (!strcmp(key, "onedrive_kept")) g_settings.onedrive_kept = atoi(val) != 0;
        else if (!strcmp(key, "brightness")) {
            int b = atoi(val);
            g_settings.brightness = b < 50 ? 50 : b > 150 ? 150 : b;
        }
        else if (!strcmp(key, "screen_filter")) {
            for (int i = 0; i < N_SCREEN_FILTERS; i++) if (!strcmp(val, k_screen_filter_keys[i])) g_settings.screen_filter = i;
        }
        else bind_settings_load(key, val);  // bind_pad_* / bind_key_*: runtime/hle/bindings.c
    }
    fclose(f);
    if (!tip_key) g_settings.menu_tip_seen = true;  // (a settings file from before the note: not a first launch)
    if (!aspect_key) g_settings.aspect_asked = true;  // (likewise: the aspect ratio was chosen already)
    if (g_settings.show_fps > FPS_OFF && g_settings.show_fps < N_FPS_CORNERS) g_settings.fps_corner = g_settings.show_fps;
    if (g_settings.input_display > FPS_OFF && g_settings.input_display < N_FPS_CORNERS) g_settings.input_corner = g_settings.input_display;
    if (g_settings.volume < 0) g_settings.volume = 0;
    if (g_settings.volume > 2) g_settings.volume = 2;
    if (g_settings.rumble_strength < 25 || g_settings.rumble_strength > 100) g_settings.rumble_strength = 100;
    LOG("[settings] loaded %s\n", SETTINGS_FILE);
}

// The Mods tab's off list: folder names with "|" between them ("|" can't be in a Windows folder name)
bool settings_mod_off(const char *name) {
    size_t n = strlen(name);
    for (const char *p = g_settings.mods_off; *p;) {
        const char *e = strchr(p, '|');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == n && !strncmp(p, name, n)) return true;
        if (!e) break;
        p = e + 1;
    }
    return false;
}
void settings_mod_set(const char *name, bool on) {
    char out[sizeof g_settings.mods_off] = "";
    size_t n = strlen(name), used = 0;
    for (const char *p = g_settings.mods_off; *p;) {  // (the list without it)
        const char *e = strchr(p, '|');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len && !(len == n && !strncmp(p, name, n)) && used + len + 2 < sizeof out)
            used += (size_t)snprintf(out + used, sizeof out - used, "%s%.*s", used ? "|" : "", (int)len, p);
        if (!e) break;
        p = e + 1;
    }
    if (!on && used + n + 2 < sizeof out) snprintf(out + used, sizeof out - used, "%s%s", used ? "|" : "", name);
    snprintf(g_settings.mods_off, sizeof g_settings.mods_off, "%s", out);
}

void settings_save(void) {
    // (online, as the friend who joined: the host's frame rate, cheats and sound buffers are only borrowed for the
    // session; the file keeps this player's own - runtime/hle/netplay.c)
    extern void net_settings_for_save(Settings *s);
    Settings s = g_settings;
    net_settings_for_save(&s);
#if PLAT_TOUCH
    // Written to unbarreled.ini.tmp, then put in its place: a phone ends apps in the background at any moment (the app
    // saves then too: vulkan/device.c), and a file cut short there lost every setting. One writer at a time. (From
    // Nycolazs's LASRecomp-Android-Plus via mamcjr's LASRecompAndroid, MIT.)
    static atomic_flag lock = ATOMIC_FLAG_INIT;
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s.tmp", SETTINGS_FILE);
    while (atomic_flag_test_and_set(&lock)) {}
    FILE *f = fopen(tmp, "w");
    if (!f) { LOG("[settings] cannot write %s\n", tmp); atomic_flag_clear(&lock); return; }
#else
    FILE *f = fopen(SETTINGS_FILE, "w");
    if (!f) { LOG("[settings] cannot write %s\n", SETTINGS_FILE); return; }
#endif
    fprintf(f, "# Unbarreled settings (edited from the in-game menu: F1, Esc, or Minus+Plus on a controller)\n");
    fprintf(f, "aspect = %s\n", s.aspect == ASPECT_ORIGINAL ? "original" : "unlocked");
    fprintf(f, "fullscreen = %d\n", s.fullscreen);
    fprintf(f, "volume = %.2f\n", s.volume);
    fprintf(f, "audio_output = %s\n", k_audio_out_keys[audio_output_normalize(s.audio_out)]);
    fprintf(f, "reverb = %d\n", s.reverb);
    fprintf(f, "movie_audio = %d\n", s.movie_audio);
    fprintf(f, "audio_low_latency = %d\n", s.audio_low_latency);
    fprintf(f, "mods_off = %s\n", s.mods_off);
    if (s.game_version[0]) fprintf(f, "game_version = %s\n", s.game_version);
    {
        static const char *const corners[] = {"off", "top_left", "top_right", "bottom_left", "bottom_right"};
        int c = s.show_fps;
        fprintf(f, "show_fps = %s\n", corners[c >= 0 && c < N_FPS_CORNERS ? c : 0]);
        c = s.fps_corner;
        fprintf(f, "fps_corner = %s\n", corners[c > 0 && c < N_FPS_CORNERS ? c : FPS_TOP_LEFT]);
        fprintf(f, "fps_advanced = %d\n", s.fps_advanced);
        c = s.input_display;
        fprintf(f, "input_display = %s\n", corners[c >= 0 && c < N_FPS_CORNERS ? c : 0]);
        c = s.input_corner;
        fprintf(f, "input_corner = %s\n", corners[c > 0 && c < N_FPS_CORNERS ? c : FPS_BOTTOM_LEFT]);
        fprintf(f, "input_display_rec = %d\n", s.input_display_rec);
    }
    fprintf(f, "hide_hud = %d\n", s.hide_hud);
    fprintf(f, "frame_interp = %d\n", s.frame_interp);
#ifdef __APPLE__
    fprintf(f, "metal_hud = %d\n", s.metal_hud);
#endif
    fprintf(f, "upscaler = %s\n", s.upscaler_auto ? "auto" : s.upscaler == UPSCALE_METALFX ? "metalfx" :
                                   s.upscaler == UPSCALE_FSR1 ? "fsr1" : "bilinear");
    fprintf(f, "antialias = %s\n", s.antialias == AA_SMAA ? "smaa" : "off");
    {
        static const char *const m[] = {"off", "ultra_quality", "quality", "balanced", "performance"};
        int q = s.fsr_mode;
        fprintf(f, "fsr = %s\n", m[q >= 0 && q < N_FSR_MODES ? q : FSR_OFF]);
        fprintf(f, "fsr_sharpness = %d\n", s.fsr_sharpness);
    }
    {
        static const char *sh[] = {"off", "0.5x", "default", "2x", "3x", "4x"};
        int q = s.shadow_quality;
        fprintf(f, "shadows = %s\n", sh[q >= SHADOW_OFF && q <= SHADOW_4X ? q : SHADOW_DEFAULT]);
    }
    fprintf(f, "ambient_occlusion = %s\n", s.ao_quality == AO_HIGH ? "high" : s.ao_quality == AO_OFF ? "off" : "switch");
    fprintf(f, "resolution = %s\n", s.res_auto ? "auto" : res_name(s.res_mode));
    fprintf(f, "dynamic_resolution = %d\n", s.dyn_res);
    fprintf(f, "dynamic_min = %d\n", s.dyn_min);
    fprintf(f, "fps_target = %s\n", s.fps_target == FPS_TARGET_30 ? "30" : "60");
    fprintf(f, "touch_controls = %s\n", s.touch_mode == 1 ? "always" : s.touch_mode == 2 ? "off" : "auto");
    fprintf(f, "touch_opacity = %.2f\n", s.touch_opacity);
    fprintf(f, "touch_stick_fixed = %d\ntouch_hide_xy_hud = %d\ntouch_edit_button = %d\n", s.touch_stick_fixed,
            s.touch_hide_xy_hud, s.touch_edit_button);
    fprintf(f, "touch_size = %.2f\n", s.touch_size);
    fprintf(f, "touch_dpad = %d\n", s.touch_dpad);
    {
        for (int i = 0; i < TOUCH_NCTL; i++)
            if (s.touch_moved[i] || s.touch_hidden[i] || (s.touch_scale[i] > 0.1f && fabsf(s.touch_scale[i] - 1) > 0.01f))
                fprintf(f, "touch_ctl_%s = %.4f, %.4f, %.2f, %d\n", touch_control_name(i), s.touch_moved[i] ? s.touch_pos[i][0] : -1,
                        s.touch_moved[i] ? s.touch_pos[i][1] : -1, s.touch_scale[i] > 0.1f ? s.touch_scale[i] : 1,
                        s.touch_hidden[i]);
    }
    fprintf(f, "rumble = %d\n", s.rumble);
    fprintf(f, "rumble_strength = %d\n", s.rumble_strength);
    fprintf(f, "controller_light = %d\n", s.controller_light);
    fprintf(f, "background_input = %d\n", s.bg_input);
    fprintf(f, "motion_controls = %d\n", s.motion);
    fprintf(f, "pause_unfocused = %d\nremember_window = %d\n", s.pause_unfocused, s.remember_window);
    fprintf(f, "mute_unfocused = %d\n", s.mute_unfocused);
    fprintf(f, "frame_rate = %d\n", s.frame_rate);
    fprintf(f, "recording_size = %d\nrecording_codec = %d\nrecording_encoder = %d\nrecording_rate_control = %d\n",
            s.rec_size, s.rec_codec, s.rec_encoder, s.rec_rc);
    fprintf(f, "recording_cq = %d\nrecording_mbps = %d\nrecording_preset = %d\nrecording_format = %d\n", s.rec_cq,
            s.rec_mbps, s.rec_preset, s.rec_format);
    fprintf(f, "recording_audio = %d\nrecording_audio_codec = %d\nrecording_audio_kbps = %d\nrecording_audio_rate = %d\n",
            s.rec_audio, s.rec_acodec, s.rec_akbps, s.rec_arate);
    fprintf(f, "recording_folder = %s\nrecording_name = %s\nrecording_split_minutes = %d\nrecording_split_mb = %d\n",
            s.rec_dir, s.rec_name, s.rec_split_min, s.rec_split_mb);
    fprintf(f, "recording_stop_after_minutes = %d\nrecording_hdr = %d\n", s.rec_limit_min, s.rec_hdr);
    fprintf(f, "vsync = %d\ndisplay = %d\nanisotropic = %d\n", s.vsync, s.display,
            s.aniso > 0 ? 1 << s.aniso : 0);
    if (s.window_w > 0 && s.window_h > 0)
        fprintf(f, "window_size = %dx%d\n", s.window_w, s.window_h);
    fprintf(f, "prompts = %s\n", k_prompt_names[s.prompts > 0 && s.prompts < N_PROMPTS ? s.prompts : 0]);
    fprintf(f, "face_buttons_by_label = %d\n", s.face_by_label);
    fprintf(f, "language = %s\n", g_language_codes[s.language > LANG_AUTO && s.language < N_LANGUAGES
                                                     ? s.language : LANG_AUTO]);
    fprintf(f, "aspect_asked = %d\n", s.aspect_asked);
    fprintf(f, "menu_tip_seen = %d\n", s.menu_tip_seen);
    fprintf(f, "onedrive_kept = %d\n", s.onedrive_kept);
    fprintf(f, "screen_filter = %s\n", k_screen_filter_keys[s.screen_filter]);
    fprintf(f, "brightness = %d\n", s.brightness);
    fprintf(f, "hdr = %d\nhdr_peak = %d\nhdr_paper_white = %d\n", s.hdr, s.hdr_peak, s.hdr_paper_white);
    fprintf(f, "cheat_invincible = %d\ncheat_lives = %d\ncheat_coins = %d\n", s.cheat_invincible,
            s.cheat_lives, s.cheat_coins);
    fprintf(f, "cheat_items = %d\ncheat_crash_guard = %d\ncheat_diddy = %d\ncheat_extras = %d\ncheat_levels = %d\n"
               "cheat_rambi = %d\ncheat_speed = %d\n",
            s.cheat_items, s.cheat_crash_guard, s.cheat_diddy, s.cheat_extras,
            s.cheat_levels, s.cheat_rambi, s.cheat_speed);
    bind_settings_save(f);
#if PLAT_TOUCH
    if (fclose(f) != 0 || rename(tmp, SETTINGS_FILE) != 0) LOG("[settings] cannot write %s\n", SETTINGS_FILE);
    atomic_flag_clear(&lock);
#else
    fclose(f);
#endif
}
