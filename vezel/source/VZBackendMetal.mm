/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on MetalNanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include "VZBackend.h"

#include <atomic>
#include <cstddef>
#include <cstring>
#include <unordered_map>

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <objc/runtime.h>
#if JUCE_MAC
#    import <AppKit/AppKit.h>
#else
#    import <UIKit/UIKit.h>
#endif

// Keeps an object alive, because JUCE modules get compiled without automatic reference counting
template<typename T>
class Owned {
public:
    Owned() = default;

    // Takes over the reference that you get from functions that start with "new", "alloc" or "create"
    explicit Owned(T newObject)
        : object(newObject)
    {
    }

    Owned(Owned const& other)
        : object([other.object retain])
    {
    }

    ~Owned()
    {
        [object release];
    }

    Owned& operator=(Owned other)
    {
        std::swap(object, other.object);
        return *this;
    }

    operator T() const
    {
        return object;
    }

private:
    T object = nil;
};

class MetalBackend final : public VZBackend {
public:
    explicit MetalBackend(CAMetalLayer* metalLayer)
        : layer(metalLayer)
        , device([metalLayer.device retain])
        , commandQueue([device newCommandQueue])
        , maxPresents(std::clamp(static_cast<int>(layer.maximumDrawableCount), 2, 3))
        , presentSemaphore(dispatch_semaphore_create(maxPresents))
    {
        Owned<id<MTLLibrary>> library;
        bool const compiled = compileShaders(true, [&](juce::String const& source) {
            NSError* error = nil;
            library = Owned<id<MTLLibrary>>([device newLibraryWithSource:@(source.toRawUTF8()) options:nil error:&error]);
            return library ? juce::String() : juce::String::fromUTF8(error.localizedDescription.UTF8String);
        });
        if (!compiled)
            return;

        vertexFunction = Function([library newFunctionWithName:@"vertexShader"]);
        fragmentFunction = Function([library newFunctionWithName:@"fragmentShader"]);
        pathFragmentFunction = Function([library newFunctionWithName:@"pathFragmentShader"]);
        singleFragmentFunction = Function([library newFunctionWithName:@"singleFragmentShader"]);
        solidFragmentFunction = Function([library newFunctionWithName:@"solidFragmentShader"]);
        indexBuffer = Owned<id<MTLBuffer>>([device newBufferWithBytes:chunkIndices.data() length:sizeof(chunkIndices) options:MTLResourceStorageModeShared]);

        constexpr uint32_t transparent = 0;
        emptyTexture = createTexture(juce::Image::ARGB, 1, 1, 0, &transparent);
    }

    ~MetalBackend() override
    {
        waitUntilIdle(presentSemaphore, maxPresents);
        waitUntilIdle(shared->semaphore, numFrames);
        layer.device = nil;
    }

    bool isValid() const { return vertexFunction != nil; }

    void createImage(int const image, juce::Image::PixelFormat const format, int const width, int const height, int const flags, void const* data) override
    {
        textures[image] = createTexture(format, width, height, flags, data);
    }

    void updateImage(int const image, int const x, int const y, int const width, int const height, int const bytesPerRow, void const* data) override
    {
        if (auto const* texture = findImage(image))
            upload(texture->texture, MTLRegionMake2D(x, y, width, height), bytesPerRow, data, false);
    }

    void deleteImage(int const image) override { textures.erase(image); }

    bool createFramebuffer(int const width, int const height) override
    {
        auto const texture = createTexture(juce::Image::ARGB, width, height, VZImageFlags::RenderTarget, nullptr).texture;
        if (!texture)
            return false;

        framebuffer = texture;
        framebufferBounds = { width, height };
        return true;
    }

