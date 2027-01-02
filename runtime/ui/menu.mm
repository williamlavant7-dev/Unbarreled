// In-game overlay menu built with Dear ImGui (Metal renderer on macOS, Vulkan elsewhere; input fed from SDL events).
//
// Threads: SDL events arrive on the main thread and are queued; the menu is laid out and drawn on the
// render thread inside backend_present, after the game image, into the same drawable.
#ifdef __APPLE__
#import <Metal/Metal.h>
#endif
#include <SDL3/SDL.h>
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <atomic>
#include <string>
#include <vector>

#include "imgui.h"
#include "i18n.h"
#include "live_preview.h"
#include "folder_url.h"
#include "option_rows.h"
#include "imgui_internal.h"  // (NavCursorVisible)
#include "osk.h"
#include "pad_nav.h"
#include "plastic.h"
#include "add_update.h"
#include "mobile/touch_ui.h"
#ifdef __APPLE__
#include "imgui_impl_metal.h"
#else
#include "imgui_impl_vulkan.h"
extern "C" bool vk_imgui_backend_init(void);  // runtime/nvn/vulkan/imgui_glue.cpp
extern "C" void vk_imgui_fonts_rebuild(void);
// runtime/nvn/vulkan/device.c: the command buffer ImGui records into (a secondary one the recorder thread executes in
// the window image's commands, or that buffer itself after the recorder caught up), then handed back
extern "C" void *vk_overlay_begin(void *window_cmd);
extern "C" void vk_overlay_end(void *window_cmd, void *cmd);
extern "C" VkImageView g_vk_scene_view;  // (runtime/nvn/vulkan/exec.c: the game image drawn this frame)
extern "C" float g_vk_scene_uv[4];
#endif

extern "C" {
#include "../hle.h"
#include "../hle/netplay.h"
#include "../settings.h"
#include "../record.h"
#include "../nvn/output_scale.h"
#include "../nvn/hud_stats.h"
#include "../menu_sfx.h"
#include "menu.h"
void input_reset(void);
extern "C" int game_in_play(void);  // hle/game_state.c
void input_apply_background(void);  // hle/input.c (the General tab's Allow background inputs)
SDL_Window *ui_window(void);  // nvn/vulkan/device.c (the folder window's parent: Add game update)
void controls_tab_draw(float scale);  // controls_ui.mm
extern "C" bool cheats_draw(float scale, bool in_game);  // cheats.mm
#ifndef __APPLE__
extern "C" int vk_hdr_status(void);  // nvn/vulkan/device.c (the Video tab's HDR rows)
extern "C" void vk_hdr_display_levels(int *paper, int *peak);
#endif
extern "C" bool renderer_program_store(void);  // nvn/shader_prep.h
void touch_tab_draw(float scale);     // controls_ui.mm (touch screens)
bool controls_ui_took_back(void);
#include "../input_bind.h"
#include "../paths.h"
#include "../platform.h"
#if PLAT_TOUCH
#include "mobile/touch_safe.h"
#endif
}
#include "input_display.h"

// ------------------------------------------------------------------ state shared with the main thread
static std::atomic<bool> g_open{false};
static std::atomic<bool> g_text_busy{false};  // a text field / the on-screen keyboard has the keys (render thread: ui_text_busy)
static std::atomic<bool> g_text_typed{false};  // an ImGui text field has the focus: the system keyboard follows (phones)
static std::atomic<bool> g_want_fullscreen_apply{false};
static std::atomic<bool> g_want_display_apply{false};  // (the Display row: the window moves on the window thread)
// The screens, for the Display row (the window thread fills it: menu_apply_window_requests)
static char g_display_names[8][64];
static std::atomic<int> g_display_count{0};

struct QEvent {
    enum { KEY, ANALOG, MOUSE_POS, MOUSE_BUTTON, WHEEL, FINGER, TEXT, RELEASE_ALL } kind;
    SDL_Event finger;  // (FINGER: the event itself - touch_ui.h runs on the render thread)
    ImGuiKey key;
    bool down;
    float value, x, y;
    int button;
    char text[32];
};
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static std::vector<QEvent> q_events;
static float g_pixel_density = 1;
static int g_win_px_w = 1, g_win_px_h = 1;  // (touch positions come normalized)
static std::atomic<int> g_safe_l{0}, g_safe_t{0}, g_safe_r{0}, g_safe_b{0};  // insets, pixels (phones: notch, home bar)
#if PLAT_TOUCH
// (runtime/hle/hud_corners.c) the side insets as a share of the window's width
extern "C" void menu_safe_insets(float *l, float *r) {
    float w = ImGui::GetCurrentContext() ? ImGui::GetIO().DisplaySize.x : 0;
    *l = w > 0 ? g_safe_l.load() / w : 0, *r = w > 0 ? g_safe_r.load() / w : 0;
}
static std::atomic<int> g_cushion_l{0}, g_cushion_r{0};  // (the same, on the camera cutout's side only: the menu pages)
#endif
static std::atomic<bool> g_ime_send{false};  // the text field being typed in: its frame, points, to give SDL (phones)
static SDL_Rect g_ime_rect;
// Phones: the menu a third larger than on a 1080-line monitor (a 6.5" screen held at arm's length: rows to touch);
// a tablet's screen is a monitor's size at arm's length: the monitor's scale
static const float kUi = PLAT_TOUCH && !plat_touch_tablet() ? 1.35f : 1.0f;

static void push(const QEvent &e) {
    pthread_mutex_lock(&q_lock);
    q_events.push_back(e);
    pthread_mutex_unlock(&q_lock);
}

bool menu_is_open(void) { return g_open.load(); }
static void set_open(bool open);
extern "C" void rt_request_reboot(int kind);  // runtime/main.c (rt.h's RT_REBOOT_GAME / RT_REBOOT_TITLE)
// A restart from the menu. Online, the game leaves the session first (the friend is told): restarted alone, the friend's
// game would wait for it.
static void game_restart(int kind) {
    if (net_menu_locked()) net_leave();
    rt_request_reboot(kind);
}
extern "C" int rt_frame_hz(void);             // runtime/hle/vi.c (the rate the game booted with)
static bool g_tabs_in_game;  // (tabs_body's in_game: the pages drawn are the in-game menu's)
// The menu in game: a bar drops down from the top over the game, its entries in a row (the one the cursor is on lit),
// a close X at its right end; each entry opens its page in a window under it. The start screen's Settings is
// launcher.mm's.
// (LAS's Cosmetics, Randomizer, Warp, Save Editor and Cheats entries went with its features)
enum { BAR_SETTINGS, BAR_RESET, BAR_QUIT, BAR_CLOSE, BAR_N };
static std::atomic<int> g_page{-1};  // the entry whose page is open (-1: the bar alone)
static int g_bar_cur;  // the bar's cursor (render thread)
static void page_open(int page);
extern "C" void menu_toggle(void) { set_open(!g_open.load()); }  // (the touch controls' menu button)
static int g_tab = -1000, g_tab_request = -2;  // (-2: no request; -1 is the Prelaunch tab; -1000: the first tab)
static int g_ask = -1;  // the bar's Reset or Quit asked (render thread): ask_popup
static int g_shown_tab = -1000;  // the page drawn last (its id)
extern "C" void menu_test_open(void) {
    set_open(true);
    // (test) LARECOMP_MENU_BAR=<entry>: the bar alone, its cursor on that entry. Otherwise a page, as before the bar:
    // LARECOMP_MENU_TAB=9 Quit, 10 Reset, any other a Settings tab
    if (getenv("LARECOMP_MENU_NOTICE")) menu_save_failed(getenv("LARECOMP_SAVE_DIR"));  // (test: the failed-save notice)
    if (getenv("LARECOMP_MENU_BAR")) { g_bar_cur = atoi(getenv("LARECOMP_MENU_BAR")) % BAR_N; return; }
    int t = getenv("LARECOMP_MENU_TAB") ? atoi(getenv("LARECOMP_MENU_TAB")) : -1;
    int page = t == 9 ? BAR_QUIT : t == 10 ? BAR_RESET : BAR_SETTINGS;
    page_open(page);
    if (t >= 0 && page == BAR_SETTINGS) { extern int g_tab_request_ext; g_tab_request_ext = t; }
    // (test) LARECOMP_PREVIEW=<row label>: that row's live preview opens straight away (its page: LARECOMP_MENU_TAB)
    if (const char *row = getenv("LARECOMP_PREVIEW")) {
        if (t >= 0) g_tab = g_shown_tab = t;
        preview_open(row, -1);
    }
}

void menu_tabs_focus(bool first_tab);
#if PLAT_TOUCH
extern "C" void touch_reset(void);  // mobile/touch_controls.mm (on-screen controls)
extern "C" bool touch_visible(void);
extern "C" bool touch_title_box(void);
extern "C" void touch_draw(ImDrawList *dl, float w, float h, ImFont *font, ImFont *menu_font);
extern "C" void touch_preview_play(bool on);
extern "C" bool touch_preview_event(const SDL_Event *e);
#else
static void touch_preview_play(bool) {}
static void touch_reset(void) {}
static bool touch_visible(void) { return false; }
static bool touch_title_box(void) { return false; }
static void touch_draw(ImDrawList *, float, float, ImFont *, ImFont *) {}
#endif
static void set_open(bool open) {
    if (open == g_open.load()) return;
    g_page = -1;  // (the bar alone first)
    g_open.store(open);
    menu_sfx_play(open ? MENU_SFX_OPEN : MENU_SFX_CLOSE);
    input_reset();  // nothing held while the menu had focus leaks into the game
    touch_reset();  // (nor touches: the menu takes them, their lifts included)
    bind_capture_cancel();
    // nor the other way round: the releases of what was held when it closed never reach the menu (it isn't capturing
    // then), so it starts with nothing held - else the cursor kept scrolling, or a press went missing, on the next open
    { QEvent q = {}; q.kind = QEvent::RELEASE_ALL; push(q); }
    if (!open) { settings_save(); osk_cancel(); g_text_busy = false; preview_reset(); }
}

static void page_open(int page) {
    g_bar_cur = page;
    if (page == BAR_SETTINGS) {
        static bool opened;  // the controller's cursor: the first tab (Controls) the first time this session, later the
        menu_tabs_focus(!opened);  // selected one
        opened = true;
    } else menu_tabs_focus(false);  // (a page alone: the first Down goes to its first row)
    if (page == BAR_RESET || page == BAR_QUIT) { g_ask = page; return; }  // (a question over the bar: ask_popup)
    g_page = page;
}

static ImGuiKey key_from_scancode(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_UP: return ImGuiKey_UpArrow;
    case SDL_SCANCODE_DOWN: return ImGuiKey_DownArrow;
    case SDL_SCANCODE_LEFT: return ImGuiKey_LeftArrow;
    case SDL_SCANCODE_RIGHT: return ImGuiKey_RightArrow;
    case SDL_SCANCODE_RETURN: return ImGuiKey_Enter;
    case SDL_SCANCODE_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDL_SCANCODE_SPACE: return ImGuiKey_Space;
    case SDL_SCANCODE_TAB: return ImGuiKey_Tab;
    case SDL_SCANCODE_BACKSPACE: return ImGuiKey_Backspace;
    case SDL_SCANCODE_DELETE: return ImGuiKey_Delete;
    case SDL_SCANCODE_HOME: return ImGuiKey_Home;
    case SDL_SCANCODE_END: return ImGuiKey_End;
    case SDL_SCANCODE_PAGEUP: return ImGuiKey_PageUp;
    case SDL_SCANCODE_PAGEDOWN: return ImGuiKey_PageDown;
    case SDL_SCANCODE_LSHIFT: return ImGuiKey_LeftShift;
    case SDL_SCANCODE_RSHIFT: return ImGuiKey_RightShift;
    case SDL_SCANCODE_LCTRL: return ImGuiKey_LeftCtrl;
    case SDL_SCANCODE_RCTRL: return ImGuiKey_RightCtrl;
    case SDL_SCANCODE_LGUI: return ImGuiKey_LeftSuper;
    case SDL_SCANCODE_RGUI: return ImGuiKey_RightSuper;
    case SDL_SCANCODE_A: return ImGuiKey_A;
    case SDL_SCANCODE_C: return ImGuiKey_C;
    case SDL_SCANCODE_V: return ImGuiKey_V;
    case SDL_SCANCODE_X: return ImGuiKey_X;
    case SDL_SCANCODE_Z: return ImGuiKey_Z;
    case SDL_SCANCODE_Q: return ImGuiKey_Q;  // previous tab
    case SDL_SCANCODE_E: return ImGuiKey_E;  // next tab
    default: return ImGuiKey_None;
    }
}


// ---- software keyboard (runtime/hle/swkbd.c: the game's name entry etc.) --------------------------------------
// The game thread waits in menu_keyboard_run (re-presenting the last frame); this dialog takes the text: typed
// directly when the player last used a keyboard, an on-screen keyboard (d-pad + confirm, back deletes, Start / + OK; buttons as in pad_nav.h) when
// they last used a controller.
static std::atomic<int> g_kbd{0};  // 1 open, 2 confirmed, 3 cancelled
static std::atomic<bool> g_last_pad{false};
static char g_kbd_text[96];
static int g_kbd_max = 8;
static bool capturing() { return g_open.load() || g_kbd.load() == 1; }
// The game's name limit counts characters as the console's keyboard does, in UTF-16 units (a character past U+FFFF
// takes two); the text is UTF-8. Cuts s after max_units of them, only between characters (a character left incomplete
// - a cut inside it, or bytes that are no character - goes too, with the rest), and returns how many units are left.
static int kbd_cut(char *s, int max_units) {
    int units = 0;
    for (unsigned char *p = (unsigned char *)s; *p;) {
        int n = *p < 0x80 ? 1 : *p >= 0xc2 && *p <= 0xdf ? 2 : *p >= 0xe0 && *p <= 0xef ? 3 : *p >= 0xf0 && *p <= 0xf4 ? 4 : 0;
        int i = 1;
        while (i < n && (p[i] & 0xc0) == 0x80) i++;
        if (i == n && n > 2 && ((*p == 0xe0 && p[1] < 0xa0) || (*p == 0xed && p[1] > 0x9f) || (*p == 0xf0 && p[1] < 0x90) ||
                                (*p == 0xf4 && p[1] > 0x8f)))
            n = 0;  // (overlong, a surrogate or past U+10FFFF: the game's UTF-8 conversion refuses those too)
        int u = n == 4 ? 2 : 1;
        if (!n || i < n || units + u > max_units) { *p = 0; break; }
        units += u, p += n;
    }
    return units;
}
// The game gets no input while this is true (runtime/hle/input.c): menu or name entry up.
extern "C" bool menu_input_captured(void) { return capturing(); }

bool menu_handle_event(const SDL_Event *e) {
    static uint32_t pad_held;  // (controller buttons down, by bit: the menu's two-button shortcuts)
    if (g_open.load() && bind_capture_event(e)) return true;  // Controls tab waiting for a new binding: it takes the press
    if (e->type == SDL_EVENT_KEY_DOWN) g_last_pad = false;
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) g_last_pad = true;
    if (PLAT_TOUCH) {  // (osk.mm: a finger or a controller types - the device used last)
        if (e->type == SDL_EVENT_FINGER_DOWN) g_last_pad = false, ui_typing_pad(false);
        if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) ui_typing_pad(true);
        if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && abs(e->gaxis.value) > 12000) g_last_pad = true, ui_typing_pad(true);
    }
    if (g_kbd.load() == 1 && e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {  // Enter confirms, Esc cancels
        if (e->key.scancode == SDL_SCANCODE_RETURN || e->key.scancode == SDL_SCANCODE_KP_ENTER) { g_kbd = 2; return true; }
        if (e->key.scancode == SDL_SCANCODE_ESCAPE) { g_kbd = 3; return true; }
    }
    if (g_kbd.load() == 1 && e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e->gbutton.button == SDL_GAMEPAD_BUTTON_START) {
        g_kbd = 2;
        return true;
    }
    // typing (a text field, the on-screen keyboard, the name entry): keys are text, not menu shortcuts
    bool typing = g_kbd.load() == 1 || (g_open.load() && g_text_busy.load());
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        if (!e->key.repeat && (e->key.scancode == SDL_SCANCODE_F1 ||
                               (e->key.scancode == SDL_SCANCODE_ESCAPE && !g_open.load()))) {
            if (!typing) set_open(!g_open.load());  // (Esc with the menu open goes to ImGui below: it cancels a field)
            return true;
        }
        if (!e->key.repeat && (e->key.scancode == SDL_SCANCODE_F11 ||
                               (e->key.scancode == SDL_SCANCODE_RETURN && (e->key.mod & (SDL_KMOD_ALT | SDL_KMOD_GUI))) ||
                               (e->key.scancode == SDL_SCANCODE_F && (e->key.mod & SDL_KMOD_GUI) && (e->key.mod & SDL_KMOD_CTRL)))) {
            g_settings.fullscreen = !g_settings.fullscreen;
            g_want_fullscreen_apply.store(true);
            settings_save();
            return true;
        }
        /* fallthrough */
    case SDL_EVENT_KEY_UP: {
        if (!capturing()) return false;
        bool down = e->type == SDL_EVENT_KEY_DOWN;
        if (down && e->key.scancode == SDL_SCANCODE_ESCAPE) {  // Esc: back out of popups, else close
            QEvent q = {};
            q.kind = QEvent::KEY; q.key = ImGuiKey_Escape; q.down = true; push(q);
            q.down = false; push(q);
            return true;
        }
        ImGuiKey k = key_from_scancode(e->key.scancode);
        if (k != ImGuiKey_None) { QEvent q = {}; q.kind = QEvent::KEY; q.key = k; q.down = down; push(q); }
        return true;
    }
    case SDL_EVENT_TEXT_INPUT:
        if (!capturing()) return false;
        { QEvent q = {}; q.kind = QEvent::TEXT; strlcpy(q.text, e->text.text, sizeof q.text); push(q); }
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        bool down = e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (e->gbutton.button < 32) pad_held = down ? pad_held | 1u << e->gbutton.button : pad_held & ~(1u << e->gbutton.button);
        // the player's shortcuts (Controls > Configure inputs > Open menu; Home and Back + Start by default). A Home
        // that isn't one goes on below, not taken (#591: it opens Steam's and other launchers' overlays).
        if (down && !typing && bind_menu_pressed(e->gbutton.button, pad_held)) {
            set_open(!g_open.load());
            return true;
        }
        if (!capturing()) return false;
        ImGuiKey k = ui_pad_key(e->gbutton.which, e->gbutton.button, down);  // (confirm / back: pad_nav.h)
        if (k != ImGuiKey_None) { QEvent q = {}; q.kind = QEvent::KEY; q.key = k; q.down = down; push(q); }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        if (!capturing()) return false;
        float v = e->gaxis.value / 32767.0f;
        QEvent q = {};
        q.kind = QEvent::ANALOG;
        switch (e->gaxis.axis) {
        case SDL_GAMEPAD_AXIS_LEFTX:
            q.key = ImGuiKey_GamepadLStickLeft; q.value = v < -0.3f ? -v : 0; push(q);
            q.key = ImGuiKey_GamepadLStickRight; q.value = v > 0.3f ? v : 0; push(q);
            break;
        case SDL_GAMEPAD_AXIS_LEFTY:
            q.key = ImGuiKey_GamepadLStickUp; q.value = v < -0.3f ? -v : 0; push(q);
            q.key = ImGuiKey_GamepadLStickDown; q.value = v > 0.3f ? v : 0; push(q);
            break;
        case SDL_GAMEPAD_AXIS_RIGHTY:  // (scrolls a right column of plain text: option_rows.mm)
            q.key = ImGuiKey_GamepadRStickUp; q.value = v < 0 ? -v : 0; push(q);
            q.key = ImGuiKey_GamepadRStickDown; q.value = v > 0 ? v : 0; push(q);
            break;
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: q.key = ImGuiKey_GamepadL2; q.value = v; push(q); break;
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: q.key = ImGuiKey_GamepadR2; q.value = v; push(q); break;
        default: break;
        }
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION:
        if (!capturing()) return false;
        if (PLAT_TOUCH && e->motion.which == SDL_TOUCH_MOUSEID) return true;  // (the finger itself: FINGER below)
        { QEvent q = {}; q.kind = QEvent::MOUSE_POS; q.x = e->motion.x * g_pixel_density; q.y = e->motion.y * g_pixel_density; push(q); }
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        if (!capturing()) return false;
        if (PLAT_TOUCH && e->button.which == SDL_TOUCH_MOUSEID) return true;
        {
            QEvent q = {};
            q.kind = QEvent::MOUSE_BUTTON;
            q.button = e->button.button == SDL_BUTTON_LEFT ? 0 : e->button.button == SDL_BUTTON_RIGHT ? 1 : 2;
            q.down = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            push(q);
        }
        return true;
    case SDL_EVENT_MOUSE_WHEEL:
        if (!capturing()) return false;
        if (PLAT_TOUCH && e->wheel.which == SDL_TOUCH_MOUSEID) return true;
        { QEvent q = {}; q.kind = QEvent::WHEEL; q.x = e->wheel.x; q.y = e->wheel.y; push(q); }
        return true;
#if PLAT_TOUCH
    case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_MOTION: case SDL_EVENT_FINGER_CANCELED:
        if (!capturing()) return false;
        if (touch_preview_event(e)) return true;  // (the Touch tab's preview: its stick / D-pad takes the thumb)
        {   // touch screens (touch_ui.h, on the render thread: drain_events)
            QEvent q = {};
            q.kind = QEvent::FINGER, q.finger = *e;
            push(q);
        }
        return true;
#endif
    default:
        return false;
    }
}

