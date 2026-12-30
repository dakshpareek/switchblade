// Windows on other Spaces for windows_mac.m. kAXWindowsAttribute lists only the current Space, so a
// fullscreen app reports no windows once the user leaves it. Elements seen earlier stay valid and are
// kept here; the rest are found by probing the app's element ids. VLC's fullscreen video is a surface
// that covers a display: on an ordinary desktop, or in a Space of its own where it may have no element.
// The private symbols are optional.
#pragma once
#include <dlfcn.h>

extern AXUIElementRef _AXUIElementCreateWithRemoteToken(CFDataRef token) __attribute__((weak_import));

#define WINS_SCAN_IDS     1000u
#define WINS_SCAN_NS      (200uLL * NSEC_PER_MSEC)
#define WINS_ALL_SPACES   7
#define WINS_FULLSCREEN_SPACE 4
#define WINS_USER_GENERATED 0x200u

typedef int (*WinsConnectionFn)(void);
typedef CFArrayRef (*WinsSpacesFn)(int, int, CFArrayRef);
typedef int (*WinsSpaceTypeFn)(int, uint64_t);
typedef CGError (*WinsOrderedFn)(int, uint32_t, uint8_t *);
typedef CGError (*WinsFrontFn)(ProcessSerialNumber *, uint32_t, uint32_t);
typedef CGError (*WinsPostFn)(ProcessSerialNumber *, uint8_t *);

static WinsConnectionFn g_wins_connection;
static WinsSpacesFn     g_wins_spaces;
static WinsSpaceTypeFn  g_wins_space_type;
static WinsOrderedFn    g_wins_ordered;
static WinsFrontFn      g_wins_front;
static WinsPostFn       g_wins_post;

static pthread_mutex_t g_wins_ax_mu = PTHREAD_MUTEX_INITIALIZER;
static NSMutableDictionary<NSNumber *, id> *g_wins_ax;       // window id -> AXUIElementRef
static NSMutableSet<NSNumber *>            *g_wins_ax_missed; // probed once without a match

static void wins_spaces_init(void) {
    g_wins_ax = [NSMutableDictionary dictionary];
    g_wins_ax_missed = [NSMutableSet set];
    void *lib = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_LAZY);
    if (!lib) return;
    g_wins_connection = (WinsConnectionFn)dlsym(lib, "SLSMainConnectionID");
    g_wins_spaces = (WinsSpacesFn)dlsym(lib, "SLSCopySpacesForWindows");
    g_wins_space_type = (WinsSpaceTypeFn)dlsym(lib, "SLSSpaceGetType");
    g_wins_ordered = (WinsOrderedFn)dlsym(lib, "SLSWindowIsOrderedIn");
    g_wins_front = (WinsFrontFn)dlsym(lib, "_SLPSSetFrontProcessWithOptions");
    g_wins_post = (WinsPostFn)dlsym(lib, "SLPSPostEventRecordTo");
}

static void wins_filter_surfaces(NSMutableArray<SwitchbladeWinRec *> *rows, pid_t pid,
                                 NSSet<NSNumber *> *windowIDs, bool complete) {
    if (!complete) return;
    NSMutableIndexSet *unmatched = [NSMutableIndexSet indexSet];
    bool matched = false;
    for (NSUInteger i = 0; i < rows.count; i++) {
        SwitchbladeWinRec *r = rows[i];
        if (r.pid != pid || !(r.flags & WINS_FLAG_ON_SCREEN)) continue;
        if ([windowIDs containsObject:@(r.wid)]) matched = true;
        else if (!r.title.length) [unmatched addIndex:i];
    }
    if (matched) [rows removeObjectsAtIndexes:unmatched];
}

static void wins_ax_remember(uint32_t wid, AXUIElementRef w) {
    pthread_mutex_lock(&g_wins_ax_mu);
    g_wins_ax[@(wid)] = (__bridge id)w;
    pthread_mutex_unlock(&g_wins_ax_mu);
}

