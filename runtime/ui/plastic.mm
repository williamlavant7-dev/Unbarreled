// The settings menus' plastic pieces (plastic.h).
//
// Each piece is an ImGui draw callback in the draw list where it belongs, so it lands under the text drawn after it
// and over what came before (panel, then the wells, then a row, then the row's text). The callback draws one quad with
// our own fragment shader: a rounded-box distance gives the shape, a bevel across its edge gives a normal, and that
// normal is lit (a key light from the top left: diffuse, a rim, a clear-coat sheen, a soft highlight leaning toward
// the mouse); outside the shape a soft drop shadow. Over a dark scene the light pieces come down a little, all alike
// (the glare guard): the game image is first shrunk to a small blurred copy (64 x 32), whose edges give how bright
// the game around the menu is. The same shader runs on Metal (MSL) and Vulkan (GLSL, plastic_vk.c): one body, two
// small wrappers.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

#include "../platform.h"  // (PLAT_TOUCH)
#include "i18n.h"
#include "imgui_internal.h"
#include "plastic.h"

static ImVec4 hex(unsigned rgb, float a = 1) {
    return ImVec4((rgb >> 16 & 255) / 255.0f, (rgb >> 8 & 255) / 255.0f, (rgb & 255) / 255.0f, a);
}
static ImU32 hex32(unsigned rgb, unsigned a = 255) { return IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, a); }

const PlasticTheme &plastic_theme(void) {
    static PlasticTheme t;
    static bool init;
    if (!init) {
        init = true;
        // Unbarreled's jungle look (our own art, drawn by the shader; user 2026-12-05: a wooden notice board): a
        // board of dark wooden planks in a light wooden frame tied with rope at the corners, the page's title on a
        // wooden sign nailed over the frame in chunky orange letters (plastic_sign); rows are words on the board,
        // orange, the selected one white on a darker band; buttons and tabs wooden planks with a teal zig-zag trim
        // (plastic_pill), the selection banana yellow with dark brown text.
        t.panel = hex(0x6A3B1C, 0.97f);
        t.panel2 = hex(0x6A3B1C, 0.97f);
        t.inset = hex(0x2A1408, 0.42f);
        t.frame = hex(0xE2A866);
        t.frame_inner = hex(0xB97A3E);
        t.row = hex(0x8A5025);
        t.row_sel = hex(0xF2C230);
        t.row_mark = hex(0x6A3E1C);  // (the category shown beside its list, the cursor elsewhere; a tab under the mouse)
        t.row_hot = hex(0xF2C230);   // (ImGui's own buttons under the cursor: as the selection, dark text)
        t.button = hex(0x8A5025);
        t.danger = hex(0x9A2E22);
        t.tab = hex(0x6E4220);
        t.tab_sel = hex(0xF2C230);
        t.tab_hot = hex(0xD9A33A);  // (a tab under the cursor or the mouse: lit, a step short of the shown page's yellow)
        t.ring = hex(0x2E9C95);     // (the game's teal plank trim)
        t.ring_sel = hex(0xFFE066);
        t.text = hex32(0xFFF5E1);
        t.text_dim = hex32(0xD7C39B);
        t.text_sel = hex32(0x3A2410);
        t.text_button = hex32(0xFFF5E1);
        t.section = hex32(0xFFD23F);
        t.value = hex32(0xFFF5E1);
        t.value_changed = hex32(0xFFE9A0);
        t.warn = hex32(0xF2A48C);
        t.title = hex32(0xFFC23A);   // (titles: an orange gradient, title -> title2)
        t.title2 = hex32(0xF05A14);
        t.arrow = hex32(0xFFD23F);
        t.ring_w = 4.0f;
        t.pill_gloss = 0.18f;  // (a soft sheen: a bright one washed out the cream text)
        t.edge = 0.08f;
        t.mottle = 0.0f;
        t.boards = 58.0f;
        t.dim = 0.45f;
        t.glare = 0.14f;
    }
    return t;
}

// one piece, as the shader reads it (16-byte rows), and the frame's values after it (push constants on Vulkan)
struct PShape {
    float rect[4];  // x0 y0 x1 y1, pixels
    float col[4];
    float col2[4];
    float p[4];  // radius, depth, gloss, kind
    float q[4];  // ring width, slab: patch size / pill: edge darkening, wood (slab: boards' height; ring: on),
                 // slab: a rough plank (its seed) / pill: a barrel's staves (their width)
};
struct PFrame { float vp[2], mouse[2], scale, glare, has_bg, pad; };

// ---- the shader body, the same for MSL and GLSL (float2 etc. are #defines in GLSL)
static const char kShade[] = R"SH(
struct Shape { float4 rect; float4 col; float4 col2; float4 p; float4 q; };

