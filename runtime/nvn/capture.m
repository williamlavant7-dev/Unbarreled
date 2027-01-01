// Video recording's frames on Metal (runtime/record.h), as runtime/nvn/vulkan/capture.c on Vulkan: every game frame's
// image (not the window's in-betweens or repeats, nor the overlay menu), drawn at the recording's size and copied out on
// the GPU, then handed to the encoder once that is done - CAP_SLOTS frames later at most, so the render thread never
// waits for the GPU just to record. Render thread only.
#include <TargetConditionals.h>
#include "../record.h"
#if REC_AVAILABLE
#import <Metal/Metal.h>

#include "../rt.h"
#include "../settings.h"
#include "../ui/input_display.h"
#include "nvn.h"
#include "renderer.h"

#define CAP_SLOTS 3

id<MTLCommandQueue> renderer_queue(void);                                                // metal.m
void metal_capture_draw(id<MTLCommandBuffer> cb, NvnTexture *t, id<MTLTexture> dst);  // metal.m
extern int rt_frame_hz(void);

// (inp: the input display's state when the frame was drawn, put in the frame as it goes to the encoder)
static struct { id<MTLBuffer> buf; id<MTLCommandBuffer> cb; uint64_t idx; bool busy, inp_on; InputShown inp; } slot[CAP_SLOTS];
static id<MTLTexture> img;
static bool on;
static uint32_t cw, ch, stride;
static int next_slot, oldest;

// The oldest frame copied out to the encoder: once the GPU is done with it (wait: waiting for it).
static bool hand_in(bool wait) {
    if (!slot[oldest].busy) return false;
    id<MTLCommandBuffer> cb = slot[oldest].cb;
    if (cb.status < MTLCommandBufferStatusCompleted) {
        if (!wait) return false;
        [cb waitUntilCompleted];
    }
    if (cb.status == MTLCommandBufferStatusError) {  // (the frame still goes in: one left out would shift the sound)
        static int n;
        if (n++ < 8) LOG("[rec] frame %llu: %s\n", (unsigned long long)slot[oldest].idx, cb.error.localizedDescription.UTF8String);
    }
    void *px = slot[oldest].buf.contents;
    if (slot[oldest].inp_on) input_display_composite(px, cw, ch, stride, &slot[oldest].inp, NULL);
    rec_frame(slot[oldest].idx, px, stride);
    slot[oldest].cb = nil;
    slot[oldest].busy = false;
    oldest = (oldest + 1) % CAP_SLOTS;
    return true;
}

static void cap_free(void) {
    for (int i = 0; i < CAP_SLOTS; i++) slot[i].buf = nil, slot[i].cb = nil, slot[i].busy = false;
    img = nil;
    next_slot = oldest = 0;
}

static bool cap_alloc(void) {
    id<MTLDevice> dev = renderer_queue().device;
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:cw height:ch mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModePrivate;
    img = [dev newTextureWithDescriptor:td];
    stride = (cw * 4 + 255) & ~255u;
    bool ok = img != nil;
    for (int i = 0; i < CAP_SLOTS; i++) {
        slot[i].buf = [dev newBufferWithLength:(NSUInteger)stride * ch options:MTLResourceStorageModeShared];
        ok &= slot[i].buf != nil;
    }
    return ok;
}

// Each game frame (metal.m backend_present_now, not for repeats): pw x ph is the picture's size in the window.
void metal_capture_frame(NvnTexture *t, double pw, double ph) {
    rec_test_frame();
    if (!on && !rec_wanted()) return;
    @autoreleasepool {
        if (on && !rec_wanted()) {  // stop: every frame copied out goes in first
            while (hand_in(true)) {}
            rec_stop();
            cap_free();
            on = false;
            return;
        }
        if (!on) {
            if (!rec_picture_size(pw, ph, &cw, &ch)) return;
            if (!cap_alloc()) { LOG("[rec] no GPU memory for a %ux%u recording\n", cw, ch); rec_fail("Not enough graphics memory for that size"); cap_free(); return; }
            if (!rec_start(cw, ch, rt_frame_hz(), NULL)) { cap_free(); return; }
            on = true;
        }
        while (hand_in(false)) {}
        if (rec_paused()) return;  // (Shift+F12: no frames until it's resumed)
        if (slot[next_slot].busy) hand_in(true);  // (the GPU CAP_SLOTS frames behind: wait for the oldest)
        rec_video_wait();
        slot[next_slot].idx = rec_next_frame();
        slot[next_slot].inp_on = g_settings.input_display != FPS_OFF && g_settings.input_display_rec;
        if (slot[next_slot].inp_on) input_shown(&slot[next_slot].inp);
        id<MTLCommandBuffer> cb = [renderer_queue() commandBuffer];
        metal_capture_draw(cb, t, img);
        id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
        [bl copyFromTexture:img sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(cw, ch, 1)
                   toBuffer:slot[next_slot].buf destinationOffset:0 destinationBytesPerRow:stride destinationBytesPerImage:(NSUInteger)stride * ch];
        [bl endEncoding];
        [cb commit];
        slot[next_slot].cb = cb;
        slot[next_slot].busy = true;
        next_slot = (next_slot + 1) % CAP_SLOTS;
    }
}
#endif