    void present(int const width, int const height, float, juce::Colour) override
    {
        if (auto const size = CGSizeMake(width, height); !CGSizeEqualToSize(layer.drawableSize, size))
            layer.drawableSize = size;

        if (!framebuffer)
            return;

        dispatch_semaphore_wait(presentSemaphore, DISPATCH_TIME_FOREVER);

        id<CAMetalDrawable> drawable = [layer nextDrawable];
        id<MTLTexture> destination = drawable.texture;
        id<MTLCommandBuffer> commandBuffer = destination ? [commandQueue commandBuffer] : nil;
        id<MTLBlitCommandEncoder> encoder = [commandBuffer blitCommandEncoder];
        if (!encoder) {
            dispatch_semaphore_signal(presentSemaphore);
            return;
        }

        // The layer reuses a few textures, and they keep their pixels (Apple doesn't document this). So we remember on every texture
        // which present it was last used for
        static char lastPresentKey;
        auto const thisPresent = ++numPresents;
        NSNumber* lastPresent = objc_getAssociatedObject(destination, &lastPresentKey);
        auto const age = lastPresent ? thisPresent - lastPresent.longLongValue : 0;

        // Every copy takes about as long as copying 400x400 extra pixels
        for (auto const& damaged : takeDamage(age, 400 * 400)) {
            auto const area = damaged.getIntersection({ static_cast<int>(destination.width), static_cast<int>(destination.height) });
            if (area.isEmpty())
                continue;

            auto const origin = MTLOriginMake(area.getX(), area.getY(), 0);
            [encoder copyFromTexture:framebuffer sourceSlice:0 sourceLevel:0 sourceOrigin:origin sourceSize:MTLSizeMake(area.getWidth(), area.getHeight(), 1)
                           toTexture:destination destinationSlice:0 destinationLevel:0 destinationOrigin:origin];
        }
        [encoder endEncoding];

        dispatch_semaphore_t const semaphore = presentSemaphore;
        [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer> buffer) {
            if (buffer.status == MTLCommandBufferStatusCompleted)
                objc_setAssociatedObject(destination, &lastPresentKey, @(thisPresent), OBJC_ASSOCIATION_RETAIN);
            dispatch_semaphore_signal(semaphore);
        }];

        // With a transaction, the drawable has to be presented from here instead of by the command buffer
        if (layer.presentsWithTransaction) {
            [commandBuffer commit];
            [commandBuffer waitUntilScheduled];
            [drawable present];
        } else {
            [commandBuffer presentDrawable:drawable];
            [commandBuffer commit];
        }
    }

    void beginFrame(float const width, float const height, bool const clear) override
    {
        viewSize[0] = width;
        viewSize[1] = height;
        clearFramebuffer = clear;

        // Wait until the GPU is done with one of the frames
        dispatch_semaphore_wait(shared->semaphore, DISPATCH_TIME_FOREVER);
        frame = std::find_if(std::begin(shared->frames), std::end(shared->frames), [](Frame const& f) { return !f.busy; });
        frame->busy = true;
        frame->uniforms.size = 0;
    }

    void endFrame(std::span<juce::Rectangle<int> const> const areas) override
    {
        id<MTLCommandBuffer> commandBuffer = [commandQueue commandBuffer];
        auto const state = shared;
        auto* const finishedFrame = frame;
        auto const measureTime = std::exchange(measureNextFrame, false);
        [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer> buffer) {
            if (measureTime && buffer.status == MTLCommandBufferStatusCompleted && buffer.GPUEndTime > buffer.GPUStartTime)
                state->gpuTime = (buffer.GPUEndTime - buffer.GPUStartTime) * 1000.0;

            finishedFrame->busy = false;
            dispatch_semaphore_signal(state->semaphore);
        }];

        encodeUploads(commandBuffer);

        arrange();

        drawLayers([&](Pass const& pass) {
            juce::Rectangle<int> const bounds(pass.width, pass.height);
            drawPass(commandBuffer, pass, findImage(pass.image)->texture, bounds, { &bounds, 1 }, true);
        });
        drawPass(commandBuffer, passes.front(), framebuffer, framebufferBounds, areas, clearFramebuffer);
        clearBatches();
        addDamage(areas);
        [commandBuffer commit];
        frame = nullptr;
    }

    void beginTimer() override { measureNextFrame = true; }
    void endTimer() override { }

    std::optional<double> getTimerResult() override
    {
        auto const time = shared->gpuTime.exchange(-1.0);
        return time >= 0.0 ? std::optional(time) : std::nullopt;
    }