static AXUIElementRef wins_ax_copy_known(pid_t pid, uint32_t wid) {
    pthread_mutex_lock(&g_wins_ax_mu);
    id el = g_wins_ax[@(wid)];
    pthread_mutex_unlock(&g_wins_ax_mu);
    pid_t owner = 0;
    if (!el || AXUIElementGetPid((__bridge AXUIElementRef)el, &owner) != kAXErrorSuccess || owner != pid) return NULL;
    return (AXUIElementRef)CFBridgingRetain(el);
}

static bool wins_covers_display(CGRect bounds) {
    CGDirectDisplayID ids[16];
    uint32_t n = 0u;
    if (CGGetActiveDisplayList(16u, ids, &n) != kCGErrorSuccess) return false;
    for (uint32_t i = 0; i < n; i++) {
        CGSize size = CGDisplayBounds(ids[i]).size;
        if (bounds.size.width >= size.width && bounds.size.height >= size.height * 0.9) return true;
    }
    return false;
}

// VLC's fullscreen window has the subrole AXUnknown, which Chrome's toolbar strips also use, so an
// unknown window counts only when it covers a display.
static bool wins_is_window_subrole(NSString *subrole, bool covers) {
    return [subrole isEqualToString:@"AXStandardWindow"] || [subrole isEqualToString:@"AXDialog"]
        || (covers && [subrole isEqualToString:@"AXUnknown"]);
}

static NSArray<NSNumber *> *wins_spaces_of(NSNumber *wid) {
    if (!g_wins_connection || !g_wins_spaces) return @[];
    return CFBridgingRelease(g_wins_spaces(g_wins_connection(), WINS_ALL_SPACES, (__bridge CFArrayRef)@[wid])) ?: @[];
}

// A closed window can linger in the window list without being ordered in.
static bool wins_is_open(uint32_t wid) {
    uint8_t ordered = 0u;
    return g_wins_connection && g_wins_ordered
        && g_wins_ordered(g_wins_connection(), wid, &ordered) == kCGErrorSuccess && ordered;
}

static bool wins_owns_fullscreen_space(NSArray<NSNumber *> *spaces) {
    return spaces.count == 1 && g_wins_space_type
        && g_wins_space_type(g_wins_connection(), spaces[0].unsignedLongLongValue) == WINS_FULLSCREEN_SPACE;
}

static NSDictionary<NSNumber *, NSArray *> *wins_copy_ax_windows(NSArray<NSNumber *> *pids) {
    NSMutableDictionary<NSNumber *, NSArray *> *out = [NSMutableDictionary dictionary];
    NSLock *lock = [NSLock new];
    dispatch_apply(pids.count, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^(size_t i) {
        @autoreleasepool {
            AXUIElementRef app = AXUIElementCreateApplication((pid_t)pids[i].intValue);
            if (!app) return;
            AXUIElementSetMessagingTimeout(app, 0.15f);
            CFTypeRef value = NULL;
            AXError err = AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, &value);
            CFRelease(app);
            id windows = CFBridgingRelease(value);
            if (err != kAXErrorSuccess || ![windows isKindOfClass:[NSArray class]]) return;
            [lock lock];
            out[pids[i]] = windows;
            [lock unlock];
        }
    });
    return out;
}

