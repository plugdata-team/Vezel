#pragma once

// Include vezel_juce.mm or vezel.cpp before this, because the internals of Vezel have no headers

#include <functional>

namespace {
// Vezel's backends, without their windows
struct OffscreenBackend {
    std::shared_ptr<void> context; // has to outlive the backend
    std::unique_ptr<VZBackend> backend;
    std::function<void()> activate; // has to happen before using it
    std::function<void()> finish; // waits for the GPU
    std::function<VZImage(int width, int height)> capture;
    std::function<VZString()> getErrors {}; // since the last time
    std::function<void()> finishShaders {}; // the ones that a window doesn't wait for
};

OffscreenBackend createSoftwareBackend()
{
    auto backend = std::make_unique<SoftwareBackend>();
    auto* const software = backend.get();
    return { nullptr, std::move(backend), [] { }, [] { }, [software](int, int) { return software->getImage(); } };
}

#if VEZEL_GL && JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED
// JUCE only makes a context for a window. It's as small as possible, because everything goes to a framebuffer
class GLWindow final : public Component
    , private OpenGLRenderer {
public:
    GLWindow()
    {
        context.setRenderer(this);
        context.setComponentPaintingEnabled(false);
#    if !JUCE_OPENGL_ES && JUCE_MAJOR_VERSION >= 9
        context.setPreferredProfile(OpenGLProfile::core);
        context.setPreferredVersion(OpenGLVersion(3, 2));
#    elif !JUCE_OPENGL_ES
        context.setOpenGLVersionRequired(OpenGLContext::openGL3_2);
#    endif
        setBounds(0, 0, 16, 16);
        addToDesktop(ComponentPeer::windowIsTemporary | ComponentPeer::windowIgnoresMouseClicks | ComponentPeer::windowIgnoresKeyPresses);
        setVisible(true);
        context.attachTo(*this);
        isReady = created.wait(5000);
#    if (JUCE_LINUX || JUCE_BSD) && JUCE_MAJOR_VERSION < 9
        Thread::sleep(200); // GLX quits the program if the thread of JUCE is still using the context
#    endif
        activate();
    }

    ~GLWindow() override
    {
        OpenGLContext::deactivateCurrentContext();
        context.detach();
    }

    // JUCE made it on its own thread, but we draw on this one
    bool activate()
    {
        for (int i = 0; isReady && i < 100; i++) {
            if (context.makeActive())
                return true;
            Thread::sleep(10);
        }
        return false;
    }

private:
    void newOpenGLContextCreated() override
    {
        created.signal();
    }

    void renderOpenGL() override { }
    void openGLContextClosing() override { }

    WaitableEvent created;
    bool isReady = false;
    OpenGLContext context;
};

OffscreenBackend createGLBackend(bool const canUseBufferTexture = true)
{
    auto const window = std::make_shared<GLWindow>();
    if (!window->activate())
        return {};

    auto backend = std::make_unique<GLBackend>(canUseBufferTexture);
    if (!backend->isValid())
        return {};

    auto const finishShaders = [backend = backend.get()] { backend->finishShaders(); };
    return {
        window,
        std::move(backend),
        [window = window.get()] { window->activate(); },
        [] { glFinish(); },
        [](int const width, int const height) {
            // The framebuffer is still bound after a frame
            std::vector<uint32_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height));
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            Image image(Image::ARGB, width, height, false, SoftwareImageType());
            Image::BitmapData data(image, Image::BitmapData::writeOnly);
            for (int y = 0; y < height; y++)
                for (int x = 0; x < width; x++) {
                    auto const* p = reinterpret_cast<uint8_t const*>(&pixels[static_cast<size_t>(height - 1 - y) * static_cast<size_t>(width) + static_cast<size_t>(x)]);
                    data.setPixelColour(x, y, Colour(p[0], p[1], p[2], p[3]));
                }
            return image;
        },
        [] {
            StringArray errors;
            for (auto error = glGetError(); error != GL_NO_ERROR && errors.size() < 10; error = glGetError())
                errors.addIfNotAlreadyThere("0x" + String::toHexString(static_cast<int>(error)));
            return errors.joinIntoString(" ");
        },
        finishShaders
    };
}
#endif

#if __APPLE__
VZString gpuName; // a part of it, or the default one if it's empty

id<MTLDevice> getMetalDevice()
{
    static id<MTLDevice> const device = [] {
        id<MTLDevice> result = MTLCreateSystemDefaultDevice();
#    if TARGET_OS_OSX
        auto* const all = MTLCopyAllDevices();
        for (id<MTLDevice> other in all)
            if ([other.name localizedCaseInsensitiveContainsString:@(toStdString(gpuName).c_str())])
                result = [other retain];
        [all release];
#    endif
        return result;
    }();
    return device;
}

void withAutoreleasePool(std::function<void()> const& function)
{
    @autoreleasepool {
        function();
    }
}
#else
void withAutoreleasePool(std::function<void()> const& function)
{
    function();
}
#endif
}

#if VEZEL_METAL
// present() copies the frame to a texture that isn't on any screen, so that we can read it
@interface CaptureLayer : CAMetalLayer
@property(nonatomic, retain) id<MTLTexture> lastTexture; // the drawable doesn't give it anymore after presenting
@end

@implementation CaptureLayer
- (void)dealloc
{
    [_lastTexture release];
    [super dealloc];
}

- (id<CAMetalDrawable>)nextDrawable
{
    id<CAMetalDrawable> const drawable = [super nextDrawable];
    self.lastTexture = drawable.texture;
    return drawable;
}
@end

namespace {
VZImage readTexture(id<MTLTexture> const texture)
{
    auto const width = texture.width, height = texture.height, bytesPerRow = width * 4;
    auto* const buffer = [[texture.device newBufferWithLength:bytesPerRow * height options:MTLResourceStorageModeShared] autorelease];
    auto* const queue = [[texture.device newCommandQueue] autorelease];
    auto* const commands = [queue commandBuffer];
    auto* const encoder = [commands blitCommandEncoder];
    [encoder copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(width, height, 1)
                    toBuffer:buffer destinationOffset:0 destinationBytesPerRow:bytesPerRow destinationBytesPerImage:bytesPerRow * height];
    [encoder endEncoding];
    [commands commit];
    [commands waitUntilCompleted];

    VZImage image(VZPixelFormat::ARGB, static_cast<int>(width), static_cast<int>(height), false);
    VZImage::BitmapData const pixels(image, VZImage::BitmapData::writeOnly);
    for (size_t y = 0; y < height; y++)
        std::memcpy(pixels.getLinePointer(static_cast<int>(y)), static_cast<std::byte const*>(buffer.contents) + y * bytesPerRow, bytesPerRow);
    return image;
}

OffscreenBackend createMetalBackend()
{
    @autoreleasepool {
        auto const device = getMetalDevice();
        if (!device)
            return {};

        auto* const layer = [CaptureLayer new];
        layer.device = device;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = NO;
        std::shared_ptr<void> const owner(layer, [](void* object) { [static_cast<CaptureLayer*>(object) release]; });

        auto backend = std::make_unique<MetalBackend>(layer);
        if (!backend->isValid())
            return {};

        auto* const target = backend.get();
        return {
            owner,
            std::move(backend),
            [] { },
            [] { }, // the timer has a result when the frame is done
            [target, layer](int const width, int const height) {
                @autoreleasepool {
                    target->present(width, height, 0.0f, {});
                    target->waitUntilIdle(); // readTexture() has a queue of its own, which doesn't wait for this one
                    return layer.lastTexture ? readTexture(layer.lastTexture) : VZImage();
                }
            }
        };
    }
}
}
#endif
