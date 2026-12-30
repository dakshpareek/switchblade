#import "../libs/switchblade_host/mac/windows_mac.m"
#include <assert.h>

static SwitchbladeWinRec *surface(pid_t pid, uint32_t wid, NSString *title) {
    SwitchbladeWinRec *r = [SwitchbladeWinRec new];
    r.pid = pid;
    r.wid = wid;
    r.title = title;
    r.flags = WINS_FLAG_ON_SCREEN;
    return r;
}

int main(void) {
    @autoreleasepool {
        SwitchbladeWinRec *toolbar = surface(10, 1, @"");
        SwitchbladeWinRec *page = surface(10, 2, @"Docs");
        SwitchbladeWinRec *untitled = surface(10, 3, @"");
        SwitchbladeWinRec *other = surface(11, 4, @"");
        SwitchbladeWinRec *named = surface(10, 5, @"Second window");
        NSMutableArray *rows = [@[toolbar, page, untitled, other, named] mutableCopy];
        wins_filter_surfaces(rows, 10, [NSSet setWithObject:@2], false);
        assert(rows.count == 5);
        wins_filter_surfaces(rows, 10, [NSSet setWithObject:@99], true);
        assert(rows.count == 5);
        wins_filter_surfaces(rows, 10, [NSSet setWithArray:@[@2, @3]], true);
        assert(([rows isEqual:@[page, untitled, other, named]]));

        // VLC is fullscreen in front, a Chrome window shows on the second display, and T3 was used last.
        SwitchbladeWinRec *vlc = surface(20, 20, @"Movie"), *shown = surface(21, 21, @"Docs");
        SwitchbladeWinRec *t3 = surface(22, 22, @"T3"), *chrome = surface(21, 23, @"Mail"), *idle = surface(23, 24, @"Idle");
        vlc.flags |= WINS_FLAG_FRONTMOST;
        t3.flags = chrome.flags = idle.flags = 0u;
        vlc.zRank = 0; shown.zRank = 1; t3.zRank = 200000; chrome.zRank = 200001; idle.zRank = 200002;
        vlc.appMru = vlc.winMru = 9; t3.appMru = 7; t3.winMru = 8; shown.appMru = chrome.appMru = 5; chrome.winMru = 3;
        rows = [@[idle, chrome, shown, t3, vlc] mutableCopy];
        wins_sort_recent(rows);
        assert(([rows isEqual:@[vlc, t3, chrome, shown, idle]]));

        // With nothing recorded yet, the visible windows keep their order and come first.
        for (SwitchbladeWinRec *r in rows) r.appMru = r.winMru = 0;
        wins_sort_recent(rows);
        assert(([rows isEqual:@[vlc, shown, t3, chrome, idle]]));

        // The other display's window is listed first, but the one in use still leads.
        shown.zRank = 0; vlc.zRank = 1;
        wins_sort_recent(rows);
        assert(rows[0] == vlc && rows[1] == shown);

        assert(wins_covers_display(CGDisplayBounds(CGMainDisplayID())));
        assert(!wins_covers_display(CGRectMake(0, 0, CGDisplayBounds(CGMainDisplayID()).size.width, 47)));
        assert(wins_is_window_subrole(@"AXUnknown", true) && !wins_is_window_subrole(@"AXUnknown", false));

        // Two visible windows of one app: another app used in between comes before the older one.
        SwitchbladeWinRec *a = surface(30, 30, @"A"), *b = surface(30, 31, @"B"), *mid = surface(31, 32, @"Mid");
        a.flags |= WINS_FLAG_FRONTMOST; b.flags |= WINS_FLAG_FRONTMOST;
        mid.flags = 0u;
        a.zRank = 0; b.zRank = 1; mid.zRank = 200000;
        a.appMru = b.appMru = 6; a.winMru = 7; b.winMru = 2; mid.appMru = mid.winMru = 4;
        rows = [@[b, mid, a] mutableCopy];
        wins_sort_recent(rows);
        assert(([rows isEqual:@[a, mid, b]]));

        // A switch to VLC was just asked for: it leads even while macOS still reports T3 in front.
        SwitchbladeWinRec *left = surface(40, 40, @"T3"), *going = surface(41, 41, @"Movie");
        left.zRank = 1; left.appMru = left.winMru = 9;
        going.flags = 0u; going.zRank = 200000; going.appMru = going.winMru = 5;
        wins_target_set(41, 41);
        WinMruEntry target = wins_target_get(clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
        assert(target.wid == 41 && target.pid == 41);
        wins_target_to_front(target, going);
        rows = [@[left, going] mutableCopy];
        wins_sort_recent(rows);
        assert(([rows isEqual:@[going, left]]));
        // It lasts until macOS settles or another app comes forward.
        assert(wins_target_get(target.stamp + WINS_FOCUS_SETTLE_NS).pid == 0);
        wins_target_settle(41);
        assert(wins_target_get(target.stamp).pid == 41);
        wins_target_settle(40);
        assert(wins_target_get(target.stamp).pid == 0);
        // A quick switch back outlives the late arrival of the switch it replaced, and nothing else.
        wins_target_set(41, 41);
        wins_target_set(40, 40);
        uint64_t back = wins_target_stamp(40, 40);
        wins_target_settle(41);
        assert(back != 0 && wins_target_stamp(40, 40) == back && wins_target_stamp(41, 41) == 0);
        wins_target_settle(42);
        assert(wins_target_stamp(40, 40) == 0);
    }
}
