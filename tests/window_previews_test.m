#import "../libs/switchblade_host/mac/window_previews_mac.m"
#include <assert.h>

_Atomic(SwitchbladeDesktop *) g_desktop;
static unsigned uploads, clears, notifications;

uint64_t blood_ui_upload_external_pixels(uint64_t host, uint64_t slot, const uint8_t *pixels,
                                         uint64_t length, uint64_t width, uint64_t height,
                                         uint64_t stride, uint64_t order) {
    assert(host == 1 && slot == PREVIEW_FIRST_TEXTURE && slot <= UI_MAX_EXTERNAL);
    assert(width == 2 && height == 1 && length == 8 && stride == 8 && order == PixelOrder_Rgba8);
    assert(pixels[0] == 255 && pixels[1] == 0 && pixels[2] == 0 && pixels[3] == 255);
    uploads++;
    return 1;
}

uint64_t blood_ui_clear_external_texture(uint64_t host, uint64_t slot) {
    assert(host == 1 && slot == PREVIEW_FIRST_TEXTURE);
    clears++;
    return 1;
}

uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b) {
    assert(host == 1 && kind == SWITCHBLADE_EV_MENU && !mods && !b);
    assert(a == SWITCHBLADE_MENU_WINDOW_PREVIEW_READY);
    notifications++;
    return 1;
}

int main(void) {
    @autoreleasepool {
        static SwitchbladeDesktop app;
        app.host = 1;
        app.headless = true;
        atomic_store(&g_desktop, &app);
        assert(!switchblade_mac_window_preview(1, 0, 42, 10));
        assert(!g_preview_host);
        app.headless = false;
        assert(!switchblade_mac_window_preview(1, PREVIEW_LIMIT, 42, 10));
        assert(!switchblade_mac_window_preview(1, 0, 0x80000000, 10));
        assert(!switchblade_mac_window_preview(1, 0, 42, 10));
        g_shareable_checked = true;
        uint64_t stale = g_previews[0].token;
        assert(!switchblade_mac_window_preview(1, 0, 42, 11));
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef ctx = CGBitmapContextCreate(NULL, 2, 1, 8, 8, space, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
        CGContextSetRGBFillColor(ctx, 1, 0, 0, 1);
        CGContextFillRect(ctx, CGRectMake(0, 0, 2, 1));
        CGImageRef image = CGBitmapContextCreateImage(ctx);
        uint16_t width = 0, height = 0;
        NSData *pixels = preview_pixels(image, &width, &height);
        CGImageRelease(image);
        CGContextRelease(ctx);
        CGColorSpaceRelease(space);
        assert(width == 2 && height == 1);
        preview_finish(1, 0, stale, pixels, width, height);
        assert(!uploads && !notifications);
        uint64_t current = g_previews[0].token;
        preview_finish(1, 0, current, pixels, width, height);
        assert(uploads == 1 && notifications == 1);
        uint64_t handle = switchblade_mac_window_preview(1, 0, 42, 11);
        assert((uint32_t)handle == (UI_IMAGE_EXTERNAL | PREVIEW_FIRST_TEXTURE));
        assert((handle >> 32) == 0x10002);
        switchblade_mac_window_preview_trim(1, 0);
        assert(clears == 1);
        preview_finish(1, 0, current, pixels, width, height);
        assert(uploads == 1 && notifications == 1);
    }
}
