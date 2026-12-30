// Video recording's frames (runtime/record.h): every game frame's image (not the window's in-betweens or repeats,
// nor the overlay menu), drawn at the recording's size and copied out in the frame's own submission, then handed to
// the encoder once that submission has completed - CAP_SLOTS frames later at most, so the render thread never waits
// for the GPU just to record. Render thread only.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../rt.h"
#include "../../settings.h"
#include "../../record.h"
#include "../../ui/input_display.h"
#include "vk.h"

#define CAP_SLOTS 3
#define CAP_MAX_W 3840  // (twice that each way with 8K chosen)
#define CAP_MAX_H 2160

void vk_capture_draw(TexBackend *b, VkImage dst, VkImageView dst_view, uint32_t w, uint32_t h, VkBuffer out, bool first,
                     const float *hdr);
extern int rt_frame_hz(void);

// (inp: the input display's state when the frame was drawn, put in the frame as it goes to the encoder)
static struct { VkBuffer buf; VmaAllocation mem; void *ptr; uint64_t seq, idx; bool busy, inp_on; InputShown inp; } slot[CAP_SLOTS];
static VkImage img;
static VmaAllocation img_mem;
static VkImageView img_view;
static bool img_new, on, hdr;  // (hdr: this recording is HDR - RGBA16, 8 bytes a pixel)
static float hdr_nits[2];        // (white, peak)
static uint32_t cw, ch;
static int next_slot, oldest;

// The oldest frame copied out to the encoder: once its submission is done (wait: waiting for it).
static bool hand_in(bool wait) {
    if (!slot[oldest].busy) return false;
    if (vk_completed_seq() < slot[oldest].seq) {
        if (!wait) return false;
        vk_wait_seq(slot[oldest].seq);
    }
    vmaInvalidateAllocation(g_vk.vma, slot[oldest].mem, 0, VK_WHOLE_SIZE);
    if (slot[oldest].inp_on) input_display_composite(slot[oldest].ptr, cw, ch, cw * (hdr ? 8 : 4), &slot[oldest].inp, hdr ? hdr_nits : NULL);
    rec_frame(slot[oldest].idx, slot[oldest].ptr, cw * (hdr ? 8 : 4));
    slot[oldest].busy = false;
    oldest = (oldest + 1) % CAP_SLOTS;
    return true;
}

static void cap_free(void) {
    for (int i = 0; i < CAP_SLOTS; i++) {
        if (slot[i].buf) vmaDestroyBuffer(g_vk.vma, slot[i].buf, slot[i].mem);
        memset(&slot[i], 0, sizeof slot[i]);
    }
    if (img_view) vkDestroyImageView(g_vk.dev, img_view, NULL), img_view = VK_NULL_HANDLE;
    if (img) vmaDestroyImage(g_vk.vma, img, img_mem), img = VK_NULL_HANDLE;
    next_slot = oldest = 0;
}

static bool cap_alloc(void) {
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = hdr ? VK_FORMAT_R16G16B16A16_UNORM : VK_FORMAT_B8G8R8A8_UNORM,
                            .extent = {cw, ch, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &img, &img_mem, NULL) != VK_SUCCESS) { img = VK_NULL_HANDLE; return false; }
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = hdr ? VK_FORMAT_R16G16B16A16_UNORM : VK_FORMAT_B8G8R8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(g_vk.dev, &vci, NULL, &img_view) != VK_SUCCESS) return false;
    img_new = true;
    for (int i = 0; i < CAP_SLOTS; i++) {
        // host-cached: the encoder reads every byte (write-combined memory crawls there, as exec.c vk_readback says)
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (uint64_t)cw * ch * (hdr ? 8 : 4),
                                 .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo bai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                       .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        if (vmaCreateBuffer(g_vk.vma, &bi, &bai, &slot[i].buf, &slot[i].mem, &info) != VK_SUCCESS) { slot[i].buf = VK_NULL_HANDLE; return false; }
        slot[i].ptr = info.pMappedData;
    }
    return true;
}

// Each game frame (device.c backend_present_now, not for repeats): pw x ph is the picture's size in the window. A new
// recording takes its shape, at the height chosen in Settings > Video > Recording (Window: its size as it is), within
// 4K (8K with that chosen) and even.
//   LARECOMP_REC_AT=<start>,<stop>  (tests) toggle the recording at those game frames, as F12 does
//   LARECOMP_REC_PAUSE_AT=<a>,<b>   (tests) pause and resume it at those game frames, as Shift+F12 does
void vk_capture_frame(TexBackend *b, double pw, double ph) {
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
    if (!on && !rec_wanted()) return;
    if (on && !rec_wanted()) {  // stop: every frame copied out goes in first
        while (hand_in(true)) {}
        rec_stop();
        cap_free();
        on = false;
        return;
    }
    if (!on) {
        static const double heights[N_REC_SIZES] = {0, 720, 1080, 1440, 2160, 4320};
        int rs = g_settings.rec_size >= 0 && g_settings.rec_size < N_REC_SIZES ? g_settings.rec_size : REC_SIZE_WINDOW;
        double s = heights[rs] > 0 && ph > 0 ? heights[rs] / ph : 1;
        pw *= s, ph *= s, s = 1;
        double most = rs == REC_SIZE_4320 ? 2 : 1;
        if (pw > CAP_MAX_W * most) s = CAP_MAX_W * most / pw;
        if (ph * s > CAP_MAX_H * most) s = CAP_MAX_H * most / ph;
        cw = (uint32_t)(pw * s) & ~1u, ch = (uint32_t)(ph * s) & ~1u;
        if (cw < 16 || ch < 16) return;
        // HDR video: asked for, the game drawing in HDR (its image linear light past white), and a video file type.
        // The video's white and peak: the HDR settings', else 203 nits (BT.2408's white) and 1000.
        hdr = g_settings.rec_hdr && b->hdr_window && g_settings.rec_format != REC_FMT_PNG;
        hdr_nits[0] = g_settings.hdr_paper_white > 0 ? (float)g_settings.hdr_paper_white : 203.0f;
        hdr_nits[1] = g_settings.hdr_peak > 0 ? (float)g_settings.hdr_peak : 1000.0f;
        if (hdr_nits[1] < hdr_nits[0]) hdr_nits[1] = hdr_nits[0];
        if (!cap_alloc()) { LOG("[rec] no GPU memory for a %ux%u recording\n", cw, ch); rec_fail("Not enough graphics memory for that size"); cap_free(); return; }
        if (!rec_start(cw, ch, rt_frame_hz(), hdr ? hdr_nits : NULL)) { cap_free(); return; }
        on = true;
    }
    while (hand_in(false)) {}
    if (rec_paused()) return;  // (Shift+F12: no frames until it's resumed)
    if (slot[next_slot].busy) hand_in(true);  // (the GPU CAP_SLOTS frames behind: wait for the oldest)
    rec_video_wait();
    slot[next_slot].idx = rec_next_frame();
    slot[next_slot].inp_on = g_settings.input_display != FPS_OFF && g_settings.input_display_rec;
    if (slot[next_slot].inp_on) input_shown(&slot[next_slot].inp);
    float hp[3] = {hdr_nits[0], hdr_nits[1], b->hdr_window ? 0.0f : 1.0f};  // (an SDR image in an HDR recording: decoded)
    vk_capture_draw(b, img, img_view, cw, ch, slot[next_slot].buf, img_new, hdr ? hp : NULL);
    img_new = false;
    slot[next_slot].seq = vk_pending_seq();
    slot[next_slot].busy = true;
    next_slot = (next_slot + 1) % CAP_SLOTS;
}