float sdbox(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
float2 sdgrad(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + r;
    float2 sg = float2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
    float2 g = max(q.x, q.y) > 0.0 ? normalize(max(q, 0.0) + 1e-4) : (q.x > q.y ? float2(1.0, 0.0) : float2(0.0, 1.0));
    return g * sg;
}
// over a dark scene a light piece comes down a little - evenly (lum: how bright the game is around the menu)
float3 glare_guard(float3 col, float lum, float glare) {
    if (glare <= 0.0) return col;
    float k = smoothstep(0.10, 0.45, lum);
    return col * mix((1.0 - glare) * float3(1.0, 0.975, 0.93), float3(1.0, 1.0, 1.0), k);  // (darker, still warm)
}
float piece_margin(Shape s) { return s.p.y * 2.6 + 3.0; }
// soft value noise (the panel's patches)
float hash2(float2 p) { return fract(sin(dot(p, float2(127.1, 311.7))) * 43758.5453); }
float vnoise(float2 p) {
    float2 i = floor(p), f = fract(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    float a = hash2(i), b = hash2(i + float2(1.0, 0.0)), c = hash2(i + float2(0.0, 1.0)), d = hash2(i + float2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
// wood: a brightness factor for grain running along x at p (pixels; boards ph tall, each its own shade and grain;
// ph <= 0: one board), and its seams (one design pixel px1)
float wood_k(float2 p, float ph, float px1) {
    float row = ph > 0.0 ? floor(p.y / ph) : 0.0;
    float fy = ph > 0.0 ? p.y - row * ph : 1e4;
    float h = hash2(float2(row, 3.7));
    float x = p.x + h * 700.0;
    float g = vnoise(float2(x / (110.0 * px1), p.y / (6.0 * px1) + row * 7.0)) * 0.6 +
              vnoise(float2(x / (30.0 * px1), p.y / (2.4 * px1) + row * 3.0)) * 0.4;
    float k = (0.90 + 0.16 * (h - 0.5)) * (0.86 + 0.24 * smoothstep(0.30, 0.80, g));
    float ln = vnoise(float2(x / (260.0 * px1), p.y / (1.4 * px1) + row * 11.0));  // (fine dark lines)
    k *= 1.0 - 0.14 * smoothstep(0.62, 0.92, ln);
    if (ph > 0.0) {  // a seam: a dark groove, a lit lip under it
        float gr = 1.0 - smoothstep(1.0 * px1, 2.6 * px1, fy);
        float lip = smoothstep(2.2 * px1, 3.2 * px1, fy) * (1.0 - smoothstep(3.6 * px1, 5.0 * px1, fy));
        float top = 1.0 - smoothstep(0.0, 1.8 * px1, ph - fy);
        k *= 1.0 - 0.55 * max(gr, top * 0.6);
        k *= 1.0 + 0.10 * lip;
    }
    return k;
}

// premultiplied colour of the piece (and its shadow) at pixel px
float4 shade(float2 px, Shape s, float2 mouse, float scale, float glare, float lum) {
    float3 L = normalize(float3(-0.45, -0.75, 0.85));
    float3 H = normalize(L + float3(0.0, 0.0, 1.0));
    float2 c = (s.rect.xy + s.rect.zw) * 0.5, hs = (s.rect.zw - s.rect.xy) * 0.5;
    float2 lp = px - c;
    float r = min(s.p.x, min(hs.x, hs.y));
    float depth = s.p.y, gloss = s.p.z;
    int kind = int(s.p.w + 0.5);
    float px1 = max(scale, 0.75);  // (one design pixel)
    float3 base = s.col.rgb;
    float alpha = s.col.a;

    if (kind == 1) {  // ---- inset: a recessed well (no drop shadow: an inner one along its top)
        float d = sdbox(lp, hs, r);
        float cov = clamp(0.5 - d, 0.0, 1.0);
        if (cov <= 0.0) return float4(0.0, 0.0, 0.0, 0.0);
        float2 g = sdgrad(lp, hs, r);
        float bev = depth * 0.8;
        float u = 1.0 - clamp(-d / bev, 0.0, 1.0);
        float3 n = normalize(float3(-g * u * 0.8, sqrt(max(1.0 - u * u, 0.0)) + 0.1));
        float lf = 0.6 + 0.4 * max(dot(n, L), 0.0) / L.z;
        float3 col = base * lf;
        float dsh = sdbox(lp - float2(0.0, depth * 0.9), hs, r);
        float is = smoothstep(-depth * 1.4, depth * 0.3, dsh);
        col *= 1.0 - 0.38 * is;
        float lip = (1.0 - smoothstep(0.0, 2.0 * px1, -d)) * clamp(g.y, 0.0, 1.0);
        col = col + (1.0 - col) * lip * 0.30;
        col = glare_guard(col, lum, glare);
        return float4(col * cov * alpha, cov * alpha);
    }

    float d;
    float u;
    float2 g;
    float3 n;
    float w = s.q.x;
    if (kind == 3) {  // ---- ring: a rounded moulding (a tube) around the panel
        float2 hc = hs - w * 0.5;
        float rc = max(r - w * 0.5, 0.0);
        float dc = sdbox(lp, hc, rc);
        if (dc < -w * 0.5 - depth * 2.0 - 2.0) return float4(0.0, 0.0, 0.0, 0.0);  // (inside the hole, past its shadow)
        d = abs(dc) - w * 0.5;
        g = sdgrad(lp, hc, rc);
        u = clamp(dc / (w * 0.5), -1.0, 1.0);
        n = normalize(float3(g * u * 0.9, sqrt(max(1.0 - u * u, 0.0)) + 0.08));
    } else {  // ---- slab / pill: a raised piece with a rounded bevel
        d = sdbox(lp, hs, r);
        if (kind == 0 && s.q.w > 0.0) {  // a rough plank: ragged ends, a V notch cut in its top and bottom edges
            float side = lp.x > 0.0 ? 7.0 : 0.0;
            float we = smoothstep(hs.x - 14.0 * px1, hs.x - 3.0 * px1, abs(lp.x));
            d += (vnoise(float2(lp.y / (3.5 * px1), s.q.w * 13.0 + side)) - 0.5) * 7.0 * px1 * we;
            if (hs.x > hs.y * 3.0) {
                float nh = min(hs.y * 0.32, 7.0 * px1);
                float n1 = (hash2(float2(s.q.w, 1.0)) - 0.5) * hs.x * 1.1, n2 = (hash2(float2(s.q.w, 2.0)) - 0.5) * hs.x * 1.1;
                float t1 = (lp.y + hs.y) - (nh - abs(lp.x - n1) * 1.4);
                float t2 = (hs.y - lp.y) - (nh * 0.8 - abs(lp.x - n2) * 1.4);
                d = max(d, -min(t1, t2));
            }
        }
        g = sdgrad(lp, hs, r);
        float bev = kind == 0 ? depth * 1.2 : max(min(depth * 1.1, min(hs.x, hs.y) * 0.9), 1.0);
        u = 1.0 - clamp(-d / bev, 0.0, 1.0);
        n = float3(g * u * 0.95, sqrt(max(1.0 - u * u, 0.0)) + 0.04);
        float2 pil = lp / hs * (kind == 2 ? 0.10 : 0.025);  // (a slight pillow over the whole top)
        n = normalize(float3(n.xy + pil, n.z));
    }
    float cov = clamp(0.5 - d, 0.0, 1.0);

    // drop shadow (outside the piece; a ring also shades the panel just inside it)
    float2 so = float2(depth * 0.18, depth * 0.55);
    float ds = sdbox(lp - so, hs, r);
    float sh = (1.0 - smoothstep(-depth * 0.7, depth * 1.6, ds)) * (kind == 0 ? 0.55 : 0.42);
    if (kind == 3) {
        float din = sdbox(lp - so * 0.8, hs - w, max(r - w, 0.0));
        float hole = sdbox(lp, hs - w, max(r - w, 0.0));
        if (hole < 0.0) sh = smoothstep(-depth * 1.3, 0.0, din) * 0.45;
    }
    sh *= alpha;
    if (cov <= 0.0) return float4(0.0, 0.0, 0.0, sh > 0.002 ? sh : 0.0);

    if (kind == 3) base = mix(s.col2.rgb, s.col.rgb, smoothstep(-0.30, 0.05, u));  // (inner stripe, outer moulding)
    if (kind == 3 && s.q.z > 0.0) {  // a wooden frame: the grain along each side (mitred at the corners)
        float2 wp = hs.x - abs(lp.x) < hs.y - abs(lp.y) ? float2(px.y, px.x + 311.0) : px;  // (the sides: grain down)
        base *= wood_k(wp, 0.0, px1);
    }
    if (kind == 0 && s.q.z > 0.0) base *= wood_k(px - s.rect.xy, s.q.z, px1);  // (boards of q.z, the grain along them)
    if (kind == 2 && s.q.w > 0.0) {  // a barrel's end: staves of q.w running up and down, rounder toward the middle
        base *= wood_k(float2(px.y - s.rect.y, px.x - s.rect.x), s.q.w, px1);
        float bx = lp.x / hs.x;
        base *= 0.72 + 0.28 * sqrt(max(1.0 - bx * bx, 0.0));
    }
    float rim_line = 0.0;
    if (kind == 0 && s.q.y > 0.0) {  // the panel in soft patches of col / col2
        float2 pp = (px - s.rect.xy) / s.q.y;
        float m = vnoise(pp) * 0.65 + vnoise(pp * 2.3 + float2(17.0, 5.0)) * 0.35;
        base = mix(s.col.rgb, s.col2.rgb, smoothstep(0.2, 0.8, m));
    }
    float rimk = 0.0;
    if (kind == 2 && w > 0.0) {  // a rim of col2 round the edge; inside it the fill darkens toward the rim (q.y)
        float id = -d;
        float inner = smoothstep(w, w + max(min(hs.x, hs.y) * 0.8, 1.0), id);
        base *= 1.0 - s.q.y * (1.0 - inner);
        rimk = 1.0 - smoothstep(w - 0.6 * px1, w + 0.6 * px1, id);
        rim_line = 1.0 - smoothstep(0.0, 1.3 * px1, abs(id - w));
    }
    float diff = max(dot(n, L), 0.0);
    float lf = 0.58 + 0.42 * diff / L.z;
    float3 col = base * lf;
    if (kind == 2) col *= mix(1.06, 0.80, smoothstep(-0.9, 1.0, lp.y / hs.y));  // (a pill: lit on top, its belly in shade)
    // specular: where the bevel turns toward the light (the rim catching it)
    float spw = kind == 0 ? 28.0 : 36.0;
    float spec = max(pow(max(dot(n, H), 0.0), spw) - pow(H.z, spw), 0.0) * gloss * (kind == 3 ? 1.6 : 1.25);
    col += float3(spec, spec, spec);
    // rim light: the top-left edge lit, the bottom-right in its own shade
    float2 ld = normalize(-L.xy);
    float rim = u * u * dot(g, ld);
    col = rim > 0.0 ? col + (1.0 - col) * rim * 0.38 * (0.4 + gloss) : col * (1.0 + rim * 0.30);
    // clear-coat sheen
    float sheen = 0.0;
    if (kind == 2) {  // the classic gloss: a bright band over the top half, fading down
        float ins = max(min(depth * 0.55, hs.y * 0.3), 1.0);
        float2 sc = float2(0.0, -hs.y * 0.42);
        float2 sb = float2(hs.x - ins * 1.2, hs.y * 0.46);
        float d2 = sdbox(lp - sc, sb, min(r, sb.y));
        float t = clamp((lp.y + hs.y) / hs.y, 0.0, 1.0);
        sheen = (1.0 - smoothstep(-0.8 * px1, 0.8 * px1, d2)) * mix(0.50, 0.06, t) * gloss;
    } else if (kind == 0) {  // a broad soft diagonal reflection across the slab
        float2 q = lp / hs;
        float band = dot(q, normalize(float2(0.55, 1.0)));
        sheen = smoothstep(0.55, 0.0, abs(band + 0.62)) * 0.085 * gloss * (1.0 - u);
    }
    // a soft highlight leaning toward the mouse (or from the top left without one)
    float2 mp = mouse.x >= 0.0 ? mouse : c + float2(-hs.x, -hs.y * 1.4);
    float2 hc2 = c + clamp((mp - c) * 0.35, -hs * 0.8, hs * 0.8) + float2(0.0, -hs.y * 0.25);
    float R = kind == 0 ? max(hs.x, hs.y) * 0.65 : max(hs.x * 0.55, hs.y * 1.2);
    float2 dh = (px - hc2) / float2(1.0, 0.75);
    sheen += exp(-dot(dh, dh) / (R * R)) * (kind == 0 ? 0.05 : 0.10) * gloss;
    col = col + (1.0 - col) * sheen;
    // the rim: its own colour, lit more evenly than the bevel it sits on (it reads all the way round)
    if (rimk > 0.0) col = mix(col, s.col2.rgb * (0.80 + 0.30 * diff / L.z) + float3(spec, spec, spec), rimk);
    // a fine dark edge: the piece reads as a separate part
    float edge = 1.0 - smoothstep(0.0, 1.6 * px1, -d);
    if (kind == 3) edge = max(edge, 1.0 - smoothstep(0.0, 1.4 * px1, d + w));
    col *= 1.0 - 0.30 * edge;
    col *= 1.0 - 0.22 * rim_line;  // (a fine line between a rim and its fill)

    col = glare_guard(col, lum, glare);
    float a = cov * alpha;
    return float4(col * a, a + sh * (1.0 - a));  // (premultiplied: the piece over its shadow)
}
)SH";

// ---- the pieces: callbacks
static PFrame g_frame;
static bool g_piece_ok;  // the pipeline exists (and on Metal: an encoder is set) - else a callback draws nothing
static int g_repeat = -1;  // LARECOMP_UI_PERF_REPEAT=<n> (test): every piece drawn n times, to measure its cost

static float g_fbs = 1;  // pixels per ImGui unit (the start screen on a Retina display: 2; the game's overlay: 1)
static void piece_clip(const ImDrawCmd *cmd, float *x0, float *y0, float *x1, float *y1) {
    *x0 = fmaxf(cmd->ClipRect.x * g_fbs, 0), *y0 = fmaxf(cmd->ClipRect.y * g_fbs, 0);
    *x1 = fminf(cmd->ClipRect.z * g_fbs, g_frame.vp[0]), *y1 = fminf(cmd->ClipRect.w * g_fbs, g_frame.vp[1]);
}
// the piece in pixels
static PShape piece_px(const void *data) {
    PShape s = *(const PShape *)data;
    for (float &v : s.rect) v *= g_fbs;
    s.p[0] *= g_fbs, s.p[1] *= g_fbs, s.q[0] *= g_fbs;
    if ((int)s.p[3] == PK_SLAB) s.q[1] *= g_fbs;  // (the patches' size)
    s.q[2] *= g_fbs;  // (wood: the boards' height)
    if ((int)s.p[3] == PK_PILL) s.q[3] *= g_fbs;  // (a barrel's staves)
    return s;
}
// the frame's values, from the target's size in pixels (mouse, scale: ImGui's units)
static void frame_set(float w, float h, ImVec2 mouse, float scale) {
    float dw = ImGui::GetIO().DisplaySize.x;
    g_fbs = dw > 0 ? w / dw : 1;
    g_frame.vp[0] = w, g_frame.vp[1] = h;
    bool mouse_ok = mouse.x > -1e30f && mouse.x >= 0 && mouse.y >= 0;
    g_frame.mouse[0] = mouse_ok ? mouse.x * g_fbs : -1, g_frame.mouse[1] = mouse_ok ? mouse.y * g_fbs : -1;
    g_frame.scale = scale * g_fbs;
    g_frame.glare = plastic_theme().glare;
    g_frame.has_bg = 0;
}
static int repeat_count(void) {
    if (g_repeat < 0) g_repeat = getenv("LARECOMP_UI_PERF_REPEAT") ? atoi(getenv("LARECOMP_UI_PERF_REPEAT")) : 1;
    return g_repeat < 1 ? 1 : g_repeat;
}

#ifdef __APPLE__
#import <Metal/Metal.h>

static const char kMslHead[] = R"MSL(
#include <metal_stdlib>
using namespace metal;
)MSL";
static const char kMslMain[] = R"MSL(
struct Frame { float2 vp; float2 mouse; float scale; float glare; float has_bg; float pad; };
struct VOut { float4 pos [[position]]; float2 px; float lum [[flat]]; };

// how bright the game is around the menu: the small copy's edges
static float scene_lum(constant Frame &f, texture2d<float> bg, sampler smp) {
    if (f.has_bg < 0.5) return 1.0;
    float lum = 0.0;
    for (int i = 0; i < 8; i++) {
        float t = (i + 0.5) / 8.0;
        float3 a = bg.sample(smp, float2(0.04, t)).rgb, b = bg.sample(smp, float2(0.96, t)).rgb;
        float3 c = bg.sample(smp, float2(t, 0.05)).rgb, d = bg.sample(smp, float2(t, 0.95)).rgb;
        lum += dot(a + b + c + d, float3(0.2126, 0.7152, 0.0722)) / 32.0;
    }
    return lum;
}

vertex VOut v_main(uint vid [[vertex_id]], constant Shape &s [[buffer(0)]], constant Frame &f [[buffer(1)]],
                   texture2d<float> bg [[texture(0)]], sampler smp [[sampler(0)]]) {
    float2 corner = float2(vid & 1, vid >> 1);
    float m = piece_margin(s);
    float2 px = mix(s.rect.xy - m, s.rect.zw + m, corner);
    VOut o;
    o.pos = float4(px.x / f.vp.x * 2.0 - 1.0, 1.0 - px.y / f.vp.y * 2.0, 0.0, 1.0);
    o.px = px;
    o.lum = scene_lum(f, bg, smp);  // (per corner, not per pixel)
    return o;
}

fragment float4 f_main(VOut in [[stage_in]], constant Shape &s [[buffer(0)]], constant Frame &f [[buffer(1)]]) {
    float4 c = shade(in.px, s, f.mouse, f.scale, f.glare, in.lum);
    if (c.a <= 0.0) discard_fragment();
    return c;
}

// the small copy: each texel the average of 4 x 4 taps over its part of the game image (uv: its rect)
struct BOut { float4 pos [[position]]; };
vertex BOut v_bg(uint vid [[vertex_id]]) {
    float2 p = float2((vid << 1) & 2, vid & 2);
    BOut o;
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    return o;
}
fragment float4 f_bg(BOut in [[stage_in]], constant float4 &uv [[buffer(0)]], texture2d<float> scene [[texture(0)]],
                     sampler smp [[sampler(0)]]) {
    float2 n = float2(64.0, 32.0);
    float2 base = floor(in.pos.xy);
    float3 sum = float3(0.0);
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            float2 t = (base + (float2(i, j) + 0.5) / 4.0) / n;
            sum += scene.sample(smp, uv.xy + t * uv.zw).rgb;
        }
    return float4(sum / 16.0, 1.0);
}
)MSL";