private:
    struct Texture {
        Owned<id<MTLTexture>> texture;
        Owned<id<MTLSamplerState>> sampler;
    };

    // Same indices as in the shaders, for both functions
    enum BufferIndex {
        View,
        Calls,
        Points,
        FirstChunk,
        SingleCall = FirstChunk // or its colour, only for the fragment shader
    };

    using Function = Owned<id<MTLFunction>>;
    using Pipeline = Owned<id<MTLRenderPipelineState>>;

    struct Pipelines {
        Pipeline normal, path, single, solid;
    };

    // An array that the GPU can read. Not write-combined: that's a lot slower for all the small writes that make up a frame
    template<typename T, int minimum>
    struct SharedArray {
        Owned<id<MTLBuffer>> buffer;
        T* data = nullptr;
        int size = 0;
        int capacity = 0;

        // Returns where to write the new elements
        T* add(id<MTLDevice> const device, int const n)
        {
            if (size + n > capacity) {
                capacity = std::max(size + n, minimum) + capacity / 2;
                Owned<id<MTLBuffer>> newBuffer([device newBufferWithLength:capacity * sizeof(T) options:MTLResourceStorageModeShared]);
                auto* newData = static_cast<T*>([newBuffer contents]);
                std::copy_n(data, size, newData);
                buffer = newBuffer;
                data = newData;
            }

            size += n;
            return data + size - n;
        }
    };

    struct Frame {
        SharedArray<Uniforms, 128> uniforms;
        std::atomic<bool> busy = false; // until the GPU is done with it
    };

    static constexpr int numFrames = 2;

    // The GPU can still be busy with this after the backend is deleted
    struct SharedState {
        Frame frames[numFrames];
        Owned<dispatch_semaphore_t> semaphore { dispatch_semaphore_create(numFrames) };
        std::atomic<double> gpuTime = -1.0;
    };

    Texture const* findImage(int const image) const
    {
        auto const it = textures.find(image);
        return it != textures.end() ? &it->second : nullptr;
    }

    Texture createTexture(juce::Image::PixelFormat const format, int const width, int const height, int const flags, void const* data)
    {
        auto const pixelFormat = format == juce::Image::SingleChannel ? MTLPixelFormatR8Unorm : MTLPixelFormatBGRA8Unorm;
        bool const mipmapped = flags & VZImageFlags::GenerateMipmaps;

        auto* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pixelFormat width:width height:height mipmapped:mipmapped];
        descriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        // The CPU never uses render targets, and it can't use any texture in the simulator
        if (TARGET_OS_SIMULATOR || flags & VZImageFlags::RenderTarget)
            descriptor.storageMode = MTLStorageModePrivate;

        Texture texture;
        texture.texture = Owned<id<MTLTexture>>([device newTextureWithDescriptor:descriptor]);

        if (data)
            upload(texture.texture, MTLRegionMake2D(0, 0, width, height), getBytesPerRow(format, width), data, true);

        auto* sampler = [[MTLSamplerDescriptor new] autorelease];
        sampler.minFilter = sampler.magFilter = MTLSamplerMinMagFilterLinear;
        if (mipmapped)
            sampler.mipFilter = MTLSamplerMipFilterLinear;
        sampler.sAddressMode = sampler.tAddressMode = flags & VZImageFlags::Repeat ? MTLSamplerAddressModeRepeat : MTLSamplerAddressModeClampToEdge;
        texture.sampler = Owned<id<MTLSamplerState>>([device newSamplerStateWithDescriptor:sampler]);

        return texture;
    }

    // Takes every place in the semaphore, so nothing else can be using it. It crashes if we delete it before giving them back
    static void waitUntilIdle(dispatch_semaphore_t const semaphore, int const count)
    {
        int acquired = 0;
        while (acquired < count && dispatch_semaphore_wait(semaphore, dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC)) == 0)
            acquired++;
        while (acquired-- > 0)
            dispatch_semaphore_signal(semaphore);
    }

    struct Upload {
        Owned<id<MTLTexture>> texture;
        Owned<id<MTLBuffer>> pixels; // empty if only the mipmaps need generating
        MTLRegion region {};
        NSUInteger stride = 0, offset = 0;
    };

    void upload(Owned<id<MTLTexture>> const& texture, MTLRegion const region, int const bytesPerRow, void const* data, [[maybe_unused]] bool const isNew)
    {
        id<MTLTexture> const target = texture;
        if (!target)
            return;

#if !TARGET_OS_SIMULATOR
        // Write directly if no earlier frame can still be sampling the texture. Once we've queued a
        // copy, keep queuing them until the draw so multiple updates stay in order.
        if (isNew || (!staging && std::ranges::none_of(shared->frames, [this](Frame const& f) { return &f != frame && f.busy; }))) {
            [target replaceRegion:region mipmapLevel:0 withBytes:data bytesPerRow:bytesPerRow];
            if (target.mipmapLevelCount > 1)
                uploads.push_back({ .texture = texture });
            return;
        }
#endif

        // Pack small updates together, with the row alignment needed for buffer-to-texture copies.
        auto const width = region.size.width * (target.pixelFormat == MTLPixelFormatR8Unorm ? 1 : 4);
        auto const stride = (width + 255) & ~NSUInteger(255);
        auto const bytes = stride * region.size.height;
        if (stagingOffset + bytes > [staging length]) {
            auto const length = std::max<NSUInteger>(256 * 1024, bytes);
            auto* const buffer = [device newBufferWithLength:length options:MTLResourceStorageModeShared];
            if (!buffer)
                return;
            staging = Owned<id<MTLBuffer>>(buffer);
            stagingOffset = 0;
        }

        auto* const dest = static_cast<std::byte*>([staging contents]) + stagingOffset;
        auto const* const source = static_cast<std::byte const*>(data);
        for (NSUInteger y = 0; y < region.size.height; ++y)
            std::memcpy(dest + y * stride, source + y * bytesPerRow, width);
        uploads.push_back({ texture, staging, region, stride, stagingOffset });
        stagingOffset += bytes;
    }

    // One blit pass before drawing, without a CPU wait per image.
    void encodeUploads(id<MTLCommandBuffer> const commandBuffer)
    {
        if (uploads.empty())
            return;

        id<MTLBlitCommandEncoder> blit = [commandBuffer blitCommandEncoder];
        for (auto const& upload : uploads) {
            id<MTLTexture> const texture = upload.texture;
            if (upload.pixels) {
                [blit copyFromBuffer:upload.pixels sourceOffset:upload.offset sourceBytesPerRow:upload.stride sourceBytesPerImage:0 sourceSize:upload.region.size
                           toTexture:texture destinationSlice:0 destinationLevel:0 destinationOrigin:upload.region.origin];
            }
            if (texture.mipmapLevelCount > 1)
                [blit generateMipmapsForTexture:texture];
        }
        [blit endEncoding];
        uploads.clear();
        staging = {};
        stagingOffset = 0;
    }

    static std::pair<MTLBlendFactor, MTLBlendFactor> getBlendFactors(juce::BlendMode const mode)
    {
        switch (mode) {
        case juce::BlendMode::sourceOver:
            return { MTLBlendFactorOne, MTLBlendFactorOneMinusSourceAlpha };
        case juce::BlendMode::destinationIn:
            return { MTLBlendFactorZero, MTLBlendFactorSourceAlpha };
        case juce::BlendMode::destinationOut:
            return { MTLBlendFactorZero, MTLBlendFactorOneMinusSourceAlpha };
        case juce::BlendMode::source:
        default:
            return { MTLBlendFactorOne, MTLBlendFactorZero };
        }
    }

    Pipeline createPipeline(MTLRenderPipelineDescriptor* descriptor)
    {
        NSError* error = nil;
        Pipeline pipeline([device newRenderPipelineStateWithDescriptor:descriptor error:&error]);
        if (!pipeline)
            juce::Logger::writeToLog("Vezel: failed to create pipeline: " + juce::String::fromUTF8(error.localizedDescription.UTF8String));
        return pipeline;
    }

    Pipelines const& getPipelines(juce::BlendMode const mode)
    {
        auto& result = pipelines[static_cast<size_t>(mode)];
        if (result.normal)
            return result;

        auto const [source, destination] = getBlendFactors(mode);
        auto* descriptor = [[MTLRenderPipelineDescriptor new] autorelease];
        descriptor.vertexFunction = vertexFunction;

        auto* colour = descriptor.colorAttachments[0];
        colour.pixelFormat = MTLPixelFormatBGRA8Unorm;
        colour.blendingEnabled = mode != juce::BlendMode::source; // so the GPU can skip what is behind it
        colour.sourceRGBBlendFactor = colour.sourceAlphaBlendFactor = source;
        colour.destinationRGBBlendFactor = colour.destinationAlphaBlendFactor = destination;
        colour.rgbBlendOperation = colour.alphaBlendOperation = mode == maximumBlendMode ? MTLBlendOperationMax : MTLBlendOperationAdd;

        descriptor.fragmentFunction = fragmentFunction;
        result.normal = createPipeline(descriptor);

        descriptor.fragmentFunction = pathFragmentFunction;
        result.path = createPipeline(descriptor);

        descriptor.fragmentFunction = singleFragmentFunction;
        result.single = createPipeline(descriptor);

        descriptor.fragmentFunction = solidFragmentFunction;
        result.solid = createPipeline(descriptor);
        return result;
    }

    void drawPass(id<MTLCommandBuffer> const commandBuffer, Pass const& pass, id<MTLTexture> const target, juce::Rectangle<int> const bounds, std::span<juce::Rectangle<int> const> const areas, bool const clear)
    {
        auto* descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
        descriptor.colorAttachments[0].texture = target;
        descriptor.colorAttachments[0].loadAction = clear ? MTLLoadActionClear : MTLLoadActionLoad;
        descriptor.colorAttachments[0].storeAction = MTLStoreActionStore;
        descriptor.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);

        encoder = [commandBuffer renderCommandEncoderWithDescriptor:descriptor];
        [encoder setViewport:{ 0.0, 0.0, static_cast<double>(bounds.getWidth()), static_cast<double>(bounds.getHeight()), 0.0, 1.0 }];

        if (!pass.batches.empty()) {
            float const width = static_cast<float>(bounds.getWidth()), height = static_cast<float>(bounds.getHeight());
            float const view[] = { width * getPixelWidth(), height * getPixelHeight(), 1.0f / width, 1.0f / height };
            [encoder setVertexBytes:view length:sizeof(view) atIndex:View];
            [encoder setVertexBuffer:frame->uniforms.buffer offset:0 atIndex:Calls];
            [encoder setVertexBuffer:pointBuffer offset:0 atIndex:Points];
            [encoder setFragmentBytes:view length:sizeof(view) atIndex:View];
            [encoder setFragmentBuffer:frame->uniforms.buffer offset:0 atIndex:Calls];
            [encoder setFragmentBuffer:pointBuffer offset:0 atIndex:Points];
        }

        boundImage = -1;
        for (auto const& area : areas)
            drawBatches(pass, area.getIntersection(bounds));

        [encoder endEncoding];
        encoder = nil;
    }

    void growPoints(int const capacity) override
    {
        Owned<id<MTLBuffer>> const buffer([device newBufferWithLength:capacity * sizeof(VZPoint) options:MTLResourceStorageModeShared]);
        movePoints(static_cast<VZPoint*>([buffer contents]), capacity);
        pointBuffer = buffer;
    }

    std::pair<Uniforms&, int> addUniforms(Batch&) override
    {
        auto& uniforms = *frame->uniforms.add(device, 1);
        return { uniforms, frame->uniforms.size - 1 };
    }

    void setScissor(juce::Rectangle<int> const area) override
    {
        [encoder setScissorRect:{ static_cast<NSUInteger>(area.getX()), static_cast<NSUInteger>(area.getY()), static_cast<NSUInteger>(area.getWidth()), static_cast<NSUInteger>(area.getHeight()) }];
    }

    void prepareToDraw(Batch const& batch) override
    {
        activePipelines = &getPipelines(batch.blendMode);

        if (boundImage != batch.image) {
            boundImage = batch.image;
            auto const* image = findImage(batch.image);
            auto const& texture = image ? *image : emptyTexture;
            [encoder setFragmentTexture:texture.texture atIndex:0];
            [encoder setFragmentSamplerState:texture.sampler atIndex:0];
        }
    }

    void draw(Batch const& batch) override
    {
        if (auto const& c = batch.solidColour) {
            float const colour[] = { c->getFloatRed(), c->getFloatGreen(), c->getFloatBlue(), 1.0f };
            [encoder setRenderPipelineState:activePipelines->solid];
            [encoder setFragmentBytes:colour length:sizeof(colour) atIndex:SingleCall];
        } else if (batch.singleCall >= 0) {
            [encoder setRenderPipelineState:activePipelines->single];
            [encoder setFragmentBytes:frame->uniforms.data + batch.singleCall length:sizeof(Uniforms) atIndex:SingleCall];
        } else {
            [encoder setRenderPipelineState:batch.hasPaths ? activePipelines->path : activePipelines->normal];
        }
        [encoder setVertexBytes:&batch.firstChunk length:sizeof(int) atIndex:FirstChunk];
        [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:batch.chunkSize * 6 indexType:MTLIndexTypeUInt16 indexBuffer:indexBuffer indexBufferOffset:0 instanceCount:batch.numChunks];
    }

    CAMetalLayer* const layer;
    Owned<id<MTLDevice>> const device;
    Owned<id<MTLCommandQueue>> const commandQueue;
    Function vertexFunction, fragmentFunction, pathFragmentFunction, singleFragmentFunction, solidFragmentFunction;
    Owned<id<MTLBuffer>> pointBuffer, indexBuffer;
    Pipelines pipelines[static_cast<size_t>(maximumBlendMode) + 1];

    std::unordered_map<int, Texture> textures;
    std::vector<Upload> uploads;
    Owned<id<MTLBuffer>> staging;
    NSUInteger stagingOffset = 0;
    Texture emptyTexture; // is bound when a batch doesn't have an image
    Owned<id<MTLTexture>> framebuffer;

    std::shared_ptr<SharedState> const shared = std::make_shared<SharedState>();
    int const maxPresents;
    Owned<dispatch_semaphore_t> const presentSemaphore;
    int64_t numPresents = 0;

    // The frame we're currently drawing
    Frame* frame = nullptr;
    bool clearFramebuffer = false;
    bool measureNextFrame = false;
    id<MTLRenderCommandEncoder> encoder = nil;
    Pipelines const* activePipelines = nullptr;
    int boundImage = -1;
};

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
    , private juce::Thread
    , private juce::ComponentMovementWatcher {
public:
    MetalContext(juce::Component& c, Callbacks& cb)
        : Thread("Vezel Metal Renderer")
        , ComponentMovementWatcher(&c)
        , component(c)
        , callbacks(cb)
        , view(createView())
        , layer(static_cast<CAMetalLayer*>(view.layer))
        , vblank(&c, [this](double) {
            if (renderRequested)
                notify();
        })
    {
        componentPeerChanged();
        startThread(Priority::high);
    }

    ~MetalContext() override
    {
        stopThread(5000);
        [view removeFromSuperview];
        [view release];
    }

    // Normally the vblank wakes the render thread. Doing that for every mouse event fills up the queue of drawables, so dragging lags behind
    void triggerRender() override { renderRequested = true; }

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
    void run() override
    {
        @autoreleasepool {
            callbacks.contextCreated(createBackend());
        }

        while (!threadShouldExit()) {
            // Always wait, to clear the signal if notify() was called while drawing. Otherwise we'd draw again without a request
            wait(-1);
            if (threadShouldExit() || !renderRequested.exchange(false))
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
            auto const name = "VZMetalView_" + juce::String::toHexString(juce::Random().nextInt64());
            Class cls = objc_allocateClassPair([NSView class], name.toRawUTF8(), 0);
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
    void componentMovedOrResized(juce::Component&, bool, bool) override { componentMovedOrResized(true, true); }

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

    void componentVisibilityChanged() override { view.hidden = !component.isShowing(); }

    juce::Component& component;
    Callbacks& callbacks;
    NativeView* const view; // we own this
    CAMetalLayer* const layer; // for the render thread, which can't use the view
    std::atomic<float> scale = 0.0f;
    std::atomic<bool> renderRequested = false;
    juce::VBlankAttachment vblank;
};

std::unique_ptr<VZBackendContext> VZBackend::createMetalContext(juce::Component& component, VZBackendContext::Callbacks& callbacks)
{
    return std::make_unique<MetalContext>(component, callbacks);
}
