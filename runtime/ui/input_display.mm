// Input display (Settings > Video): the game buttons and left stick this PC's player presses, as the game reads them
// (runtime/hle/input.c input_shown), drawn as a small controller in a corner: a button lights up while it's held.
// The face buttons sit where they are on the player's controller, named as the game's button icons name them
// (Settings > Controls > Button icons), and the shoulder buttons take that controller's names.
//
// On the window it's one more overlay (menu.mm). With "Show in recordings" it's in F12's videos too: the same drawing
// (an ImDrawList) is filled in on the CPU into each recorded frame before it goes to the encoder, at the video's own
// size (runtime/nvn/vulkan/capture.c). The recording's image is the game's alone, without the window's overlays.
#include "imgui.h"
#include "imgui_internal.h"
#include <math.h>
#include <string.h>

#include "input_display.h"

extern "C" {
#include "../settings.h"
#include "../input_bind.h"
int input_pad_family(void);  // runtime/hle/input.c
}
ImFont *menu_overlay_font(void);          // runtime/ui/menu.mm
ImGuiContext *menu_overlay_context(void);  // (the same: NULL until the overlay is set up)

static const float kW = 250, kH = 112;  // the display's size in its units
static const float kSize = 1.5f;        // its units at 1080p (as the frame rate counter, half as big again as the menus)
static const ImU32 c_bg = IM_COL32(0, 0, 0, 165), c_off = IM_COL32(255, 255, 255, 40),
                   c_edge = IM_COL32(255, 255, 255, 105), c_on = IM_COL32(255, 255, 255, 235),
                   c_label = IM_COL32(255, 255, 255, 215), c_label_on = IM_COL32(24, 24, 24, 255);

// 0 Nintendo, 1 Xbox, 2 PlayStation: as the game's button icons
static int family(void) {
    switch (g_settings.prompts) {
    case PROMPTS_NINTENDO: return 0;
    case PROMPTS_XBOX: case PROMPTS_XBOX360: return 1;
    case PROMPTS_PLAYSTATION: case PROMPTS_PS4: case PROMPTS_PS3: return 2;
    default: return input_pad_family();  // (Auto: the controller's)
    }
}

static void label_at(ImDrawList *dl, ImFont *f, float size, ImVec2 c, ImU32 col, const char *t) {
    ImVec2 ts = f->CalcTextSizeA(size, FLT_MAX, 0, t);
    dl->AddText(f, size, ImVec2(floorf(c.x - ts.x * 0.5f + 0.5f), floorf(c.y - ts.y * 0.5f + 0.5f)), col, t);
}

static void key(ImDrawList *dl, ImFont *f, ImVec2 o, float s, float x0, float y0, float x1, float y1, bool on, const char *t) {
    ImVec2 a(o.x + x0 * s, o.y + y0 * s), b(o.x + x1 * s, o.y + y1 * s);
    dl->AddRectFilled(a, b, on ? c_on : c_off, 5 * s);
    if (!on) dl->AddRect(a, b, c_edge, 5 * s, 0, 1.2f * s);
    if (t) label_at(dl, f, 13 * s, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), on ? c_label_on : c_label, t);
}

// A round button; its label a letter, or (PlayStation) a shape: 0 cross, 1 circle, 2 square, 3 triangle
static void round_button(ImDrawList *dl, ImFont *f, ImVec2 c, float r, float s, bool on, const char *t, int shape) {
    dl->AddCircleFilled(c, r, on ? c_on : c_off, 24);
    if (!on) dl->AddCircle(c, r, c_edge, 24, 1.2f * s);
    ImU32 col = on ? c_label_on : c_label;
    float k = r * 0.42f, w = 1.7f * s;
    if (t) label_at(dl, f, 15 * s, c, col, t);
    else if (shape == 0) {
        dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), col, w);
        dl->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y - k), col, w);
    } else if (shape == 1) dl->AddCircle(c, k * 1.05f, col, 16, w);
    else if (shape == 2) dl->AddRect(ImVec2(c.x - k * 0.9f, c.y - k * 0.9f), ImVec2(c.x + k * 0.9f, c.y + k * 0.9f), col, 0, 0, w);
    else dl->AddTriangle(ImVec2(c.x, c.y - k * 1.1f), ImVec2(c.x - k * 1.05f, c.y + k * 0.75f), ImVec2(c.x + k * 1.05f, c.y + k * 0.75f), col, w);
}

