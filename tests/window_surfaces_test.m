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
        wins_filter_surfaces(rows, 10, [NSSet setWithObject:@2], 2);
        assert(rows.count == 5);
        wins_filter_surfaces(rows, 10, [NSSet setWithObject:@99], 1);
        assert(rows.count == 5);
        wins_filter_surfaces(rows, 10, [NSSet setWithArray:@[@2, @3]], 2);
        assert(([rows isEqual:@[page, untitled, other, named]]));
    }
}