// Remember window size (Video tab): the window opens at the size it had when Unbarreled last quit. The size is taken
// at exit (every quit ends in exit()), not in fullscreen or maximized - those keep the last plain window's size.
static SDL_Window *g_remember_win;
static void remember_at_exit(void) {
    if (!g_settings.remember_window || !g_remember_win) return;
    SDL_WindowFlags fl = SDL_GetWindowFlags(g_remember_win);
    int w, h;
    if ((fl & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) || !SDL_GetWindowSize(g_remember_win, &w, &h))
        return;
    if (w == g_settings.window_w && h == g_settings.window_h) return;
    g_settings.window_w = w, g_settings.window_h = h;
    settings_save();
}
extern "C" void rt_window_size(int *w, int *h) {  // before the window is made: the remembered size, if it's on
    if (g_settings.remember_window && g_settings.window_w >= 320 && g_settings.window_h >= 180)
        *w = g_settings.window_w, *h = g_settings.window_h;
}
extern "C" void rt_window_remember(void *w) {
    if (!g_remember_win) atexit(remember_at_exit);
    g_remember_win = (SDL_Window *)w;
}
// The game starting again as a new process (main.c relaunch). leaving: the size is taken now and the window hidden,
// and this process's exit (after the new one's) leaves the settings file alone - the new process has written its own.
// Back (the new process didn't start): the window shows again.
extern "C" void menu_relaunch_window(bool leaving) {
    static SDL_Window *kept;
    if (leaving) {
        remember_at_exit();
        kept = g_remember_win, g_remember_win = NULL;
        if (SDL_Window *w = ui_window()) SDL_HideWindow(w);
    } else {
        g_remember_win = kept;
        if (SDL_Window *w = ui_window()) SDL_ShowWindow(w);
    }
}

extern "C" uint32_t g_window_resize_request;  // (test scripts: runtime/hle/input.c "resize")
extern "C" uint64_t g_window_move_request;    // ("move")
void menu_apply_window_requests(void *win) {
    SDL_Window *w = (SDL_Window *)win;
    g_pixel_density = SDL_GetWindowPixelDensity(w);
    SDL_GetWindowSizeInPixels(w, &g_win_px_w, &g_win_px_h);
#if PLAT_TOUCH
    // phones: text input shows the system keyboard - only while an ImGui text field has the focus (not the on-screen
    // keys or the system prompt), not the whole time the menu is open
    bool want_text = capturing() && g_text_typed.load();
    if (g_ime_send.exchange(false)) SDL_SetTextInputArea(w, &g_ime_rect, 0);  // (SDL slides the view up off the keyboard)
    {   // the safe area (points -> pixels): the menu keeps out of the notch and the home indicator. Held while the
        // system keyboard is up: SDL slides the view up to keep the text field (ImGui's IME rect) above the keyboard,
        // which takes the view's bottom off the home indicator - a new safe area, which would move the field, and SDL
        // would slide again: the screen shook back and forth between the two.
        SDL_Rect sa;
        int ww, wh;
        bool kbd = want_text || SDL_TextInputActive(w) || SDL_ScreenKeyboardShown(w);
        if (!kbd && SDL_GetWindowSafeArea(w, &sa) && SDL_GetWindowSize(w, &ww, &wh) && ww > 0 && wh > 0) {
            g_safe_l = (int)(sa.x * g_pixel_density), g_safe_t = (int)(sa.y * g_pixel_density);
            g_safe_r = (int)((ww - sa.x - sa.w) * g_pixel_density), g_safe_b = (int)((wh - sa.y - sa.h) * g_pixel_density);
            float cl = g_safe_l, cr = g_safe_r;
            touch_cushion(&cl, &cr, w);
            g_cushion_l = (int)cl, g_cushion_r = (int)cr;
        }
    }
#else
    bool want_text = capturing();
#endif
    static bool text_input;
    if (want_text != text_input) {
        if (want_text) SDL_StartTextInput(w);
        else SDL_StopTextInput(w);
        text_input = want_text;
    }
    static bool first = true;
#if !PLAT_TOUCH
    {   // the screens (Display row): listed again every 2 s, a screen can be plugged in while the game runs
        static uint64_t listed;
        uint64_t now = SDL_GetTicks();
        if (first || now - listed > 2000) {
            listed = now;
            int n = 0;
            SDL_DisplayID *ids = SDL_GetDisplays(&n);
            if (n > 8) n = 8;
            for (int i = 0; i < n; i++) {
                const char *name = SDL_GetDisplayName(ids[i]);
                snprintf(g_display_names[i], sizeof g_display_names[i], "%d: %s", i + 1, name && *name ? name : "Screen");
            }
            g_display_count.store(ids ? n : 0);
            SDL_free(ids);
        }
        // Display (Video tab): the window opens on that screen and goes there when it's changed. Fullscreen fills the
        // screen the window is on, so it's left and put back around the move.
        if ((first && g_settings.display > 0) || g_want_display_apply.exchange(false)) {
            int n = 0;
            SDL_DisplayID *ids = SDL_GetDisplays(&n);
            SDL_DisplayID to = ids && n ? (g_settings.display > 0 && g_settings.display <= n ? ids[g_settings.display - 1]
                                                                                             : SDL_GetPrimaryDisplay())
                                        : 0;
            SDL_free(ids);
            if (to && SDL_GetDisplayForWindow(w) != to) {
                bool fs = (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN) != 0;
                if (fs) SDL_SetWindowFullscreen(w, false);
                SDL_SetWindowPosition(w, SDL_WINDOWPOS_CENTERED_DISPLAY(to), SDL_WINDOWPOS_CENTERED_DISPLAY(to));
                SDL_SyncWindow(w);
                LOG("[ui] window moved to display %d (%s): now on %s\n", g_settings.display, SDL_GetDisplayName(to),
                    SDL_GetDisplayName(SDL_GetDisplayForWindow(w)));
                if (fs) SDL_SetWindowFullscreen(w, true);
            }
        }
    }
#endif
    if (first || g_want_fullscreen_apply.exchange(false)) {
        first = false;
#ifdef __ANDROID__
        SDL_SetWindowFullscreen(w, true);  // (always: there is no window to go back to)
#else
        SDL_SetWindowFullscreen(w, g_settings.fullscreen);
#endif
    }
    if (uint32_t r = __atomic_exchange_n(&g_window_resize_request, 0u, __ATOMIC_RELAXED))
        SDL_SetWindowSize(w, (int)(r >> 16), (int)(r & 0xffff));
    if (uint64_t m = __atomic_exchange_n(&g_window_move_request, 0ull, __ATOMIC_RELAXED))
        SDL_SetWindowPosition(w, (int)((m >> 16) & 0xffff) - 32768, (int)(m & 0xffff) - 32768);
}

// ------------------------------------------------------------------ render thread
static bool g_inited;
#ifdef __APPLE__
static id<MTLTexture> g_scene;  // (menu_set_scene: this frame's game image, for the glare guard)
static float g_scene_uv[4];
void menu_set_scene(id<MTLTexture> tex, const float uv[4]) {
    g_scene = tex;
    memcpy(g_scene_uv, uv, sizeof g_scene_uv);
}
#endif
static ImGuiContext *g_ctx;  // ours: the start screen (back to it after a reboot) has its own context
static ImFont *g_font, *g_font_big;
static ImFont *g_menu_font, *g_menu_font_big;  // the menu window (Segoe UI Semibold); everything else keeps g_font
static int g_focus_tab = -99;  // put the nav cursor on this tab next frame (-100: the selected one; -99: none)
static int g_focus_frames;

// The start screen's Settings opening: the controller's cursor starts on the first tab the first time in a session,
// later on the tab that's selected
static bool g_page_fresh_seen;  // (focus_check: the menu opened)
static bool g_page_fresh;  // the page shown hasn't been entered yet: the first Down goes to its first enabled row
static bool g_page_focus_next;  // (that page has no option rows: its first control takes the cursor next frame)
void menu_tabs_focus(bool first_tab) {
    g_focus_tab = first_tab ? -1 : -100, g_focus_frames = 0, g_page_fresh = g_page_fresh_seen = true;
}
int g_tab_request_ext = -1;

static void style_init(void) {
    ImGuiStyle &s = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    s.WindowRounding = 14; s.FrameRounding = 8; s.GrabRounding = 8; s.TabRounding = 8; s.ChildRounding = 10;
    s.WindowPadding = ImVec2(46, 40); s.FramePadding = ImVec2(14, 8); s.ItemSpacing = ImVec2(14, 12);
    s.WindowBorderSize = 0; s.ScrollbarSize = 18;
    ImVec4 *c = s.Colors;
    ImVec4 gold(0.93f, 0.76f, 0.33f, 1), gold_dim(0.62f, 0.49f, 0.20f, 1), green(0.15f, 0.36f, 0.25f, 1);
    c[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.09f, 0.08f, 0.94f);
    c[ImGuiCol_ChildBg] = ImVec4(0.09f, 0.13f, 0.11f, 0.85f);
    c[ImGuiCol_PopupBg] = ImVec4(0.07f, 0.10f, 0.09f, 0.98f);
    c[ImGuiCol_Text] = ImVec4(0.96f, 0.94f, 0.88f, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.62f, 0.64f, 0.58f, 1);
    c[ImGuiCol_FrameBg] = ImVec4(0.13f, 0.19f, 0.16f, 1);
    c[ImGuiCol_FrameBgHovered] = green;
    c[ImGuiCol_FrameBgActive] = ImVec4(0.19f, 0.45f, 0.31f, 1);
    c[ImGuiCol_Button] = ImVec4(0.14f, 0.22f, 0.18f, 1);
    c[ImGuiCol_ButtonHovered] = green;
    c[ImGuiCol_ButtonActive] = ImVec4(0.21f, 0.50f, 0.34f, 1);
    c[ImGuiCol_Header] = green;
    c[ImGuiCol_HeaderHovered] = ImVec4(0.19f, 0.45f, 0.31f, 1);
    c[ImGuiCol_HeaderActive] = ImVec4(0.21f, 0.50f, 0.34f, 1);
    c[ImGuiCol_Tab] = ImVec4(0.12f, 0.18f, 0.15f, 1);
    c[ImGuiCol_TabHovered] = green;
    c[ImGuiCol_TabSelected] = ImVec4(0.21f, 0.44f, 0.31f, 1);
    c[ImGuiCol_TabSelectedOverline] = gold;
    c[ImGuiCol_CheckMark] = gold;
    c[ImGuiCol_SliderGrab] = gold_dim;
    c[ImGuiCol_SliderGrabActive] = gold;
    c[ImGuiCol_NavCursor] = gold;
    c[ImGuiCol_Separator] = ImVec4(0.30f, 0.36f, 0.30f, 1);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_WindowBg];
}

// The menus' colours (plastic.h: the classic look, as Mario Kart World Recomp's and SavageWindRecomp's menus) over
// that, only while a menu is drawn: the overlays over the game (FPS counter, run timer, trackers, cards) keep the
// style above. Window backgrounds are the panel (plastic_widgets); child windows clear.
static void style_menu(ImGuiStyle &s) {
    ImVec4 *c = s.Colors;
    const PlasticTheme &t = plastic_theme();
    ImVec4 clear(0, 0, 0, 0);
    c[ImGuiCol_WindowBg] = t.panel;
    c[ImGuiCol_ChildBg] = clear;
    c[ImGuiCol_PopupBg] = ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.98f);
    c[ImGuiCol_Text] = plastic_col(t.text);
    c[ImGuiCol_TextDisabled] = plastic_col(t.text_dim);
    c[ImGuiCol_Border] = t.frame;
    c[ImGuiCol_FrameBg] = ImVec4(0, 0, 0, 0.30f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0, 0, 0, 0.40f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0, 0, 0, 0.45f);
    c[ImGuiCol_Button] = t.button;
    c[ImGuiCol_ButtonHovered] = t.row_hot;
    c[ImGuiCol_ButtonActive] = t.row_sel;
    c[ImGuiCol_Header] = t.row_mark;
    c[ImGuiCol_HeaderHovered] = t.row_hot;
    c[ImGuiCol_HeaderActive] = t.row_sel;
    c[ImGuiCol_PlotHistogram] = c[ImGuiCol_PlotHistogramHovered] = t.ring_sel;
    c[ImGuiCol_NavCursor] = clear;  // (the rows and tabs draw the cursor themselves; ImGui's buttons: plastic.mm)
    c[ImGuiCol_Separator] = ImVec4(t.ring_sel.x, t.ring_sel.y, t.ring_sel.z, 110 / 255.0f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0.20f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.22f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.32f);
    c[ImGuiCol_ScrollbarGrabActive] = t.ring_sel;
    c[ImGuiCol_TextSelectedBg] = ImVec4(t.row_sel.x, t.row_sel.y, t.row_sel.z, 0.6f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, t.dim);
    s.ScrollbarRounding = 9;
    s.WindowPadding = ImVec2(28, 22);
}