static id<MTLRenderPipelineState> g_pipe, g_bg_pipe;
static MTLPixelFormat g_pipe_fmt = MTLPixelFormatInvalid;
static id<MTLSamplerState> g_smp;
static id<MTLTexture> g_bg, g_dummy;
static id<MTLRenderCommandEncoder> g_enc;

static void build(id<MTLDevice> dev, MTLPixelFormat fmt) {
    if (g_pipe && g_pipe_fmt == fmt) return;
    static bool failed;
    if (failed) return;
    NSError *err = nil;
    std::string src = std::string(kMslHead) + kShade + kMslMain;
    id<MTLLibrary> lib = [dev newLibraryWithSource:@(src.c_str()) options:nil error:&err];
    if (!lib) { fprintf(stderr, "[plastic] shader: %s\n", err.localizedDescription.UTF8String); failed = true; return; }
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:@"v_main"];
    pd.fragmentFunction = [lib newFunctionWithName:@"f_main"];
    pd.colorAttachments[0].pixelFormat = fmt;
    pd.colorAttachments[0].blendingEnabled = YES;  // (premultiplied)
    pd.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
    pd.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    pd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
    pd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    g_pipe = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
    if (!g_pipe) { fprintf(stderr, "[plastic] pipeline: %s\n", err.localizedDescription.UTF8String); failed = true; return; }
    g_pipe_fmt = fmt;
    MTLRenderPipelineDescriptor *bd = [MTLRenderPipelineDescriptor new];
    bd.vertexFunction = [lib newFunctionWithName:@"v_bg"];
    bd.fragmentFunction = [lib newFunctionWithName:@"f_bg"];
    bd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    g_bg_pipe = [dev newRenderPipelineStateWithDescriptor:bd error:&err];
    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
    sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
    g_smp = [dev newSamplerStateWithDescriptor:sd];
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:64
                                                                                  height:32 mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModePrivate;
    g_bg = [dev newTextureWithDescriptor:td];
    td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1 height:1 mipmapped:NO];
    g_dummy = [dev newTextureWithDescriptor:td];
}