static void wins_scan_app(pid_t pid, NSMutableSet<NSNumber *> *wanted, NSSet<NSNumber *> *covering, uint64_t deadline) {
    if (!_AXUIElementCreateWithRemoteToken || !_AXUIElementGetWindow) return;
    for (uint64_t element = 0; element < WINS_SCAN_IDS && wanted.count > 0; element++) {
        if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) >= deadline) return;
        uint8_t token[20] = {0};
        uint32_t magic = 0x636f636fu;
        memcpy(token, &pid, sizeof pid);
        memcpy(token + 8, &magic, sizeof magic);
        memcpy(token + 12, &element, sizeof element);
        NSData *data = [NSData dataWithBytes:token length:sizeof token];
        AXUIElementRef w = _AXUIElementCreateWithRemoteToken((__bridge CFDataRef)data);
        if (!w) continue;
        AXUIElementSetMessagingTimeout(w, 0.025f);
        CGWindowID wid = 0u;
        if (_AXUIElementGetWindow(w, &wid) == kAXErrorSuccess && [wanted containsObject:@(wid)]) {
            // Some apps answer only for the controls inside a window, which name it.
            CFTypeRef outer = NULL;
            NSString *role = g2_ax_copy_nsstring(w, kAXRoleAttribute);
            if (![role isEqualToString:@"AXWindow"]
                && AXUIElementCopyAttributeValue(w, kAXWindowAttribute, &outer) == kAXErrorSuccess
                && outer && CFGetTypeID(outer) == AXUIElementGetTypeID()) {
                CFRelease(w);
                w = (AXUIElementRef)CFRetain(outer);
            }
            if (outer) CFRelease(outer);
            NSString *subrole = g2_ax_copy_nsstring(w, kAXSubroleAttribute);
            CGWindowID named = 0u;
            if (subrole.length > 0 && _AXUIElementGetWindow(w, &named) == kAXErrorSuccess && named == wid
                && wins_is_window_subrole(subrole, [covering containsObject:@(wid)])) {
                wins_ax_remember(wid, w);
                [wanted removeObject:@(wid)];
            }
        }
        CFRelease(w);
    }
}

// Appends the windows of regular apps that sit on another Space and are not in `byWid` yet.
static void wins_append_other_spaces(NSMutableArray<SwitchbladeWinRec *> *recs,
                                     NSMutableDictionary<NSNumber *, SwitchbladeWinRec *> *byWid,
                                     NSDictionary<NSNumber *, NSRunningApplication *> *appsByPid) {
    NSArray<NSDictionary *> *all = CFBridgingRelease(CGWindowListCopyWindowInfo(
        kCGWindowListOptionAll | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
    if (!all) return;
    NSMutableSet<NSNumber *> *alive = [NSMutableSet setWithCapacity:all.count];
    NSMutableSet<NSNumber *> *covering = [NSMutableSet set];
    NSMutableDictionary<NSNumber *, NSArray<NSNumber *> *> *spaces = [NSMutableDictionary dictionary];
    NSMutableArray<NSDictionary *> *found = [NSMutableArray array];
    NSMutableDictionary<NSNumber *, NSMutableSet<NSNumber *> *> *scan = [NSMutableDictionary dictionary];
    for (NSDictionary *info in all) {
        NSNumber *wid = info[(id)kCGWindowNumber], *pid = info[(id)kCGWindowOwnerPID];
        if (!wid || !pid) continue;
        [alive addObject:wid];
        CGRect bounds = CGRectZero;
        NSDictionary *dict = info[(id)kCGWindowBounds];
        if (!appsByPid[pid] || byWid[wid] || [info[(id)kCGWindowLayer] intValue] != 0
            || [info[(id)kCGWindowIsOnscreen] boolValue] || [info[(id)kCGWindowAlpha] doubleValue] <= 0.0
            || !dict || !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)dict, &bounds)
            || bounds.size.width < 48.0 || bounds.size.height < 36.0 || !wins_is_open(wid.unsignedIntValue)) continue;
        NSArray<NSNumber *> *on = wins_spaces_of(wid);
        if (on.count == 0) continue;
        spaces[wid] = on;
        [found addObject:info];
        if (wins_covers_display(bounds)) [covering addObject:wid];
        pthread_mutex_lock(&g_wins_ax_mu);
        bool probe = !g_wins_ax[wid] && ![g_wins_ax_missed containsObject:wid];
        pthread_mutex_unlock(&g_wins_ax_mu);
        if (!probe) continue;
        if (!scan[pid]) scan[pid] = [NSMutableSet set];
        [scan[pid] addObject:wid];
    }

    NSArray<NSNumber *> *pids = scan.allKeys;
    uint64_t deadline = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + WINS_SCAN_NS;
    dispatch_apply(pids.count, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^(size_t i) {
        @autoreleasepool { wins_scan_app((pid_t)pids[i].intValue, scan[pids[i]], covering, deadline); }
    });

    pthread_mutex_lock(&g_wins_ax_mu);
    for (NSNumber *pid in pids) [g_wins_ax_missed unionSet:scan[pid]];
    [g_wins_ax_missed intersectSet:alive];
    for (NSNumber *wid in g_wins_ax.allKeys) if (![alive containsObject:wid]) [g_wins_ax removeObjectForKey:wid];
    pthread_mutex_unlock(&g_wins_ax_mu);

    // Ordinary windows first, so a fullscreen surface is listed only when its Space has nothing else.
    NSMutableSet<NSString *> *listed = [NSMutableSet set];
    uint32_t order = 0u;
    for (int surfaces = 0; surfaces < 2; surfaces++) {
        for (NSDictionary *info in found) {
            if (recs.count >= WINS_MAX_ROWS) return;
            NSNumber *wid = info[(id)kCGWindowNumber];
            if (byWid[wid]) continue;
            NSRunningApplication *app = appsByPid[info[(id)kCGWindowOwnerPID]];
            pid_t pid = app.processIdentifier;
            NSString *place = [NSString stringWithFormat:@"%d %@", pid, spaces[wid][0]];
            AXUIElementRef w = wins_ax_copy_known(pid, wid.unsignedIntValue);
            NSString *title = nil, *subrole = nil;
            if (w) {
                AXUIElementSetMessagingTimeout(w, 0.025f);
                title = g2_ax_copy_nsstring(w, kAXTitleAttribute);
                subrole = g2_ax_copy_nsstring(w, kAXSubroleAttribute);
                CFRelease(w);
            }
            bool wanted = surfaces
                ? [covering containsObject:wid] && ![listed containsObject:place]
                    && (w || wins_owns_fullscreen_space(spaces[wid]))
                : w && ![subrole isEqualToString:@"AXUnknown"];
            if (!wanted) continue;
            [listed addObject:place];
            SwitchbladeWinRec *r = [[SwitchbladeWinRec alloc] init];
            r.wid = wid.unsignedIntValue;
            r.pid = pid;
            r.bundle = app.bundleIdentifier ?: @"";
            r.appName = app.localizedName ?: @"";
            r.appPath = app.bundleURL ? app.bundleURL.path : @"";
            r.title = title ?: @"";
            r.flags = app.isHidden ? WINS_FLAG_HIDDEN_APP : 0u;
            r.zRank = 200000u + order++;
            r.winMru = wins_mru_stamp_for_win(r.wid);
            r.appMru = wins_mru_stamp_for_pid(pid);
            byWid[wid] = r;
            [recs addObject:r];
        }
    }
}