// The menu windows' font file (in game and the start screen's Settings): Segoe UI Semibold on Windows, else a plain
// sans of the system's, else the bundled DejaVu Sans; NULL: none found
const char *menu_font_file(void) {
    static char dejavu[1024];
    const char *bundled = rt_resource("DejaVuSans.ttf", "third_party/fonts/DejaVu/DejaVuSans.ttf", dejavu, sizeof dejavu) ? dejavu : NULL;
    const char *paths[] = {getenv("LARECOMP_MENU_FONT"), "C:/Windows/Fonts/seguisb.ttf", "C:/Windows/Fonts/segoeui.ttf",
                           "/System/Library/Fonts/Avenir Next.ttc", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", bundled};
    for (const char *p : paths) {
        if (!p) continue;
        if (FILE *f = fopen(p, "rb")) { fclose(f); return p; }  // (a missing file is an assertion in ImGui, not a NULL return)
    }
    return NULL;
}

// The fonts, with the glyphs of the menus' language (i18n.h): again when it changes
static void load_fonts(void) {
    ImGuiIO &io = ImGui::GetIO();
    io.Fonts->Clear();
    g_font = g_font_big = g_menu_font = g_menu_font_big = NULL;
    i18n_fonts_stale(io.Fonts);
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    char dejavu[1024];  // none of the system's: the bundled DejaVu Sans (third_party/fonts/DejaVu, in every release)
    const char *bundled = rt_resource("DejaVuSans.ttf", "third_party/fonts/DejaVu/DejaVuSans.ttf", dejavu, sizeof dejavu) ? dejavu : NULL;
    const char *paths[] = {"/System/Library/Fonts/Avenir Next.ttc", "/System/Library/Fonts/Helvetica.ttc",
                           "C:/Windows/Fonts/segoeui.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                           "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", bundled};
    for (const char *p : paths) {
        if (!p) continue;
        if (FILE *f = fopen(p, "rb")) fclose(f);  // a missing file is an assertion in ImGui, not a NULL return
        else continue;
        if (!g_font) g_font = io.Fonts->AddFontFromFileTTF(p, 34, &cfg, i18n_glyph_ranges()), i18n_merge_fonts(io.Fonts, 34);
        if (g_font && !g_font_big) {
            ImFontConfig b = cfg;
            b.FontNo = 0;
            g_font_big = io.Fonts->AddFontFromFileTTF(p, 56, &b, i18n_glyph_ranges());
            i18n_merge_fonts(io.Fonts, 56);
        }
    }
    // the menu window itself: a plain sans at 26 px for 1080 lines (as Mario Kart World Recomp's menu) - Segoe UI
    // Semibold on Windows, else the first of the fonts above; the FPS counter, overlays and on-screen keyboard keep
    // the fonts above
    if (const char *p = menu_font_file()) {
        g_menu_font = io.Fonts->AddFontFromFileTTF(p, 26, &cfg, i18n_glyph_ranges());
        i18n_merge_fonts(io.Fonts, 26);
        g_menu_font_big = io.Fonts->AddFontFromFileTTF(p, 44, &cfg, i18n_glyph_ranges());
        i18n_merge_fonts(io.Fonts, 44);
    }
    if (!g_font) g_font = io.Fonts->AddFontDefault(), i18n_merge_fonts(io.Fonts, 13);
    if (!g_font_big) g_font_big = g_font;
    if (!g_menu_font || !g_menu_font_big) g_menu_font = g_font, g_menu_font_big = g_font_big;
}

#ifdef __APPLE__
static id<MTLDevice> g_dev;  // (the font texture again: load_fonts)
static void init(id<MTLDevice> dev) {
    g_dev = dev;
#else
static void init(void) {
#endif
    IMGUI_CHECKVERSION();
    g_ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.IniFilename = NULL;
    load_fonts();
    style_init();
#ifdef __APPLE__
    ImGui_ImplMetal_Init(dev);
#else
    vk_imgui_backend_init();
#endif
    g_inited = true;
}

static TouchUi g_touch;  // (render thread)
static void drain_events(ImGuiIO &io) {
    pthread_mutex_lock(&q_lock);
    std::vector<QEvent> ev;
    ev.swap(q_events);
    pthread_mutex_unlock(&q_lock);
    // a rebind (Controls tab) takes every release while it waits: the confirm press that started it, a stick let go
    static bool capture_was;
    if (bind_capture_active(NULL, NULL, NULL) != capture_was) capture_was = !capture_was, ui_pad_release_all(io);
    for (const QEvent &q : ev) {
        switch (q.kind) {
        case QEvent::KEY: io.AddKeyEvent(q.key, q.down); break;
        case QEvent::ANALOG: {
            // the left stick only steps the cursor (pressed or not): ImGui also scrolls the window under the cursor by
            // its analog value, so a tilt moved the column and the selection at once (user 2026-11-13). The right
            // stick scrolls (option_rows.mm stick_scroll).
            bool lstick = q.key == ImGuiKey_GamepadLStickUp || q.key == ImGuiKey_GamepadLStickDown ||
                          q.key == ImGuiKey_GamepadLStickLeft || q.key == ImGuiKey_GamepadLStickRight;
            io.AddKeyAnalogEvent(q.key, q.value > 0.1f, lstick ? 0.0f : q.value);
            break;
        }
        case QEvent::MOUSE_POS: io.AddMousePosEvent(q.x, q.y); break;
        case QEvent::MOUSE_BUTTON: io.AddMouseButtonEvent(q.button, q.down); break;
        case QEvent::WHEEL: io.AddMouseWheelEvent(q.x, q.y); break;
        case QEvent::FINGER:
            io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
            g_touch.event(&q.finger, (float)g_win_px_w, (float)g_win_px_h, [&](float x, float y) { io.AddMousePosEvent(x, y); },
                          [&](bool down) { io.AddMouseButtonEvent(0, down); });
            break;
        case QEvent::TEXT: io.AddInputCharactersUTF8(q.text); break;
        case QEvent::RELEASE_ALL: ui_pad_release_all(io); break;
        }
    }
}

extern "C" void renderer_get_scale(float *sx, float *sy);
extern "C" int input_pad_family(void);  // runtime/hle/input.c
extern "C" double output_scale_dynamic_factor(void);
#ifdef __APPLE__
extern "C" double ui_game_fps(void);    // runtime/nvn/metal.m (-1: every frame of the game is shown)
extern "C" double ui_interp_fps(void);  // runtime/nvn/metal.m (-1: frame interpolation off)
#endif

#ifdef __APPLE__
// Metal HUD turned on while its library isn't loaded (the game started with the setting off): it shows only after a
// restart (runtime/main.c metal_hud_relaunch). LARECOMP_MENU_HUD_RESTART=1 (test): the note opens with the Video tab.
static void metal_hud_restart_popup(float scale) {
    static bool test = getenv("LARECOMP_MENU_HUD_RESTART") != NULL;
    if (test) test = false, ImGui::OpenPopup("##hudrestart");
    if (!ImGui::BeginPopupModal("##hudrestart", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
        return;
    ImGui::TextColored(plastic_col(plastic_theme().title), "%s", L("Restart required"));
    ImGui::Spacing();
    ImGui::TextUnformatted(L("The Metal HUD shows after you restart the game."));
    ImGui::Spacing();
    ImGui::Spacing();
    ImGui::SetItemDefaultFocus();
    if (ImGui::Button(L("OK"), ImVec2(220 * scale, 0)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
#endif

static void tab_display(void) {
    float scale = ImGui::GetFontSize() / 34;
    opt_begin("##video", scale);
    opt_section("Display");
    const char *aspects[] = {LN("Unlocked"), LN("Original 16:9")};
    preview_text(LN("Configure the shape of the picture. Unlocked fills the window, Original keeps 16:9."), NULL);
    opt_preview("Aspect ratio", &g_settings.aspect, aspects, 2, ASPECT_UNLOCKED,
               "Unlocked fills the window and shows more of the island on wide screens, up to ultrawide. Original keeps "
               "the game's 16:9 view with bars.");
    bool fs = g_settings.fullscreen;
    if (!PLAT_TOUCH && opt_toggle("Fullscreen", &fs, false, "Fills the screen. You can also press F11, Alt+Enter or Cmd+Ctrl+F.")) {
        g_settings.fullscreen = fs;
        g_want_fullscreen_apply.store(true);
    }
    if (!PLAT_TOUCH) {  // (a phone's window is the screen)
        int n = g_display_count.load();
        if (n > 1) {
            const char *names[9] = {LN("Main screen")};
            for (int i = 0; i < n; i++) names[i + 1] = g_display_names[i];
            int d = g_settings.display <= n ? g_settings.display : 0;
            if (opt_choice("Display", &d, names, n + 1, 0, "The screen the game opens on and goes fullscreen on.")) {
                g_settings.display = d;
                g_want_display_apply.store(true);
            }
        }
    }
    opt_toggle("VSync", &g_settings.vsync, true,
               "Shows each image in step with your display, with no tearing. Off shows images as soon as they're "
               "ready: a little less delay, but lines can tear across the picture.");
    {   // (runtime/hle/vi.c rt_frame_hz: the game's vsync and frame step, the rate it booted with)
        static const char *rates[] = {LN("60 fps"), LN("120 fps")};
        int ri = g_settings.frame_rate == 120 ? 1 : 0;
        if (opt_choice("Frame rate", &ri, rates, 2, 0,
                       "How many frames a second the game runs. 120 is smoother but needs a faster PC. Changes after a "
                       "restart."))
            g_settings.frame_rate = ri ? 120 : 60;
        // in game, another rate than the one running: a button to boot the game again with it, as the Mods page's
        if (g_tabs_in_game && (g_settings.frame_rate == 120 ? 120 : 60) != rt_frame_hz()) {
            opt_button_next();
            if (opt_action("Restart game to apply", "",
                           "The game starts again at this frame rate. Progress since your last save is lost.")) {
                LOG("[menu] frame rate %d chosen: the game boots again\n", g_settings.frame_rate);
                settings_save();
                game_restart(RT_REBOOT_GAME);
                set_open(false);
            }
        }
    }
#ifndef __APPLE__
    if (!PLAT_TOUCH) {  // HDR (runtime/nvn/vulkan/device.c): on or off when the game starts; its brightness live
        int st = vk_hdr_status();
        const char *now = st == 3   ? L("Your graphics driver has no HDR output.")
                          : !g_settings.hdr ? ""
                          : st == 0 ? L("Restart the game to turn it on.")
                          : st == 1 ? L("Your display isn't in HDR mode, so the game shows in SDR. Turn on HDR in "
                                        "Windows display settings.")
                                    : "";
        char d[768];  // (in the menus' language already: the row leaves it as it is)
        snprintf(d, sizeof d, "%s%s%s",
                 L("Brighter highlights on an HDR display: the sun, the sky and fire shine past white."),
                 now[0] ? "\n\n" : "", now);
        opt_toggle("HDR", &g_settings.hdr, false, d);
        bool on = g_settings.hdr;
        // Auto (0, the default): what the display reports, shown beside it while the game is in HDR; one step below
        // each row's lowest number
        int dpaper = 0, dpeak = 0;
        vk_hdr_display_levels(&dpaper, &dpeak);
        char auto_peak[64], auto_paper[64], n[32];
        snprintf(n, sizeof n, L("%d nits"), dpeak);
        snprintf(auto_peak, sizeof auto_peak, dpeak ? "%s (%s)" : "%s", L("Auto"), n);
        snprintf(n, sizeof n, L("%d nits"), dpaper);
        snprintf(auto_paper, sizeof auto_paper, dpaper ? "%s (%s)" : "%s", L("Auto"), n);
        opt_child_begin(on);
        int v = g_settings.hdr_peak ? g_settings.hdr_peak : 350;
        if (!on) opt_disable_next(), opt_needs_next("HDR");
        if (opt_int("Peak brightness", &v, 350, 4000, 50, 350, "%d nits",
                    "The brightest your display can show. Auto uses what your display reports. Highlights are softened "
                    "into it.", auto_peak))
            g_settings.hdr_peak = v == 350 ? 0 : v;
        v = g_settings.hdr_paper_white ? g_settings.hdr_paper_white : 70;
        if (!on) opt_disable_next(), opt_needs_next("HDR");
        if (opt_int("Paper white", &v, 70, 500, 10, 70, "%d nits",
                    "How bright white is: the HUD, the menus and the game up to its usual white. Auto matches your "
                    "desktop's white.", auto_paper))
            g_settings.hdr_paper_white = v == 70 ? 0 : v;
        opt_child_end();
    }
#endif
    {   // the game picture's brightness (screen_filter.h: a gamma curve in the present, our menus left as they are)
        static char pct[11][8];
        static const char *names[11];
        if (!names[0])
            for (int i = 0; i < 11; i++) snprintf(pct[i], sizeof pct[i], "%d%%", 50 + i * 10), names[i] = pct[i];
        int bi = (g_settings.brightness - 50 + 5) / 10;
        bi = bi < 0 ? 0 : bi > 10 ? 10 : bi;
        preview_text(LN("Configure how bright the game's picture is."), NULL);
        if (opt_preview("Brightness", &bi, names, 11, 5,
                        "How bright the game's picture is. Higher lifts dark areas, lower deepens them. Black and "
                        "white stay as they are.", false))
            g_settings.brightness = 50 + bi * 10;
    }
    opt_toggle("Hide HUD", &g_settings.hide_hud, false,
               "Hides the hearts, counters and items in levels. The pause menu still shows.");
    opt_toggle("Blue KONG letters", &g_settings.blue_letters, false, "In Mirror Mode, the KONG letters in levels are blue.");
    {   // on / off, and its corner under it (user 2026-11-12): show_fps is the corner shown (or off), fps_corner the one
        // it comes back to
        static const char *corners[] = {LN("Top left"), LN("Top right"), LN("Bottom left"), LN("Bottom right")};
        bool on = g_settings.show_fps != FPS_OFF;
        if (g_settings.fps_corner <= FPS_OFF || g_settings.fps_corner >= N_FPS_CORNERS) g_settings.fps_corner = FPS_TOP_LEFT;
        if (opt_toggle("Show FPS", &on, false, "Shows the frame rate in a corner of the screen."))
            g_settings.show_fps = on ? g_settings.fps_corner : FPS_OFF;
        opt_child_begin(on);
        if (!on) opt_disable_next(), opt_needs_next("Show FPS");
        int ci = g_settings.fps_corner - FPS_TOP_LEFT;
        if (opt_choice("Position", &ci, corners, 4, 0, "Which corner the frame rate sits in.")) {
            g_settings.fps_corner = FPS_TOP_LEFT + ci;
            if (on) g_settings.show_fps = g_settings.fps_corner;
        }
        if (!on) opt_disable_next(), opt_needs_next("Show FPS");
        opt_toggle("Show advanced information", &g_settings.fps_advanced, false,
                   "Adds a frame time graph, CPU and GPU load, memory, the renderer's work, shader builds and the "
                   "current level. Mostly for testing and bug reports.");
        opt_child_end();
    }
    {   // the input display (runtime/ui/input_display.mm): as Show FPS, on / off and its corner
        static const char *corners[] = {LN("Top left"), LN("Top right"), LN("Bottom left"), LN("Bottom right")};
        bool on = g_settings.input_display != FPS_OFF;
        if (g_settings.input_corner <= FPS_OFF || g_settings.input_corner >= N_FPS_CORNERS) g_settings.input_corner = FPS_BOTTOM_LEFT;
        if (opt_toggle("Input display", &on, false, "Shows the buttons you press in a corner of the screen."))
            g_settings.input_display = on ? g_settings.input_corner : FPS_OFF;
        opt_child_begin(on);
        if (!on) opt_disable_next(), opt_needs_next("Input display");
        int ci = g_settings.input_corner - FPS_TOP_LEFT;
        if (opt_choice("Position", &ci, corners, 4, 2, "Which corner the input display sits in.")) {
            g_settings.input_corner = FPS_TOP_LEFT + ci;
            if (on) g_settings.input_display = g_settings.input_corner;
        }
#if REC_AVAILABLE
        if (!on) opt_disable_next(), opt_needs_next("Input display");
        opt_toggle("Show in recordings", &g_settings.input_display_rec, true, "Videos recorded with F12 show it too.");
#endif
        opt_child_end();
    }
#ifdef __APPLE__
    if (opt_toggle("Metal HUD", &g_settings.metal_hud, false,
                   "Shows Apple's performance overlay with frame rate, GPU time and memory. Turning it on may need a "
                   "restart.") &&
        g_settings.metal_hud && !getenv("MTL_HUD_ENABLED"))
        ImGui::OpenPopup("##hudrestart");
    metal_hud_restart_popup(scale);
#endif
    if (!PLAT_TOUCH)  // (a phone's window is the screen)
        opt_toggle("Remember window size", &g_settings.remember_window, false,
                   "The window opens at the size it was when you quit.");

    opt_section("Rendering");
    // (user 2026-11-12) Resolution first, then Dynamic resolution - its own toggle, Resolution set aside while it's
    // on - with its floor; the Upscaler further down, above Anti-aliasing
    // (an AMD FSR 1 quality mode sets Resolution and Dynamic resolution aside: output_scale.c)
    bool fsr_on = fsr_mode_share(g_settings.fsr_mode) > 0;
    bool dyn = g_settings.dyn_res && !fsr_on;
    // display order -> RES_* (the ini / enum order predates the menu order)
    // (up to 4x: 7680 x 4320, 8K - more only ran out of GPU memory, and sat next to 75% in the list)
    // (Match display in the middle: left from it 75% / 50% / 25%, right 1x-4x; user 2026-10-11)
    // (720p / 1080p / 1440p: that many lines whatever the display, user 2026-11-25; 4K / 6K / 8K are 2x / 3x / 4x the
    //  Switch's 1080p, as before)
    static const char *res[] = {LN("25%"), LN("50%"), LN("75%"), LN("Match display"), LN("720p"), LN("1080p"),
                                LN("1440p"), LN("4K"), LN("6K"), LN("8K")};
    static const int res_mode[] = {RES_Q25, RES_Q50, RES_Q75, RES_MATCH, RES_P720, RES_P1080, RES_P1440, 2, 3, 4};
    enum { RES_MATCH_AT = 3 };
    enum { NRES = sizeof res_mode / sizeof res_mode[0] };
    {
        int ri = RES_MATCH_AT, rdef = RES_MATCH_AT;  // (rdef: the GPU's default)
        for (int i = 0; i < NRES; i++) {
            if (res_mode[i] == g_settings.res_mode || (g_settings.res_mode == 1 && res_mode[i] == RES_P1080)) ri = i;  // (1x: 1080p)
            if (res_mode[i] == g_default_res_mode) rdef = i;
        }
        float sx, sy;
        renderer_get_scale(&sx, &sy);
        char d[1024];  // (in the menus' language already: the row leaves it as it is)
        snprintf(d, sizeof d,
                 L("How sharp the 3D image is. Match display uses your screen's resolution. 720p to 8K render that many "
                   "lines whatever the window's size. 75%%, 50%% and 25%% are for slower machines.\n\n"
                   "Rendering at %.0f x %.0f."),
                 1920.0 * sx, 1080.0 * sy);
        char note[32];  // (the preview's value: "50% (800×450)", its text the user's - 2026-11-03)
        snprintf(note, sizeof note, "%.0f×%.0f", 1920.0 * sx, 1080.0 * sy);
        preview_text(LN("Configure the resolution used for rendering the game. Higher values are more demanding on "
                        "your graphics hardware."), note);
        if (fsr_on) opt_disable_next(), opt_needs_next("AMD FSR 1", "Off");
        else if (dyn) opt_disable_next(), opt_needs_next("Dynamic resolution", "Off");
        if (opt_preview("Resolution", &ri, res, NRES, rdef, d, false))
            g_settings.res_mode = res_mode[ri], g_settings.res_auto = false;
    }
    {
        char now[160] = "", d[640];  // (in the menus' language already: the row leaves it as it is)
        if (dyn)
            snprintf(now, sizeof now, L("Dynamic is at %.0f%% of the display right now."), output_scale_dynamic_factor() * 100);
        snprintf(d, sizeof d, "%s%s%s",
                 L("Raises and lowers the resolution as needed to hold 60 fps, up to your screen's resolution. "
                   "The Resolution setting is set aside while it's on."),
                 now[0] ? "\n\n" : "", now);
        if (fsr_on) opt_disable_next(), opt_needs_next("AMD FSR 1", "Off");
        if (opt_toggle("Dynamic resolution", &g_settings.dyn_res, false, d)) dyn = g_settings.dyn_res;
    }
    // Minimum resolution on Dynamic's line (user 2026-11-12): how low it goes - greyed out while it's off. (It had an
    // FPS target too, 60 or 30. DKCR moves its world a fixed step a frame, so aiming for 30 only let a slow GPU play in
    // slow motion at a higher resolution: 60 always, since 2026-12-24.)
    opt_child_begin(dyn);
    {  // Dynamic's floor (output_scale.c dyn_set_floor)
        static const char *mins[] = {LN("360p"), LN("540p"), LN("720p")};
        static const int min_lines[] = {360, 540, 720};
        int mi = 1;
        for (int i = 0; i < 3; i++) if (min_lines[i] == g_settings.dyn_min) mi = i;
        if (!dyn) opt_disable_next(), opt_needs_next("Dynamic resolution");
        if (opt_choice("Minimum resolution", &mi, mins, 3, 1,
                       "How low Dynamic can go. Lower keeps the frame rate up in busy scenes but looks softer."))
            g_settings.dyn_min = min_lines[mi];
    }
    opt_child_end();
    // the upscaler, above Anti-aliasing (user 2026-11-12): does something only while the game renders below the window - a share of it (25-75%), 1x-4x short
    // of the window's height (1x is 720 lines on an integrated GPU), or Dynamic
    int rm = g_settings.res_mode, lines = rm >= 1 && rm <= 8 ? (rm == 1 && g_gpu_integrated ? 720 : 1080 * rm) : 0;
    int win_h = g_win_px_h > 1 ? g_win_px_h : (int)ImGui::GetIO().DisplaySize.y;
    bool below = rm == RES_Q25 || rm == RES_Q50 || rm == RES_Q75 || (lines > 0 && lines < win_h);
    bool scaled = dyn || below;  // (no line to Resolution: Dynamic turns it on too - user 2026-11-12)
#ifndef __APPLE__
    {   // AMD FSR 1's quality modes, as games list them (user 2026-12-11): the game at a share of the window
        // (fsr_mode_share), FSR 1 scaling it up, Resolution and Dynamic resolution set aside
        static const char *fsr[] = {LN("Off"), LN("Ultra Quality"), LN("Quality"), LN("Balanced"), LN("Performance")};
        char d[1024], note[32] = "";  // (in the menus' language already: the row leaves it as it is)
        snprintf(d, sizeof d, "%s",
                 L("Renders the game below your screen's resolution and scales it up with AMD FSR 1, for a higher "
                   "frame rate. Ultra Quality looks best, Performance runs fastest. Resolution and Dynamic resolution "
                   "are set aside while it's on."));
        if (fsr_on) {
            float sx, sy;
            renderer_get_scale(&sx, &sy);
            char at[160];
            snprintf(at, sizeof at, L("Rendering at %.0f x %.0f."), 1920.0 * sx, 1080.0 * sy);
            size_t n = strlen(d);
            snprintf(d + n, sizeof d - n, "\n\n%s", at);
            snprintf(note, sizeof note, "%.0f×%.0f", 1920.0 * sx, 1080.0 * sy);
        }
        preview_text(LN("Configure AMD FSR 1. Lower quality modes run faster."), note[0] ? note : NULL);
        if (opt_preview("AMD FSR 1", &g_settings.fsr_mode, fsr, N_FSR_MODES, FSR_OFF, d))
            fsr_on = fsr_mode_share(g_settings.fsr_mode) > 0;
    }
    {   // RCAS, the sharpen after FSR's upscale (fsr_rcas_con): FSR on, or the Upscaler's AMD FSR 1 while the game
        // renders below the window
        bool sharp_on = fsr_on || (g_settings.upscaler == UPSCALE_FSR1 && scaled);
        static char pct[11][8];
        static const char *sharp[11];
        if (!sharp[0]) {
            sharp[0] = LN("Off");
            for (int i = 1; i <= 10; i++) snprintf(pct[i], sizeof pct[i], "%d%%", i * 10), sharp[i] = pct[i];
        }
        int si = (g_settings.fsr_sharpness + 5) / 10;
        si = si < 0 ? 0 : si > 10 ? 10 : si;
        opt_child_begin(sharp_on);
        if (!sharp_on) opt_disable_next(), opt_needs_next("AMD FSR 1");
        preview_text(LN("Configure how much AMD FSR 1 sharpens the picture."), NULL);
        if (opt_preview("Sharpness", &si, sharp, 11, 9,
                        "How much AMD FSR 1 sharpens the picture after scaling it up. Higher is crisper, lower is "
                        "softer.", false))
            g_settings.fsr_sharpness = si * 10;
        opt_child_end();
    }
#endif
    {   // each OS's own upscaler next to bilinear (UPSCALE_SHARP: MetalFX on macOS, AMD FSR 1 on Windows)
#ifdef __APPLE__
        static const char *ups[] = {LN("Bilinear"), LN("MetalFX")};
        const char *ud = LN("How the picture is scaled up when it renders below your window's resolution. MetalFX is "
                            "Apple's upscaler and looks sharper, Bilinear is plain and soft.");
#else
        static const char *ups[] = {LN("Bilinear"), LN("AMD FSR 1")};
        const char *ud = LN("How the picture is scaled up when it renders below your window's resolution. AMD FSR 1 "
                            "sharpens edges as it scales, Bilinear is plain and soft.");
#endif
        int ui = g_settings.upscaler == UPSCALE_BILINEAR ? 0 : 1;
        char udm[1024];
        if (fsr_on) opt_disable_next(), opt_needs_next("AMD FSR 1", "Off");
        else if (!scaled) {  // (renders at the window's size or above: nothing to scale up)
            snprintf(udm, sizeof udm, "%s\n\n%s", L(ud),
                     L("Does nothing unless the game renders below your screen's resolution: a lower Resolution, or "
                       "Dynamic resolution."));
            ud = udm;
            opt_disable_next();  // (its note says why, in place of a "Needs" line: no one value turns it on)
        }
        preview_text(LN("Configure how the game is scaled up to fit your window."), NULL);
        if (opt_preview("Upscaler", &ui, ups, 2, g_default_upscaler == UPSCALE_BILINEAR ? 0 : 1, ud))
            g_settings.upscaler = ui ? UPSCALE_SHARP : UPSCALE_BILINEAR, g_settings.upscaler_auto = false;
    }
    static const char *aa[] = {LN("Off"), LN("SMAA")};
    preview_text(LN("Configure the smoothing of jagged edges. SMAA keeps textures sharp."), NULL);
    opt_preview("Anti-aliasing", &g_settings.antialias, aa, 2, AA_OFF,
               "Smooths jagged edges. SMAA keeps textures sharp and helps most at a lower internal resolution.");
    static const char *aniso[] = {LN("Default"), LN("2x"), LN("4x"), LN("8x"), LN("16x")};
    opt_choice("Texture filtering", &g_settings.aniso, aniso, 5, 0,
               "Anisotropic filtering. Keeps ground and walls sharp when seen at an angle. 16x is the sharpest, with "
               "little cost on most graphics cards.");
    static const char *ao[] = {LN("Default"), LN("High"), LN("Off")};
    preview_text(LN("Configure the soft shadows where objects meet the ground and walls."), NULL);
    opt_preview("Ambient occlusion", &g_settings.ao_quality, ao, 3, AO_SWITCH,
               "The soft shadows in corners and around objects. High draws them at up to twice the Switch's resolution, "
               "so their edges are sharper. Off removes them.");
    static const char *shadows[] = {LN("Off"), LN("0.5x"), LN("Default"), LN("2x"), LN("3x"), LN("4x")};
    preview_text(LN("Configure the shadows that objects and characters cast."), NULL);
    opt_preview("Shadows", &g_settings.shadow_quality, shadows, 6, SHADOW_DEFAULT,
               "The shadows that objects and characters cast. 2x to 4x draw them at that many times the Switch's "
               "resolution, so their edges are sharper. Higher uses more graphics memory. 0.5x is faster with blockier "
               "edges. Off removes them.");

    if (renderer_program_store())
        opt_toggle("Prepare all shaders", &g_settings.all_shaders, false,
               "Builds every shader in the game before it starts, for less stutter while playing. The next start takes "
               "several minutes and uses about 1 GB of disk space. Changes apply the next time you start the game.");

    if (FRAME_GENERATION_SHOWN) {  // (hidden for now: settings.h)
        opt_section("Experimental");  // (user 2026-11-12)
        opt_toggle("Frame Generation", &g_settings.frame_interp, false,
                   "Draws extra images between the game's frames for smoother motion, up to your display's refresh "
                   "rate. On a 120 Hz display the game shows 120 fps. Some visual glitches are possible.");
    }
    opt_end();
}

// Recording (F12, runtime/record.h): every option is read when a recording starts, so they're greyed out while one runs
static void rec_size_text(char *out, size_t cap, double bytes) {  // "245 MB", "1.4 GB"
    if (bytes >= 1e9) snprintf(out, cap, "%.1f GB", bytes / 1e9);
    else snprintf(out, cap, "%.0f MB", bytes / 1e6);
}

// A choice of values (minutes, MB: 0 Off) as a row
static void rec_value_choice(const char *label, int *v, const int *vals, const char *const *names, int n, const char *desc,
                             bool off) {
    int i = 0;
    for (int k = 0; k < n; k++) if (vals[k] == *v) i = k;
    if (off) opt_disable_next();
    if (opt_choice(label, &i, (const char **)names, n, 0, desc)) *v = vals[i];
}

static void SDLCALL rec_folder_picked(void *, const char *const *files, int) {
    if (!files || !files[0]) return;  // (cancelled)
    snprintf(g_settings.rec_dir, sizeof g_settings.rec_dir, "%s", files[0]);
    settings_save();
}

// (on the main thread: this menu is drawn on the GPU thread, and macOS ends the game when a file window is made there)
static void SDLCALL rec_folder_ask(void *) {
    SDL_ShowOpenFolderDialog(rec_folder_picked, NULL, SDL_GetKeyboardFocus(), g_settings.rec_dir[0] ? g_settings.rec_dir : NULL, false);
}

static void tab_recording(void) {
    opt_begin("##recording", ImGui::GetFontSize() / 34);
    RecStats st;
    rec_stats(&st);
    bool on = st.running;
    opt_section("Recording");
    opt_button_next();
    if (opt_action(on ? "Stop recording" : "Start recording", "",
#ifdef __APPLE__
                   "Records every frame the game draws, with its sound and without the menu. F12 starts and stops it at "
                   "any time (fn+F12 on most Mac keyboards).")) {
#else
                   "Records every frame the game draws, with its sound and without the menu. F12 starts and stops it at "
                   "any time.")) {
#endif
        rec_toggle();
        if (!on) set_open(false);  // (back to the game: the recording starts there)
    }
    if (!on) opt_disable_next();
    opt_button_next();
    if (opt_action(st.paused ? "Resume recording" : "Pause recording", "",
                   "Leaves everything out of the video until you resume, so the video goes on from where it stopped. "
                   "Shift+F12 pauses and resumes at any time."))
        rec_pause_toggle();
    char status[256], size[32];
    rec_size_text(size, sizeof size, (double)st.bytes);
    if (on) {
        int t = (int)st.seconds;
        snprintf(status, sizeof status, "%s %d:%02d, %s", st.paused ? L("Paused") : L("Recording"), t / 60, t % 60, size);
    } else snprintf(status, sizeof status, "%s", rec_last_error()[0] ? L("Couldn't record") : L("Not recording"));
    char sdesc[768] = "";
    size_t o = 0;
    if (rec_last_error()[0] && !on) o += snprintf(sdesc + o, sizeof sdesc - o, "%s\n\n", rec_last_error());
    if (on || st.frames) {  // (stopped: the last recording's)
        o += snprintf(sdesc + o, sizeof sdesc - o, "%s %llu", L("Frames:"), (unsigned long long)st.frames);
        if (st.repeats) o += snprintf(sdesc + o, sizeof sdesc - o, " (%llu %s)", (unsigned long long)st.repeats, L("repeated while loading"));
        o += snprintf(sdesc + o, sizeof sdesc - o, "\n%s %s", L("Size:"), size);
        if (st.part > 1) o += snprintf(sdesc + o, sizeof sdesc - o, ", %d %s", st.part, L("files"));
        if (st.mbps > 0) o += snprintf(sdesc + o, sizeof sdesc - o, "\n%s %.0f Mbit/s", L("Average:"), st.mbps);
        o += snprintf(sdesc + o, sizeof sdesc - o, "\n");
    }
    if (rec_encoder_used()[0]) snprintf(sdesc + o, sizeof sdesc - o, "%s %s", L("Encoder:"), rec_encoder_used());
    if (rec_last_error()[0] && !on) opt_warn_next();
    opt_value_shown_next();
    opt_action("Status", status, sdesc[0] ? sdesc : L("Whether a recording is running, how long it is and its size so far."));
    {  // the size a minute of video takes: the bitrate, or the last recording's average with constant quality
        ImGuiIO &io = ImGui::GetIO();
        static const double heights[N_REC_SIZES] = {0, 720, 1080, 1440, 2160, 4320};
        double h = heights[g_settings.rec_size >= 0 && g_settings.rec_size < N_REC_SIZES ? g_settings.rec_size : 0];
        double w = h ? h * 16 / 9 : io.DisplaySize.x * io.DisplayFramebufferScale.x;
        if (!h) h = io.DisplaySize.y * io.DisplayFramebufferScale.y;
        double hz = g_settings.frame_rate == 120 ? 120 : 60;
        double v = on ? st.mbps : g_settings.rec_rc != REC_RC_CQ ? (g_settings.rec_mbps ? g_settings.rec_mbps : fmin(w * h * hz * 0.25 / 1e6, REC_AUTO_MBPS_MAX)) : st.mbps;
        if (!on && v > 0 && g_settings.rec_audio) {
            static const double lossless[N_REC_ACODECS] = {0, 0, 0.9, 1.5};
            int a = g_settings.rec_acodec >= 0 && g_settings.rec_acodec < N_REC_ACODECS ? g_settings.rec_acodec : 0;
            v += lossless[a] ? lossless[a] : g_settings.rec_akbps / 1000.0;
        }
        char est[64];
        if (v > 0) {
            char m[32];
            rec_size_text(m, sizeof m, v * 1e6 / 8 * 60);
            snprintf(est, sizeof est, "%s %s %s", L("about"), m, L("a minute"));
        } else snprintf(est, sizeof est, "%s", L("After a recording"));
        opt_value_shown_next();
        opt_action("Size", est,
                   "How much space a minute of video takes. With constant quality it depends on the picture: this is "
                   "the last recording's average.");
    }

    opt_section("Video");
    bool pics = g_settings.rec_format == REC_FMT_PNG;  // (pictures: no video codec, the sound as PCM)
    static const char *sizes[] = {LN("Window"), "720p", "1080p", "1440p", "4K", "8K"};
    if (on) opt_disable_next();
    opt_choice("Resolution", &g_settings.rec_size, sizes, N_REC_SIZES, REC_SIZE_WINDOW,
               "The video's size. Window records the picture at the size it has in the window. The others keep the "
               "window's shape at that height. 8K is only sharper than 4K with the game's own resolution at 8K (Settings > Video). It is saved as "
               "H.265 when H.264 is chosen, and can slow the game down while it records.");
#if REC_VIDEO
    static const char *codecs[] = {"H.264", "H.265 (HEVC)", "AV1"};
    if (on || pics) opt_disable_next();
#ifdef __APPLE__  // (Apple's own encoder, VideoToolbox: no AV1, nothing to choose between, no presets)
    int codec = g_settings.rec_codec == REC_CODEC_H264 ? 0 : 1;
    if (opt_choice("Codec", &codec, codecs, 2, REC_CODEC_H264, "H.264 plays everywhere. H.265 makes smaller files at the same quality."))
        g_settings.rec_codec = codec;
#else
    opt_choice("Codec", &g_settings.rec_codec, codecs, N_REC_CODECS, REC_CODEC_H264,
               "H.264 plays everywhere. H.265 and AV1 make smaller files at the same quality. AV1 needs a newer "
               "graphics card (NVIDIA RTX 40, AMD RX 7000, Intel Arc).");
    static const char *encs[] = {LN("Auto"), "NVIDIA NVENC", "AMD AMF", "Media Foundation"};
    if (on || pics) opt_disable_next();
    opt_choice("Encoder", &g_settings.rec_encoder, encs, N_REC_ENCS, REC_ENC_AUTO,
               "What compresses the video, on your graphics card. Auto picks the first that works. Media Foundation is "
               "Windows' own and works with any graphics card, Intel's too.");
#endif
    static const char *rcs[] = {LN("Constant quality"), LN("Variable bitrate"), LN("Constant bitrate")};
    if (on || pics) opt_disable_next();
    opt_choice("Rate control", &g_settings.rec_rc, rcs, N_REC_RCS, REC_RC_CQ,
               "Constant quality keeps the picture the same and lets the file size change. The bitrates keep the file "
               "size steady: variable lets busy scenes take more.");
    opt_child_begin(true);
    if (on || pics || g_settings.rec_rc != REC_RC_CQ) opt_disable_next();
    opt_int("Quality level", &g_settings.rec_cq, 1, 51, 1, 20, "%d",
            "Constant quality: lower is sharper with bigger files. 15 to 25 suits most videos.");
    if (on || pics || g_settings.rec_rc == REC_RC_CQ) opt_disable_next();
    opt_int("Bitrate", &g_settings.rec_mbps, 0, 300, 5, 0, "%d Mbit/s",
            "Variable and constant bitrate: the video's data rate. Auto is about 30 Mbit/s at 1080p 60 fps.", LN("Auto"));
    opt_child_end();
#ifndef __APPLE__
    static const char *presets[] = {LN("Fastest"), LN("Fast"), LN("Balanced"), LN("Quality"), LN("Best")};
    if (on || pics) opt_disable_next();
    opt_choice("Preset", &g_settings.rec_preset, presets, N_REC_PRESETS, REC_PRESET_BALANCED,
               "How hard the encoder works. Best looks better at the same size and is slower. Media Foundation has "
               "no presets.");
    {  // HDR video: the game's own HDR picture (Settings > Video > HDR), 10-bit BT.2020 PQ (record.c)
        int hs = vk_hdr_status();
        bool game_hdr = hs == 1 || hs == 2;
        const char *why = !game_hdr ? L("Turn on HDR in Settings > Video first.")
                        : g_settings.rec_hdr && pics ? L("Pictures are recorded in SDR.")
                        : g_settings.rec_hdr && g_settings.rec_codec == REC_CODEC_H264 ? L("HDR needs H.265 or AV1: choose one in Codec.")
                        : g_settings.rec_hdr && g_settings.rec_encoder == REC_ENC_MF ? L("HDR needs the NVIDIA or AMD encoder.")
                                                                                       : "";
        char d[768];
        snprintf(d, sizeof d, "%s%s%s",
                 L("10-bit video with the game's HDR highlights, for HDR displays and YouTube. Uses the white and peak "
                   "brightness from Settings > Video."),
                 why[0] ? "\n\n" : "", why);
        if (g_settings.rec_hdr && game_hdr && why[0]) opt_warn_next();
        if (on || !game_hdr) opt_disable_next();
        opt_shown_next();
        opt_toggle(L("HDR"), &g_settings.rec_hdr, false, d);
    }
#endif
#endif

    opt_section("Audio");
    if (on) opt_disable_next();
    opt_toggle("Record sound", &g_settings.rec_audio, true, "The game's sound in the video.");
    opt_child_begin(g_settings.rec_audio);
    static const char *acodecs[] = {"AAC", "Opus", "FLAC", "PCM"};
    if (on || pics || !g_settings.rec_audio) opt_disable_next();
    opt_choice("Audio codec", &g_settings.rec_acodec, acodecs, N_REC_ACODECS, REC_ACODEC_AAC,
               "AAC plays everywhere. Opus is smaller at the same quality. FLAC and PCM keep the sound exactly as the "
               "game made it, in bigger files.");
    {
        static const char *kb[] = {"128 kbps", "192 kbps", "256 kbps", "320 kbps"};
        static const int kv[] = {128, 192, 256, 320};
        int ki = 1;
        for (int i = 0; i < 4; i++) if (kv[i] == g_settings.rec_akbps) ki = i;
        bool lossy = g_settings.rec_acodec == REC_ACODEC_AAC || g_settings.rec_acodec == REC_ACODEC_OPUS;
        if (on || pics || !g_settings.rec_audio || !lossy) opt_disable_next();
        if (opt_choice("Audio bitrate", &ki, kb, 4, 1, "AAC and Opus: higher sounds better, with bigger files.", false))
            g_settings.rec_akbps = kv[ki];
        static const char *rates[] = {"48 kHz", "44.1 kHz"};
        int ri = g_settings.rec_arate == 44100 ? 1 : 0;
        if (on || !g_settings.rec_audio || g_settings.rec_acodec == REC_ACODEC_OPUS) opt_disable_next();
        if (opt_choice("Sample rate", &ri, rates, 2, 0, "48 kHz is the game's own. Opus is always 48 kHz."))
            g_settings.rec_arate = ri ? 44100 : 48000;
    }
    opt_child_end();

    opt_section("Files");
#if REC_VIDEO
    static const char *fmts[] = {"MP4", "MKV", "MOV", LN("PNG pictures")};
    bool fits = rec_combo_ok(g_settings.rec_format, g_settings.rec_codec, g_settings.rec_acodec, g_settings.rec_audio);
    if (!fits) opt_warn_next();
    if (on) opt_disable_next();
    opt_choice("File type", &g_settings.rec_format, fmts, N_REC_FMTS, REC_FMT_MP4,
               fits ? "MP4 plays everywhere. MKV keeps what was recorded if the game closes suddenly. MOV is for "
                      "editing on a Mac. PNG pictures saves every frame as a picture in a folder, with the sound as a "
                      "WAV: the most exact, and very big."
                    : "This file type can't hold the codecs chosen above. Choose another file type or codec.");
#else  // (pictures only: nothing to choose)
    opt_value_shown_next();
    opt_action("File type", L("PNG pictures"), "Saves every frame as a picture in a folder, with the sound as a WAV.");
#endif
    if (on) opt_disable_next();
    opt_text("File name", g_settings.rec_name, sizeof g_settings.rec_name, "Unbarreled {date} {time}",
             "The videos' names. {date}, {time}, {res}, {fps} and {codec} are filled in.");
    char where[1100];
    rec_folder(where, sizeof where);
#ifdef _WIN32
    for (char *p = where; *p; p++) if (*p == '/') *p = '\\';
#endif
    opt_value_shown_next();
    opt_action("Folder", where, "Where videos are saved.");
    if (on) opt_disable_next();
    opt_button_next();
    if (opt_action("Choose folder", "", "Pick any folder for your videos."))
        SDL_RunOnMainThread(rec_folder_ask, NULL, false);
    if (g_settings.rec_dir[0]) {
        if (on) opt_disable_next();
        opt_button_next();
#ifdef __APPLE__
        static const char *back = "Saves videos in Movies > Unbarreled again.";
#else
        static const char *back = "Saves videos in the recordings folder next to the game again.";
#endif
        if (opt_action("Use the default folder", "", back))
            g_settings.rec_dir[0] = 0, settings_save();
    }
    opt_button_next();
    if (opt_action("Open folder", "", "Shows your videos in the file browser.")) {
        char dir[1100];
        rec_folder(dir, sizeof dir);
        SDL_CreateDirectory(dir);
        SDL_OpenURL(folder_url(dir).c_str());
    }

    opt_section("Length");
    static const int split_mins[] = {0, 5, 10, 15, 30, 60};
    static const char *split_min_names[] = {LN("Off"), "5 min", "10 min", "15 min", "30 min", "1 h"};
    rec_value_choice("Split every", &g_settings.rec_split_min, split_mins, split_min_names, 6,
                     "Starts a new file after this much video. Each file plays on its own.", on);
    static const int split_mbs[] = {0, 1024, 2048, 4096, 8192};
    static const char *split_mb_names[] = {LN("Off"), "1 GB", "2 GB", "4 GB", "8 GB"};
    rec_value_choice("Split at size", &g_settings.rec_split_mb, split_mbs, split_mb_names, 5,
                     "Starts a new file when one reaches this size.", on);
    static const int limits[] = {0, 1, 5, 10, 15, 30, 60, 120};
    static const char *limit_names[] = {LN("Off"), "1 min", "5 min", "10 min", "15 min", "30 min", "1 h", "2 h"};
    rec_value_choice("Stop after", &g_settings.rec_limit_min, limits, limit_names, 8,
                     "Stops the recording after this much video.", on);
    opt_end();
}

// Touch screens, a page of the bar's own: called right after opt_begin: the page's own X at the top right of the rows' panel with the page's name on its line
// (a title for the whole page, as the Randomizer's column headings: the sections scroll under it), then the rows in a
// list that scrolls on its own (the panel itself doesn't, so the X stays). The X in the screen's corner was under the
// panel. True when the head was drawn: the caller closes the list (opt_list_end) before opt_end.
static bool g_page_x, g_page_x_pressed;
static float g_page_x_scale;  // (the menu's scale: every page's X and heading the same size, whatever the page's own)
extern "C" bool menu_page_head(const char *title, float scale) {
#if PLAT_TOUCH
    if (!g_page_x) return false;
    scale = g_page_x_scale;
    float top = 10 * scale, bx = 44 * 1.35f * scale;  // (plastic_close_pane's place and size)
    if (plastic_close_pane(44 * scale, scale)) g_page_x_pressed = true;
    ImGui::SetCursorPosY(top + (bx - ImGui::GetTextLineHeight()) / 2);
    ImGui::TextColored(plastic_col(plastic_theme().section), "%s", L(title));
    ImGui::SetCursorPosY(top + bx + 4 * scale);
    opt_list_begin();
    return true;
#else
    (void)title, (void)scale;
    return false;
#endif
}

static void tab_audio(void) {
    opt_begin("##audio", ImGui::GetFontSize() / 34);
    opt_section("Volume");
    float pct = roundf(g_settings.volume * 100);
    if (opt_slider("Volume", &pct, 0, 200, 5, 100, "%g%%",
                   "The game's volume. 100% is normal, higher is louder."))
        g_settings.volume = pct / 100.0f;
    opt_choice("Output", &g_settings.audio_out, g_audio_outs, N_AUDIO_OUTS, AUDIO_OUT_STEREO,
               "Stereo for speakers and headphones. 5.1 spreads the game's stereo sound over all six speakers of a 5.1 system.");
    opt_toggle("Low latency", &g_settings.audio_low_latency, false,
               "Less delay between the game and its sound. Turn it off if the sound crackles. Changes the next time "
               "the game starts.");
    opt_toggle("Movie audio", &g_settings.movie_audio, true,
               "Sound in the opening and ending movies. Changes the next time a movie plays.");
    // (no Enable reverb: it switched the audio renderer's reverb, and DKCR never opens the renderer - its own echo is
    // part of the stereo it sends to its audio output, runtime/services/audio.c)
    opt_end();
}

extern "C" int rt_game_versions(const char *keys[], const char *labels[], int max);  // runtime/main.c
extern "C" const char *rt_game_version_playing(void);

// Mods (services/fs.c mods_find): each folder in mods/ with its on / off (settings_mod_off). The game lays mods over its
// files when it starts, so in game a change needs a restart (the same as the bar's Reset); on the start screen it
// applies at PLAY. The folder is read again every 2 s while the tab is open (mods dropped in meanwhile).
static void tab_mods(bool in_game) {
    static FsMod mods[64];
    static int n = -1;
    static double scanned;
    double now = ImGui::GetTime();
    if (n < 0 || now - scanned > 2.0) n = fs_mods_list(mods, 64), scanned = now;
    opt_begin("##mods", ImGui::GetFontSize() / 34);
    opt_section("Mods");
    char want[2048] = "";  // (the mods that would be used, as fs_mods_used lists them)
    if (!n) {
        opt_disable_next();
        opt_action("No mods yet", "", "Put each mod in its own folder in the mods folder, with a romfs folder inside.");
    }
    for (int i = 0; i < n; i++) {
        const FsMod &m = mods[i];
        bool named_off = m.name[0] == '_', on = m.romfs && !named_off && !settings_mod_off(m.name);
        char d[600];
        if (!m.romfs) {
            snprintf(d, sizeof d, "%s", L("There's no romfs folder in this mod's folder, so it can't be used."));
            opt_disable_next();
        } else if (named_off) {
            snprintf(d, sizeof d, "%s", L("Off because its folder name starts with _."));
            opt_disable_next();
        } else {
            snprintf(d, sizeof d, L("%d files. Replaces or adds game files while it's on."), m.files);
        }
        opt_shown_next();  // (the folder's own name)
        if (opt_toggle(m.name, &on, true, d)) settings_mod_set(m.name, on), settings_save();
        if (on) {
            size_t u = strlen(want);
            snprintf(want + u, sizeof want - u, "%s%s", u ? "|" : "", m.name);
        }
    }
    if (in_game && strcmp(want, fs_mods_used())) {
        opt_button_next();
        if (opt_action("Restart game to apply", "", "Mods change when the game starts. Progress since your last save is lost.")) {
            LOG("[menu] mods changed: the game boots again\n");
            settings_save();
            game_restart(RT_REBOOT_GAME);
            set_open(false);
        }
    }
    opt_section("Folder");
    opt_button_next();
    if (opt_action("Open mods folder", "", "Shows the mods folder in the file browser.")) {
        char dir[1200];
        snprintf(dir, sizeof dir, "%s/mods", rt_data_root());
        SDL_CreateDirectory(dir);
        SDL_OpenURL(folder_url(dir).c_str());
    }
    opt_end();
}

// Reset and Quit (the bar's entries): a question over the bar, as Reset to vanilla's (user 2026-11-03). Reset: the game
// boots again (the intro movie). Quit: back to the start screen ("Return to Launcher") or out to the desktop. In the
// Settings window's look (user 2026-12-05): its rope-tied frame, the title on a wooden sign, the choices as the bar's
// planks. Left / right move the cursor (it starts on Cancel), A / Enter picks, B / Esc is Cancel.
enum { ASK_CANCEL, ASK_RESET, ASK_LAUNCHER, ASK_QUIT };
static float bar_badge(float ph);
static void bar_entry(ImDrawList *dl, float x, float y, float w, float ph, float pad, float fs, bool sel, bool hot,
                      const char *name, float scale);
static void ask_popup(float scale) {
    if (g_ask >= 0 && !ImGui::IsPopupOpen("##ask")) ImGui::OpenPopup("##ask");
    bool quit = g_ask == BAR_QUIT;
    int ids[3], n = 0;
    ids[n++] = ASK_CANCEL;
    if (!quit) ids[n++] = ASK_RESET;
    else {
        ids[n++] = ASK_LAUNCHER;
#if !PLAT_TOUCH  // (phone apps don't quit themselves)
        ids[n++] = ASK_QUIT;
#endif
    }
    static const char *const names[] = {LN("Cancel"), LN("Reset"), LN("Return to Launcher"), LN("Quit")};
    ImGuiIO &io = ImGui::GetIO();
    ImGui::PushFont(g_menu_font);
    float fs = ImGui::GetFontSize(), ph = fs + 20 * scale, badge = bar_badge(ph), pad = 22 * scale, gap = 20 * scale;
    float pw[3], row = (n - 1) * gap;  // (each its name's width, as the bar's)
    for (int k = 0; k < n; k++) row += pw[k] = ImGui::CalcTextSize(L(names[ids[k]])).x + 2 * pad + badge;
    const char *msg = L("Progress since your last save is lost.");
    ImVec2 ms = ImGui::CalcTextSize(msg);
    const char *title = quit ? L("Quit") : L("Reset Game");
    float tw = ImGui::CalcTextSize(title).x;
    float in = 36 * scale;  // (the title at the top left in gold, as the Settings window's)
    float w = fmaxf(fmaxf(row, ms.x), tw) + 2 * in;
    float top = in + fs + 28 * scale, h = top + ms.y + 36 * scale + ph + in;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal("##ask", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                                   ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav)) {
        ImGui::PopFont();
        return;
    }
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 wp = ImGui::GetWindowPos();
    plastic_panel(dl, wp, ImVec2(wp.x + w, wp.y + h), scale, true);
    const PlasticTheme &pt = plastic_theme();
    dl->AddText(ImGui::GetFont(), fs, ImVec2(wp.x + in, wp.y + in), pt.title, title);
    dl->AddText(ImGui::GetFont(), fs, ImVec2(wp.x + (w - ms.x) * 0.5f, wp.y + top), pt.text, msg);

    static int cur;  // (the cursor: an index into ids)
    static int frames;
    frames++;
    // LARECOMP_MENU_ASK=cancel / launcher / reset (test): picks that choice a few frames after the question opens
    static const char *test = getenv("LARECOMP_MENU_ASK");
    int pick = -1;
    if (test && frames == 30)
        pick = !strcmp(test, "launcher") ? ASK_LAUNCHER : !strcmp(test, "reset") ? ASK_RESET : !strcmp(test, "cancel") ? ASK_CANCEL : -1;
    auto pressed = [](ImGuiKey a, ImGuiKey b, ImGuiKey c) {
        return ImGui::IsKeyPressed(a) || ImGui::IsKeyPressed(b) || ImGui::IsKeyPressed(c);
    };
    int step = pressed(ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow) ? 1
               : pressed(ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_LeftArrow) ? -1 : 0;
    if (step && cur + step >= 0 && cur + step < n) cur += step, menu_sfx_play(MENU_SFX_CURSOR);
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false) || ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
        ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) || ImGui::IsKeyPressed(ImGuiKey_Space, false))
        pick = ids[cur];
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        pick = ASK_CANCEL;
    static ImVec2 last_mouse(-1, -1);
    bool mouse_moved = io.MousePos.x != last_mouse.x || io.MousePos.y != last_mouse.y;
    last_mouse = io.MousePos;
    float x = wp.x + (w - row) * 0.5f, y = wp.y + h - in - ph;
    for (int k = 0; k < n; k++) {
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        ImGui::PushID(k);
        bool clicked = ImGui::InvisibleButton("##choice", ImVec2(pw[k], ph));
        ImGui::PopID();
        bool hot = ImGui::IsItemHovered();
        if (hot && mouse_moved && cur != k) cur = k, menu_sfx_play(MENU_SFX_CURSOR);
        if (clicked) pick = ids[k];
        bar_entry(dl, x, y, pw[k], ph, pad, fs, k == cur, hot, L(names[ids[k]]), scale);
        x += pw[k] + gap;
    }
    ImGui::PopFont();

    if (pick == ASK_CANCEL) menu_sfx_play(MENU_SFX_CANCEL);
    else if (pick == ASK_RESET) {
        LOG("[menu] reset: the game boots again\n");
        settings_save();
        game_restart(RT_REBOOT_GAME);
        set_open(false);
    } else if (pick == ASK_LAUNCHER) {
        LOG("[menu] quit: back to the start screen\n");
        settings_save();
        game_restart(RT_REBOOT_TITLE);
        set_open(false);
    } else if (pick == ASK_QUIT) {
        LOG("[menu] quit: to the desktop\n");
        settings_save();
        if (net_menu_locked()) net_leave();  // (the friend is told at once)
        SDL_Event q = {};
        q.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&q);
    }
    if (pick >= 0) g_ask = -1, frames = 0, cur = 0, ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// A save that failed (runtime/services/fs.c, any thread): the menu opens with it over the bar, in the menus' look, and
// OK closes it again if it opened for it. It was a system alert, on Mac and Windows only (user 2026-11-11).
static pthread_mutex_t g_notice_lock = PTHREAD_MUTEX_INITIALIZER;
static std::string g_notice_pending;  // the save folder (g_notice_lock)
static std::string g_notice;          // shown (render thread)
static bool g_notice_closes;          // the menu was closed: OK closes it again
extern "C" void menu_save_failed(const char *folder) {
    pthread_mutex_lock(&g_notice_lock);
    g_notice_pending = folder && folder[0] ? folder : "?";
    pthread_mutex_unlock(&g_notice_lock);
}
static void notice_take(void) {
    pthread_mutex_lock(&g_notice_lock);
    std::string n;
    n.swap(g_notice_pending);
    pthread_mutex_unlock(&g_notice_lock);
    if (n.empty() || !g_notice.empty()) return;
    g_notice = n;
    if (!g_open.load()) set_open(true), g_notice_closes = true;
    g_page = -1;  // (over the bar)
}
static void notice_popup(float scale) {
    if (g_notice.empty()) return;
    if (!ImGui::IsPopupOpen("##notice")) ImGui::OpenPopup("##notice");
    if (!ImGui::BeginPopupModal("##notice", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
        return;
    ImGui::PushFont(g_menu_font_big);
    ImGui::TextColored(plastic_col(plastic_theme().title), "%s", L("Couldn't save"));
    ImGui::PopFont();
    ImGui::Spacing();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 820 * scale);
    ImGui::TextUnformatted(L("The game may say it saved, but it didn't. Your previous save is unchanged."));
    ImGui::Spacing();
    ImGui::TextUnformatted(L("Make sure this folder can be written to and the disk has free space:"));
    ImGui::TextColored(plastic_col(plastic_theme().text_dim), "%s", g_notice.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImGui::Spacing();
    ImGui::SetItemDefaultFocus();
    if (ImGui::Button(L("OK"), ImVec2(260 * scale, 0)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::CloseCurrentPopup();
        g_notice.clear();
        if (g_notice_closes) set_open(false);
        g_notice_closes = false;
    }
    ImGui::EndPopup();
}

// Reset to vanilla (the round arrow beside the close X): the game as Nintendo made it - 16:9 and no screen filter;
// Video / Audio otherwise and the controls stay.
static void reset_to_vanilla(bool in_game) {
    Settings &s = g_settings;
    s.aspect = ASPECT_ORIGINAL;
    s.screen_filter = 0;
    LOG("[menu] reset to vanilla%s\n", !in_game ? " (start screen)" : "");
    settings_save();
}

// (seed: LAS's randomizer seed being left; DKCR has none.) True when Reset was pressed.
static bool vanilla_popup(float scale, bool seed, bool in_game) {
    (void)seed;
    // LARECOMP_MENU_VANILLA=ask / reset / cancel (test): the question opens with the menu; reset / cancel press that
    // button a few frames later
    static const char *test = getenv("LARECOMP_MENU_VANILLA");
    static int test_frames;
    if (test && !test_frames++) ImGui::OpenPopup("##vanilla");
    bool test_reset = test && test_frames == 30 && !strcmp(test, "reset");
    bool test_cancel = test && test_frames == 30 && !strcmp(test, "cancel");
    if (!ImGui::BeginPopupModal("##vanilla", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
        return false;
    ImGui::TextColored(plastic_col(plastic_theme().title), "%s", L("Reset to vanilla?"));
    ImGui::Spacing();
    ImGui::TextUnformatted(L("This resets your settings to the vanilla game experience.\nYour controls stay as they are."));
    ImGui::Spacing();
    ImGui::Spacing();
    ImVec2 bs(220 * scale, 0);
    for (const char *s : {L("Reset"), L("Cancel")})
        bs.x = fmaxf(bs.x, ImGui::CalcTextSize(s).x + 2 * ImGui::GetStyle().FramePadding.x + 16 * scale);
    bool reset = false;
    if (ImGui::Button(L("Reset"), bs) || test_reset) {
        ImGui::CloseCurrentPopup();
        reset_to_vanilla(in_game);
        reset = true;
    }
    ImGui::SameLine();
    ImGui::SetItemDefaultFocus();
    if (ImGui::Button(L("Cancel"), bs) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false) || test_cancel) {
        LOG("[menu] reset to vanilla cancelled\n");
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    return reset;
}


// ---- reusing the overlay's last drawing (LARECOMP_OVERLAY_CACHE=0: off, a new ImGui frame every present as before)
// While only the FPS counter and / or the run timer are up (no menu, no input, nothing interactive or animated), the
// overlay draws the same thing frame after frame: ImGui's NewFrame + layout + Render then run for nothing on the
// render thread. Their drawing is described by a key (the text shown, the window size); while it stays the same, the
// last frame's draw data (ImGui keeps it until the next NewFrame) is drawn again. Only after three frames in a row
// built with that key: an auto-sized window (the FPS counter) settles over the frames after its text changes.
// The FPS counter then shows the same average as ImGui's io.Framerate (the last 60 frame times), sampled twice a
// second instead of every frame.
static int g_ov_cache = -1;
static char g_ov_key[288];
static int g_ov_same;  // frames built in a row with g_ov_key
static float g_fps_dt[60];
static int g_fps_n, g_fps_i;
static double g_fps_sum, g_fps_shown, g_fps_at;
static void fps_note(double now, float dt) {
    if (g_fps_n == 60) g_fps_sum -= g_fps_dt[g_fps_i];
    else g_fps_n++;
    g_fps_dt[g_fps_i] = dt;
    g_fps_sum += dt;
    g_fps_i = (g_fps_i + 1) % 60;
    if (now - g_fps_at >= 0.5 || now < g_fps_at) {
        g_fps_at = now;
        g_fps_shown = g_fps_sum > 0 ? g_fps_n / g_fps_sum : 0;
#ifdef __APPLE__
        double f = ui_interp_fps();  // (frame interpolation on: different images, not the overlay's vsync rate)
        double g = ui_game_fps();
        if (f < 0) f = g;
        if (f >= 0) g_fps_shown = f;
#endif
    }
}

// Reboot (runtime/main.c): the game is gone - menu and name dialog close; the ImGui context stays.
RT_ON_RESET(menu_reset) {
    set_open(false);
    g_kbd = 0;
    osk_cancel();
#if PLAT_TOUCH
    plat_touch_prompt_cancel();
#endif
    pthread_mutex_lock(&q_lock);
    q_events.clear();
    pthread_mutex_unlock(&q_lock);
}

static void keyboard_draw(ImGuiIO &io, float scale) {
    static bool was_open, was_pad;
    bool pad = g_last_pad.load(), appearing = !was_open || pad != was_pad;  // (switching device: focus the new one)
    was_open = true, was_pad = pad;
#if PLAT_TOUCH
    if (!pad) {
        // a phone without a controller: the system's text prompt (its keyboard, paste), as the menu's own fields;
        // nothing of ours under it
        if (appearing) plat_touch_prompt(L("Enter your name"), "", g_kbd_text, 0, L("OK"), L("Cancel"));
        int r = plat_touch_prompt_poll(g_kbd_text, sizeof g_kbd_text);
        if (r) g_kbd = r > 0 ? 2 : 3;
        if (g_kbd.load() != 1) was_open = false;
        return;
    }
#endif
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize,
                                                  IM_COL32(0, 0, 0, (int)(plastic_theme().dim * 255)));
    float w = fminf(io.DisplaySize.x * 0.9f, 1100 * scale);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, 0), ImGuiCond_Always);
    ImGui::Begin("##kbd", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushFont(g_font_big);
    ImGui::TextColored(plastic_col(plastic_theme().title), "%s", L("Enter your name"));
    ImGui::PopFont();
    if (!pad) {  // keyboard: type straight into the field
        if (appearing) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        ImGui::PushFont(g_font_big);
        ImGui::InputText("##name", g_kbd_text, (size_t)(g_kbd_max * 4 + 1 < (int)sizeof g_kbd_text ? g_kbd_max * 4 + 1 : sizeof g_kbd_text),
                         ImGuiInputTextFlags_CallbackCharFilter,
                         [](ImGuiInputTextCallbackData *d) -> int { return d->EventChar < 0x20 ? 1 : 0; });
        ImGui::PopFont();
        int units = kbd_cut(g_kbd_text, g_kbd_max);
        ImGui::TextDisabled(L("Enter  confirm      Esc  cancel      (%d / %d)"), units, g_kbd_max);
    } else {  // controller: on-screen keyboard (osk.mm, shared with our menus' text fields; a phone's keys for fingers too)
#if PLAT_TOUCH
        if (appearing) plat_touch_prompt_cancel();  // (a controller picked up mid-entry: the prompt goes)
#endif
        int r = osk_keys(g_kbd_text, sizeof g_kbd_text, g_kbd_max, appearing, scale, g_font_big, true, PLAT_TOUCH && !plat_touch_tablet());
        if (r) g_kbd = r > 0 ? 2 : 3;  // (Start / + confirms in menu_handle_event too)
    }
    ImGui::End();
    if (g_kbd.load() != 1) was_open = false;
}

// Game thread (runtime/hle/swkbd.c): show the dialog, re-present the last frame until it's answered.
// Returns 1 confirmed (out = text, UTF-8), 0 cancelled.
extern "C" int menu_keyboard_run(const char *initial, int max_len, char *out, int cap) {
    extern void backend_represent(void);
    snprintf(g_kbd_text, sizeof g_kbd_text, "%s", initial ? initial : "");
    g_kbd_max = max_len > 0 && max_len < (int)sizeof g_kbd_text / 4 ? max_len : 8;
    input_reset();
    g_kbd = 1;
    // (test) LARECOMP_KBD_AUTO=<text>: answer at once
    if (getenv("LARECOMP_KBD_AUTO")) { snprintf(g_kbd_text, sizeof g_kbd_text, "%s", getenv("LARECOMP_KBD_AUTO")); g_kbd = 2; }
    while (g_kbd.load() == 1 && !g_rt_unwind) {  // ~60 Hz (a reboot cancels)
        uint64_t t0 = SDL_GetTicks();
        backend_represent();
        uint64_t dt = SDL_GetTicks() - t0;
        if (dt < 16) SDL_Delay((uint32_t)(16 - dt));
    }
    kbd_cut(g_kbd_text, g_kbd_max);  // (whatever entered it: typed, on-screen keys, the test hook)
    bool ok = g_kbd.load() == 2 && g_kbd_text[0];
    if (ok) snprintf(out, cap, "%s", g_kbd_text);
    g_kbd = 0;
    input_reset();
    return ok;
}

// LARECOMP_MENU_FOCUS_LOG=1 (test; tools/menu_focus_sweep.sh): every Down / Up on a page of option rows is checked a
// few frames later against the rows' order and logged "[menu] focus check ... OK / FAIL": the first Down after a tab
// switch (however it came) or the menu opening, and Down from the tab bar, land on the page's first enabled row; Down
// goes to the next row (the last one stays), Up to the row before, and Up from the top row onto the selected tab.
static void focus_check(bool down, bool up, bool any_down, int focused_tab, int tab, const char *tab_name) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_MENU_FOCUS_LOG") != NULL;
    if (!on) return;
    static int shown = -1000, due_in, want, from, prev_focus = -1;  // (want: a row index, -1: the selected tab)
    static bool first_down_due;
    static const char *what;
    if (tab != shown || g_page_fresh_seen) shown = tab, first_down_due = true, g_page_fresh_seen = false, prev_focus = -1;
    int n = opt_row_count(), first = opt_first_row(), focus = opt_focused_row();
    if (any_down && !down) first_down_due = false;  // (a held Down's repeat: the first Down was checked or skipped)
    if ((down || up) && !due_in && n > 0) {
        from = prev_focus, due_in = 4;
        if (down && (first_down_due || from < 0)) want = first, what = first_down_due ? "first Down" : "Down from the tab bar";
        else if (down) want = from + 1 < n ? from + 1 : from, what = "Down";
        else if (from > 0) want = from - 1, what = "Up";
        else if (from == 0) want = -1, what = "Up from the top row";
        else due_in = 0;  // (Up on the tab bar: not a page move)
        if (down) first_down_due = false;
    } else if (down && n == 0 && first_down_due) {
        first_down_due = false;
        LOG("[menu] focus check: first Down on %s SKIP (no option rows)\n", tab_name);
    }
    prev_focus = focus;
    if (!due_in || --due_in) return;
    bool ok = want >= 0 ? focus == want : focused_tab == tab;
    char got[160];
    if (focus >= 0) snprintf(got, sizeof got, "\"%s\"", opt_row_label(focus));
    else snprintf(got, sizeof got, "tab %d", focused_tab);
    char exp[160];
    if (want >= 0) snprintf(exp, sizeof exp, "\"%s\"", opt_row_label(want));
    else snprintf(exp, sizeof exp, "tab %d", tab);
    LOG("[menu] focus check: %s on %s from %s -> %s (want %s) %s\n", what, tab_name,
        from >= 0 ? opt_row_label(from) : "the tab bar", got, exp, ok ? "OK" : "FAIL");
}

// The General tab: the language and the window's behaviour (LAS's General tab less its Link's Awakening rows: text
// speed, blur, the Hero Mode icon, the speedrun timer and LiveSplit)
static void general_draw(float scale) {
    opt_begin("##general", scale);
    opt_section("General");
    {
        // what the game is told the console's language is: its text follows this (runtime/settings.c), and the menus
        // at once. Each language by its own name (the row leaves names it has no translation for as they are). 1.0.0
        // has no Brazilian Portuguese text: the game stays English there.
        const char *code = settings_menu_language(), *auto_name = "English";
        for (int i = 1; i < N_LANGUAGES; i++)
            if (!strcmp(code, g_language_codes[i])) auto_name = g_language_endonyms[i];
        char autol[64];
        snprintf(autol, sizeof autol, L("Auto (%s)"), auto_name);
        const char *names[N_LANGUAGES];
        names[0] = autol;
        for (int i = 1; i < N_LANGUAGES; i++) names[i] = g_language_endonyms[i];
        bool menus_only = strcmp(code, "en-US") && !strcmp(settings_language(), "en-US");
        if (opt_choice("Language", &g_settings.language, names, N_LANGUAGES, LANG_AUTO,
                       menus_only ? "The language of the menus. The game has no text in this language, so it stays English."
                                  : "The language of the menus and the game's text. The game's text changes after a restart."))
            settings_save();
        // in game, the game's text in another language than the one chosen (it reads it as it starts): a button to
        // start it again in the new one, as Frame rate's
        const char *told = rt_boot_language();
        if (g_tabs_in_game && told && strcmp(settings_language(), told)) {
            opt_button_next();
            if (opt_action("Restart game to apply", "",
                           "The game starts again in this language. Progress since your last save is lost.")) {
                LOG("[menu] language %s chosen: the game boots again\n", settings_language());
                settings_save();
                game_restart(RT_REBOOT_GAME);
                set_open(false);
            }
        }
    }
    {
        // which release to play, when game files of two are there (runtime/main.c: versions/ in the data folder). The
        // game code of each is loaded at start, so the choice applies from the next start.
        const char *keys[8], *labels[8];
        int n = rt_game_versions(keys, labels, 8), cur = 0;
        for (int i = 1; i < n; i++)
            if (!strcmp(g_settings.game_version, keys[i])) cur = i;
        if (n > 1 && opt_choice("Game version", &cur, labels, n, 0,
                                "Which release of the game to play. Changes after a restart.")) {
            snprintf(g_settings.game_version, sizeof g_settings.game_version, "%s", cur ? keys[cur] : "");
            settings_save();
        }
        // in game, another version than the one playing chosen: a button to start the game again with it now (user
        // 2026-12-11), as the Mods page's. Its game code loads in a new process (main.c relaunch). (Not on phones and
        // tablets: iOS can't start a process.)
        const char *playing = rt_game_version_playing();
        if (!PLAT_TOUCH && g_tabs_in_game && n > 1 && playing && strcmp(keys[cur], playing)) {
            opt_button_next();
            if (opt_action("Restart game to apply", "",
                           "The game starts again with this version. Progress since your last save is lost.")) {
                LOG("[menu] game version %s chosen: the game starts again\n", labels[cur]);
                settings_save();
                game_restart(RT_REBOOT_RELAUNCH);
                set_open(false);
            }
        }
        // the original release only: its update's game files added from here (add_update.h). Added, the update is
        // the version to play from the next start, which builds its game code first.
        int st = add_update_state();
        if (add_update_wanted() || st != ADD_UPDATE_IDLE) {
            char pct[32] = "";
            if (st == ADD_UPDATE_COPYING) snprintf(pct, sizeof pct, "%d%%", (int)(add_update_progress() * 100));
            const char *value = st == ADD_UPDATE_COPYING ? pct : st == ADD_UPDATE_DONE ? "Restart to play it"
                              : st == ADD_UPDATE_FAILED ? "Not added" : NULL;
            std::string desc = st == ADD_UPDATE_FAILED ? add_update_error()
                             : "Add the update's game files (1.1.0): choose the folder with its exefs and romfs folders. "
                               "The next start builds its game code first.";
            if (opt_action("Add game update", value, desc.c_str()) && st != ADD_UPDATE_COPYING && st != ADD_UPDATE_DONE)
                add_update_reset(), add_update_pick(ui_window());
        }
    }
    if (!PLAT_TOUCH && opt_toggle("Pause on focus lost", &g_settings.pause_unfocused, false,
                                  "The game pauses while its window isn't in front."))
        settings_save();
    if (!PLAT_TOUCH && opt_toggle("Mute on focus lost", &g_settings.mute_unfocused, false,
                                  "The game's sound is muted while its window isn't in front."))
        settings_save();
    if (!PLAT_TOUCH && opt_toggle("Allow background inputs", &g_settings.bg_input, false,
                                  "Controllers keep working while another window is in front. macOS may ask for Input "
                                  "Monitoring permission."))
        input_apply_background(), settings_save();
    opt_end();
}

// The live preview (live_preview.h) of a row on the page shown: instead of the tabs, until it closes. The pages with
// opt_preview rows: Video.
static float g_preview_scale = 1;
static void preview_page(void) {
    if (g_shown_tab == 0) tab_display();
    else if (g_shown_tab == 11) general_draw(ImGui::GetFontSize() / 34);  // (as tab_display's scale)
#if PLAT_TOUCH
    else if (g_tab == 10) touch_tab_draw(g_preview_scale);
#endif
}
bool menu_preview_frame(float scale, ImFont *font, ImFont *font_big) {
    g_preview_scale = scale;
    // (the on-screen controls are mostly along the bottom; the game's X / Y items are along the top)
    preview_place_top(PLAT_TOUCH && g_tab == 10 && strcmp(preview_label(), "Hide X/Y item HUD") != 0);
    return preview_active() && (preview_draw(scale, font, font_big, preview_page), true);
}

#if PLAT_TOUCH
// A menu page's title on a touch screen: an icon in the screen's corner (a notch or a camera hole sits mid-height, clear
// of it). tab: -1000 Settings (a gear), 3 Randomizer (a die), 4 Warp (a map pin), 2 Save Editor (a floppy disk),
// 7 Cosmetics (a paint palette), 5 Cheats (a star)
// (its left edge: 14 px in, or further on an iPhone, clear of the screen's rounded corner)
static float page_corner_x(float scale) {
    float bs = 44 * 1.35f * scale;
    return fmaxf(14 * scale, plastic_corner_clear(12 * scale + bs * 0.5f, bs * 0.5f) - bs * 0.5f);
}
static void page_corner_icon(int tab, float scale) {
    float bs = 44 * 1.35f * scale, ox = page_corner_x(scale), oy = 12 * scale;
    ImVec2 vp = ImGui::GetMainViewport()->Pos, c(vp.x + ox + bs * 0.5f, vp.y + oy + bs * 0.5f);
    // (a page whose X is in a pane (the Randomizer, Warp, Save Editor): level with that X, last frame's)
    if (ImGui::GetFrameCount() - g_plastic_pane_close_frame <= 1) c.y = g_plastic_pane_close_cy;
    float r = bs * 0.42f;
    ImU32 gc = ImGui::ColorConvertFloat4ToU32(plastic_col(plastic_theme().title));
    ImVec4 p = plastic_theme().panel;
    p.w = 1;
    ImU32 cut = ImGui::ColorConvertFloat4ToU32(p);  // (the holes: the paper's colour)
    ImDrawList *gd = ImGui::GetWindowDrawList();
    gd->PushClipRectFullScreen();
    if (tab == -1000) {
        gd->AddCircle(c, r * 0.52f, gc, 32, r * 0.34f);
        for (int k = 0; k < 8; k++) {
            float a = k * 3.14159265f / 4, ca = cosf(a), sa = sinf(a), hw = r * 0.15f;
            ImVec2 in(c.x + ca * r * 0.6f, c.y + sa * r * 0.6f), out(c.x + ca * r, c.y + sa * r);
            gd->AddQuadFilled(ImVec2(in.x - sa * hw * 1.25f, in.y + ca * hw * 1.25f), ImVec2(out.x - sa * hw, out.y + ca * hw),
                              ImVec2(out.x + sa * hw, out.y - ca * hw), ImVec2(in.x + sa * hw * 1.25f, in.y - ca * hw * 1.25f), gc);
        }
    } else if (tab == 3) {
        float e = r * 0.86f, o = e * 0.5f, pr = e * 0.17f;
        gd->AddRectFilled(ImVec2(c.x - e, c.y - e), ImVec2(c.x + e, c.y + e), gc, r * 0.28f);
        const float pip[5][2] = {{-1, -1}, {1, -1}, {0, 0}, {-1, 1}, {1, 1}};  // (a five)
        for (const auto &p : pip) gd->AddCircleFilled(ImVec2(c.x + p[0] * o, c.y + p[1] * o), pr, cut, 16);
    } else if (tab == 4) {
        float hr = r * 0.68f;
        ImVec2 head(c.x, c.y - r * 0.3f);
        gd->AddCircleFilled(head, hr, gc, 32);
        gd->AddTriangleFilled(ImVec2(c.x - hr * 0.86f, head.y + hr * 0.5f), ImVec2(c.x + hr * 0.86f, head.y + hr * 0.5f), ImVec2(c.x, c.y + r), gc);
        gd->AddCircleFilled(head, hr * 0.42f, cut, 24);
    } else if (tab == 7) {
        gd->AddCircleFilled(c, r * 0.95f, gc, 32);
        gd->AddCircleFilled(ImVec2(c.x + r * 0.42f, c.y + r * 0.38f), r * 0.2f, cut, 16);  // (the thumb hole)
        const float well[4][2] = {{-0.48f, -0.1f}, {-0.2f, -0.52f}, {0.3f, -0.48f}, {-0.3f, 0.42f}};  // (the paints)
        for (const auto &w : well) gd->AddCircleFilled(ImVec2(c.x + w[0] * r, c.y + w[1] * r), r * 0.15f, cut, 16);
    } else if (tab == 5) {
        ImVec2 pt[10];  // (a five-pointed star: points and the notches between them)
        for (int k = 0; k < 10; k++) {
            float a = -3.14159265f / 2 + k * 3.14159265f / 5, rr = k & 1 ? r * 0.42f : r;
            pt[k] = ImVec2(c.x + cosf(a) * rr, c.y + sinf(a) * rr);
        }
        for (int k = 0; k < 10; k += 2) gd->AddTriangleFilled(pt[(k + 9) % 10], pt[k], pt[k + 1], gc);
        ImVec2 mid[5] = {pt[1], pt[3], pt[5], pt[7], pt[9]};
        gd->AddConvexPolyFilled(mid, 5, gc);
    } else {
        float e = r * 0.92f;
        ImVec2 a(c.x - e, c.y - e), b(c.x + e, c.y + e);
        gd->AddRectFilled(a, b, gc, r * 0.14f);
        gd->AddRectFilled(ImVec2(c.x - e * 0.5f, a.y + e * 0.08f), ImVec2(c.x + e * 0.5f, a.y + e * 0.72f), cut, r * 0.06f);  // shutter
        gd->AddRectFilled(ImVec2(c.x + e * 0.14f, a.y + e * 0.18f), ImVec2(c.x + e * 0.38f, a.y + e * 0.62f), gc);
        gd->AddRectFilled(ImVec2(c.x - e * 0.66f, c.y + e * 0.08f), ImVec2(c.x + e * 0.66f, b.y), cut, r * 0.06f);  // label
    }
    gd->PopClipRect();
}
#endif

// A page alone on a touch screen (the bar's pages but Settings; the start screen's Randomizer): its icon
// in the corner for a title, the page from the top of the screen, clear of the icon. Returns the indent to undo.
extern "C" float menu_page_corner(int tab, float scale) {
#if PLAT_TOUCH
    page_corner_icon(tab, scale);
    float bs = 44 * 1.35f * scale;
    ImVec2 vp = ImGui::GetMainViewport()->Pos, p = ImGui::GetCursorScreenPos();
    float indent = fmaxf(0, vp.x + page_corner_x(scale) + 8 * scale + bs - p.x);
    ImGui::SetCursorScreenPos(ImVec2(p.x, vp.y + 14 * scale));
    if (indent > 0) ImGui::Indent(indent);
    return indent;
#else
    (void)tab, (void)scale;
    return 0;
#endif
}

// false: nothing of the game is loaded yet - the tabs that need it are greyed out; prelaunch: the start screen's own
// first tab, game files and fonts, drawn by launcher.mm). only: one page alone, without the tab bar (the in-game menu
// bar's pages but Settings).
// Online (runtime/hle/netplay.c): play with a friend on their own PC. Each picks Host or Join, sends their code and
// enters the other's; the host's save and settings are used, and both games restart for it.
static void tab_online(void) {
    opt_begin("##online", ImGui::GetFontSize() / 34);
    NetInfo in;
    net_info(&in);
    static char friend_code[64];
    opt_section("Online");
    if (in.phase == NET_IDLE || in.phase == NET_ENDED) {
        if (in.phase == NET_ENDED && in.status[0]) {
            opt_warn_next();
            opt_value_shown_next();
            opt_action("Status", L(in.status), "What happened last.");
        }
        opt_button_next();
        if (opt_action("Host a game", "", "You're player 1. Your save and settings are used. The game restarts when your "
                       "friend joins."))
            friend_code[0] = 0, net_open(true);
        opt_button_next();
        if (opt_action("Join a game", "", "You're player 2, on your friend's save. Your own saves aren't touched. The "
                       "game restarts when you connect."))
            friend_code[0] = 0, net_open(false);
        opt_end();
        return;
    }
    opt_value_shown_next();
    opt_action("Status", L(in.status), in.host ? "You're player 1." : "You're player 2.");
    if (in.phase == NET_LOOKUP || in.phase == NET_CODE) {
        opt_value_shown_next();
        opt_action("Your code", in.code[0] ? in.code : "...",
                   "Send it to your friend (a message, a chat). It holds your internet address: share it with friends only.");
        if (!in.code[0]) opt_disable_next();
        opt_button_next();
        if (opt_action("Copy your code", "", "Copies your code, to paste in a message to your friend.")) SDL_SetClipboardText(in.code);
        if (in.strict_router) {
            opt_warn_next();
            opt_action("Router", "Strict", "Your router may not let your friend's game in. If connecting fails, try another "
                       "network, or a virtual network app both of you run.");
        }
        if (in.phase != NET_CODE) opt_disable_next();
        opt_text("Friend's code", friend_code, sizeof friend_code, "Paste your friend's code", "The code your friend sent you.");
        if (in.phase != NET_CODE) opt_disable_next();
        opt_button_next();
        if (opt_action("Paste friend's code", "", "Pastes a code you copied.")) {
            char *t = SDL_GetClipboardText();
            if (t) snprintf(friend_code, sizeof friend_code, "%s", t), SDL_free(t);
        }
        static char why[200];
        if (in.phase != NET_CODE || !friend_code[0]) opt_disable_next();
        opt_button_next();
        if (opt_action("Connect", "", "Both of you press Connect, in any order.")) {
            why[0] = 0;
            net_connect(friend_code, why, sizeof why);
        }
        if (why[0]) {
            opt_warn_next();
            opt_value_shown_next();
            opt_action("Code", L(why), "Check the code and try again.");
        }
    }
    if (in.phase == NET_PLAYING) {
        char ping[32], delay[32];
        snprintf(ping, sizeof ping, in.ping_ms < 0 ? "-" : "%d ms", in.ping_ms);
        snprintf(delay, sizeof delay, "%d %s", in.delay, L("frames"));
        opt_value_shown_next();
        opt_action("Ping", ping, "How long a message takes to your friend's game and back.");
        opt_value_shown_next();
        opt_action("Input delay", delay, "Both games use each controller this many frames after it's pressed, so neither "
                   "waits for the other.");
        if (in.out_of_sync) opt_warn_next();
        opt_action("Games", in.out_of_sync ? "Out of sync" : "In sync",
                   in.out_of_sync ? "Your games no longer match. Leave and connect again." : "Both games are the same.");
    }
    opt_button_next();
    if (opt_action(in.phase == NET_PLAYING ? "Leave" : "Cancel", "",
                   in.phase == NET_PLAYING ? "Stops playing online. The game restarts on your own save." : "Stops connecting."))
        net_leave(), friend_code[0] = 0;
    opt_end();
}

// The Settings windows on the desktop: a Back button at the foot (B / Esc too) - g_page_foot is its room under the
// page (0: none), g_back_pressed its click
static float g_page_foot;
static bool g_back_pressed;
static float back_foot(void) { return PLAT_TOUCH ? 0 : ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y; }

static void tabs_body(float scale, bool in_game, void (*prelaunch)(float), int only = -1000) {
    g_tabs_in_game = in_game;
    // (id: the page; -1 = Prelaunch)
    struct Tab { const char *name; int id; bool on; };
    Tab tabs[16];
    int ntabs = 0;
    if (prelaunch) tabs[ntabs++] = {LN("System"), -1, true};
    static const char *names[] = {LN("Video"), LN("Audio"), LN("Save Editor"), LN("Randomizer"), LN("Warp"),
                                  LN("Cheats"), LN("Gameplay"), LN("Cosmetics"), PLAT_TOUCH ? LN("Controller") : LN("Controls"), LN("Quit"),
                                  LN("Touch"), LN("General"), LN("Recording"), LN("Mods"), LN("Online")};
    // General, Controls, Video, Audio, Cheats (ids stay: test hooks; General leads, after the start screen's System).
    // Quit is the in-game menu bar's own entry. LAS's Save Editor, Randomizer, Warp, Gameplay and Cosmetics went with
    // its features (their ids stay unused). 12 is Recording, 14 Online. Touch screens: Touch after General. Mods last.
    // Cheats and Online only in game (greyed out on the start screen); Cheats not while playing online (the host's)
#if PLAT_TOUCH
    static const int order[] = {11, 10, 8, 0, 1, 12, 5, 14, 13};
#else
    static const int order[] = {11, 8, 0, 1, 12, 5, 14, 13};
#endif
    int keep_tab = g_tab;  // (one page alone: the Settings window's tab stays as it was)
    if (only != -1000) tabs[ntabs++] = {names[only], only, true}, g_tab = only;
    else
        for (int i : order) if (i != 12 || REC_AVAILABLE) tabs[ntabs++] = {names[i], i, (in_game || (i != 5 && i != 14)) && !(i == 5 && net_menu_locked())};
    int cur = 0;  // g_tab / g_tab_request hold ids
    for (int i = 0; i < ntabs; i++) if (tabs[i].id == g_tab) cur = i;
    if (!tabs[cur].on) cur = 0;
    // L/R (or Q/E) switch tabs, skipping greyed-out ones and stopping at the first / last (not while typing: Q / E are letters then, and the on-screen
    // keyboard has the controller)
    static const int cycle = getenv("LARECOMP_MENU_TAB_CYCLE") ? atoi(getenv("LARECOMP_MENU_TAB_CYCLE")) : 0;
    static int cycle_frames, cycle_i;  // (test) <frames>: each tab in turn, that many frames each (screenshot series)
    if (cycle > 0 && cycle_frames++ % cycle == 0 && cycle_i < ntabs) g_tab_request_ext = tabs[cycle_i++].id;
    if (g_tab_request_ext >= 0) { g_tab_request = g_tab_request_ext; g_tab_request_ext = -1; }
    bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId), typing = ui_text_busy();
    static int focused_tab = -99;  // the tab the controller's cursor is on (from the frame before; -99: none)
    bool switching = false;  // (L / R this frame: the page changes next frame)
    if (!any_popup && !typing && only == -1000) {
        int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1
                 : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false) ? -1 : 0;
        int i = cur;
        if (step) do i += step; while (i >= 0 && i < ntabs && !tabs[i].on);
        if (step && i >= 0 && i < ntabs) {
            g_tab_request = tabs[i].id;
            // the cursor goes onto the new tab (left behind on the tab bar, A on it switched straight back - user
            // 2026-10-11; left in the old page, it stayed on a row that is gone, and Down went on from where that row
            // had been)
            g_focus_tab = tabs[i].id, g_focus_frames = 0;
            switching = true;
            menu_sfx_play(MENU_SFX_TAB);
        }
    }
    bool down = !any_popup && !typing && (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown) ||
                                          ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown) ||
                                          ImGui::IsKeyPressed(ImGuiKey_DownArrow));
    bool up = !any_popup && !typing && (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp) ||
                                        ImGui::IsKeyPressed(ImGuiKey_GamepadLStickUp) || ImGui::IsKeyPressed(ImGuiKey_UpArrow));
    // The first Down on a page just switched to (L / R, a click or A on a tab, the menu opening), or Down with the
    // cursor on the tab bar: the page's first enabled row, top to bottom - never ImGui's pick from wherever its cursor
    // was (a row of the page before, the tab bar's x). Option rows take it (opt_focus_first); a page without them gets
    // its first control (g_page_focus_next).
    if (ImGui::GetIO().MouseClicked[0]) g_page_fresh = false;  // (the mouse went into the page)
    bool down_from_tab = down && !switching &&
                         ((focused_tab != -99 && ImGui::GetCurrentContext()->NavCursorVisible) || g_page_fresh);
    if (down_from_tab) {
        ImGui::NavMoveRequestCancel();  // (ImGui's own move this frame)
        g_page_fresh = false;
        g_focus_tab = -99, g_focus_frames = 0;  // (the cursor stops going back to the tab)
    }
    opt_focus_first(down_from_tab);
    // Up / Down on a page of option rows: the next / previous row in order (opt_nav_step), not ImGui's spatial pick
    if ((down || up) && !down_from_tab && !switching && opt_nav_step(down ? 1 : -1)) ImGui::NavMoveRequestCancel();
    opt_frame_reset();
    // The cursor moved out of the page (ImGui's pick, applied this frame for last frame's press - Up from the page's
    // top control): onto the selected tab. ImGui's pick was the tab nearest the control's x (Controls, from most
    // rows), or the close button
    ImGuiContext &g = *ImGui::GetCurrentContext();
    ImGuiWindow *root = ImGui::GetCurrentWindow()->RootWindow;
    static bool nav_in_page;  // (the frame before: the cursor on a control of the page - its child windows)
    static ImGuiID tabs_win;  // (the tab bar's own scrolling child, when the tabs don't fit: part of the bar, not the page)
    bool nav_on_bar = g.NavWindow && (g.NavWindow == root || g.NavWindow->ID == tabs_win);
    if (nav_in_page && g.NavJustMovedToId && nav_on_bar && !any_popup) g_focus_tab = -100, g_focus_frames = 0;
    // The tabs: a row of our own pieces (the selected one orange), each a button the controller's cursor can stand on;
    // the selected tab's page under them
    if (g_tab_request != -2)
        for (int k = 0; k < ntabs; k++)
            if (tabs[k].id == g_tab_request && tabs[k].on) g_tab = tabs[k].id;
    g_tab_request = -2;
    if (!tabs[cur].on || tabs[cur].id != g_tab) {
        bool found = false;
        for (int k = 0; k < ntabs; k++) found |= tabs[k].id == g_tab && tabs[k].on;
        if (!found) g_tab = tabs[cur].on ? tabs[cur].id : tabs[0].id;
    }
    if (only == -1000) {
        const PlasticTheme &pt = plastic_theme();
        // the tabs (user 2026-12-11: as Mario Kart World Recomp's, ImGui's tab bar look): boxes rounded at the top, the
        // shown page's a lighter green, a line in its colour under the row; the controller's cursor a gold line round one
        const float kName = 1.0f;
        float gap = 4 * scale, pad = 14 * scale + ImGui::GetFontSize() * 0.5f, th = ImGui::GetFontSize() + 16 * scale;
        float tabs_cut = 0, badge = 0;
        float bar_x = ImGui::GetCursorScreenPos().x, bar_w = ImGui::GetContentRegionAvail().x;
#if PLAT_TOUCH
        {   // the Settings window on a touch screen: a gear in the screen's corner for its title (a notch or a camera
            // hole sits mid-height, clear of it), the tabs beside it on the top row, short of the corner buttons
            // (plastic.mm corner_button)
            float bs = 44 * 1.35f * scale, ox = page_corner_x(scale), oy = 12 * scale;
            ImVec2 vp = ImGui::GetMainViewport()->Pos;
            page_corner_icon(-1000, scale);
            ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(fmaxf(p.x, vp.x + ox + bs + gap), vp.y + oy + (bs - th) * 0.5f));
            tabs_cut = 2 * bs + 8 * scale;  // (the corner buttons, side by side on the tabs' row)
            tabs_cut += fmaxf(0, plastic_corner_clear(oy + bs * 0.5f, bs * 0.5f) - (16 * scale + bs * 0.5f));  // (iPhone: moved in)
        }
#endif
        float tw[16], text_w[16], total = 0, avail = ImGui::GetContentRegionAvail().x - 4 * scale - tabs_cut;
        for (int k = 0; k < ntabs; k++)  // (each tab also sits 2 px right of the cursor: counted, or the bar overflowed)
            text_w[k] = ImGui::CalcTextSize(L(tabs[k].name)).x * kName, total += text_w[k] + badge + (k ? gap : 0) + 2 * scale;
        // a narrow window: tighter tabs; still too wide: on a phone the bar scrolls sideways instead of squeezing them,
        // on the desktop the names (long ones: Russian, German) a little smaller
        const float min_pad = 12 * scale;
        bool scroll = PLAT_TOUCH && total + 2 * min_pad * ntabs > avail;
        if (scroll) pad = min_pad;
        else if (total + 2 * pad * ntabs > avail) pad = fmaxf((avail - total) / (2 * ntabs), 3 * scale);
        float tfs = ImGui::GetFontSize() * kName;
        if (!scroll) {
            float names = total - gap * (ntabs - 1) - (2 * scale + badge) * ntabs;
            float room = avail - gap * (ntabs - 1) - (2 * pad + 2 * scale + badge) * ntabs;
            if (names > room && names > 0) {
                float k = fmaxf(room / names, 0.6f);
                tfs *= k;
                for (int i = 0; i < ntabs; i++) text_w[i] *= k;
            }
        }
        for (int k = 0; k < ntabs; k++) tw[k] = text_w[k] + badge + 2 * pad;
        if (scroll) {
            ImGui::BeginChild("##tabs", ImVec2(avail + 4 * scale, th + 6 * scale), ImGuiChildFlags_NavFlattened,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoBackground);
            tabs_win = ImGui::GetCurrentWindow()->ID;
        }
        ImDrawList *dl = ImGui::GetWindowDrawList();
        static int shown_sel = -99;  // (the selected tab brought into view once, when it changes)
        if (g_focus_tab == -1 && !prelaunch) g_focus_tab = 11;  // (no Prelaunch in game: General, the first tab)
        for (int k = 0; k < ntabs; k++) {
            const Tab &t = tabs[k];
            ImGui::BeginDisabled(!t.on);
            if (k) ImGui::SameLine(0, gap);
            ImVec2 p = ImGui::GetCursorScreenPos();
            p.x += 2 * scale;
            ImGui::SetCursorScreenPos(p);
            ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));  // (the piece shows the cursor)
            ImGui::PushID(t.id + 2);
            bool clicked = ImGui::InvisibleButton("##tab", ImVec2(tw[k], th),
                                                  ImGuiButtonFlags_EnableNav | ImGuiButtonFlags_PressedOnClick);
            menu_sfx_tab_item();
            ImGui::PopID();
            ImGui::PopStyleColor();
            bool focus_here = g_focus_tab == t.id || (g_focus_tab == -100 && t.id == g_tab);
            if (focus_here) {  // the controller's cursor starts on this tab
                ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
                ImGui::SetNavCursorVisible(true);
                // a few frames: the page's child window appearing makes ImGui pick its first widget once it's laid out
                if (++g_focus_frames >= 4) g_focus_tab = -99, g_focus_frames = 0;
                else g_focus_tab = t.id;
                if (scroll) ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeX);
            }
            if (clicked && t.on) g_tab = t.id;
            bool sel = t.id == g_tab;
            if (scroll && sel && shown_sel != t.id) shown_sel = t.id, ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeX);
            bool cursor = ImGui::IsItemFocused() && g.NavCursorVisible, hot = (cursor || ImGui::IsItemHovered()) && !sel && t.on;
            ImVec4 c = sel ? pt.tab_sel : hot ? pt.tab_hot : pt.tab;
            if (!t.on) c.w *= 0.45f;
            ImVec2 ta(p.x, p.y), tb(p.x + tw[k], p.y + th);
            dl->AddRectFilled(ta, tb, ImGui::ColorConvertFloat4ToU32(c), 8 * scale, ImDrawFlags_RoundCornersTop);
            if (cursor) dl->AddRect(ta, tb, ImGui::ColorConvertFloat4ToU32(pt.ring_sel), 8 * scale, ImDrawFlags_RoundCornersTop,
                                    fmaxf(2 * scale, 1.0f));
            ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(tfs, FLT_MAX, 0, L(t.name));
            dl->AddText(ImGui::GetFont(), tfs, ImVec2((ta.x + tb.x - ts.x) * 0.5f, (ta.y + tb.y - ts.y) * 0.5f),
                        t.on ? pt.text : pt.text_dim, L(t.name));
            if (ImGui::IsItemFocused()) focused_tab = t.id;
            else if (focused_tab == t.id) focused_tab = -99;
            ImGui::EndDisabled();
        }
        if (scroll) ImGui::EndChild();
        if (!scroll) {  // the line under the row
            float y = ImGui::GetItemRectMax().y, lw = fmaxf(floorf(2 * scale), 1.0f);
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(bar_x, y - lw), ImVec2(bar_x + bar_w, y),
                                                      ImGui::ColorConvertFloat4ToU32(pt.tab_sel));
        }
    }
    for (int k = 0; k < ntabs; k++) {
        const Tab &t = tabs[k];
        if (t.id != g_tab) continue;
        if (t.id != g_shown_tab) g_shown_tab = t.id, g_page_fresh = true, g_page_focus_next = false;
        ImGui::Dummy(ImVec2(0, 4 * scale));
        ImGui::BeginChild("##page", ImVec2(0, -g_page_foot), ImGuiChildFlags_None,  // (the rest of the window: no hint line)
                          ImGuiWindowFlags_NavFlattened);
        if (g_page_focus_next) {  // (a page without option rows: its first control)
            g_page_focus_next = false;
            ImGui::SetKeyboardFocusHere();
            ImGui::SetNavCursorVisible(true);
        }
        switch (t.id) {
        case -1: prelaunch(scale); break;
        case 0: tab_display(); break;
        case 1: tab_audio(); break;
        case 12: tab_recording(); break;
        case 14: tab_online(); break;
        case 13: tab_mods(in_game); break;
        case 11: general_draw(scale); break;
        case 8: controls_tab_draw(scale); break;
        case 5:
            if (cheats_draw(scale, in_game)) {
                LOG("[menu] Always Rambi switched: the game boots again\n");
                settings_save();
                game_restart(RT_REBOOT_GAME);
                set_open(false);
            }
            break;
#if PLAT_TOUCH
        case 10: touch_tab_draw(scale); break;
#endif
        }
        static const char *scroll_test = getenv("LARECOMP_MENU_SCROLL");  // test hook: page scroll, 0..1
        if (scroll_test) ImGui::SetScrollY(ImGui::GetScrollMaxY() * (float)atof(scroll_test));
        // no enabled option row took the cursor: the page's first control, next frame (SetKeyboardFocusHere: the
        // first item that takes the cursor, in order)
        if (opt_focus_first_left() && down_from_tab) g_page_focus_next = true;
        ImGui::EndChild();
    }
    if (g_page_foot > 0) {  // Back, at the window's foot on the right (as Mario Kart World Recomp's start screen)
        const ImGuiStyle &st = ImGui::GetStyle();
        const char *bt = L("Back");
        float bw = ImGui::CalcTextSize(bt).x + st.FramePadding.x * 4;
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - st.WindowPadding.x - bw);
        if (ImGui::Button(bt, ImVec2(bw, 0))) g_back_pressed = true, menu_sfx_play(MENU_SFX_DECIDE);
    }
    opt_focus_first_left();  // (no page drawn: nothing took it)
    nav_in_page = g.NavWindow && g.NavWindow != g.NavWindow->RootWindow && g.NavWindow->RootWindow == root &&
                  g.NavWindow->ID != tabs_win;
    // (checks: fresh presses only - a held key's repeats come faster than a check's few frames)
    bool down1 = down && (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown, false) ||
                          ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown, false) || ImGui::IsKeyPressed(ImGuiKey_DownArrow, false));
    bool up1 = up && (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp, false) ||
                      ImGui::IsKeyPressed(ImGuiKey_GamepadLStickUp, false) || ImGui::IsKeyPressed(ImGuiKey_UpArrow, false));
    for (int k = 0; k < ntabs; k++)
        if (tabs[k].id == g_tab) focus_check(down1, up1, down, focused_tab, g_tab, tabs[k].name);
    if (only != -1000) g_tab = keep_tab;
}