void plastic_frame_begin(id<MTLDevice> dev, id<MTLCommandBuffer> cb, id<MTLTexture> target, id<MTLTexture> scene,
                         const float scene_uv[4], ImVec2 mouse, float scale) {
    g_enc = nil;
    build(dev, target.pixelFormat);
    g_piece_ok = false;
    if (!g_pipe) return;
    frame_set((float)target.width, (float)target.height, mouse, scale);
    if (scene && g_bg_pipe) {  // the small copy of the game image (only while the menu is open)
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = g_bg;
        rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
        [e setRenderPipelineState:g_bg_pipe];
        [e setFragmentBytes:scene_uv length:16 atIndex:0];
        [e setFragmentTexture:scene atIndex:0];
        [e setFragmentSamplerState:g_smp atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
        g_frame.has_bg = 1;
    }
}

void plastic_set_encoder(id<MTLRenderCommandEncoder> enc) {
    g_enc = g_pipe ? enc : nil;
    g_piece_ok = g_enc != nil;
}

// LARECOMP_UI_PERF=1 (test): the present command buffer's GPU time (the game image's scaling draw + the overlay),
// averaged over 240 frames, logged with the menu's state
void plastic_perf_note(id<MTLCommandBuffer> cb, bool menu_open) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_UI_PERF") != NULL;
    if (!on) return;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
        static double sum;
        static int n, n_open;
        double ms = (done.GPUEndTime - done.GPUStartTime) * 1000;
        if (ms <= 0 || ms > 100) return;
        sum += ms, n++, n_open += menu_open;
        if (n == 240) {
            fprintf(stderr, "[plastic] perf: menu %s repeat %d: present GPU %.3f ms avg (240 frames)\n",
                    n_open == 240 ? "open" : n_open ? "mixed" : "closed", repeat_count(), sum / n);
            sum = 0, n = n_open = 0;
        }
    }];
}

static void draw_cb(const ImDrawList *, const ImDrawCmd *cmd) {
    if (!g_piece_ok || !g_enc || !cmd->UserCallbackData) return;
    PShape s = piece_px(cmd->UserCallbackData);
    float x0, y0, x1, y1;
    piece_clip(cmd, &x0, &y0, &x1, &y1);
    if (x1 <= x0 || y1 <= y0) return;
    [g_enc setScissorRect:(MTLScissorRect){(NSUInteger)x0, (NSUInteger)y0, (NSUInteger)(x1 - x0), (NSUInteger)(y1 - y0)}];
    [g_enc setRenderPipelineState:g_pipe];
    [g_enc setVertexBytes:&s length:sizeof s atIndex:0];
    [g_enc setVertexBytes:&g_frame length:sizeof g_frame atIndex:1];
    [g_enc setFragmentBytes:&s length:sizeof s atIndex:0];
    [g_enc setFragmentBytes:&g_frame length:sizeof g_frame atIndex:1];
    [g_enc setVertexTexture:g_frame.has_bg > 0.5f ? g_bg : g_dummy atIndex:0];
    [g_enc setVertexSamplerState:g_smp atIndex:0];
    for (int i = 0, n = repeat_count(); i < n; i++) [g_enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
}

#else  // ---- Vulkan (runtime/nvn/vulkan/plastic_vk.c)
#include "imgui_impl_vulkan.h"
extern "C" {
bool vk_plastic_init(const char *vs, const char *fs, const char *bg_fs);
void vk_plastic_bg(void *scene_view, const float uv[4]);
void vk_plastic_draw(VkCommandBuffer cb, const void *push, uint32_t size, int x, int y, uint32_t w, uint32_t h, float vw,
                     float vh, bool has_bg, int repeat);
bool vk_gpu_split_ns(uint64_t out[4]);
}

static const char kGlslHead[] = R"GL(#version 450
#define float2 vec2
#define float3 vec3
#define float4 vec4
)GL";
static const char kGlslPush[] = R"GL(
layout(push_constant) uniform P { vec4 rect; vec4 col; vec4 col2; vec4 p; vec4 q; vec4 f0; vec4 f1; } pc;
layout(set = 0, binding = 0) uniform sampler2D bg;
Shape piece() { return Shape(pc.rect, pc.col, pc.col2, pc.p, pc.q); }
)GL";
static const char kGlslVert[] = R"GL(
layout(location = 0) out vec2 o_px;
layout(location = 1) flat out float o_lum;
// how bright the game is around the menu: the small copy's edges (f1.z: there is one)
float scene_lum() {
    if (pc.f1.z < 0.5) return 1.0;
    float lum = 0.0;
    for (int i = 0; i < 8; i++) {
        float t = (float(i) + 0.5) / 8.0;
        vec3 a = textureLod(bg, vec2(0.04, t), 0.0).rgb, b = textureLod(bg, vec2(0.96, t), 0.0).rgb;
        vec3 c = textureLod(bg, vec2(t, 0.05), 0.0).rgb, d = textureLod(bg, vec2(t, 0.95), 0.0).rgb;
        lum += dot(a + b + c + d, vec3(0.2126, 0.7152, 0.0722)) / 32.0;
    }
    return lum;
}
void main() {
    Shape s = piece();
    vec2 corner = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    float m = piece_margin(s);
    vec2 px = mix(s.rect.xy - m, s.rect.zw + m, corner);
    vec2 c = vec2(px.x / pc.f0.x * 2.0 - 1.0, px.y / pc.f0.y * 2.0 - 1.0);
    // f1.w: the Vulkan swapchain's pre-rotation in quarter turns (vulkan/plastic_vk.c, device.c vk_sc_rect)
    if (pc.f1.w > 0.5) c = pc.f1.w < 2.0 ? vec2(-c.y, c.x) : vec2(c.y, -c.x);
    gl_Position = vec4(c, 0.0, 1.0);
    o_px = px;
    o_lum = scene_lum();
}
)GL";
static const char kGlslFrag[] = R"GL(
layout(location = 0) in vec2 i_px;
layout(location = 1) flat in float i_lum;
layout(location = 0) out vec4 o;
void main() {
    vec4 c = shade(i_px, piece(), pc.f0.zw, pc.f1.x, pc.f1.y, i_lum);
    if (c.a <= 0.0) discard;
    o = c;
}
)GL";
static const char kGlslBg[] = R"GL(#version 450
layout(push_constant) uniform P { vec4 uv; } pc;
layout(set = 0, binding = 0) uniform sampler2D scene;
layout(location = 0) out vec4 o;
// the small copy: each texel the average of 4 x 4 taps over its part of the game image
void main() {
    vec2 n = vec2(64.0, 32.0);
    vec2 base = floor(gl_FragCoord.xy);
    vec3 sum = vec3(0.0);
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            vec2 t = (base + (vec2(i, j) + 0.5) / 4.0) / n;
            sum += texture(scene, pc.uv.xy + t * pc.uv.zw).rgb;
        }
    o = vec4(sum / 16.0, 1.0);
}
)GL";

