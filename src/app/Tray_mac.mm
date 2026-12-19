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

// The AeroTube v2 winged-play logo mark as a template image.
NSImage* markImage() {
    NSImage* img = [NSImage imageWithSize:NSMakeSize(18, 18) flipped:NO drawingHandler:^BOOL(NSRect) {
        auto draw = ^(CGFloat alpha, void (^build)(NSBezierPath*)) {
            [[NSColor colorWithWhite:0 alpha:alpha] setFill];
            NSBezierPath* p = [NSBezierPath bezierPath];
            [p setWindingRule:NSWindingRuleEvenOdd];
            build(p);
            [p fill];
        };
        auto M = [](NSBezierPath* p, CGFloat x, CGFloat y) { [p moveToPoint:NSMakePoint(x, y)]; };
        auto C = [](NSBezierPath* p, CGFloat x1, CGFloat y1, CGFloat x2, CGFloat y2, CGFloat x, CGFloat y) {
            [p curveToPoint:NSMakePoint(x, y) controlPoint1:NSMakePoint(x1, y1) controlPoint2:NSMakePoint(x2, y2)];
        };
#define M(x, y) M(p, x, y);
#define C(x1, y1, x2, y2, x, y) C(p, x1, y1, x2, y2, x, y);
        draw(1.00f, ^(NSBezierPath* p) { M(2.13f,16.56f) C(2.13f,16.56f,2.09f,16.48f,2.09f,16.41f) C(2.08f,16.26f,2.07f,15.87f,2.09f,15.65f) C(2.11f,15.44f,2.15f,15.29f,2.19f,15.13f) C(2.23f,14.98f,2.27f,14.87f,2.33f,14.72f) C(2.39f,14.57f,2.48f,14.39f,2.57f,14.23f) C(2.67f,14.08f,2.80f,13.90f,2.89f,13.78f) C(2.98f,13.66f,3.01f,13.61f,3.12f,13.51f) C(3.27f,13.38f,3.56f,13.13f,3.76f,12.98f) C(3.96f,12.83f,4.10f,12.74f,4.34f,12.61f) C(4.58f,12.47f,4.91f,12.30f,5.20f,12.16f) C(5.49f,12.02f,5.76f,11.93f,6.08f,11.78f) C(6.40f,11.63f,6.83f,11.42f,7.11f,11.26f) C(7.39f,11.10f,7.59f,10.95f,7.77f,10.81f) C(7.94f,10.67f,8.01f,10.61f,8.15f,10.43f) C(8.30f,10.24f,8.63f,9.67f,8.63f,9.67f) C(8.63f,9.67f,8.65f,10.24f,8.64f,10.37f) C(8.64f,10.40f,8.61f,10.40f,8.61f,10.43f) C(8.59f,10.49f,8.61f,10.62f,8.57f,10.75f) C(8.52f,10.91f,8.42f,11.20f,8.33f,11.38f) C(8.23f,11.56f,8.12f,11.70f,8.02f,11.83f) C(7.91f,11.96f,7.83f,12.03f,7.70f,12.14f) C(7.57f,12.25f,7.40f,12.38f,7.25f,12.49f) C(7.09f,12.60f,6.98f,12.68f,6.77f,12.80f) C(6.39f,13.02f,5.37f,13.58f,4.95f,13.83f) C(4.64f,14.02f,4.43f,14.18f,4.24f,14.31f) C(4.04f,14.45f,3.96f,14.50f,3.78f,14.66f) C(3.55f,14.88f,3.04f,15.36f,2.82f,15.59f) C(2.64f,15.78f,2.55f,15.92f,2.44f,16.08f) C(2.32f,16.24f,2.13f,16.56f,2.13f,16.56f) [p closePath]; });
        draw(0.76f, ^(NSBezierPath* p) { M(1.92f,13.69f) C(1.92f,13.69f,1.94f,13.36f,1.99f,13.16f) C(2.03f,12.96f,2.11f,12.70f,2.19f,12.50f) C(2.28f,12.30f,2.41f,12.09f,2.51f,11.95f) C(2.60f,11.81f,2.66f,11.74f,2.75f,11.63f) C(2.84f,11.53f,2.93f,11.43f,3.07f,11.32f) C(3.21f,11.20f,3.37f,11.07f,3.59f,10.93f) C(3.81f,10.80f,4.04f,10.67f,4.38f,10.52f) C(4.72f,10.38f,5.42f,10.15f,5.64f,10.08f) C(5.68f,10.07f,5.70f,10.09f,5.74f,10.07f) C(5.91f,10.02f,6.40f,9.86f,6.66f,9.77f) C(6.92f,9.67f,7.09f,9.59f,7.28f,9.49f) C(7.47f,9.39f,7.64f,9.27f,7.80f,9.14f) C(7.96f,9.01f,8.14f,8.83f,8.25f,8.69f) C(8.37f,8.54f,8.46f,8.34f,8.51f,8.27f) C(8.51f,8.26f,8.54f,8.27f,8.54f,8.27f) C(8.54f,8.27f,8.48f,8.70f,8.43f,8.88f) C(8.39f,9.06f,8.35f,9.18f,8.26f,9.35f) C(8.18f,9.53f,8.03f,9.77f,7.91f,9.92f) C(7.80f,10.07f,7.70f,10.15f,7.56f,10.27f) C(7.42f,10.38f,7.22f,10.52f,7.08f,10.61f) C(6.93f,10.71f,6.87f,10.75f,6.70f,10.82f) C(6.33f,10.99f,5.30f,11.40f,4.82f,11.61f) C(4.41f,11.80f,4.08f,11.98f,3.86f,12.09f) C(3.71f,12.17f,3.66f,12.21f,3.52f,12.30f) C(3.34f,12.43f,3.02f,12.62f,2.76f,12.85f) C(2.50f,13.08f,2.10f,13.54f,1.97f,13.68f) C(1.95f,13.69f,1.92f,13.69f,1.92f,13.69f) [p closePath]; });
        draw(0.58f, ^(NSBezierPath* p) { M(15.70f,9.12f) C(15.66f,9.19f,15.65f,9.21f,15.59f,9.27f) C(15.51f,9.35f,15.40f,9.48f,15.23f,9.59f) C(14.96f,9.78f,14.44f,10.12f,13.97f,10.41f) C(13.50f,10.70f,12.79f,11.09f,12.43f,11.31f) C(12.16f,11.47f,12.01f,11.58f,11.81f,11.72f) C(11.62f,11.86f,11.41f,12.03f,11.26f,12.17f) C(11.10f,12.31f,10.90f,12.56f,10.90f,12.56f) C(10.90f,12.56f,10.90f,12.46f,10.93f,12.40f) C(10.98f,12.29f,11.10f,12.08f,11.21f,11.91f) C(11.32f,11.75f,11.46f,11.57f,11.59f,11.43f) C(11.72f,11.28f,11.80f,11.19f,11.97f,11.04f) C(12.16f,10.88f,12.40f,10.68f,12.73f,10.46f) C(13.21f,10.14f,14.43f,9.38f,14.82f,9.11f) C(14.96f,9.02f,15.04f,8.94f,15.11f,8.86f) C(15.19f,8.78f,15.24f,8.70f,15.29f,8.61f) C(15.34f,8.52f,15.38f,8.45f,15.40f,8.32f) C(15.42f,8.19f,15.42f,7.94f,15.40f,7.80f) C(15.38f,7.67f,15.33f,7.59f,15.29f,7.51f) C(15.25f,7.43f,15.21f,7.37f,15.15f,7.30f) C(15.09f,7.23f,15.01f,7.15f,14.93f,7.08f) C(14.86f,7.02f,14.79f,6.97f,14.69f,6.91f) C(14.55f,6.82f,14.34f,6.71f,14.10f,6.55f) C(13.40f,6.10f,11.19f,4.64f,10.52f,4.21f) C(10.34f,4.10f,10.19f,4.02f,10.07f,3.97f) C(9.96f,3.92f,9.88f,3.91f,9.79f,3.90f) C(9.69f,3.89f,9.58f,3.89f,9.51f,3.90f) C(9.44f,3.90f,9.42f,3.91f,9.36f,3.93f) C(9.27f,3.98f,9.06f,4.06f,8.94f,4.15f) C(8.82f,4.24f,8.71f,4.38f,8.65f,4.47f) C(8.59f,4.55f,8.58f,4.59f,8.54f,4.69f) C(8.49f,4.81f,8.43f,5.08f,8.37f,5.23f) C(8.30f,5.37f,8.25f,5.46f,8.16f,5.57f) C(8.07f,5.69f,7.96f,5.80f,7.84f,5.90f) C(7.71f,5.99f,7.57f,6.08f,7.41f,6.15f) C(7.25f,6.21f,7.01f,6.26f,6.89f,6.29f) C(6.81f,6.30f,6.75f,6.28f,6.71f,6.29f) C(6.68f,6.29f,6.68f,6.32f,6.65f,6.32f) C(6.56f,6.33f,6.25f,6.31f,6.16f,6.32f) C(6.13f,6.32f,6.13f,6.35f,6.10f,6.36f) C(6.03f,6.36f,5.79f,6.35f,5.72f,6.36f) C(5.69f,6.36f,5.69f,6.38f,5.66f,6.39f) C(5.59f,6.40f,5.40f,6.41f,5.31f,6.42f) C(5.22f,6.44f,5.17f,6.48f,5.11f,6.49f) C(5.07f,6.50f,5.00f,6.49f,5.00f,6.49f) C(5.00f,6.49f,5.19f,6.26f,5.33f,6.16f) C(5.46f,6.06f,5.66f,5.95f,5.81f,5.88f) C(5.97f,5.81f,6.07f,5.78f,6.27f,5.74f) C(6.49f,5.70f,6.91f,5.68f,7.13f,5.64f) C(7.32f,5.60f,7.44f,5.53f,7.55f,5.46f) C(7.66f,5.39f,7.71f,5.32f,7.78f,5.24f) C(7.84f,5.16f,7.89f,5.07f,7.92f,4.99f) C(7.96f,4.90f,7.98f,4.81f,7.99f,4.71f) C(8.00f,4.60f,8.00f,4.47f,7.99f,4.35f) C(7.98f,4.24f,7.97f,4.17f,7.92f,4.04f) C(7.87f,3.90f,7.76f,3.66f,7.68f,3.52f) C(7.60f,3.37f,7.55f,3.30f,7.43f,3.17f) C(7.29f,3.01f,7.04f,2.74f,6.81f,2.55f) C(6.59f,2.35f,6.40f,2.21f,6.09f,2.03f) C(5.77f,1.84f,4.92f,1.45f,4.92f,1.45f) C(4.92f,1.45f,5.34f,1.48f,5.62f,1.54f) C(5.94f,1.61f,6.46f,1.74f,6.83f,1.85f) C(7.19f,1.96f,7.46f,2.06f,7.82f,2.19f) C(8.17f,2.33f,8.59f,2.51f,8.94f,2.67f) C(9.29f,2.83f,9.58f,2.98f,9.91f,3.15f) C(10.24f,3.33f,10.51f,3.48f,10.93f,3.73f) C(11.37f,3.99f,11.85f,4.30f,12.50f,4.72f) C(13.21f,5.18f,14.68f,6.14f,15.20f,6.50f) C(15.40f,6.64f,15.51f,6.74f,15.63f,6.90f) C(15.76f,7.06f,15.88f,7.32f,15.94f,7.45f) C(15.99f,7.55f,16.00f,7.62f,16.01f,7.70f) C(16.03f,7.78f,16.01f,7.87f,16.01f,7.91f) C(16.02f,7.94f,16.05f,7.94f,16.05f,7.97f) C(16.05f,8.05f,16.04f,8.26f,16.01f,8.39f) C(15.99f,8.52f,15.96f,8.62f,15.91f,8.74f) C(15.86f,8.86f,15.75f,9.04f,15.70f,9.12f) [p closePath]; });
        draw(1.00f, ^(NSBezierPath* p) { M(9.58f,11.44f) C(9.50f,11.43f,9.46f,11.39f,9.41f,11.36f) C(9.37f,11.33f,9.36f,11.31f,9.33f,11.27f) C(9.30f,11.23f,9.26f,11.19f,9.26f,11.12f) C(9.24f,10.08f,9.24f,6.08f,9.26f,5.04f) C(9.26f,4.95f,9.30f,4.90f,9.33f,4.85f) C(9.36f,4.80f,9.42f,4.75f,9.46f,4.72f) C(9.49f,4.70f,9.50f,4.69f,9.54f,4.68f) C(9.61f,4.68f,9.75f,4.62f,9.86f,4.68f) C(10.67f,5.17f,13.62f,7.10f,14.41f,7.62f) C(14.51f,7.69f,14.56f,7.74f,14.61f,7.82f) C(14.65f,7.89f,14.69f,7.99f,14.68f,8.08f) C(14.68f,8.18f,14.64f,8.29f,14.57f,8.38f) C(14.50f,8.47f,14.39f,8.53f,14.28f,8.60f) C(14.16f,8.67f,14.05f,8.72f,13.89f,8.82f) C(13.18f,9.28f,10.68f,10.93f,10.01f,11.37f) C(9.95f,11.40f,9.93f,11.43f,9.86f,11.44f) C(9.78f,11.45f,9.65f,11.45f,9.58f,11.44f) [p closePath]; });
        draw(0.66f, ^(NSBezierPath* p) { M(2.33f,10.95f) C(2.33f,10.95f,2.39f,10.70f,2.47f,10.52f) C(2.55f,10.35f,2.67f,10.10f,2.81f,9.90f) C(2.96f,9.70f,3.19f,9.47f,3.34f,9.34f) C(3.47f,9.22f,3.57f,9.17f,3.69f,9.09f) C(3.81f,9.02f,3.90f,8.95f,4.07f,8.88f) C(4.27f,8.80f,4.60f,8.69f,4.86f,8.61f) C(5.12f,8.54f,5.50f,8.47f,5.65f,8.44f) C(5.71f,8.43f,5.76f,8.44f,5.80f,8.44f) C(5.82f,8.43f,5.83f,8.41f,5.86f,8.40f) C(5.89f,8.40f,5.94f,8.41f,6.00f,8.40f) C(6.11f,8.39f,6.31f,8.35f,6.51f,8.30f) C(6.71f,8.25f,7.01f,8.17f,7.20f,8.09f) C(7.40f,8.02f,7.57f,7.92f,7.69f,7.85f) C(7.80f,7.79f,7.84f,7.75f,7.94f,7.67f) C(8.03f,7.59f,8.17f,7.46f,8.25f,7.36f) C(8.34f,7.26f,8.40f,7.12f,8.44f,7.08f) C(8.45f,7.07f,8.47f,7.08f,8.47f,7.08f) C(8.47f,7.08f,8.40f,7.41f,8.33f,7.58f) C(8.27f,7.74f,8.15f,7.95f,8.09f,8.07f) C(8.04f,8.16f,8.02f,8.20f,7.95f,8.28f) C(7.86f,8.37f,7.70f,8.54f,7.60f,8.63f) C(7.50f,8.71f,7.45f,8.74f,7.35f,8.81f) C(7.25f,8.87f,7.10f,8.95f,6.96f,9.01f) C(6.83f,9.08f,6.73f,9.13f,6.56f,9.19f) C(6.18f,9.30f,5.15f,9.57f,4.72f,9.70f) C(4.40f,9.80f,4.22f,9.87f,3.97f,9.98f) C(3.72f,10.08f,3.45f,10.21f,3.25f,10.32f) C(3.04f,10.43f,2.90f,10.53f,2.77f,10.63f) C(2.64f,10.72f,2.54f,10.83f,2.47f,10.89f) C(2.42f,10.93f,2.33f,10.95f,2.33f,10.95f) [p closePath]; });
        draw(0.58f, ^(NSBezierPath* p) { M(3.42f,8.47f) C(3.42f,8.47f,3.45f,8.34f,3.50f,8.26f) C(3.55f,8.16f,3.66f,8.00f,3.77f,7.88f) C(3.88f,7.76f,4.06f,7.61f,4.16f,7.53f) C(4.24f,7.46f,4.28f,7.44f,4.37f,7.39f) C(4.47f,7.33f,4.57f,7.27f,4.72f,7.21f) C(4.87f,7.15f,5.13f,7.08f,5.28f,7.04f) C(5.42f,7.00f,5.52f,6.98f,5.62f,6.97f) C(5.71f,6.96f,5.79f,6.97f,5.83f,6.97f) C(5.86f,6.97f,5.86f,6.94f,5.89f,6.94f) C(5.95f,6.93f,6.14f,6.94f,6.20f,6.94f) C(6.24f,6.93f,6.24f,6.90f,6.27f,6.90f) C(6.37f,6.89f,6.65f,6.90f,6.85f,6.87f) C(7.06f,6.83f,7.32f,6.77f,7.51f,6.69f) C(7.70f,6.62f,7.85f,6.53f,8.01f,6.41f) C(8.16f,6.29f,8.43f,5.95f,8.43f,5.95f) C(8.43f,5.95f,8.44f,6.01f,8.43f,6.04f) C(8.42f,6.11f,8.39f,6.23f,8.33f,6.35f) C(8.27f,6.49f,8.15f,6.71f,8.05f,6.85f) C(7.94f,6.99f,7.82f,7.10f,7.70f,7.19f) C(7.58f,7.30f,7.45f,7.37f,7.32f,7.44f) C(7.17f,7.51f,7.01f,7.57f,6.86f,7.62f) C(6.72f,7.66f,6.62f,7.69f,6.44f,7.72f) C(6.13f,7.77f,5.34f,7.87f,5.00f,7.93f) C(4.75f,7.97f,4.61f,8.01f,4.41f,8.06f) C(4.22f,8.12f,4.00f,8.20f,3.83f,8.27f) C(3.67f,8.34f,3.42f,8.47f,3.42f,8.47f) [p closePath]; });
#undef M
#undef C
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

Tray::Tray(bool) : impl_(std::make_unique<Impl>()), accent_(0x1BDBBB) {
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
