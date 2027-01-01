// Draws the demo without JUCE, in a macOS window with Metal. CMake compiles this as Objective-C++
#include <vezel/vezel.h>

#include "demo.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>

@interface AppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation AppDelegate
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)application
{
    return YES;
}
@end

int main()
{
    @autoreleasepool {
        auto* app = [NSApplication sharedApplication];
        auto* delegate = [AppDelegate new];
        app.delegate = delegate;
        app.activationPolicy = NSApplicationActivationPolicyRegular;

        auto const style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
        auto* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1040, 680) styleMask:style backing:NSBackingStoreBuffered defer:NO];
        window.releasedWhenClosed = NO;
        window.title = @"Vezel";
        auto* layer = [CAMetalLayer layer];
        auto* view = window.contentView;
        view.layer = layer;
        view.wantsLayer = YES;

        auto const context = VZContext::createMetal((__bridge void*)layer);
        if (!context)
            return 1;
        Demo demo({ VZTypeface::createFromFile(FONT_FOLDER "Roboto-Regular.ttf"), 14.0f }, { VZTypeface::createFromFile(FONT_FOLDER "Roboto-Bold.ttf"), 14.0f });

        auto const startTime = CACurrentMediaTime();
        auto const drawFrame = [&] {
            if (!(window.occlusionState & NSWindowOcclusionStateVisible))
                return;
            auto const size = view.bounds.size;
            auto const mouse = window.mouseLocationOutsideOfEventStream;
            auto const width = static_cast<float>(size.width), height = static_cast<float>(size.height);
            auto& g = context->beginFrame(width, height, static_cast<float>(window.backingScaleFactor));
            demo.draw(g, { width, height }, { static_cast<float>(mouse.x), static_cast<float>(size.height - mouse.y) }, static_cast<float>(CACurrentMediaTime() - startTime));
            context->endFrame();
        };

        // Also runs while you resize the window
        auto* timer = [NSTimer timerWithTimeInterval:1.0 / 60.0 repeats:YES block:^(NSTimer*) { drawFrame(); }];
        [[NSRunLoop currentRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];

        [window center];
        [window makeKeyAndOrderFront:nil];
        [app activateIgnoringOtherApps:YES];
        [app run];
    }
}