void plastic_frame_begin_vk(void *scene, const float scene_uv[4], float w, float h, ImVec2 mouse, float scale) {
    static int built = -1;
    if (built < 0) {
        std::string vs = std::string(kGlslHead) + kShade + kGlslPush + kGlslVert;
        std::string fs = std::string(kGlslHead) + kShade + kGlslPush + kGlslFrag;
        built = vk_plastic_init(vs.c_str(), fs.c_str(), kGlslBg);
    }
    g_piece_ok = built > 0;
    if (!g_piece_ok) return;
    frame_set(w, h, mouse, scale);
    if (scene) {  // the small copy of the game image (only while the menu is open)
        vk_plastic_bg(scene, scene_uv);
        g_frame.has_bg = 1;
    }
}

// LARECOMP_UI_PERF=1 (test): the window image's GPU time per frame (the game image's scaling draw + the overlay),
// averaged over 240 frames, logged with the menu's state
void plastic_perf_note_vk(bool menu_open) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_UI_PERF") != NULL;
    if (!on) return;
    static uint64_t prev[4];
    static int n, n_open;
    uint64_t sp[4];
    if (!vk_gpu_split_ns(sp)) return;
    if (!prev[3]) { memcpy(prev, sp, sizeof prev); return; }
    n_open += menu_open;
    if (++n < 240) return;
    double frames = (double)(sp[3] - prev[3]);
    if (frames > 0)
        fprintf(stderr, "[plastic] perf: menu %s repeat %d: window GPU %.3f ms avg (%.0f frames)\n",
                n_open == n ? "open" : n_open ? "mixed" : "closed", repeat_count(), (sp[1] - prev[1]) / 1e6 / frames, frames);
    memcpy(prev, sp, sizeof prev);
    n = n_open = 0;
}

static void draw_cb(const ImDrawList *, const ImDrawCmd *cmd) {
    if (!g_piece_ok || !cmd->UserCallbackData) return;
    ImGui_ImplVulkan_RenderState *rs = (ImGui_ImplVulkan_RenderState *)ImGui::GetPlatformIO().Renderer_RenderState;
    if (!rs) return;
    float x0, y0, x1, y1;
    piece_clip(cmd, &x0, &y0, &x1, &y1);
    if (x1 <= x0 || y1 <= y0) return;
    float push[28];
    PShape s = piece_px(cmd->UserCallbackData);
    memcpy(push, &s, sizeof s);
    memcpy(push + 20, &g_frame, sizeof g_frame);
    vk_plastic_draw(rs->CommandBuffer, push, sizeof push, (int)x0, (int)y0, (uint32_t)(x1 - x0), (uint32_t)(y1 - y0),
                    g_frame.vp[0], g_frame.vp[1], g_frame.has_bg > 0.5f, repeat_count());
}
#endif

void plastic_add(ImDrawList *dl, ImVec2 a, ImVec2 b, float radius, ImVec4 col, int kind, float depth, float gloss,
                 ImVec4 col2, float ring, float extra, float wood, float rough) {
    if (b.x <= a.x || b.y <= a.y) return;
    PShape s = {{a.x, a.y, b.x, b.y}, {col.x, col.y, col.z, col.w}, {col2.x, col2.y, col2.z, col2.w},
                {radius, depth, gloss, (float)kind}, {ring, extra, wood, rough}};
    dl->AddCallback(draw_cb, &s, sizeof s);
    dl->AddCallback(ImDrawCallback_ResetRenderState, NULL);
}

void plastic_pill(ImDrawList *dl, ImVec2 a, ImVec2 b, float radius, ImVec4 col, float depth, float gloss, float scale,
                  bool lit) {
    const PlasticTheme &t = plastic_theme();
    ImVec4 ring = lit ? t.ring_sel : t.ring;
    ring.w = col.w;  // (a faded piece: its rim too)
    float w = fminf(t.ring_w * scale, (b.y - a.y) * 0.12f);
    plastic_add(dl, a, b, radius, col, PK_PILL, depth, gloss * t.pill_gloss, ring, w, t.edge);
    // the planks' zig-zag trim along their top and bottom edges (as the game's menu planks), in the rim's colour,
    // between the rounded ends; over the piece, under its text
    float h = b.y - a.y;
    if (h < 18 * scale || b.x - a.x < 4 * radius) return;
    float amp = fmaxf(2.0f, fminf(3.2f * scale, h * 0.07f)), period = amp * 2.6f, thick = fmaxf(1.0f, 1.6f * scale);
    float x0 = a.x + radius * 0.9f, x1 = b.x - radius * 0.9f;
    int n = (int)((x1 - x0) / period);
    if (n < 2) return;
    period = (x1 - x0) / (float)n;
    ImU32 c = ImGui::ColorConvertFloat4ToU32(ImVec4(ring.x, ring.y, ring.z, ring.w * 0.9f));
    for (int edge = 0; edge < 2; edge++) {
        float y = edge == 0 ? a.y + w + amp + 1.5f * scale : b.y - w - amp - 1.5f * scale;
        ImVec2 pts[1024];
        int k = 0;
        for (int i = 0; i <= 2 * n && k < 1024; i++)
            pts[k++] = ImVec2(x0 + period * 0.5f * (float)i, y + ((i & 1) ? amp : -amp) * (edge == 0 ? 1.0f : -1.0f));
        dl->AddPolyline(pts, k, c, ImDrawFlags_None, thick);
    }
}

