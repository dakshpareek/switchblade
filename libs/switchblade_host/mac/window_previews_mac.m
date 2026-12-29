#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include "desktop_internal.h"

enum { PREVIEW_FIRST_TEXTURE = 8, PREVIEW_LIMIT = 6, PREVIEW_WIDTH = 448, PREVIEW_HEIGHT = 216 };

typedef enum { PreviewEmpty, PreviewQueued, PreviewAttempted, PreviewReady } PreviewStatus;

typedef struct {
    uint64_t token;
    CGWindowID wid;
    pid_t pid;
    PreviewStatus status;
    uint16_t width;
    uint16_t height;
} WindowPreview;

static WindowPreview g_previews[PREVIEW_LIMIT];
static uint64_t g_preview_host;
static uint64_t g_preview_session;
static uint64_t g_preview_token;
static bool g_preview_busy;
static bool g_shareable_checked;
static SCShareableContent *g_shareable;

static void preview_start_next(void);

static void preview_finish(uint64_t host, unsigned index, uint64_t token, NSData *pixels,
                           uint16_t width, uint16_t height) {
    g_preview_busy = false;
    WindowPreview *slot = &g_previews[index];
    if (g_preview_host == host && slot->token == token && pixels.length > 0
        && blood_ui_upload_external_pixels(host, PREVIEW_FIRST_TEXTURE + index, pixels.bytes,
                                           pixels.length, width, height, width * 4u, PixelOrder_Rgba8)) {
        slot->status = PreviewReady;
        slot->width = width;
        slot->height = height;
        desktop_post_menu(desktop_for(host), SWITCHBLADE_MENU_WINDOW_PREVIEW_READY, 0);
    }
    preview_start_next();
}

static NSData *preview_pixels(CGImageRef image, uint16_t *width, uint16_t *height) {
    if (!image) return nil;
    size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
    if (w == 0 || w > PREVIEW_WIDTH || h == 0 || h > PREVIEW_HEIGHT) return nil;
    NSMutableData *pixels = [NSMutableData dataWithLength:w * h * 4u];
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (!cs) return nil;
    CGContextRef ctx = CGBitmapContextCreate(pixels.mutableBytes, w, h, 8, w * 4u, cs,
                                             kCGImageAlphaNoneSkipLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(cs);
    if (!ctx) return nil;
    CGRect area = CGRectMake(0, 0, w, h);
    CGContextSetRGBFillColor(ctx, 0, 0, 0, 1);
    CGContextFillRect(ctx, area);
    CGContextDrawImage(ctx, area, image);
    CGContextRelease(ctx);
    *width = (uint16_t)w;
    *height = (uint16_t)h;
    return pixels;
}

static void preview_capture(SCWindow *window, unsigned index) API_AVAILABLE(macos(14.0)) {
    CGSize size = window.frame.size;
    if (!isfinite(size.width) || !isfinite(size.height) || size.width <= 0 || size.height <= 0) return;
    CGFloat scale = fmin(PREVIEW_WIDTH / size.width, PREVIEW_HEIGHT / size.height);
    SCContentFilter *filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:window];
    SCStreamConfiguration *config = [SCStreamConfiguration new];
    config.width = (size_t)fmax(1, floor(size.width * scale));
    config.height = (size_t)fmax(1, floor(size.height * scale));
    config.ignoreShadowsSingleWindow = YES;
    config.showsCursor = NO;
    uint64_t host = g_preview_host;
    uint64_t token = g_previews[index].token;
    g_preview_busy = true;
    [SCScreenshotManager captureImageWithFilter:filter configuration:config completionHandler:^(CGImageRef image, NSError *error) {
        uint16_t w = 0, h = 0;
        NSData *pixels = error ? nil : preview_pixels(image, &w, &h);
        dispatch_async(dispatch_get_main_queue(), ^{ preview_finish(host, index, token, pixels, w, h); });
    }];
}

static void preview_start_next(void) {
    if (!g_preview_host || g_preview_busy) return;
    if (@available(macOS 14.0, *)) {
        if (!g_shareable_checked) {
            g_shareable_checked = true;
            if (!CGPreflightScreenCaptureAccess()) return;
            uint64_t session = g_preview_session;
            g_preview_busy = true;
            [SCShareableContent getShareableContentExcludingDesktopWindows:YES onScreenWindowsOnly:NO
                                                       completionHandler:^(SCShareableContent *content, NSError *error) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    g_preview_busy = false;
                    if (g_preview_session == session && !error) g_shareable = content;
                    preview_start_next();
                });
            }];
            return;
        }
        if (!g_shareable) return;
        for (unsigned index = 0; index < PREVIEW_LIMIT; index++) {
            WindowPreview *slot = &g_previews[index];
            if (slot->status != PreviewQueued) continue;
            slot->status = PreviewAttempted;
            for (SCWindow *window in g_shareable.windows) {
                if (window.windowID == slot->wid && window.owningApplication.processID == slot->pid) {
                    preview_capture(window, index);
                    if (g_preview_busy) return;
                    break;
                }
            }
        }
    }
}

uint64_t switchblade_mac_window_preview(uint64_t host, uint64_t index, uint64_t wid, uint64_t pid) {
    SwitchbladeDesktop *d = desktop_for(host);
    if (!d || d->headless || ![NSThread isMainThread] || index >= PREVIEW_LIMIT
        || wid == 0 || wid >= UINT32_C(0x80000000) || pid == 0 || pid > INT32_MAX) return 0;
    if (g_preview_host != host) {
        switchblade_mac_window_preview_trim(g_preview_host, 0);
        g_preview_host = host;
    }
    WindowPreview *slot = &g_previews[index];
    if (slot->wid != (CGWindowID)wid || slot->pid != (pid_t)pid) {
        if (slot->status == PreviewReady) (void)blood_ui_clear_external_texture(host, PREVIEW_FIRST_TEXTURE + index);
        *slot = (WindowPreview){ .token = ++g_preview_token, .wid = (CGWindowID)wid, .pid = (pid_t)pid, .status = PreviewQueued };
        return 0;
    }
    if (slot->status != PreviewReady) return 0;
    uint32_t image = UI_IMAGE_EXTERNAL | (PREVIEW_FIRST_TEXTURE + (uint32_t)index);
    return ((uint64_t)slot->height << 48) | ((uint64_t)slot->width << 32) | image;
}

uint64_t switchblade_mac_window_preview_trim(uint64_t host, uint64_t count) {
    if (!host || g_preview_host != host || ![NSThread isMainThread]) return 0;
    for (uint64_t index = count; index < PREVIEW_LIMIT; index++) {
        if (g_previews[index].status == PreviewReady)
            (void)blood_ui_clear_external_texture(host, PREVIEW_FIRST_TEXTURE + index);
        g_previews[index] = (WindowPreview){ 0 };
    }
    if (count == 0) {
        g_preview_host = 0;
        g_preview_session++;
        g_shareable = nil;
        g_shareable_checked = false;
    } else {
        preview_start_next();
    }
    return 1;
}