// The menu's look for a window of the start screen's (its game files window): until menu_style_end
static ImGuiStyle g_style_saved;
void menu_style_begin(float scale) {
    g_style_saved = ImGui::GetStyle();
    style_init();
    style_menu(ImGui::GetStyle());
    ImGui::GetStyle().ScaleAllSizes(scale);
}
void menu_style_end(void) { ImGui::GetStyle() = g_style_saved; }

// only: one page alone (the start screen's Randomizer panel: 3). True when its Back button was pressed.
bool menu_tabs_draw(float scale, ImFont *font, ImFont *font_big, bool in_game, void (*prelaunch)(float), int only) {
    ImFont *f0 = g_font, *f1 = g_font_big;
    g_font = font, g_font_big = font_big;
    ImGuiStyle saved = ImGui::GetStyle();  // the menu's look (the start screen has its own style)
    style_init();
    style_menu(ImGui::GetStyle());
    ImGui::GetStyle().ScaleAllSizes(scale);
    g_page_foot = only == -1000 ? back_foot() : 0;
    tabs_body(scale, in_game, prelaunch, only);
    g_page_foot = 0;
    bool back = g_back_pressed;
    g_back_pressed = false;
    ImGui::GetStyle() = saved;
    g_font = f0, g_font_big = f1;
    return back;
}