void plastic_panel(ImDrawList *dl, ImVec2 a, ImVec2 b, float scale, bool full_frame) {
    const PlasticTheme &t = plastic_theme();
    float small = !full_frame && fminf(b.x - a.x, b.y - a.y) < 420 * scale ? 0.7f : 1.0f;  // (popups: a slimmer frame)
    float fw = 34 * scale * small, in = 4 * scale * small;
    dl->PushClipRectFullScreen();
    // (a soft sheen: the dark paper stays close to its own colour)
    plastic_add(dl, a, b, 14 * scale * small, t.panel, PK_SLAB, 14 * scale * small, 0.3f, t.panel2, 0, t.mottle * scale,
                t.boards * scale * small);
    plastic_add(dl, ImVec2(a.x + in, a.y + in), ImVec2(b.x - in, b.y - in), 8 * scale * small, t.frame, PK_RING,
                7 * scale * small, 0.8f, t.frame_inner, fw, 0, 1);
    if (small == 1.0f) {  // rope tied round the frame's corners: three turns across each corner
        float cx[2] = {a.x + in + fw * 0.5f, b.x - in - fw * 0.5f}, cy[2] = {a.y + in + fw * 0.5f, b.y - in - fw * 0.5f};
        ImU32 rope = hex32(0xD9B77E), dark = hex32(0x5E3E1A), hi = hex32(0xF2DDB0);
        for (int k = 0; k < 4; k++) {
            float sx = k & 1 ? -1.0f : 1.0f, sy = k & 2 ? -1.0f : 1.0f;  // (toward the board's inside)
            ImVec2 o(cx[k & 1], cy[k >> 1]);
            for (int i = 0; i < 3; i++) {
                float d = (float)(i - 1) * 13.0f * scale, L = 36 * scale;
                ImVec2 m(o.x + sx * d * 0.7071f, o.y + sy * d * 0.7071f);  // (along the corner's diagonal)
                ImVec2 e(sx * L * 0.7071f, -sy * L * 0.7071f);            // (across it)
                ImVec2 p0(m.x - e.x, m.y - e.y), p1(m.x + e.x, m.y + e.y);
                dl->AddLine(p0, p1, dark, 14.0f * scale);
                dl->AddLine(p0, p1, rope, 10.0f * scale);
                dl->AddLine(ImVec2(p0.x - sx * 1.2f * scale, p0.y - sy * 1.2f * scale),
                            ImVec2(p1.x - sx * 1.2f * scale, p1.y - sy * 1.2f * scale), hi, 2.2f * scale);
            }
        }
    }
    dl->PopClipRect();
}

// Text with a dark outline (o: its width), the fill a gradient top -> bottom (one colour: top == bottom)
void plastic_text(ImDrawList *dl, ImFont *font, float size, ImVec2 pos, ImU32 top, ImU32 bottom, const char *text,
                  float o, ImU32 outline) {
    if (o > 0)
        for (int i = 0; i < 12; i++) {
            float an = (float)i * 6.2831853f / 12;
            dl->AddText(font, size, ImVec2(pos.x + cosf(an) * o, pos.y + sinf(an) * o), outline, text);
        }
    int v0 = dl->VtxBuffer.Size;
    dl->AddText(font, size, pos, top, text);
    if (top != bottom)
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, ImVec2(pos.x, pos.y + size * 0.25f),
                                                     ImVec2(pos.x, pos.y + size * 0.85f), top, bottom);
}

// A page's title on a wooden sign nailed over the panel's top left, its letters chunky orange (a..b: the sign)
void plastic_sign(ImDrawList *dl, ImVec2 a, ImVec2 b, ImFont *font, float size, const char *text, float scale) {
    const PlasticTheme &t = plastic_theme();
    float h = b.y - a.y;
    dl->PushClipRectFullScreen();
    plastic_add(dl, a, b, 10 * scale, t.frame, PK_SLAB, 9 * scale, 0.5f, t.frame, 0, 0, h * 0.5f + 0.5f);
    for (int k = 0; k < 2; k++) {  // the nails
        ImVec2 c(k ? b.x - 22 * scale : a.x + 22 * scale, (a.y + b.y) * 0.5f);
        dl->AddCircleFilled(c, 7.5f * scale, hex32(0x6B4320));
        dl->AddCircleFilled(ImVec2(c.x - 1 * scale, c.y - 1 * scale), 5.5f * scale, hex32(0xA8763E));
        dl->AddCircleFilled(ImVec2(c.x - 2 * scale, c.y - 2 * scale), 2.0f * scale, hex32(0xD6A866));
    }
    ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, text);
    ImVec2 p((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f);
    plastic_text(dl, font, size, ImVec2(p.x + 2 * scale, p.y + 4 * scale), hex32(0x3A1E0A, 150), hex32(0x3A1E0A, 150), text,
                 4 * scale, hex32(0x3A1E0A, 150));  // (its shadow on the sign)
    plastic_text(dl, font, size, p, t.title, t.title2, text, 3.5f * scale, hex32(0x4A2208));
    dl->PopClipRect();
}

// A jungle leaf from its stem at o, pointing at angle an (radians), len long and wid wide: a dark edge, the two halves
// in a lit and a shaded green either side of its rib
static void leaf(ImDrawList *dl, ImVec2 o, float an, float len, float wid, float alpha) {
    const int N = 10;
    float cs = cosf(an), sn = sinf(an);
    auto at = [&](float x, float y) { return ImVec2(o.x + x * cs - y * sn, o.y + x * sn + y * cs); };
    auto col = [&](unsigned rgb) { return hex32(rgb, (unsigned)(alpha * 255)); };
    ImVec2 half[2][N + 1], edge[2 * N];
    for (int sd = 0; sd < 2; sd++)
        for (int i = 0; i <= N; i++) {
            float t = (float)i / N, w = wid * powf(sinf(t * IM_PI), 0.75f) * (1 - 0.25f * t);  // (broad, then a long tip)
            half[sd][i] = at(t * len, sd ? w : -w);
        }
    int k = 0;  // the outline: out along one side and back along the other
    for (int i = 0; i <= N; i++) edge[k++] = half[0][i];
    for (int i = N - 1; i >= 1; i--) edge[k++] = half[1][i];
    dl->AddPolyline(edge, k, col(0x1E4A10), ImDrawFlags_Closed, fmaxf(2.2f, wid * 0.16f));
    ImVec2 pts[N + 2];
    unsigned fill[2] = {0x86CC3E, 0x4C9A26};
    for (int sd = 0; sd < 2; sd++) {
        int n = 0;
        pts[n++] = o;
        for (int i = 1; i < N; i++) pts[n++] = half[sd][i];
        pts[n++] = at(len, 0);
        dl->AddConvexPolyFilled(pts, n, col(fill[sd]));
    }
    dl->AddLine(o, at(len * 0.92f, 0), col(0x2E6E18), fmaxf(1.2f, wid * 0.09f));
    for (int i = 1; i <= 3; i++)  // (veins off the rib on the lit half)
        dl->AddLine(at(len * 0.22f * i, 0), at(len * (0.22f * i + 0.12f), -wid * 0.45f), col(0x5FA830), fmaxf(1.0f, wid * 0.06f));
}

