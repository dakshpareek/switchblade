// Exercise the actual desktop host geometry without creating a window.
#include "panel_placement.h"
#include <assert.h>

int main(void) {
    NSSize full = NSMakeSize(750, 460);
    NSSize compact = NSMakeSize(750, 56);
    NSRect work = NSMakeRect(0, 0, 1280, 800);
    NSRect automatic = NSZeroRect;
    NSRect frame = panel_placement(work, full, 1, NSZeroRect, &automatic);
    assert(NSEqualRects(frame, NSMakeRect(265, 204, 750, 460))); // 136 above, 204 below
    frame = panel_placement(work, compact, 1, frame, &automatic);
    assert(NSEqualRects(frame, NSMakeRect(265, 608, 750, 56)));

    // Expanding in place keeps the search bar fixed. A changed work area must
    // still re-center it on the next summon, not mistake the resize for a drag.
    frame = NSMakeRect(265, 204, 750, 460);
    work = NSMakeRect(0, 0, 1440, 900);
    frame = panel_placement(work, full, 1, frame, &automatic);
    assert(NSEqualRects(frame, NSMakeRect(345, 264, 750, 460)));
    frame = panel_placement(work, full, 1, frame, &automatic);
    assert(NSEqualRects(frame, NSMakeRect(345, 264, 750, 460)));

    // Deliberate origins survive content changes and clamp at the work-area edges.
    frame = panel_placement(work, full, 1, NSMakeRect(100, 500, 750, 56), &automatic);
    assert(NSEqualRects(frame, NSMakeRect(100, 96, 750, 460)));
    frame = panel_placement(work, compact, 1, NSMakeRect(750, 0, 750, 460), &automatic);
    assert(NSEqualRects(frame, NSMakeRect(690, 404, 750, 56)));

    // The next display is left of and below the main display. Scale the panel
    // in points, not backing pixels. Both heights share a top edge of 620.
    work = NSMakeRect(-1440, -150, 1440, 900);
    frame = panel_placement(work, full, 1.25, frame, &automatic);
    assert(NSEqualRects(frame, NSMakeRect(-1189, 45, 938, 575)));
    frame = panel_placement(work, compact, 1.25, frame, &automatic);
    assert(NSEqualRects(frame, NSMakeRect(-1189, 550, 938, 70)));

    work = NSMakeRect(20, 42, 1920, 1440);
    frame = panel_placement(work, full, 1, frame, &automatic);
    assert(NSEqualRects(frame, NSMakeRect(605, 705, 750, 460))); // capped at 317 above
    work = NSMakeRect(20, 42, 800, 500);
    frame = panel_placement(work, full, 1, frame, &automatic);
    assert(NSEqualRects(frame, NSMakeRect(45, 66, 750, 460)));
    frame = panel_placement(work, compact, 1.5, frame, &automatic);
    assert(NSEqualRects(frame, NSMakeRect(20, 458, 1125, 84))); // oversized: keep search reachable

    // The window switcher is wider and taller than the launcher: centred, and all of it on screen.
    NSRect fresh = NSZeroRect;
    work = NSMakeRect(0, 70, 1512, 880);
    frame = panel_placement(work, NSMakeSize(PANEL_MAX_W_PT, PANEL_MAX_H_PT), 1, NSZeroRect, &fresh);
    assert(NSContainsRect(work, frame) && NSMidX(frame) == NSMidX(work));
    return 0;
}