// Records the window an app had focused as it lost focus, so a switch made without Switchblade
// still ranks the right one of several windows.
static void wins_mru_note_left(pid_t pid) {
    uint64_t stamp = wins_mru_tick();
    dispatch_async(g_wins_enum_q, ^{
        if (!AXIsProcessTrusted() || !_AXUIElementGetWindow) return;
        AXUIElementRef app = AXUIElementCreateApplication(pid);
        if (!app) return;
        AXUIElementSetMessagingTimeout(app, 0.025f);
        CFTypeRef w = NULL;
        CGWindowID wid = 0u;
        if (AXUIElementCopyAttributeValue(app, kAXFocusedWindowAttribute, &w) == kAXErrorSuccess && w) {
            if (CFGetTypeID(w) == AXUIElementGetTypeID()
                && _AXUIElementGetWindow((AXUIElementRef)w, &wid) == kAXErrorSuccess) {
                wins_ax_remember(wid, (AXUIElementRef)w);
                wins_mru_stamp_win(wid, pid, stamp);
            }
            CFRelease(w);
        }
        CFRelease(app);
    });
}

// Fronting an app leaves the key window to the app, and Chrome keeps the one it had. This event
// record is the one WindowServer sends when a window becomes key.
static void wins_make_key(ProcessSerialNumber *psn, uint32_t wid) {
    if (!g_wins_post) return;
    uint8_t record[0xf8] = {0};
    record[0x04] = sizeof record;
    record[0x3a] = 0x10;
    memcpy(record + 0x3c, &wid, sizeof wid);
    memset(record + 0x20, 0xff, 0x10);
    for (uint8_t phase = 1; phase <= 2; phase++) {
        record[0x08] = phase;
        (void)g_wins_post(psn, record);
    }
}