// A button as a rough wooden plank (user 2026-12-05: a jungle sign - a plank with a barrel at its end, leaves behind)
void plastic_plank(ImDrawList *dl, ImVec2 a, ImVec2 b, float badge, ImFont *font, float fs, const char *text, int state,
                   float alpha, float scale) {
    float h = b.y - a.y, cy = (a.y + b.y) * 0.5f, x0 = badge > 0 ? a.x + badge * 0.5f : a.x;
    dl->PushClipRectFullScreen();
    // leaves behind both ends: out from under the barrel, and up and down off the plank's right end
    float L = h * 1.05f, W = h * 0.36f;
    if (badge > 0) {
        ImVec2 c(a.x + badge * 0.5f, cy);
        leaf(dl, c, -IM_PI * 0.84f, badge * 0.5f + L * 0.55f, W, alpha);
        leaf(dl, c, IM_PI * 0.80f, badge * 0.5f + L * 0.45f, W * 0.9f, alpha);
        leaf(dl, ImVec2(c.x + badge * 0.15f, cy), -IM_PI * 0.62f, badge * 0.5f + L * 0.5f, W, alpha);
    }
    leaf(dl, ImVec2(b.x - h * 0.30f, cy), -IM_PI * 0.27f, L, W, alpha);
    leaf(dl, ImVec2(b.x - h * 0.25f, cy + h * 0.1f), IM_PI * 0.25f, L * 0.9f, W * 0.9f, alpha);
    // the plank: a lighter wood on the chosen one
    static const unsigned wood[4] = {0x8A5226, 0xB06A30, 0xC97C36, 0xDE9244};  // (3: chosen, the cursor on it)
    ImVec4 wc = hex(wood[state], alpha);
    unsigned hsh = 7;
    for (const char *c = text; *c; c++) hsh = hsh * 31 + (unsigned char)*c;
    float seed = 1.0f + (float)(hsh % 97);  // (each name its own notches)
    plastic_add(dl, ImVec2(x0, a.y), b, 4 * scale, wc, PK_SLAB, (state ? 6.0f : 4.5f) * scale, 0.5f, wc, 0, 0, h * 4,
                seed);
    float tx0 = badge > 0 ? a.x + badge * 1.02f : a.x;
    if (badge > 0) {  // the barrel's end: staves in an iron hoop with rivets, DK on it
        ImVec2 c(a.x + badge * 0.5f, cy), r(badge * 0.5f, badge * 0.5f);
        ImVec2 p0(c.x - r.x, c.y - r.y), p1(c.x + r.x, c.y + r.y);
        plastic_add(dl, p0, p1, badge * 0.5f, hex(0xA9652C, alpha), PK_PILL, 5 * scale, 0.8f, hex(0x8C9298, alpha),
                    badge * 0.12f, 0.15f, 0, badge * 0.19f);
        for (int i = 0; i < 8; i++) {
            float an = (i + 0.5f) * IM_PI / 4, rr = badge * 0.44f;
            ImVec2 q(c.x + cosf(an) * rr, c.y + sinf(an) * rr);
            dl->AddCircleFilled(q, badge * 0.04f, hex32(0x3C4046, (unsigned)(alpha * 255)));
            dl->AddCircleFilled(ImVec2(q.x - badge * 0.01f, q.y - badge * 0.01f), badge * 0.022f,
                                hex32(0xC9CED4, (unsigned)(alpha * 255)));
        }
        float ds = badge * 0.52f;
        ImVec2 dsz = font->CalcTextSizeA(ds, FLT_MAX, 0, "DK");
        ImVec2 dp(c.x - dsz.x * 0.5f, c.y - dsz.y * 0.5f - badge * 0.02f);
        ImU32 dark = hex32(0x3A1606, (unsigned)(alpha * 255));
        plastic_text(dl, font, ds, dp, dark, dark, "DK", 4.2f * scale, dark);
        plastic_text(dl, font, ds, dp, hex32(0xFF4630, (unsigned)(alpha * 255)), hex32(0xC8160C, (unsigned)(alpha * 255)),
                     "DK", 2.4f * scale, hex32(0xFFD23F, (unsigned)(alpha * 255)));
    }
    // the name: yellow (pale on a resting plank) in a dark outline, its shadow on the wood
    ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, text);
    ImVec2 tp((tx0 + b.x - ts.x) * 0.5f, cy - ts.y * 0.5f - 1 * scale);
    unsigned A = (unsigned)(alpha * 255);
    plastic_text(dl, font, fs, ImVec2(tp.x + 1.5f * scale, tp.y + 2.5f * scale), hex32(0x2A1004, A / 2), hex32(0x2A1004, A / 2),
                 text, 2.6f * scale, hex32(0x2A1004, A / 2));
    ImU32 top = state ? hex32(0xFFF06A, A) : hex32(0xF2DEB4, A), bot = state ? hex32(0xF7B000, A) : hex32(0xD6B47C, A);
    plastic_text(dl, font, fs, tp, top, bot, text, 2.8f * scale, hex32(0x4A2208, A));
    dl->PopClipRect();
}

void plastic_panel_full(ImDrawList *dl, ImVec2 a, ImVec2 b, float scale) {
    const PlasticTheme &t = plastic_theme();
    float off = 60 * scale;  // (the slab's rounded corners and bevel past the screen's edges)
    dl->PushClipRectFullScreen();
    plastic_add(dl, ImVec2(a.x - off, a.y - off), ImVec2(b.x + off, b.y + off), 26 * scale, t.panel, PK_SLAB, 14 * scale, 0.3f,
                t.panel2, 0, t.mottle * scale);
    dl->PopClipRect();
}

void plastic_well(ImDrawList *dl, ImVec2 a, ImVec2 b, float scale) {
    dl->PushClipRectFullScreen();
    plastic_add(dl, a, b, 16 * scale, plastic_theme().inset, PK_INSET, 8 * scale, 0);
    dl->PopClipRect();
}

void plastic_progress(ImDrawList *dl, ImVec2 a, ImVec2 b, float frac, float scale) {
    const PlasticTheme &t = plastic_theme();
    float h = b.y - a.y, in = fmaxf(3 * scale, h * 0.14f);
    dl->PushClipRectFullScreen();
    plastic_add(dl, a, b, h * 0.5f, t.inset, PK_INSET, fminf(8 * scale, h * 0.35f), 0);
    dl->PopClipRect();
    ImVec2 ia(a.x + in, a.y + in), ib(b.x - in, b.y - in);
    float w = ib.x - ia.x, ph = ib.y - ia.y;
    if (w <= ph || ph <= 0) return;
    float x0 = 0, x1 = frac;
    if (frac < 0) {  // (not known: a third of the track sliding across, in and out at the ends)
        float p = fmodf(-frac, 1.0f) * 1.3f - 0.3f;
        x0 = fmaxf(0.0f, p), x1 = fminf(1.0f, p + 0.3f);
    }
    x1 = fminf(fmaxf(x1, 0.0f), 1.0f);
    if (x1 - x0 <= 0) return;
    // (at least as long as it is high: a pill shorter than that has no straight part and looks like a dot)
    float l = ia.x + w * x0, r = fmaxf(ia.x + w * x1, l + ph);
    if (r > ib.x) l -= r - ib.x, r = ib.x;
    plastic_pill(dl, ImVec2(l, ia.y), ImVec2(r, ib.y), ph * 0.5f, t.row_sel, 4 * scale, 1.0f, scale, true);
}

void plastic_progress_bar(float frac, ImVec2 size, const char *overlay, float scale) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float avail = ImGui::GetContentRegionAvail().x;
    float w = size.x > 0 ? size.x : avail, h = size.y > 0 ? size.y : ImGui::GetFrameHeight();
    float tw = overlay && overlay[0] ? ImGui::CalcTextSize(overlay).x + 16 * scale : 0;
    ImGui::Dummy(ImVec2(w, h));
    plastic_progress(ImGui::GetWindowDrawList(), p, ImVec2(p.x + w - tw, p.y + h), frac, scale);
    if (tw > 0)
        ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + w - tw + 16 * scale, p.y + (h - ImGui::GetTextLineHeight()) * 0.5f),
                                            plastic_theme().text, overlay);
}

