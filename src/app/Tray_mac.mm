// Tray on macOS (see Tray.h): an NSStatusItem in the menu bar, the AeroTube mark as a template image (it follows the
// menu bar's light / dark look). A click opens its menu: play / pause, next, previous, private session, show, support,
// quit, the same items as the Linux tray (app/StatusNotifier). balloon() is only logged for now (UserNotifications
// needs a signed bundle).
#include "app/Tray.h"

#include "core/I18n.h"
#include "core/Log.h"
#include "core/Utf.h"

#import <AppKit/AppKit.h>

#include <atomic>

using st::app::Tray;

@interface STTrayTarget : NSObject <NSMenuDelegate>
@property(nonatomic, assign) Tray* tray;
@property(nonatomic, copy) void (^onCommand)(NSInteger);
@property(nonatomic, copy) void (^onMenuWillOpen)(NSMenu*);
@end

@implementation STTrayTarget
- (void)pick:(NSMenuItem*)item { if (self.onCommand) self.onCommand(item.tag); }
- (void)menuWillOpen:(NSMenu*)menu { if (self.onMenuWillOpen) self.onMenuWillOpen(menu); }
@end

namespace st::app {

namespace {

std::atomic<int> g_shown{0};

// The AeroTube v2 logo mark as a template image: swept aero orbital arcs framing the split play wing.
NSImage* markImage() {
    NSImage* img = [NSImage imageWithSize:NSMakeSize(18, 18) flipped:NO drawingHandler:^BOOL(NSRect) {
        auto addArc = ^(CGFloat rOuter, CGFloat rInner, CGFloat deg1, CGFloat deg2, CGFloat alpha) {
            // Note: AppKit flipped:NO has +y up; angles match clockwise-visually by flipping signs.
            [[NSColor colorWithWhite:0 alpha:alpha] setFill];
            NSBezierPath* p = [NSBezierPath bezierPath];
            [p appendBezierPathWithArcWithCenter:NSMakePoint(9, 9) radius:rOuter startAngle:deg1 endAngle:deg2 clockwise:YES];
            [p appendBezierPathWithArcWithCenter:NSMakePoint(9, 9) radius:rInner startAngle:deg2 endAngle:deg1 clockwise:NO];
            [p closePath];
            [p fill];
        };
        addArc(8.0f, 6.0f, 202.0f, 32.0f, 1.0f);
        addArc(8.0f, 6.0f, 22.0f, -148.0f, 0.42f);

        [[NSColor colorWithWhite:0 alpha:1.0] setFill];
        NSBezierPath* wing = [NSBezierPath bezierPath];
        [wing moveToPoint:NSMakePoint(6.6f, 12.6f)];
        [wing lineToPoint:NSMakePoint(13.2f, 9.0f)];
        [wing lineToPoint:NSMakePoint(6.6f, 5.4f)];
        [wing lineToPoint:NSMakePoint(6.6f, 7.7f)];
        [wing lineToPoint:NSMakePoint(10.0f, 9.0f)];
        [wing lineToPoint:NSMakePoint(6.6f, 10.3f)];
        [wing closePath];
        [wing fill];

        [[NSColor colorWithWhite:0 alpha:0.45] setFill];
        [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(6.6f - 0.85f, 9.0f - 0.85f, 1.7f, 1.7f)] fill];
        return YES;
    }];
    [img setTemplate:YES];   // (`template` is a C++ keyword in ObjC++)
    return img;
}

NSString* ns(const std::wstring& s) { return [NSString stringWithUTF8String:toUtf8(s).c_str()] ?: @""; }

} // namespace

bool Tray::shownInDesktop() { return g_shown.load() > 0; }

struct Tray::Impl {
    NSStatusItem* item = nil;
    STTrayTarget* target = nil;
    NSMenu* menu = nil;
};

Tray::Tray(bool) : impl_(std::make_unique<Impl>()), accent_(0xDDFF47) {
    tip_ = L"AeroTube";
    Impl& d = *impl_;
    d.item = [[NSStatusBar systemStatusBar] statusItemWithLength:NSSquareStatusItemLength];
    if (!d.item) {
        ST_LOG_WARN("tray", "no status item: no menu bar icon");
        return;
    }
    d.item.button.image = markImage();
    d.item.button.toolTip = @"AeroTube";
    d.target = [STTrayTarget new];
    d.target.tray = this;
    d.target.onCommand = ^(NSInteger tag) {
        run([this, tag] {
            if (onCommand) onCommand(static_cast<Command>(tag));
        });
    };
    d.menu = [[NSMenu alloc] initWithTitle:@"AeroTube"];
    d.menu.autoenablesItems = NO;
    d.menu.delegate = d.target;
    // The items are rebuilt right before the menu opens (menuState: playing, a track, the private session).
    d.target.onMenuWillOpen = ^(NSMenu* m) {
        MenuState s = menuState ? menuState() : MenuState{};
        [m removeAllItems];
        auto add = [&](const std::wstring& title, Command c, bool enabled, NSString* key) {
            NSMenuItem* it = [[NSMenuItem alloc] initWithTitle:ns(title) action:@selector(pick:) keyEquivalent:key ?: @""];
            it.target = impl_->target;
            it.tag = static_cast<NSInteger>(c);
            it.enabled = enabled;
            [m addItem:it];
            return it;
        };
        add(s.playing ? L"Pause" : L"Play", Command::TogglePlay, s.hasTrack, nil);
        add(L"Next", Command::Next, s.hasTrack, nil);
        add(L"Previous", Command::Previous, s.hasTrack, nil);
        [m addItem:[NSMenuItem separatorItem]];
        add(L"Private session", Command::PrivateSession, true, nil).state = s.privateSession ? NSControlStateValueOn : NSControlStateValueOff;
        [m addItem:[NSMenuItem separatorItem]];
        add(L"Show AeroTube", Command::Show, true, nil);
        [m addItem:[NSMenuItem separatorItem]];
        add(L"Exit", Command::Quit, true, @"q");
    };
    d.item.menu = d.menu;
    added_ = true;
    ++g_shown;
}

Tray::~Tray() {
    Impl& d = *impl_;
    if (d.item) [[NSStatusBar systemStatusBar] removeStatusItem:d.item];
    d.item = nil;
    if (added_) --g_shown;
}

void Tray::run(const std::function<void()>& fn) const {
    try {
        fn();
    } catch (const std::exception& e) {
        ST_LOG_ERROR("tray", "command threw: {}", e.what());
    } catch (...) {
        ST_LOG_ERROR("tray", "command threw");
    }
}

void Tray::setTooltip(const std::wstring& tip) {
    if (tip == tip_) return;
    tip_ = tip;
    if (impl_->item) impl_->item.button.toolTip = ns(tip);
}

void Tray::balloon(const std::wstring& title, const std::wstring&, bool) {
    ST_LOG_INFO("tray", "notification not shown (macOS): {}", toUtf8(title));
}

void Tray::setDarkMenus(bool) {}   // the system draws the menu
void Tray::setAccent(uint32_t rgb) { accent_ = rgb; }   // a template image follows the menu bar, not the accent

} // namespace st::app