// Plus / Minus: small round buttons with + and - (Nintendo), or the Menu / Options lines and the View / Create squares
static void small_button(ImDrawList *dl, ImVec2 c, float s, bool on, bool plus, int fam) {
    float r = 7.5f * s, k = 3.6f * s, w = 1.6f * s;
    dl->AddCircleFilled(c, r, on ? c_on : c_off, 20);
    if (!on) dl->AddCircle(c, r, c_edge, 20, 1.2f * s);
    ImU32 col = on ? c_label_on : c_label;
    if (fam == 0) {
        dl->AddLine(ImVec2(c.x - k, c.y), ImVec2(c.x + k, c.y), col, w);
        if (plus) dl->AddLine(ImVec2(c.x, c.y - k), ImVec2(c.x, c.y + k), col, w);
    } else if (plus) {
        for (int i = -1; i <= 1; i++) dl->AddLine(ImVec2(c.x - k, c.y + i * k * 0.6f), ImVec2(c.x + k, c.y + i * k * 0.6f), col, w * 0.8f);
    } else {
        dl->AddRect(ImVec2(c.x - k, c.y - k * 0.8f), ImVec2(c.x + k * 0.35f, c.y + k * 0.35f), col, 0, 0, w * 0.8f);
        dl->AddRect(ImVec2(c.x - k * 0.35f, c.y - k * 0.35f), ImVec2(c.x + k, c.y + k * 0.8f), col, 0, 0, w * 0.8f);
    }
}

static void draw(ImDrawList *dl, ImFont *f, ImVec2 o, float s, const InputShown &st) {
    auto held = [&](int bit) { return (st.b >> bit & 1) != 0; };
    auto at = [&](float x, float y) { return ImVec2(o.x + x * s, o.y + y * s); };
    int fam = family();
    dl->AddRectFilled(o, at(kW, kH), c_bg, 14 * s);

    static const char *const shoulders[3][4] = {{"ZL", "L", "R", "ZR"}, {"LT", "LB", "RB", "RT"}, {"L2", "L1", "R1", "R2"}};
    const char *const *sh = shoulders[fam >= 0 && fam <= 2 ? fam : 0];
    key(dl, f, o, s, 10, 8, 44, 25, held(BIND_ZL), sh[0]);
    key(dl, f, o, s, 48, 8, 82, 25, held(BIND_L), sh[1]);
    key(dl, f, o, s, 168, 8, 202, 25, held(BIND_R), sh[2]);
    key(dl, f, o, s, 206, 8, 240, 25, held(BIND_ZR), sh[3]);

    {   // the left stick: where it's pushed, a dot in its ring (pressed in: the ring lit)
        ImVec2 c = at(40, 67);
        float x = st.lx / 32767.0f, y = -st.ly / 32767.0f, m = sqrtf(x * x + y * y);
        if (m > 1) x /= m, y /= m;
        bool in = held(BIND_LSTICK);
        dl->AddCircleFilled(c, 24 * s, in ? IM_COL32(255, 255, 255, 120) : c_off, 32);
        dl->AddCircle(c, 24 * s, in ? c_on : c_edge, 32, (in ? 2.4f : 1.2f) * s);
        dl->AddCircleFilled(ImVec2(c.x + x * 14 * s, c.y + y * 14 * s), 10 * s, m > 0.25f ? c_on : IM_COL32(255, 255, 255, 120), 24);
    }
    {   // the D-pad
        key(dl, f, o, s, 90, 61, 102, 74, held(BIND_UP), NULL);
        key(dl, f, o, s, 90, 86, 102, 99, held(BIND_DOWN), NULL);
        key(dl, f, o, s, 77, 74, 90, 86, held(BIND_LEFT), NULL);
        key(dl, f, o, s, 102, 74, 115, 86, held(BIND_RIGHT), NULL);
    }
    small_button(dl, at(112, 42), s, held(BIND_MINUS), false, fam);
    small_button(dl, at(138, 42), s, held(BIND_PLUS), true, fam);

    {   // the face buttons, each where it's bound on the controller (south, east, west, north)
        static const ImVec2 pos[4] = {ImVec2(196, 93), ImVec2(219, 70), ImVec2(173, 70), ImVec2(196, 47)};
        static const char *const names[2][4] = {{"B", "A", "Y", "X"}, {"A", "B", "X", "Y"}};
        static const int shape[4] = {0, 1, 2, 3};  // (PlayStation: cross, circle, square, triangle)
        static const int slot[4] = {BIND_A, BIND_B, BIND_X, BIND_Y}, home[4] = {1, 0, 3, 2};  // (the Switch's places)
        bool used[4] = {};
        int where[4];
        for (int i = 0; i < 4; i++) {
            int h = bind_prompt_host(slot[i]);
            where[i] = h >= 0 && h < 4 && !used[h] ? h : -1;
            if (where[i] >= 0) used[where[i]] = true;
        }
        for (int i = 0; i < 4; i++)  // (bound elsewhere: a free place, the Switch's own first)
            if (where[i] < 0) {
                int h = home[i];
                for (int k = 0; used[h] && k < 4; k++) h = k;
                where[i] = h, used[h] = true;
            }
        for (int i = 0; i < 4; i++) {
            int p = where[i];
            round_button(dl, f, at(pos[p].x, pos[p].y), 11 * s, s, held(slot[i]), fam == 2 ? NULL : names[fam == 1][p],
                         shape[p]);
        }
    }
}