// the round button's piece and its icon: the X, or (reset) an arrow going round
static bool round_button(const char *id, float bx, float scale, bool reset) {
    const PlasticTheme &t = plastic_theme();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
    bool pressed = ImGui::InvisibleButton(id, ImVec2(bx, bx), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    bool hot = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && GImGui->NavCursorVisible);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    plastic_pill(dl, p, ImVec2(p.x + bx, p.y + bx), bx * 0.5f, hot ? t.row_sel : t.row, 6 * scale, 1.0f, scale, hot);
    ImU32 col = hot ? t.text_sel : t.text;
    float m = bx * 0.32f, th = (hot ? 3.0f : 2.6f) * scale * 1.5f, dy = -1 * scale;
    if (!reset) {
        dl->AddLine(ImVec2(p.x + m, p.y + m + dy), ImVec2(p.x + bx - m, p.y + bx - m + dy), col, th);
        dl->AddLine(ImVec2(p.x + bx - m, p.y + m + dy), ImVec2(p.x + m, p.y + bx - m + dy), col, th);
        return pressed;
    }
    // an open circle from the top, round anticlockwise to the top right, with the arrowhead at its start
    ImVec2 c(p.x + bx * 0.5f, p.y + bx * 0.5f + dy);
    float r = bx * 0.2f, a0 = -IM_PI * 0.5f, a1 = a0 - IM_PI * 1.55f;
    dl->PathArcTo(c, r, a0, a1, 24);
    dl->PathStroke(col, 0, th);
    float h = th * 1.7f;  // the arrowhead at the top, pointing right (the way the circle turns back to it)
    ImVec2 tip(c.x + h * 0.9f, c.y - r);
    dl->AddTriangleFilled(tip, ImVec2(c.x - h * 0.2f, c.y - r - h), ImVec2(c.x - h * 0.2f, c.y - r + h), col);
    return pressed;
}

bool plastic_close_button(float bx, float scale) { return round_button("##close", bx, scale, false); }

float g_plastic_corner_r;
float g_plastic_pane_close_cy;
int g_plastic_pane_close_frame = -10;

float plastic_corner_clear(float cy, float r) {
    float R = g_plastic_corner_r, dy = R - cy, a = R - r * 1.15f;  // (a: the centre's room inside the curve, a margin kept)
    if (R <= 0 || dy <= 0) return 0;  // (no rounded corner, or below it)
    return a > dy ? R - sqrtf(a * a - dy * dy) : R;
}

// slot 0: the corner itself; each slot further one button (and a gap) to the left
static bool corner_button(float bx, float scale, int slot, bool reset, bool in_pane = false) {
    // in the window's top right corner, clear of the frame (its moulding ends 20 px in), and out of the layout: the
    // line it's on keeps its height
    ImGuiWindow *w = ImGui::GetCurrentWindow();
    ImGuiWindowTempData keep = w->DC;
    float m = 34 * scale, y = w->Pos.y + m;
    if (PLAT_TOUCH) {  // (no frame to clear on a full-screen page: the screen's corner, and a finger's size)
        m = 16 * scale, bx *= 1.35f;  // (m: not under the window's clip, half its padding in)
        y = ImGui::GetMainViewport()->Pos.y + 12 * scale;
        if (in_pane) m = 10 * scale, y = w->Pos.y + m;  // (inside a pane's box: the current window is the pane)
    }
    float x = w->Pos.x + w->Size.x - m - bx;
    if (PLAT_TOUCH) {  // (iPhone: in from the rounded corner as far as it takes)
        ImGuiViewport *vp = ImGui::GetMainViewport();
        float r = bx * 0.5f, need = plastic_corner_clear(y + r - vp->Pos.y, r), have = vp->Pos.x + vp->Size.x - (x + r);
        if (need > have) x -= need - have;
    }
    if (PLAT_TOUCH && in_pane) g_plastic_pane_close_cy = y + bx * 0.5f, g_plastic_pane_close_frame = ImGui::GetFrameCount();
    ImGui::SetCursorScreenPos(ImVec2(x - slot * (bx + 12 * scale), y));
    bool r = round_button(reset ? "##reset" : "##close", bx, scale, reset);
    w->DC.CursorPos = keep.CursorPos, w->DC.CursorPosPrevLine = keep.CursorPosPrevLine;
    w->DC.CursorMaxPos = keep.CursorMaxPos, w->DC.IdealMaxPos = keep.IdealMaxPos;
    w->DC.CurrLineSize = keep.CurrLineSize, w->DC.PrevLineSize = keep.PrevLineSize;
    w->DC.CurrLineTextBaseOffset = keep.CurrLineTextBaseOffset, w->DC.PrevLineTextBaseOffset = keep.PrevLineTextBaseOffset;
    w->DC.IsSameLine = keep.IsSameLine, w->DC.IsSetPos = keep.IsSetPos;
    return r;
}

bool plastic_close_corner(float bx, float scale) { return corner_button(bx, scale, 0, false); }
bool plastic_close_pane(float bx, float scale) { return corner_button(bx, scale, 0, false, true); }

bool plastic_reset_corner(float bx, float scale) {
    bool r = corner_button(bx, scale, 1, true);
    if (ImGui::IsItemHovered() || (ImGui::IsItemFocused() && GImGui->NavCursorVisible)) ImGui::SetTooltip("%s", L("Reset to vanilla"));
    return r;
}

// ---- ImGui's own frames and windows as pieces (third_party/imgui: GImGuiLasFrameHook, called from RenderFrame and
// a window's background)
static bool g_widgets;
extern ImU32 GImGuiLasButtonText;
static bool frame_hook(ImDrawList *dl, const ImVec2 &a, const ImVec2 &b, ImU32 col, float rounding, int what, int flags) {
    if (!g_widgets) return false;
    ImGuiContext &g = *GImGui;
    const PlasticTheme &t = plastic_theme();
    float scale = g.Style.ScrollbarSize / 18.0f;  // (the style is scaled to the window: menu.mm)
    if (what == 1) {  // a window's background: top-level windows and popups get the panel; child windows stay clear
        if ((flags & ImGuiWindowFlags_ChildWindow) && !(flags & ImGuiWindowFlags_Popup)) return false;
        if (flags & ImGuiWindowFlags_Tooltip) return false;
        plastic_panel(dl, a, b, scale);
        return true;
    }
    auto is = [&](ImGuiCol c) { return col == ImGui::GetColorU32(c); };
    bool focus = g.NavId && g.LastItemData.ID == g.NavId && g.NavCursorVisible;
    float h = b.y - a.y, r = fminf(rounding > 0 ? rounding * 1.25f : 10 * scale, h * 0.5f);
    if (is(ImGuiCol_Button) || is(ImGuiCol_ButtonHovered) || is(ImGuiCol_ButtonActive)) {
        bool hot = !is(ImGuiCol_Button) || focus;
        ImVec4 c = hot ? t.row_hot : t.row;
        c.w *= ImGui::ColorConvertU32ToFloat4(col).w;  // (disabled: faded)
        if (hot) GImGuiLasButtonText = t.text_sel;  // (its label, drawn next: light on the dark piece)
        plastic_pill(dl, ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, b.y - 2 * scale), r, c, (hot ? 6 : 4.5f) * scale,
                     hot ? 1.0f : 0.7f, scale, hot);
        return true;
    }
    if (is(ImGuiCol_Header) || is(ImGuiCol_HeaderHovered) || is(ImGuiCol_HeaderActive)) {
        bool hot = !is(ImGuiCol_Header) || focus;
        plastic_pill(dl, a, b, r, hot ? t.row_mark : t.row, 3.5f * scale, 0.6f, scale, hot);  // (deep ochre: cream text stays)
        return true;
    }
    if (is(ImGuiCol_FrameBg) || is(ImGuiCol_FrameBgHovered) || is(ImGuiCol_FrameBgActive)) {
        ImVec4 c = t.inset;
        c.w *= ImGui::ColorConvertU32ToFloat4(col).w;
        plastic_add(dl, a, b, fminf(r, 12 * scale), c, PK_INSET, fminf(6 * scale, h * 0.3f), 0);
        if (focus || g.LastItemData.ID == g.ActiveId)  // (the text field being typed in / under the cursor)
            dl->AddRect(a, b, ImGui::ColorConvertFloat4ToU32(t.row_sel), fminf(r, 12 * scale), 0, 2.5f * scale);
        return true;
    }
    return false;
}
extern bool (*GImGuiLasFrameHook)(ImDrawList *, const ImVec2 &, const ImVec2 &, ImU32, float, int, int);
void plastic_widgets(bool on) {
    GImGuiLasFrameHook = frame_hook;
    g_widgets = on;
}