// The start screen's Settings: Reset to vanilla beside its close X, as in game (user 2026-11-11). seed: PLAY would
// start a seed. True when Reset was pressed (the caller drops that seed: nothing is running to reboot).
bool menu_reset_corner(float bx, float scale, ImFont *font, ImFont *font_big, bool seed) {
    ImFont *f0 = g_font, *f1 = g_font_big;
    g_font = font, g_font_big = font_big;
    ImGuiStyle saved = ImGui::GetStyle();  // (the question in the menu's look, as menu_tabs_draw's pages)
    style_init();
    style_menu(ImGui::GetStyle());
    ImGui::GetStyle().ScaleAllSizes(scale);
    if (plastic_reset_corner(bx, scale)) ImGui::OpenPopup("##vanilla");
    bool r = vanilla_popup(scale, seed, false);
    ImGui::GetStyle() = saved;
    g_font = f0, g_font_big = f1;
    return r;
}

// The menu bar (in game; its window is drawn in the menu's font), only while no page is open: left / right (d-pad,
// stick, arrows, L / R, Q / E) move the cursor, A / Enter opens the entry, B / Esc closes the menu. The mouse lights
// the entry under it, a click opens it (the page is drawn from the next frame: the press that opened it isn't the
// page's too).
static const char *g_bar_names[BAR_N] = {LN("Settings"), LN("Reset"), LN("Quit"), ""};
// an entry's tab at x, y (w x ph), its name in the current font at size fs
static float bar_badge(float ph) { (void)ph; return 0; }  // (room for an entry's badge: none)
static void bar_entry(ImDrawList *dl, float x, float y, float w, float ph, float pad, float fs, bool sel, bool hot,
                      const char *name, float scale) {
    // (a button, as the Settings window's - the user wants the bar's look to match Settings, 2026-11-03: the cursor's
    // entry lit, in a gold line)
    (void)pad;
    plastic_plank(dl, ImVec2(x, y), ImVec2(x + w, y + ph), bar_badge(ph), ImGui::GetFont(), fs, name, sel ? 3 : hot ? 1 : 0,
                  1.0f, scale);
}