// Asks WindowServer to front one window, which also moves to its Space. False when the window is
// minimized or unknown to WindowServer, which Accessibility handles.
static AXUIElementRef wins_find_ax_window_exact(pid_t pid, uint32_t wid32);
static bool wins_front_window(pid_t pid, uint32_t wid) {
    if (!g_wins_front || wid == 0u || wid >= 0x80000000u) return false;
    // Without its element the window cannot be raised alone, and its app's other windows come along.
    AXUIElementRef win = wins_ax_copy_known(pid, wid);
    if (!win) win = wins_find_ax_window_exact(pid, wid);
    if (win) AXUIElementSetMessagingTimeout(win, 0.15f);
    bool ok = false;
    if (!win || !wins_ax_is_bool_true(win, kAXMinimizedAttribute)) {
        ProcessSerialNumber psn = {0};
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        ok = GetProcessForPID(pid, &psn) == noErr
            && g_wins_front(&psn, wid, WINS_USER_GENERATED) == kCGErrorSuccess;
#pragma clang diagnostic pop
        if (ok) wins_make_key(&psn, wid);
        if (ok && win) (void)AXUIElementPerformAction(win, kAXRaiseAction);
    }
    if (win) CFRelease(win);
    return ok;
}

// True when the target replaced a switch to `pid` before macOS can have settled it. Needs g_mru_mu.
static bool wins_target_is_quick(pid_t pid) {
    return g_wins_target_before.pid == pid && g_wins_target.stamp - g_wins_target_before.stamp < WINS_FOCUS_SETTLE_NS;
}

static void wins_target_set(uint32_t wid, pid_t pid) {
    pthread_mutex_lock(&g_mru_mu);
    g_wins_target_before = g_wins_target;
    g_wins_target = (WinMruEntry){ .pid = pid, .wid = wid, .stamp = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) };
    pthread_mutex_unlock(&g_mru_mu);
}

// Another app coming forward means the user moved on from the target, unless it is the late arrival of
// the switch the target replaced.
static void wins_target_settle(pid_t activated) {
    pthread_mutex_lock(&g_mru_mu);
    if (g_wins_target.pid != activated && !wins_target_is_quick(activated)) g_wins_target = (WinMruEntry){0};
    pthread_mutex_unlock(&g_mru_mu);
}

static WinMruEntry wins_target_get(uint64_t now) {
    pthread_mutex_lock(&g_mru_mu);
    WinMruEntry t = g_wins_target;
    pthread_mutex_unlock(&g_mru_mu);
    return t.pid > 0 && now - t.stamp < WINS_FOCUS_SETTLE_NS ? t : (WinMruEntry){0};
}

static bool wins_is_on_screen(uint32_t wid) {
    CFArrayRef info = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, wid);
    bool shown = false;
    if (info && CFArrayGetCount(info) > 0) {
        CFBooleanRef on = CFDictionaryGetValue(CFArrayGetValueAtIndex(info, 0), kCGWindowIsOnscreen);
        shown = on && CFBooleanGetValue(on);
    }
    if (info) CFRelease(info);
    return shown;
}

// The stamp of the switch to this window, or 0 once another switch or app replaced it.
static uint64_t wins_target_stamp(pid_t pid, uint32_t wid) {
    pthread_mutex_lock(&g_mru_mu);
    uint64_t stamp = g_wins_target.pid == pid && g_wins_target.wid == wid ? g_wins_target.stamp : 0u;
    pthread_mutex_unlock(&g_mru_mu);
    return stamp;
}

// WindowServer does not move to the Space of a window that was never shown: its app becomes active
// while the display stays where it was. True once `wid` is on screen, or when another switch replaced
// this one; false when only activating the app will show it.
#define WINS_SHOW_WAIT_MS 400u
static bool wins_shown_or_replaced(pid_t pid, uint32_t wid) {
    for (uint32_t waited = 0u; ; waited += 20u) {
        if (wins_is_on_screen(wid) || !wins_target_stamp(pid, wid)) return true;
        if (waited >= WINS_SHOW_WAIT_MS) return false;
        usleep(20000);
    }
}