// Where the display goes: corner (FPS_*) of a w x h picture, `m` in from its edges
static ImVec2 origin(int corner, float w, float h, float s, float m) {
    bool right = corner == FPS_TOP_RIGHT || corner == FPS_BOTTOM_RIGHT, bottom = corner == FPS_BOTTOM_LEFT || corner == FPS_BOTTOM_RIGHT;
    return ImVec2(right ? w - m - kW * s : m, bottom ? h - m - kH * s : m);
}

void input_display_overlay(float scale) {
    int corner = g_settings.input_display;
    if (corner <= FPS_OFF || corner >= N_FPS_CORNERS) return;
    ImGuiIO &io = ImGui::GetIO();
    float m = 16 * scale;
    ImVec2 o = origin(corner, io.DisplaySize.x, io.DisplaySize.y, scale * kSize, m);
    if (g_settings.show_fps == corner) {  // (the frame rate counter has that corner: next to it, away from the edge)
        ImGuiWindow *w = ImGui::FindWindowByName("##fps");
        if (w && w->Active) {
            bool bottom = corner == FPS_BOTTOM_LEFT || corner == FPS_BOTTOM_RIGHT;
            o.y += (bottom ? -1 : 1) * (w->Size.y + 8 * scale);
        }
    }
    InputShown st;
    input_shown(&st);
    draw(ImGui::GetForegroundDrawList(), menu_overlay_font(), o, scale * kSize, st);
}

// ---- in a recorded frame: the drawing's triangles filled in on the CPU (texture: the font atlas, as on screen)

static float srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
static uint16_t pq_encode(float nits) {
    const float m1 = 0.1593017578125f, m2 = 78.84375f, c1 = 0.8359375f, c2 = 18.8515625f, c3 = 18.6875f;
    float p = powf(fmaxf(nits, 0.0f) / 10000.0f, m1), v = powf((c1 + c2 * p) / (1 + c3 * p), m2);
    return (uint16_t)(fminf(fmaxf(v, 0.0f), 1.0f) * 65535.0f + 0.5f);
}

struct Target {
    uint8_t *px;
    uint32_t w, h, stride;
    bool hdr;
    uint16_t pq[256];  // (HDR: an 8-bit sRGB level as PQ, white at the recording's white)
};