// The bar as a picture at the cursor, as wide as width at most, Settings lit: the start screen's note on opening the
// menu (launcher.mm menu_tip) shows what opens. In the current font, shrunk to fit.
void menu_bar_picture(float width, float scale) {
    float fs = ImGui::GetFontSize(), natural = 0;
    for (int e = 0; e < BAR_CLOSE; e++)
        natural += ImGui::CalcTextSize(L(g_bar_names[e])).x + (2 * 22 + 20) * scale + bar_badge(fs + 20 * scale);
    natural += 2 * 30 * scale + fs + 20 * scale;  // (the frame's insets and the X)
    float k = fminf(1.0f, width / natural), s = scale * k, w = natural * k;
    fs *= k;
    float in = 30 * s, ph = fs + 20 * s, pad = 22 * s, gap = 20 * s, bh = ph + 2 * in;
    ImVec2 a = ImGui::GetCursorScreenPos();
    a.x += (width - w) * 0.5f;
    ImGui::Dummy(ImVec2(width, bh));
    ImDrawList *dl = ImGui::GetWindowDrawList();
    plastic_panel(dl, a, ImVec2(a.x + w, a.y + bh), s);
    float x = a.x + in, y = a.y + in;
    for (int e = 0; e < BAR_CLOSE; e++) {
        float ew = ImGui::CalcTextSize(L(g_bar_names[e])).x * k + 2 * pad + bar_badge(ph);
        bar_entry(dl, x, y, ew, ph, pad, fs, e == BAR_SETTINGS, false, L(g_bar_names[e]), s);
        x += ew + gap;
    }
    // the close X (as plastic_close_button draws it)
    const PlasticTheme &pt = plastic_theme();
    float bx = ph, m = bx * 0.32f, th = 2.6f * s * 1.5f, dy = -1 * s;
    ImVec2 p(a.x + w - in - bx, y);
    plastic_pill(dl, p, ImVec2(p.x + bx, p.y + bx), bx * 0.5f, pt.row, 6 * s, 1.0f, s, false);
    dl->AddLine(ImVec2(p.x + m, p.y + m + dy), ImVec2(p.x + bx - m, p.y + bx - m + dy), pt.text, th);
    dl->AddLine(ImVec2(p.x + bx - m, p.y + m + dy), ImVec2(p.x + m, p.y + bx - m + dy), pt.text, th);
}