// A switch back during a Space animation loses: macOS ends the animation on the window it was going
// to. Ask again until the settle time is over.
#define WINS_KEEP_STEP_MS 200
static void wins_keep_in_front_step(pid_t pid, uint32_t wid, uint64_t stamp) {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, WINS_KEEP_STEP_MS * NSEC_PER_MSEC), g_wins_action_q, ^{
        if (wins_target_stamp(pid, wid) != stamp
            || clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - stamp >= WINS_FOCUS_SETTLE_NS) return;
        if (!wins_is_on_screen(wid)) (void)wins_front_window(pid, wid);
        wins_keep_in_front_step(pid, wid, stamp);
    });
}

static void wins_keep_in_front(pid_t pid, uint32_t wid) {
    pthread_mutex_lock(&g_mru_mu);
    bool quick = g_wins_target_before.pid > 0 && wins_target_is_quick(g_wins_target_before.pid);
    pthread_mutex_unlock(&g_mru_mu);
    uint64_t stamp = quick ? wins_target_stamp(pid, wid) : 0u;
    if (stamp) wins_keep_in_front_step(pid, wid, stamp);
}

// Marks the window a switch just asked for as the one in front, ahead of every reported window.
static void wins_target_to_front(WinMruEntry target, SwitchbladeWinRec *r) {
    if (target.pid <= 0 || !r || r.pid != target.pid) return;
    r.flags = (r.flags | WINS_FLAG_ON_SCREEN | WINS_FLAG_FRONTMOST) & ~(WINS_FLAG_MINIMIZED | WINS_FLAG_HIDDEN_APP);
    r.zRank = 0u;
}

// The window in front comes first, then the most recently used. Visible windows keep the
// front-to-back order WindowServer reports, and windows on other Spaces are merged in by last use.
// Activation is tracked per app, so only the app's latest window takes the app's stamp.
static void wins_sort_recent(NSMutableArray<SwitchbladeWinRec *> *recs) {
    NSMutableDictionary<NSNumber *, SwitchbladeWinRec *> *latest = [NSMutableDictionary dictionary];
    NSMutableArray<SwitchbladeWinRec *> *visible = [NSMutableArray array], *away = [NSMutableArray array];
    for (SwitchbladeWinRec *r in recs) {
        bool shown = (r.flags & WINS_FLAG_ON_SCREEN) && !(r.flags & WINS_FLAG_MINIMIZED);
        [(shown ? visible : away) addObject:r];
        SwitchbladeWinRec *top = latest[@(r.pid)];
        bool by_z = (r.flags & WINS_FLAG_FRONTMOST) != 0u;
        if (!top || (!by_z && r.winMru > top.winMru)
            || ((by_z || r.winMru == top.winMru) && r.zRank < top.zRank)) latest[@(r.pid)] = r;
    }
    uint64_t (^used)(SwitchbladeWinRec *) = ^uint64_t(SwitchbladeWinRec *r) {
        return latest[@(r.pid)] == r && r.appMru > r.winMru ? r.appMru : r.winMru;
    };
    [visible sortUsingComparator:^NSComparisonResult(SwitchbladeWinRec *a, SwitchbladeWinRec *b) {
        return [@(a.zRank) compare:@(b.zRank)];
    }];
    [away sortUsingComparator:^NSComparisonResult(SwitchbladeWinRec *a, SwitchbladeWinRec *b) {
        uint64_t ua = used(a), ub = used(b);
        if (ua != ub) return ua > ub ? NSOrderedAscending : NSOrderedDescending;
        if (a.appMru != b.appMru) return a.appMru > b.appMru ? NSOrderedAscending : NSOrderedDescending;
        if (a.zRank != b.zRank) return a.zRank < b.zRank ? NSOrderedAscending : NSOrderedDescending;
        return [a.appName localizedCaseInsensitiveCompare:b.appName];
    }];
    // With several displays WindowServer can list another display's windows first.
    for (NSUInteger i = 1; i < visible.count && !(visible[0].flags & WINS_FLAG_FRONTMOST); i++) {
        if (!(visible[i].flags & WINS_FLAG_FRONTMOST)) continue;
        SwitchbladeWinRec *front = visible[i];
        [visible removeObjectAtIndex:i];
        [visible insertObject:front atIndex:0];
    }
    // A visible window is at least as recent as every visible window behind it.
    NSMutableArray<NSNumber *> *recent = [NSMutableArray array];
    uint64_t best = 0;
    for (SwitchbladeWinRec *r in visible.reverseObjectEnumerator) {
        best = MAX(best, used(r));
        [recent insertObject:@(best) atIndex:0];
    }
    [recs removeAllObjects];
    NSUInteger v = 0, o = 0;
    while (v < visible.count || o < away.count) {
        bool front = v == 0 && visible.count > 0 && (visible[0].flags & WINS_FLAG_FRONTMOST);
        bool take = o >= away.count || (v < visible.count
            && (front || recent[v].unsignedLongLongValue >= used(away[o])));
        [recs addObject:take ? visible[v++] : away[o++]];
    }
}

