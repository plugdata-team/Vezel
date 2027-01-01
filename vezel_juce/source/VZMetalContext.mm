/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <pthread.h>
#include <random>
#include <thread>

#if JUCE_MAC
using NativeView = NSView;
#else
using NativeView = UIView;

@interface VZMetalView : UIView
@end

@implementation VZMetalView

+ (Class)layerClass
{
    return [CAMetalLayer class];
}

// Lets touches through
- (BOOL)pointInside:(CGPoint)point withEvent:(UIEvent*)event
{
    return NO;
}

@end
#endif

class MetalContext final : public VZBackendContext
    , private juce::ComponentMovementWatcher {
public:
    MetalContext(juce::Component& c, Callbacks& cb)
        : ComponentMovementWatcher(&c)
        , component(c)
        , callbacks(cb)
        , view(createView())
        , layer(static_cast<CAMetalLayer*>(view.layer))
        , vblank(&c, [this](double) {
            if (renderRequested)
                wake();
        })
    {
        componentPeerChanged();
        thread = std::thread([this] { run(); });
    }

    ~MetalContext() override
    {
        shouldExit = true;
        wake();
        thread.join();
        [view removeFromSuperview];
        [view release];
    }

    // Normally the vblank wakes the render thread. Doing that for every mouse event fills up the queue of drawables, so dragging lags behind
    void triggerRender() override
    {
        renderRequested = true;
    }

    float getScale() override
    {
        // JUCE leaves out the global scale here
        auto const componentScale = juce::Component::getApproximateScaleFactorForComponent(&component) * juce::Desktop::getInstance().getGlobalScaleFactor();
        if (auto const newScale = getPixelScale() * componentScale; newScale > 0.0f)
            scale = newScale;
        return scale;
    }

    void setVsyncEnabled([[maybe_unused]] bool const shouldBeEnabled) override
    {
#if JUCE_MAC
        layer.displaySyncEnabled = shouldBeEnabled;
#endif
    }

private:
    void wake()
    {
        {
            std::scoped_lock const lock(wakeLock);
            isAwake = true;
        }
        wakeCondition.notify_one();
    }

    void waitUntilAwake()
    {
        std::unique_lock lock(wakeLock);
        wakeCondition.wait(lock, [this] { return isAwake; });
        isAwake = false;
    }

    void run()
    {
        pthread_setname_np("Vezel Metal Renderer");
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);

        @autoreleasepool {
            callbacks.contextCreated(createBackend());
        }

        while (!shouldExit) {
            // It can wake up without a request, if wake() was called while drawing
            waitUntilAwake();
            if (shouldExit || !renderRequested.exchange(false))
                continue;

            @autoreleasepool {
                callbacks.renderFrame(scale, false);
            }
        }

        @autoreleasepool {
            callbacks.contextClosing();
        }
    }

    std::unique_ptr<VZBackend> createBackend() const
    {
        if (!layer.device)
            return nullptr;

        auto backend = std::make_unique<MetalBackend>(layer);
        return backend->isValid() ? std::move(backend) : nullptr;
    }

#if JUCE_MAC
    static NSView* passThroughHitTest(id, SEL, NSPoint)
    {
        return nil;
    }

    // Lets mouse events through. Objective-C class names are shared by the whole process, so it needs a random one to not clash between plugins
    static Class getViewClass()
    {
        static Class viewClass = [] {
            std::random_device random;
            auto const name = "VZMetalView_" + std::to_string(random()) + std::to_string(random());
            Class cls = objc_allocateClassPair([NSView class], name.c_str(), 0);
            auto* hitTest = class_getInstanceMethod([NSView class], @selector(hitTest:));
            class_addMethod(cls, @selector(hitTest:), (IMP)passThroughHitTest, method_getTypeEncoding(hitTest));
            objc_registerClassPair(cls);
            return cls;
        }();
        return viewClass;
    }
#endif

    static NativeView* createView()
    {
#if JUCE_MAC
        NSView* view = [[getViewClass() alloc] initWithFrame:NSZeroRect];
        view.layer = [[CAMetalLayer new] autorelease];
        view.wantsLayer = YES;
#else
        UIView* view = [VZMetalView new];
#endif
        auto* layer = static_cast<CAMetalLayer*>(view.layer);
        layer.device = [MTLCreateSystemDefaultDevice() autorelease];
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = NO;
        return view;
    }

    float getPixelScale() const
    {
#if JUCE_MAC
        return static_cast<float>([view convertSizeToBacking:NSMakeSize(1.0, 1.0)].width);
#else
        return static_cast<float>(view.window.screen.scale);
#endif
    }

    // The other version isn't called if only a parent changes, for example when a host scales the editor
    void componentMovedOrResized(juce::Component&, bool, bool) override
    {
        componentMovedOrResized(true, true);
    }

    void componentMovedOrResized(bool, bool) override
    {
        if (auto* peer = component.getPeer()) {
            auto const area = peer->getAreaCoveredBy(component);
            view.frame = CGRectMake(area.getX(), area.getY(), area.getWidth(), area.getHeight());
        }
    }

    void componentPeerChanged() override
    {
        auto* peer = component.getPeer();
        auto* parent = peer ? (NativeView*)peer->getNativeHandle() : nil;
        if (view.superview != parent) {
            [view removeFromSuperview];
            [parent addSubview:view];
            layer.contentsScale = getPixelScale();
            componentMovedOrResized(true, true);
        }
        componentVisibilityChanged();
    }

    void componentVisibilityChanged() override
    {
        view.hidden = !component.isShowing();
    }

    juce::Component& component;
    Callbacks& callbacks;
    NativeView* const view; // we own this
    CAMetalLayer* const layer; // for the render thread, which can't use the view
    std::atomic<float> scale = 0.0f;
    std::atomic<bool> renderRequested = false, shouldExit = false;
    std::mutex wakeLock;
    std::condition_variable wakeCondition;
    bool isAwake = false;
    std::thread thread;
    juce::VBlankAttachment vblank;
};

std::unique_ptr<VZBackendContext> VZBackendContext::createMetal(Component& component, Callbacks& callbacks)
{
    return std::make_unique<MetalContext>(component, callbacks);
}