static double g_bar_t0 = -1;  // when the bar began to drop (-1: not shown - the menu is closed or a page is open)
static void bar_draw(ImGuiIO &io, float scale) {
    const PlasticTheme &pt = plastic_theme();
    double now = ImGui::GetTime();
    if (g_bar_t0 < 0) g_bar_t0 = now;
    float e = fminf((float)(now - g_bar_t0) / 0.18f, 1);  // (drops down from above the screen, slowing as it lands)
    e = 1 - (1 - e) * (1 - e) * (1 - e);
    ImGui::PushFont(g_menu_font);
    float fs = ImGui::GetFontSize(), in = 30 * scale, ph = fs + 20 * scale, m = 12 * scale;
    // (phones: inside the safe area sideways, the wider side inset on both sides; the top is free in landscape)
    float sx = PLAT_TOUCH ? (float)fmaxf(g_safe_l, g_safe_r) : 0;
    float bh = ph + 2 * in, top = m - (1 - e) * (bh + m);
    ImGui::SetNextWindowPos(ImVec2(m + sx, top), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x - 2 * (m + sx), bh), ImGuiCond_Always);
    ImGui::Begin("##bar", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    // the keys
    if (!ui_text_busy() && g_ask < 0 && g_notice.empty()) {
        auto pressed = [](ImGuiKey a, ImGuiKey b, ImGuiKey c) {
            return ImGui::IsKeyPressed(a) || ImGui::IsKeyPressed(b) || ImGui::IsKeyPressed(c);
        };
        int step = pressed(ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow) ||
                           ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1
                   : pressed(ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_LeftArrow) ||
                           ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false) ? -1 : 0;
        if (step) g_bar_cur = (g_bar_cur + step + BAR_N) % BAR_N, menu_sfx_play(MENU_SFX_CURSOR);
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false) || ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
            ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) || ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
            if (g_bar_cur == BAR_CLOSE) set_open(false);
            else page_open(g_bar_cur), menu_sfx_play(MENU_SFX_DECIDE);
        } else if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            set_open(false);
    }
    // the entries: a row from the left, the cursor's lit as the selected tab is
    static ImVec2 last_mouse(-1, -1);  // (not io.MouseDelta: none for the mouse's first move)
    bool mouse_moved = io.MousePos.x != last_mouse.x || io.MousePos.y != last_mouse.y;
    last_mouse = io.MousePos;
    float x = wp.x + in, y = wp.y + in, pad = 22 * scale, gap = 20 * scale;
    // too wide for the bar (eight entries: long names - Russian, German - on a phone's larger menu): tighter entries,
    // then the names a little smaller, as the Settings tabs do (tabs_body)
    float text_w[BAR_CLOSE], names_w = 0, tfs = fs;
    for (int k = 0; k < BAR_CLOSE; k++) names_w += text_w[k] = ImGui::CalcTextSize(L(g_bar_names[k])).x;
    float room = ws.x - 2 * in - ph - (gap + bar_badge(ph)) * BAR_CLOSE;  // (the close X, the gaps and the barrels)
    if (names_w + 2 * pad * BAR_CLOSE > room) pad = fmaxf((room - names_w) / (2 * BAR_CLOSE), 8 * scale);
    if (names_w + 2 * pad * BAR_CLOSE > room && names_w > 0) {
        float k = fmaxf((room - 2 * pad * BAR_CLOSE) / names_w, 0.6f);
        tfs *= k;
        for (float &t : text_w) t *= k;
    }
    for (int k = 0; k < BAR_CLOSE; k++) {
        float tw = text_w[k], w = tw + 2 * pad + bar_badge(ph);
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        ImGui::PushID(k);
        bool clicked = ImGui::InvisibleButton("##entry", ImVec2(w, ph), ImGuiButtonFlags_PressedOnClick);
        ImGui::PopID();
        bool hot = ImGui::IsItemHovered();
        if (hot && mouse_moved && g_bar_cur != k) g_bar_cur = k, menu_sfx_play(MENU_SFX_CURSOR);
        if (clicked) page_open(k), menu_sfx_play(MENU_SFX_DECIDE);
        bar_entry(dl, x, y, w, ph, pad, tfs, k == g_bar_cur, hot, L(g_bar_names[k]), scale);
        x += w + gap;
    }
    // the close X at the right end (the cursor on it: a ring round it)
    float bx = ph;
    ImVec2 xp(wp.x + ws.x - in - bx, y);
    if (g_bar_cur == BAR_CLOSE)
        plastic_pill(dl, ImVec2(xp.x - 5 * scale, xp.y - 5 * scale), ImVec2(xp.x + bx + 5 * scale, xp.y + bx + 5 * scale),
                     bx * 0.5f + 5 * scale, pt.tab_sel, 7 * scale, 1.0f, scale, true);
    ImGui::SetCursorScreenPos(xp);
    if (plastic_close_button(bx, scale)) set_open(false);
    if (ImGui::IsItemHovered() && mouse_moved && g_bar_cur != BAR_CLOSE)
        g_bar_cur = BAR_CLOSE, menu_sfx_play(MENU_SFX_CURSOR);
    ImGui::End();
    ImGui::PopFont();
}

// Show FPS > Show advanced information (user 2026-11-12): the frame rate counter as a developer overlay, in the
// counter's corner - the frame rate (and the game's own under Frame Generation), the last 2 s of game frame times
// against the frame pacing target, the game thread's, the render thread's and the GPU's busy share of a frame,
// Dynamic's resolution, memory, the renderer's work per frame, shader builds and where the game is. A see-through box
// as the plain counter's, not the menus' plastic. (hud_stats.h: what it reads; called inside the "##fps" corner set up)
extern "C" const char *game_level_name(void);    // hle/widescreen.c
extern "C" bool game_camera_zone_id(uint32_t *id);
// Show FPS's counter (user 2026-11-12): the frame rate alone in the advanced overlay's box, its number bright and "fps"
// dim beside it (it showed Dynamic's resolution under it too: that's the advanced overlay's now)
static void fps_box(float scale) {
    const float fk = 1.5f;  // (as the advanced overlay)
    scale *= fk;
    ImGui::SetNextWindowBgAlpha(0.62f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8 * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * scale, 9 * scale));
    ImGui::Begin("##fps", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                    ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImFont *font = ImGui::GetFont();
    float big = ImGui::GetFontSize() * fk, small = big * 0.5f;
    char b[32];
    snprintf(b, sizeof b, "%.0f", g_ov_cache ? g_fps_shown : ImGui::GetIO().Framerate);
    ImVec2 p = ImGui::GetCursorScreenPos();
    float nw = font->CalcTextSizeA(big, FLT_MAX, 0, b).x, gap = small * 0.4f;
    dl->AddText(font, big, p, IM_COL32(255, 255, 255, 255), b);
    dl->AddText(font, small, ImVec2(p.x + nw + gap, p.y + big - small * 1.25f), IM_COL32(180, 178, 169, 255), "fps");
    ImGui::Dummy(ImVec2(nw + gap + font->CalcTextSizeA(small, FLT_MAX, 0, "fps").x, big));
    ImGui::End();
    ImGui::PopStyleVar(2);
}

static void perf_overlay(float scale) {
    // half as big again as the menus' scale at every size (user 2026-11-12: easier to read), as long as the box fits
    // the window's height
    const float fk = fmaxf(1.0f, fminf(1.5f, ImGui::GetIO().DisplaySize.y * 0.9f / (330 * scale)));
    scale *= fk;  // (the fonts are drawn at the menus' scale: their sizes take fk below)
    PaceHud ph;
    RendererHud rh;
    pace_hud(&ph);
    renderer_hud(&rh);
    // per frame / per second figures, over half-second windows
    static uint64_t w_frames, w_draws, w_passes, w_disp, w_comp;
    static double w_comp_ms, w_t;
    static double draws, passes, disp, comp_s, comp_ms_s;
    double now = ImGui::GetTime();
    if (now - w_t >= 0.5) {
        double df = (double)(ph.frames - w_frames), dt = now - w_t;
        if (w_t > 0 && df > 0) {
            draws = (rh.draws - w_draws) / df, passes = (rh.passes - w_passes) / df, disp = (rh.dispatches - w_disp) / df;
            comp_s = (rh.compiles - w_comp) / dt, comp_ms_s = rh.compile_ms >= 0 ? (rh.compile_ms - w_comp_ms) / dt : -1;
        }
        w_frames = ph.frames, w_draws = rh.draws, w_passes = rh.passes, w_disp = rh.dispatches, w_comp = rh.compiles;
        w_comp_ms = rh.compile_ms, w_t = now;
    }

    const ImU32 c_text = IM_COL32(255, 255, 255, 255), c_dim = IM_COL32(180, 178, 169, 255);
    const ImU32 c_ok = IM_COL32(151, 196, 89, 255), c_warn = IM_COL32(239, 159, 39, 255), c_bad = IM_COL32(240, 149, 149, 255);
    ImFont *font = ImGui::GetFont();
    float big = ImGui::GetFontSize() * fk, small = big * 0.5f;
    auto width = [&](float size, const char *t) { return font->CalcTextSizeA(size, FLT_MAX, 0, t).x; };

    // what it shows, first: the box is as wide as its widest row (a wider font or a longer translation, Android's
    // "Draws / passes / dispatches" ran into its value) and its footer, 250 at least
    double shown = g_ov_cache ? g_fps_shown : ImGui::GetIO().Framerate;
    char fps_n[16], head[96];
    snprintf(fps_n, sizeof fps_n, "%.0f", shown);
    // the frame's work against the target's time (user 2026-11-12, as Metal HUD: "8 / 16.7 ms" has room to spare; the
    // frame's own time sits at the target while it keeps up): 60's; under Frame Generation the game's own frame
    // rate before it
    float target = 16.7f;
    if (g_settings.frame_interp && ph.fps > 0 && shown > ph.fps * 1.3)
        snprintf(head, sizeof head, L("%.0f game, %.1f / %.1f ms"), ph.fps, ph.work_ms, target);
    else snprintf(head, sizeof head, "%.1f / %.1f ms", ph.work_ms, target);
    struct Line { const char *label; char value[80]; ImU32 col; };
    Line lines[8];
    int nl = 0;
    auto add = [&](const char *label, ImU32 col) -> char * {
        Line &l = lines[nl++];
        l.label = label, l.col = col, l.value[0] = 0;
        return l.value;
    };
    int rw = 0, rh2 = 0;  // (the size the game draws at, whatever Internal resolution is; Dynamic's share of it too)
    output_scale_render_size(&rw, &rh2);
    if (rw > 0) {
        if (g_settings.dyn_res && fsr_mode_share(g_settings.fsr_mode) <= 0)
            snprintf(add(L("Resolution"), c_text), 80, "%dx%d  %.0f%%", rw, rh2, output_scale_dynamic_factor() * 100);
        else snprintf(add(L("Resolution"), c_text), 80, "%dx%d", rw, rh2);
    }
    if (uint64_t ram = plat_mem_used_bytes()) snprintf(add(L("Memory"), c_text), 80, "%.1f GB", ram / 1073741824.0);
    if (rh.gpu_bytes) snprintf(add(L("GPU memory"), c_text), 80, "%.1f GB", rh.gpu_bytes / 1073741824.0);
    snprintf(add(L("Textures"), c_text), 80, "%d  %.0f MB", rh.textures, rh.texture_bytes / 1048576.0);
    snprintf(add(L("Draws / passes / dispatches"), c_text), 80, "%.0f / %.0f / %.0f", draws, passes, disp);
    {
        char *v = add(L("Shaders built"), comp_s > 0 ? c_warn : c_text);
        if (comp_ms_s >= 0) snprintf(v, 80, L("%.0f a second, %.0f ms"), comp_s, comp_ms_s);
        else snprintf(v, 80, L("%.0f a second"), comp_s);
    }
    if (game_in_play()) {
        uint32_t zone;
        char *v = add(L("Level"), c_text);
        if (game_camera_zone_id(&zone)) snprintf(v, 80, "%s  %X", game_level_name(), zone);
        else snprintf(v, 80, "%s", game_level_name());
    }
    // the system's name and version, short (user 2026-11-12): plat_system_info's up to its details - "macOS 15.4",
    // "Windows 11", "Android 15" (not the phone's model and kernel), "Debian GNU/Linux 12" - and a long Linux name
    // cut at 24 characters
    static char os_name[64];
    if (!os_name[0]) {
        PlatSysInfo si = {};
        plat_system_info(&si);
        snprintf(os_name, sizeof os_name, "%s", si.os);
        os_name[strcspn(os_name, "(,")] = 0;
        for (size_t n = strlen(os_name); n && os_name[n - 1] == ' '; n--) os_name[n - 1] = 0;
        if (strlen(os_name) > 24) strcpy(os_name + 21, "...");  // (os-release names are ASCII)
    }
    char foot[256];
    snprintf(foot, sizeof foot, "%s · %s · %s", rh.gpu_name ? rh.gpu_name : "", rh.backend ? rh.backend : "", os_name);
    float gap = small * 1.2f, w = fmaxf(250 * scale, width(small * 0.9f, foot));
    w = fmaxf(w, width(big, fps_n) + small * 0.4f + width(small, "fps") + gap + width(small, head));
    for (int i = 0; i < nl; i++) w = fmaxf(w, width(small, lines[i].label) + gap + width(small, lines[i].value));

    ImGui::SetNextWindowBgAlpha(0.62f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8 * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * scale, 9 * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6 * scale, 2 * scale));
    ImGui::Begin("##fps", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                    ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    auto text = [&](ImVec2 at, float size, ImU32 col, const char *t) { dl->AddText(font, size, at, col, t); };
    ImVec2 p = ImGui::GetCursorScreenPos();
    float y = p.y;

    // the frame rate shown (under Frame Generation the in-betweens too), the work / target pair on the right
    text(ImVec2(p.x, y), big, c_text, fps_n);
    text(ImVec2(p.x + width(big, fps_n) + small * 0.4f, y + big - small * 1.25f), small, c_dim, "fps");
    text(ImVec2(p.x + w - width(small, head), y + big - small * 1.25f), small, c_dim, head);
    y += big + 4 * scale;

    // the game frames' times: a line against the target, spikes in amber
    float gh = 38 * scale, top_ms = target * 2.5f;
    dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w, y + gh), IM_COL32(255, 255, 255, 18), 3 * scale);
    float ty = y + gh - gh * target / top_ms;
    for (float dx = 0; dx < w; dx += 6 * scale)
        dl->AddLine(ImVec2(p.x + dx, ty), ImVec2(p.x + fminf(dx + 3 * scale, w), ty), IM_COL32(255, 255, 255, 60), 1);
    if (ph.n > 1) {
        float step = w / (HUD_FRAMES - 1);
        for (int i = 1; i < ph.n; i++) {
            float x0 = p.x + w - (ph.n - i) * step, x1 = x0 + step;
            float y0 = y + gh - gh * fminf(ph.frame_ms[i - 1], top_ms) / top_ms;
            float y1 = y + gh - gh * fminf(ph.frame_ms[i], top_ms) / top_ms;
            dl->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), ph.frame_ms[i] > target * 1.5f ? c_warn : c_ok, 1.5f * scale);
        }
    }
    y += gh + 6 * scale;

    // busy shares: a bar and its percent each (green, amber past 75%, red past 95%: the frame no longer fits)
    float lw = fmaxf(width(small, L("Game")), fmaxf(width(small, L("Render")), width(small, "GPU"))) + small;
    float bw = w - lw - width(small, "100%") - small;
    char r[32];
    auto bar = [&](const char *label, double pct) {
        text(ImVec2(p.x, y), small, c_dim, label);
        float bx = p.x + lw, by = y + small * 0.35f, bh = small * 0.4f;
        dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(255, 255, 255, 46), bh * 0.5f);
        if (pct >= 0) {
            ImU32 c = pct > 95 ? c_bad : pct > 75 ? c_warn : c_ok;
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw * (float)fmin(pct, 100) / 100, by + bh), c, bh * 0.5f);
            snprintf(r, sizeof r, "%.0f%%", pct);
        } else snprintf(r, sizeof r, "-");
        text(ImVec2(p.x + w - width(small, r), y), small, c_text, r);
        y += small * 1.25f;
    };
    bar(L("Game"), ph.cpu_game);
    if (ph.cpu_render >= 0) bar(L("Render"), ph.cpu_render);
    bar("GPU", ph.gpu);
    y += 3 * scale;

    for (int i = 0; i < nl; i++) {  // label / value lines
        text(ImVec2(p.x, y), small, c_dim, lines[i].label);
        text(ImVec2(p.x + w - width(small, lines[i].value), y), small, lines[i].col, lines[i].value);
        y += small * 1.25f;
    }
    y += 2 * scale;
    text(ImVec2(p.x, y), small * 0.9f, c_dim, foot);
    y += small * 1.1f;

    ImGui::Dummy(ImVec2(w, y - p.y));
    ImGui::End();
    ImGui::PopStyleVar(3);
}