// True when w is a real standard window (role AXWindow, subrole empty/AXStandardWindow) and
// not a Desktop AXScrollArea, an AXSheet on a document window, or a bare application element.
static bool wins_is_standard_ax_window(AXUIElementRef w) {
    if (!w) return false;
    NSString *role = g2_ax_copy_nsstring(w, kAXRoleAttribute);
    if (role.length == 0 || ![role isEqualToString:@"AXWindow"]) return false;
    NSString *sub = g2_ax_copy_nsstring(w, kAXSubroleAttribute);
    return (sub.length == 0 || [sub isEqualToString:@"AXStandardWindow"]);
}

static AXUIElementRef wins_find_ax_window_mode(pid_t pid, uint32_t wid, bool exact) {
    if (pid <= 0 || !AXIsProcessTrusted() || (exact && (wid == 0u || wid >= 0x80000000u || !_AXUIElementGetWindow))) return NULL;
    AXUIElementRef app_el = AXUIElementCreateApplication(pid);
    if (!app_el) return NULL;
    AXUIElementSetMessagingTimeout(app_el, 0.15f);
    CFTypeRef arrRef = NULL;
    AXUIElementRef matched = NULL;
    AXUIElementRef first_std = NULL;
    if (AXUIElementCopyAttributeValue(app_el, kAXWindowsAttribute, &arrRef) == kAXErrorSuccess && arrRef) {
        if (CFGetTypeID(arrRef) == CFArrayGetTypeID()) {
            CFArrayRef arr = (CFArrayRef)arrRef;
            CFIndex n = CFArrayGetCount(arr);
            for (CFIndex i = 0; i < n; i++) {
                AXUIElementRef w = (AXUIElementRef)CFArrayGetValueAtIndex(arr, i);
                if (!exact && !first_std && wins_is_standard_ax_window(w)) first_std = (AXUIElementRef)CFRetain(w);
                if (wid > 0u && wid < 0x80000000u && _AXUIElementGetWindow) {
                    CGWindowID cwid = 0u;
                    if (_AXUIElementGetWindow(w, &cwid) == kAXErrorSuccess && (uint32_t)cwid == wid) {
                        matched = (AXUIElementRef)CFRetain(w);
                        break;
                    }
                }
            }
        }
        CFRelease(arrRef);
    }
    CFRelease(app_el);
    if (!matched && wid > 0u && wid < 0x80000000u) matched = wins_ax_copy_known(pid, wid);
    if (matched) { if (first_std) CFRelease(first_std); return matched; }
    return exact ? NULL : first_std;
}
static AXUIElementRef wins_find_ax_window(pid_t pid, uint32_t wid) { return wins_find_ax_window_mode(pid, wid, false); }
static AXUIElementRef wins_find_ax_window_exact(pid_t pid, uint32_t wid32) { return wins_find_ax_window_mode(pid, wid32, true); }