static void fill_triangle(Target &t, const ImDrawVert &v0, const ImDrawVert &v1, const ImDrawVert &v2, const ImVec4 &clip,
                          const uint8_t *tex, int tw, int th) {
    float area = (v1.pos.x - v0.pos.x) * (v2.pos.y - v0.pos.y) - (v1.pos.y - v0.pos.y) * (v2.pos.x - v0.pos.x);
    if (fabsf(area) < 1e-8f) return;
    float x0 = fmaxf(fminf(fminf(v0.pos.x, v1.pos.x), v2.pos.x), fmaxf(clip.x, 0.0f));
    float y0 = fmaxf(fminf(fminf(v0.pos.y, v1.pos.y), v2.pos.y), fmaxf(clip.y, 0.0f));
    float x1 = fminf(fmaxf(fmaxf(v0.pos.x, v1.pos.x), v2.pos.x), fminf(clip.z, (float)t.w));
    float y1 = fminf(fmaxf(fmaxf(v0.pos.y, v1.pos.y), v2.pos.y), fminf(clip.w, (float)t.h));
    if (x0 >= x1 || y0 >= y1) return;
    const ImDrawVert *v[3] = {&v0, &v1, &v2};
    float col[3][4];
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 4; k++) col[i][k] = (float)(v[i]->col >> (8 * k) & 0xff);  // (R, G, B, A)
    float inv = 1.0f / area;
    for (int y = (int)floorf(y0); y < (int)ceilf(y1); y++) {
        float py = y + 0.5f;
        uint8_t *row = t.px + (size_t)y * t.stride;
        for (int x = (int)floorf(x0); x < (int)ceilf(x1); x++) {
            float px = x + 0.5f;
            float w0 = ((v1.pos.x - px) * (v2.pos.y - py) - (v1.pos.y - py) * (v2.pos.x - px)) * inv;
            float w1 = ((v2.pos.x - px) * (v0.pos.y - py) - (v2.pos.y - py) * (v0.pos.x - px)) * inv;
            float w2 = 1 - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            float a = (w0 * col[0][3] + w1 * col[1][3] + w2 * col[2][3]) / 255.0f;
            float u = w0 * v0.uv.x + w1 * v1.uv.x + w2 * v2.uv.x, vv = w0 * v0.uv.y + w1 * v1.uv.y + w2 * v2.uv.y;
            {   // the atlas's alpha, bilinear (its colour is white)
                float fx = u * tw - 0.5f, fy = vv * th - 0.5f;
                int ix = (int)floorf(fx), iy = (int)floorf(fy);
                float ax = fx - ix, ay = fy - iy, s = 0;
                for (int j = 0; j < 4; j++) {
                    int sx = ix + (j & 1), sy = iy + (j >> 1);
                    sx = sx < 0 ? 0 : sx >= tw ? tw - 1 : sx;
                    sy = sy < 0 ? 0 : sy >= th ? th - 1 : sy;
                    s += tex[((size_t)sy * tw + sx) * 4 + 3] * ((j & 1) ? ax : 1 - ax) * ((j >> 1) ? ay : 1 - ay);
                }
                a *= s / 255.0f;
            }
            if (a <= 0.002f) continue;
            if (a > 1) a = 1;
            float c[3];
            for (int k = 0; k < 3; k++) c[k] = w0 * col[0][k] + w1 * col[1][k] + w2 * col[2][k];
            if (t.hdr) {  // RGBA16: blended as PQ levels (the overlay's colours are greys: the same in BT.2020)
                uint16_t *p = (uint16_t *)(row + (size_t)x * 8);
                for (int k = 0; k < 3; k++) {
                    int lv = (int)(c[k] + 0.5f);
                    p[k] = (uint16_t)(t.pq[lv < 0 ? 0 : lv > 255 ? 255 : lv] * a + p[k] * (1 - a) + 0.5f);
                }
            } else {  // BGRA8
                uint8_t *p = row + (size_t)x * 4;
                for (int k = 0; k < 3; k++) p[2 - k] = (uint8_t)(c[k] * a + p[2 - k] * (1 - a) + 0.5f);
            }
        }
    }
}

extern "C" void input_display_composite(void *pixels, uint32_t w, uint32_t h, uint32_t stride, const InputShown *st,
                                        const float *nits) {
    int corner = g_settings.input_display;
    ImGuiContext *ctx = menu_overlay_context();
    if (!ctx || corner <= FPS_OFF || corner >= N_FPS_CORNERS || w < 64 || h < 64) return;
    ImGuiContext *prev = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(ctx);
    ImFontAtlas *atlas = ImGui::GetIO().Fonts;
    unsigned char *tex = NULL;
    int tw = 0, th = 0;
    atlas->GetTexDataAsRGBA32(&tex, &tw, &th);  // (kept since the overlay set its fonts up)
    if (tex && tw > 0 && th > 0) {
        static ImDrawList *dl;
        if (!dl) dl = IM_NEW(ImDrawList)(ImGui::GetDrawListSharedData());
        dl->_ResetForNewFrame();
        dl->PushClipRect(ImVec2(0, 0), ImVec2((float)w, (float)h));
        dl->PushTextureID(atlas->TexID);
        float s = h / 1080.0f;
        draw(dl, menu_overlay_font(), origin(corner, (float)w, (float)h, s * kSize, 16 * s), s * kSize, *st);
        static Target t;
        t.px = (uint8_t *)pixels, t.w = w, t.h = h, t.stride = stride, t.hdr = nits != NULL;
        static float pq_white = -1;
        if (t.hdr && pq_white != nits[0]) {
            for (int i = 0; i < 256; i++) t.pq[i] = pq_encode(srgb_to_linear(i / 255.0f) * nits[0]);
            pq_white = nits[0];
        }
        for (const ImDrawCmd &cmd : dl->CmdBuffer) {
            if (cmd.UserCallback || !cmd.ElemCount) continue;
            const ImDrawIdx *idx = dl->IdxBuffer.Data + cmd.IdxOffset;
            const ImDrawVert *vtx = dl->VtxBuffer.Data + cmd.VtxOffset;
            for (unsigned i = 0; i + 2 < cmd.ElemCount; i += 3)
                fill_triangle(t, vtx[idx[i]], vtx[idx[i + 1]], vtx[idx[i + 2]], cmd.ClipRect, tex, tw, th);
        }
    }
    ImGui::SetCurrentContext(prev);
}