// Whether menu_render draws anything: the menu, the keyboard, an overlay (FPS, the touch controls).
// Before the game's first frame (a first start's shader preparation: shader_prep_boot): "Preparing shaders" and a bar
// in the middle of the black window. done < 0: not shown.
static std::atomic<int> g_status_done{-1}, g_status_total{0};
extern "C" void menu_status(int done, int total) { g_status_total = total, g_status_done = done; }
static void status_draw(float scale) {
    int done = g_status_done.load(), total = g_status_total.load();
    ImGuiIO &io = ImGui::GetIO();
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImFont *font = g_font_big ? g_font_big : ImGui::GetFont();
    float fs = ImGui::GetFontSize() * 1.2f, cx = io.DisplaySize.x * 0.5f, cy = io.DisplaySize.y * 0.5f;
    const char *t = L("Preparing shaders");
    ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, t);
    dl->AddText(font, fs, ImVec2(cx - ts.x * 0.5f, cy - ts.y - 14 * scale), IM_COL32(255, 255, 255, 255), t);
    float w = fminf(io.DisplaySize.x * 0.5f, 720 * scale), h = 10 * scale, f = total > 0 ? (float)done / (float)total : 0;
    ImVec2 a(cx - w * 0.5f, cy + 10 * scale), b(cx + w * 0.5f, cy + 10 * scale + h);
    dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 48), h * 0.5f);
    if (f > 0) dl->AddRectFilled(a, ImVec2(a.x + w * fminf(f, 1.0f), b.y), IM_COL32(255, 255, 255, 230), h * 0.5f);
}

static bool render_needed(bool open, bool kbd, bool touch) {
    return open || kbd || g_settings.show_fps || g_settings.input_display || touch || g_status_done.load() >= 0 ||
           rec_running() || rec_error_recent();
}

// (runtime/ui/input_display.mm)
ImFont *menu_overlay_font(void) { return g_font ? g_font : ImGui::GetFont(); }
ImGuiContext *menu_overlay_context(void) { return g_inited ? g_ctx : NULL; }

#ifdef __APPLE__
void menu_render(id<MTLDevice> dev, id<MTLCommandBuffer> cb, id<MTLTexture> target) {
    const double tw = target.width, th = target.height;
#else
void menu_render(void *cmd, uint32_t target_w, uint32_t target_h) {
    const double tw = target_w, th = target_h;
#endif
    notice_take();  // (a save failed: the menu opens with it)
    bool open = g_open.load();
    bool kbd = g_kbd.load() == 1;
#ifdef __APPLE__
    plastic_perf_note(cb, open);  // (LARECOMP_UI_PERF test only)
#else
    plastic_perf_note_vk(open);
#endif
    // (on-screen controls: mobile/touch_controls.mm; also under the live preview of their own settings)
    bool touch = (!open && !kbd && touch_visible()) || (PLAT_TOUCH && open && preview_active() && g_tab == 10 && g_settings.touch_mode != 2);
    // (the stick / D-pad takes the thumb on the Movement row's preview only: on the others the panel may sit over it)
    touch_preview_play(PLAT_TOUCH && open && preview_active() && g_tab == 10 && g_settings.touch_mode != 2 &&
                       !strcmp(preview_label(), "Movement"));
    if (!render_needed(open, kbd, touch)) {
        if (g_inited) { pthread_mutex_lock(&q_lock); q_events.clear(); pthread_mutex_unlock(&q_lock); }
        g_ov_same = 0;  // (shown again: built afresh first)
        return;
    }
#ifdef __APPLE__
    if (!g_inited) init(dev);
#else
    if (!g_inited) init();
#endif
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)tw, (float)th);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    static double last;
    // (nanoseconds: two images drawn within a millisecond - an in-between and its frame on Vulkan - counted the gap as
    // 1/60 s, and 120 images a second showed as 70 fps)
    double now = SDL_GetTicksNS() / 1e9;
    io.DeltaTime = last > 0 && now > last ? (float)(now - last) : 1.0f / 60;
    last = now;
    if (g_ov_cache < 0) g_ov_cache = !getenv("LARECOMP_OVERLAY_CACHE") || atoi(getenv("LARECOMP_OVERLAY_CACHE")) != 0;
    char key[sizeof g_ov_key];
    key[0] = 0;
    if (g_ov_cache) {
        fps_note(now, io.DeltaTime);
        // (only the FPS counter; input only reaches ImGui while the menu or the name entry is up)
        // (not the advanced overlay: it changes every frame)
        if (!open && !kbd && !touch && !(g_settings.show_fps && g_settings.fps_advanced) && g_status_done.load() < 0) {
            pthread_mutex_lock(&q_lock);
            bool events = !q_events.empty();
            pthread_mutex_unlock(&q_lock);
            int rw = 0, rh = 0;  // (Dynamic: the render size shown with the frame rate)
            if (g_settings.show_fps && g_settings.dyn_res && fsr_mode_share(g_settings.fsr_mode) <= 0) output_scale_render_size(&rw, &rh);
            RecStats rs;  // (the REC mark: its time, pause and size)
            rec_stats(&rs);
            InputShown in = {};  // (the input display: what it shows, and how the buttons are named)
            if (g_settings.input_display) input_shown(&in);
            if (!events) snprintf(key, sizeof key, "%.0fx%.0f fps %d %.0f %dx%d rec %d %d %llu in %d %x %d %d %d %d %d",
                                  tw, th, (int)g_settings.show_fps, g_settings.show_fps ? g_fps_shown : 0.0, rw, rh,
                                  rs.running ? (int)rs.seconds : rec_error_recent() ? -2 : -1, (int)rs.paused,
                                  (unsigned long long)(rs.bytes / 1000000), g_settings.input_display, in.b, in.lx, in.ly,
                                  g_settings.prompts, input_pad_family(), g_settings.face_by_label);
        }
        ImDrawData *dd = ImGui::GetDrawData();
        if (key[0] && g_ov_same >= 3 && !strcmp(key, g_ov_key) && dd && dd->Valid) {
            g_text_busy = false;  // (the menu is closed)
#ifdef __APPLE__
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
            rp.colorAttachments[0].texture = target;
            rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            ImGui_ImplMetal_NewFrame(rp);  // (the backend's target description only)
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            ImGui_ImplMetal_RenderDrawData(dd, cb, enc);
            [enc endEncoding];
#else
            void *oc = vk_overlay_begin(cmd);  // (as below)
            ImGui_ImplVulkan_RenderDrawData(dd, (VkCommandBuffer)oc);
            vk_overlay_end(cmd, oc);
#endif
            return;
        }
        if (key[0] && !strcmp(key, g_ov_key)) g_ov_same++;
        else { memcpy(g_ov_key, key, sizeof key); g_ov_same = key[0] ? 1 : 0; }
    }
    drain_events(io);
    // fonts are built at 34/56 px for a ~1080 px tall output; scale to the window (phones: kUi larger)
    float scale = (float)(th / 1080.0) * kUi;
    if (scale < 0.45f) scale = 0.45f;
    io.FontGlobalScale = scale;
    // a drag / flick: this frame's scroll, applied after NewFrame (touch_scroll_apply)
    float touch_px = g_touch.frame(io.DeltaTime, [&](float x, float y) { io.AddMousePosEvent(x, y); },
                                   [&](bool down) { io.AddMouseButtonEvent(0, down); });

#ifdef __APPLE__
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = target;
    rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
#endif
    // spacing/rounding follow the output size too (style tuned for 1080 p)
    // (the overlays' style, and the menu's: the parchment colours only while the menu / name entry is drawn)
    static ImGuiStyle base, ov_style, menu_style;
    static float style_scale = -1;
    if (style_scale < 0) base = ImGui::GetStyle();
    if (fabsf(style_scale - scale) > 0.01f) {
        ov_style = base;
        ov_style.ScaleAllSizes(scale);
        menu_style = base;
        style_menu(menu_style);
        menu_style.ScaleAllSizes(scale);
        style_scale = scale;
    }
    ImGui::GetStyle() = ov_style;
    if (i18n_fonts_stale(io.Fonts)) {  // (the Language setting changed: the glyphs of the new one)
        load_fonts();
#ifdef __APPLE__
        ImGui_ImplMetal_DestroyFontsTexture();
        ImGui_ImplMetal_CreateFontsTexture(g_dev);
#else
        vk_imgui_fonts_rebuild();
#endif
    }
#ifdef __APPLE__
    ImGui_ImplMetal_NewFrame(rp);
#else
    ImGui_ImplVulkan_NewFrame();
#endif
    ImGui::NewFrame();
    g_touch.scroll_apply(touch_px);

    if (g_settings.show_fps) {
        int c = g_settings.show_fps;
        bool right = c == FPS_TOP_RIGHT || c == FPS_BOTTOM_RIGHT, bottom = c == FPS_BOTTOM_LEFT || c == FPS_BOTTOM_RIGHT;
        float m = 16 * scale;
        ImGui::SetNextWindowPos(ImVec2(right ? io.DisplaySize.x - m : m, bottom ? io.DisplaySize.y - m : m), 0,
                                ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));
        if (g_settings.fps_advanced) perf_overlay(scale);
        else fps_box(scale);
    }
    if (!open) input_display_overlay(scale);  // (not over the menu: the game gets no buttons while it's open)

    if (rec_running() || rec_error_recent()) {  // (F12, runtime/record.h; drawn over the window only, never in the
        // video) - the opposite top corner to a top-right frame rate counter. A recording that couldn't start says why.
        float m = 20 * scale, r = 9 * scale;
        bool left = g_settings.show_fps == FPS_TOP_RIGHT;
        ImFont *f = g_font_big ? g_font_big : ImGui::GetFont();
        float fs = 22 * scale;
        int t = (int)rec_seconds();
        char label[256];
        RecStats st;
        rec_stats(&st);
        char size[32];
        rec_size_text(size, sizeof size, (double)st.bytes);
        if (rec_running()) snprintf(label, sizeof label, "%s %d:%02d  %s", st.paused ? L("PAUSED") : "REC", t / 60, t % 60, size);
        else snprintf(label, sizeof label, "%s %s", L("Couldn't record:"), rec_last_error());
        ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0, label);
        float x = left ? m : io.DisplaySize.x - m - ts.x - 2.6f * r;
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled(ImVec2(x - 0.6f * r, m - 0.5f * r), ImVec2(x + 2.6f * r + ts.x + 0.4f * r, m + 2.5f * r),
                          IM_COL32(0, 0, 0, 140), r);
        if (rec_paused()) {  // (two bars: paused)
            dl->AddRectFilled(ImVec2(x + 0.2f * r, m + 0.1f * r), ImVec2(x + 0.8f * r, m + 1.9f * r), IM_COL32(255, 255, 255, 255));
            dl->AddRectFilled(ImVec2(x + 1.2f * r, m + 0.1f * r), ImVec2(x + 1.8f * r, m + 1.9f * r), IM_COL32(255, 255, 255, 255));
        } else dl->AddCircleFilled(ImVec2(x + r, m + r), r, IM_COL32(230, 40, 40, 255));
        dl->AddText(f, fs, ImVec2(x + 2.4f * r, m + r - ts.y * 0.5f), IM_COL32(255, 255, 255, 255), label);
    }

    {   // online play (runtime/hle/netplay.c): waiting for the friend's game, out of sync, or the session ended
        NetInfo ni;
        net_info(&ni);
        static double ended_at = -1;
        static NetPhase last = NET_IDLE;
        if (ni.phase == NET_ENDED && last == NET_PLAYING) ended_at = ImGui::GetTime();
        last = ni.phase;
        const char *msg = ni.phase == NET_PLAYING && ni.waiting ? L("Waiting for your friend...")
                        : ni.phase == NET_PLAYING && ni.out_of_sync ? L("Out of sync with your friend")
                        : ended_at >= 0 && ImGui::GetTime() - ended_at < 8 ? ni.status : NULL;
        if (msg && msg[0]) {
            ImFont *f = g_font_big ? g_font_big : ImGui::GetFont();
            float fs = 22 * scale, m = 20 * scale, pad = 10 * scale;
            ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0, msg);
            float x = (io.DisplaySize.x - ts.x) * 0.5f;
            ImDrawList *dl = ImGui::GetForegroundDrawList();
            dl->AddRectFilled(ImVec2(x - pad, m - pad * 0.6f), ImVec2(x + ts.x + pad, m + ts.y + pad * 0.6f), IM_COL32(0, 0, 0, 160), pad);
            dl->AddText(f, fs, ImVec2(x, m), IM_COL32(255, 255, 255, 255), msg);
        }
    }

    if (g_status_done.load() >= 0) status_draw(scale);

    if (touch) touch_draw(ImGui::GetBackgroundDrawList(), io.DisplaySize.x, io.DisplaySize.y, g_font_big ? g_font_big : ImGui::GetFont(),
                          g_menu_font_big ? g_menu_font_big : ImGui::GetFont());

    if (open || kbd) {  // (the menu's colours; its windows, popups and buttons as plastic pieces)
        ImGui::GetStyle() = menu_style;
        plastic_widgets(true);
    }
    if (!open || preview_active()) g_bar_t0 = -1;
    if (open && preview_active()) {  // (the live preview: the game, a panel at the bottom)
        if (PLAT_TOUCH) preview_safe_area(g_safe_l, g_safe_t, g_safe_r, g_safe_b);  // (the menu window's)
        menu_preview_frame(scale, g_menu_font, g_menu_font_big);
        menu_sfx_frame(true);
    } else if (open) {
        // A page open: the bar goes up and the page has the whole screen (user 2026-11-03); B brings the bar down again
        int page = g_page.load();
        if (page < 0) bar_draw(io, scale), ask_popup(scale), notice_popup(scale);
        else g_bar_t0 = -1;
        static int shown = -1;  // (a page just opened takes ImGui's focus)
        if (page < 0) shown = -1;
        if (page >= 0) {
            // dim the game behind the page (the bar alone leaves it as it is)
            ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize,
                                                          IM_COL32(0, 0, 0, (int)(plastic_theme().dim * 255)));
            if (page != shown) ImGui::SetNextWindowFocus(), shown = page;
            // (as Mario Kart World Recomp's menu window: the game shows round it)
            float w = fminf(io.DisplaySize.x * 0.88f, 1400 * scale), h = fminf(io.DisplaySize.y * 0.86f, 820 * scale);
            ImVec2 centre(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
#if PLAT_TOUCH
            ImGuiWindowFlags page_flags = ImGuiWindowFlags_NoBackground;
            {   // phones and tablets: the paper fills the screen, the window (what's on it) stays clear of a camera cutout,
                // on its own side only. Top to bottom it takes the whole screen: in landscape nothing is in the way
                // there (Android's bars are hidden but still reported), and past the edges by the window's padding, so
                // the page runs to them.
                float sl = g_cushion_l, pad = ImGui::GetStyle().WindowPadding.y, top = 14 * scale - pad;
                g_plastic_corner_r = touch_corner_radius(g_safe_l, g_safe_r);  // (the corner buttons keep off the curve)
                // (to the screen's right edge, for the corner buttons: what's on the page keeps the inset, below)
                w = io.DisplaySize.x - sl, h = io.DisplaySize.y + pad - 8 * scale - top;
                centre = ImVec2(sl + w * 0.5f, top + h * 0.5f);
                plastic_panel_full(ImGui::GetBackgroundDrawList(), ImVec2(0, 0), io.DisplaySize, scale);
            }
#else
            ImGuiWindowFlags page_flags = 0;
#endif
            ImGui::SetNextWindowPos(centre, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
            ImGui::Begin("##menu", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | page_flags);
#if PLAT_TOUCH
            ImGui::GetCurrentWindow()->WorkRect.Max.x -= g_cushion_r;
            ImGui::GetCurrentWindow()->ContentRegionRect.Max.x -= g_cushion_r;
#endif
            ImFont *keep_big = g_font_big;  // (the window in the menu's font; header() uses g_font_big)
            g_font_big = g_menu_font_big;
            ImGui::PushFont(g_menu_font);
            // header as on the start screen's Settings: the page's title, and a close X in the corner (B / Esc too:
            // back to the bar). ("Title screen" - rt_request_reboot(RT_REBOOT_TITLE) - is to find a new home; user
            // 2026-10-11.)
            static const char *titles[] = {LN("Settings")};
            static const int only[] = {-1000};  // (the pages' tab ids)
            bool pane_x = false;  // (touch: a page whose X is in a pane: none since LAS's pages went)
#if PLAT_TOUCH
            // (an icon for the title; Settings': tabs_body)
            float page_indent = page != BAR_SETTINGS ? menu_page_corner(only[page], scale) : 0;
#else
            // the title in gold at the top left, the page below it
            ImGui::TextColored(plastic_col(plastic_theme().title), "%s", L(titles[page]));
#endif
            bool back = false;
            {
                float bx = (PLAT_TOUCH ? 44 : 34) * scale;
                if (PLAT_TOUCH && !pane_x && plastic_close_corner(bx, scale)) back = true;  // (desktop: Back at the foot)
                if (page == BAR_SETTINGS) {
                    if (plastic_reset_corner(bx, scale)) ImGui::OpenPopup("##vanilla");
                    vanilla_popup(scale, false, true);
                }
            }

            bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId), typing = ui_text_busy();  // (before
            g_page_x = false, g_page_x_scale = scale;
            g_page_foot = back_foot();
            tabs_body(scale, true, NULL, only[page]);                                             //  the pages run)
            g_page_x = false, g_page_foot = 0;
            if (g_back_pressed) g_back_pressed = false, back = true;
#if PLAT_TOUCH
            if (page_indent > 0) ImGui::Unindent(page_indent);
            if (g_page_x_pressed) g_page_x_pressed = false, back = true;
#endif
            // B with nothing focused-deeper goes back to the bar (not the Esc / B that ends typing: typing is from the
            // frame before, so it's still true the frame a field lets go)
            if (!any_popup && !typing && !ui_text_busy() && !controls_ui_took_back() &&
                ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
                back = true;
            if (back && g_page.load() == page) g_page = -1;
            ImGui::PopFont();
            g_font_big = keep_big;
            ImGui::End();
            osk_draw(g_font_big, scale);  // (a text field activated with the controller)
            menu_sfx_frame(true);
        } else menu_sfx_idle_check();
    }

    if (kbd) keyboard_draw(io, scale);
    plastic_widgets(false);
    ImGui::GetStyle() = ov_style;
    ImGui::Render();
    g_text_busy = open && ui_text_busy();
    g_text_typed = open && ui_text_typed_into();
    {   // (phones: the field's frame for SDL's keyboard, pixels -> points; this context has no ImGui platform backend)
        ImVec2 mn, mx;
        if (PLAT_TOUCH && ui_text_field_rect(&mn, &mx)) {
            float d = g_pixel_density;
            g_ime_rect = {(int)(mn.x / d), (int)(mn.y / d), (int)((mx.x - mn.x) / d), (int)((mx.y - mn.y) / d)};
            g_ime_send = true;
        }
    }
    // the pieces (and, the menu open over the game, the small copy of the game image they read): only with the menu or
    // the name entry up
    bool pieces = open || kbd || touch_title_box();
#ifdef __APPLE__
    id<MTLTexture> scene = g_scene;
    g_scene = nil;
    if (pieces) plastic_frame_begin(dev, cb, target, open ? scene : nil, g_scene_uv, io.MousePos, scale);
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    plastic_set_encoder(pieces ? enc : nil);
    ImGui_ImplMetal_RenderDrawData(ImGui::GetDrawData(), cb, enc);
    plastic_set_encoder(nil);
    [enc endEncoding];
#else
    if (pieces) {
        plastic_frame_begin_vk(open ? (void *)g_vk_scene_view : NULL, g_vk_scene_uv, (float)tw, (float)th, io.MousePos, scale);
    }
    // ImGui records its commands itself. Not into cmd, the window image's command buffer, while the recorder thread
    // (record.c) may still be recording it (one thread at a time on a command buffer and its pool: f054d8b, the device
    // loss entering Mabe Village), and without waiting for the recorder to catch up every frame either (a full drain:
    // 20-30 ms a frame on the Steam Deck): into a secondary command buffer of device.c's, which the recorder executes
    // in cmd in order - after the uploads queued above (overlay icons). Decided right here, where the draw data is
    // final, so an overlay turning on during this function can't miss it. (Recorder off: into cmd directly.)
    void *oc = vk_overlay_begin(cmd);
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)oc);  // inside the window image's rendering
    vk_overlay_end(cmd, oc);
#endif
}
