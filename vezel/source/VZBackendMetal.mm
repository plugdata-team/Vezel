/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on MetalNanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <atomic>
#include <cstddef>
#include <cstring>
#include <map>
#include <unordered_map>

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
        : layer([metalLayer retain])
        , device([metalLayer.device retain])
        , commandQueue([device newCommandQueue])
        , maxPresents(std::clamp(static_cast<int>(layer.maximumDrawableCount), 2, 3))
        , presentSemaphore(dispatch_semaphore_create(maxPresents))
    {
        auto const [library, error] = compile(getShaderSource());
        if (!library) {
            writeToLog("Vezel: failed to compile the built-in shaders: " + error);
            return;
        }

        auto const getFunction = [&library = library](NSString* const name, bool const isSimple = false) { return MetalBackend::getFunction(library, name, isSimple); };
        vertexFunction = getFunction(@"vertexShader");
        fragmentFunction = getFunction(@"fragmentShader");
        pathFragmentFunction = getFunction(@"pathFragmentShader");
        singleFragmentFunction = getFunction(@"singleFragmentShader");
        simpleFragmentFunction = getFunction(@"fragmentShader", true);
        simplePathFragmentFunction = getFunction(@"pathFragmentShader", true);
        simpleSingleFragmentFunction = getFunction(@"singleFragmentShader", true);
        solidFragmentFunction = getFunction(@"solidFragmentShader");
        opaqueVertexFunction = getFunction(@"opaqueVertexShader");
        opaqueFragmentFunction = getFunction(@"opaqueFragmentShader");
        effectFunction = getFunction(@"effectShader");
        if (@available(macOS 10.15, iOS 13.0, *))
            isAppleGPU = [device supportsFamily:MTLGPUFamilyApple1];
        testDepth = createDepthState(false);
        writeDepth = createDepthState(true);
        auto const indices = getIndices();
        indexBuffer = Owned<id<MTLBuffer>>([device newBufferWithBytes:indices.data() length:indices.size() * sizeof(uint16_t) options:MTLResourceStorageModeShared]);

        constexpr uint32_t transparent = 0;
        emptyTexture = createTexture(VZPixelFormat::ARGB, 1, 1, 0, &transparent);
    }

    ~MetalBackend() override
    {
        waitUntilIdle();
        layer.device = nil;
        [layer release];
    }

    // Until the GPU is done with every frame
    void waitUntilIdle()
    {
        waitUntilIdle(presentSemaphore, maxPresents);
        waitUntilIdle(shared->semaphore, numFrames);
    }

    bool isValid() const
    {
        return vertexFunction != nil;
    }

    void createImage(int const image, VZPixelFormat const format, int const width, int const height, int const flags, void const* data) override
    {
        textures[image] = createTexture(format, width, height, flags, data);
    }

    void updateImage(int const image, int const x, int const y, int const width, int const height, int const bytesPerRow, void const* data) override
    {
        if (auto const* texture = findImage(image))
            upload(texture->texture, MTLRegionMake2D(x, y, width, height), bytesPerRow, data, false);
    }

    void deleteImage(int const image) override
    {
        textures.erase(image);
    }

    bool createFramebuffer(int const width, int const height) override
    {
        auto const texture = createTexture(VZPixelFormat::ARGB, width, height, VZImageFlags::RenderTarget, nullptr).texture;
        if (!texture)
            return false;

        framebuffer = texture;
        framebufferBounds = { width, height };
        return true;
    }

    void present(int const width, int const height, float, VZColour) override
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

    void endFrame(std::span<VZRectangle<int> const> const areas) override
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

        arrange(areas);

        drawLayers([&](Pass const& pass, bool const clear) {
            VZRectangle<int> const bounds(pass.width, pass.height);
            drawPass(commandBuffer, pass, findImage(pass.image)->texture, bounds, { &bounds, 1 }, clear);
        });
        drawPass(commandBuffer, passes.front(), framebuffer, framebufferBounds, areas, clearFramebuffer);
        clearBatches();
        addDamage(areas);
        [commandBuffer commit];
        frame = nullptr;
    }

    void beginTimer() override
    {
        measureNextFrame = true;
    }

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
        SingleCall = FirstChunk // or its colour or the values of an effect, only for the fragment shader
    };

    using Function = Owned<id<MTLFunction>>;
    using Pipeline = Owned<id<MTLRenderPipelineState>>;

    struct Pipelines {
        Pipeline normal, path, single, simple, simplePath, simpleSingle, solid, opaque;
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

    Texture createTexture(VZPixelFormat const format, int const width, int const height, int const flags, void const* data)
    {
        auto const pixelFormat = format == VZPixelFormat::SingleChannel ? MTLPixelFormatR8Unorm : MTLPixelFormatBGRA8Unorm;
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

    static std::pair<MTLBlendFactor, MTLBlendFactor> getBlendFactors(VZBlendMode const mode)
    {
        switch (mode) {
        case VZBlendMode::sourceOver:
            return { MTLBlendFactorOne, MTLBlendFactorOneMinusSourceAlpha };
        case VZBlendMode::destinationIn:
            return { MTLBlendFactorZero, MTLBlendFactorSourceAlpha };
        case VZBlendMode::destinationOut:
            return { MTLBlendFactorZero, MTLBlendFactorOneMinusSourceAlpha };
        case VZBlendMode::source:
        default:
            return { MTLBlendFactorOne, MTLBlendFactorZero };
        }
    }

    Owned<id<MTLDepthStencilState>> createDepthState(bool const writes) const
    {
        auto* descriptor = [[MTLDepthStencilDescriptor new] autorelease];
        descriptor.depthCompareFunction = MTLCompareFunctionLessEqual;
        descriptor.depthWriteEnabled = writes;
        return Owned<id<MTLDepthStencilState>>([device newDepthStencilStateWithDescriptor:descriptor]);
    }

    // Can be larger than this
    id<MTLTexture> getDepthTexture(NSUInteger const width, NSUInteger const height)
    {
        if ([depthTexture width] < width || [depthTexture height] < height) {
            auto* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:depthFormat width:std::max([depthTexture width], width) height:std::max([depthTexture height], height) mipmapped:NO];
            descriptor.usage = MTLTextureUsageRenderTarget;
            descriptor.storageMode = MTLStorageModePrivate;
            if (@available(macOS 11.0, *))
                if (!TARGET_OS_SIMULATOR && isAppleGPU)
                    descriptor.storageMode = MTLStorageModeMemoryless; // these GPUs only need it while they draw
            depthTexture = Owned<id<MTLTexture>>([device newTextureWithDescriptor:descriptor]);
        }
        return depthTexture;
    }

    // Returns what's wrong if it doesn't work
    std::pair<Owned<id<MTLLibrary>>, std::string> compile(std::string const& source) const
    {
        NSError* error = nil;
        Owned<id<MTLLibrary>> library([device newLibraryWithSource:@(source.c_str()) options:nil error:&error]);
        return { library, library ? "" : error.localizedDescription.UTF8String };
    }

    static Function getFunction(id<MTLLibrary> const library, NSString* const name, bool const isSimple = false)
    {
        auto* const constants = [[MTLFunctionConstantValues new] autorelease];
        [constants setConstantValue:&isSimple type:MTLDataTypeBool atIndex:0];
        return Function([library newFunctionWithName:name constantValues:constants error:nil]);
    }

    MTLRenderPipelineDescriptor* createPipelineDescriptor() const
    {
        auto* descriptor = [[MTLRenderPipelineDescriptor new] autorelease];
        descriptor.vertexFunction = vertexFunction;
        descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        descriptor.depthAttachmentPixelFormat = usesDepth ? depthFormat : MTLPixelFormatInvalid;
        return descriptor;
    }

    Pipeline createPipeline(MTLRenderPipelineDescriptor* descriptor)
    {
        NSError* error = nil;
        Pipeline pipeline([device newRenderPipelineStateWithDescriptor:descriptor error:&error]);
        if (!pipeline)
            writeToLog(std::string("Vezel: failed to create pipeline: ") + error.localizedDescription.UTF8String);
        return pipeline;
    }

    Pipelines const& getPipelines(VZBlendMode const mode)
    {
        auto& result = pipelines[usesDepth][static_cast<size_t>(mode)];
        if (result.normal)
            return result;

        auto* descriptor = createPipelineDescriptor();
        setBlendMode(descriptor, mode);

        descriptor.fragmentFunction = fragmentFunction;
        result.normal = createPipeline(descriptor);

        descriptor.fragmentFunction = pathFragmentFunction;
        result.path = createPipeline(descriptor);

        descriptor.fragmentFunction = singleFragmentFunction;
        result.single = createPipeline(descriptor);

        descriptor.fragmentFunction = simpleFragmentFunction;
        result.simple = createPipeline(descriptor);

        descriptor.fragmentFunction = simplePathFragmentFunction;
        result.simplePath = createPipeline(descriptor);

        descriptor.fragmentFunction = simpleSingleFragmentFunction;
        result.simpleSingle = createPipeline(descriptor);

        descriptor.fragmentFunction = solidFragmentFunction;
        result.solid = createPipeline(descriptor);

        if (mode == VZBlendMode::source) {
            descriptor.vertexFunction = opaqueVertexFunction;
            descriptor.fragmentFunction = opaqueFragmentFunction;
            result.opaque = createPipeline(descriptor);
        }
        return result;
    }

    static void setBlendMode(MTLRenderPipelineDescriptor* const descriptor, VZBlendMode const mode)
    {
        auto const [source, destination] = getBlendFactors(mode);
        auto* colour = descriptor.colorAttachments[0];
        colour.blendingEnabled = mode != VZBlendMode::source; // so the GPU can skip what is behind it
        colour.sourceRGBBlendFactor = colour.sourceAlphaBlendFactor = source;
        colour.destinationRGBBlendFactor = colour.destinationAlphaBlendFactor = destination;
        colour.rgbBlendOperation = colour.alphaBlendOperation = mode == VZBlendMode::maximum ? MTLBlendOperationMax : MTLBlendOperationAdd;
    }

    // Compiles it the first time
    id<MTLRenderPipelineState> getCustomPipeline(std::shared_ptr<VZShader::Source const> const& source)
    {
        auto it = customShaders.find(source);
        if (it == customShaders.end()) {
            std::erase_if(customShaders, [](auto const& item) { return item.first.expired(); });
            auto const [library, error] = compile(getShaderSource(source->name, "#line 1\n" + source->metal.text + "\n"));
            it = customShaders.emplace(source, CustomShader { getFunction(library, @"fragmentShader") }).first;
            if (!it->second.function)
                addBrokenShader(*source, error);
        }

        auto& [function, customPipelines] = it->second;
        auto& pipeline = customPipelines[usesDepth];
        if (function && !pipeline) {
            auto* descriptor = createPipelineDescriptor();
            descriptor.fragmentFunction = function;
            setBlendMode(descriptor, VZBlendMode::sourceOver); // the only one that they use
            pipeline = createPipeline(descriptor);
            if (!pipeline) {
                addBrokenShader(*source, "its pipeline can't be made");
                function = {};
            }
        }
        return pipeline;
    }

    VZShader::Source::Code const* getCode(VZShader::Source const& shader) const override
    {
        return &shader.metal;
    }

    void drawPass(id<MTLCommandBuffer> const commandBuffer, Pass const& pass, id<MTLTexture> const target, VZRectangle<int> const bounds, std::span<VZRectangle<int> const> const areas, bool const clear)
    {
        auto* descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
        descriptor.colorAttachments[0].texture = target;
        auto const background = pass.background.value_or(VZColour());
        descriptor.colorAttachments[0].loadAction = clear || pass.background ? MTLLoadActionClear : MTLLoadActionLoad;
        descriptor.colorAttachments[0].storeAction = MTLStoreActionStore;
        descriptor.colorAttachments[0].clearColor = MTLClearColorMake(background.getFloatRed(), background.getFloatGreen(), background.getFloatBlue(), background.getFloatAlpha());

        usesDepth = pass.usesDepth;
        if (usesDepth) {
            descriptor.depthAttachment.texture = getDepthTexture(target.width, target.height);
            descriptor.depthAttachment.loadAction = MTLLoadActionClear;
            descriptor.depthAttachment.storeAction = MTLStoreActionDontCare;
        }

        encoder = [commandBuffer renderCommandEncoderWithDescriptor:descriptor];
        [encoder setViewport:{ 0.0, 0.0, static_cast<double>(bounds.getWidth()), static_cast<double>(bounds.getHeight()), 0.0, 1.0 }];

        if (!pass.isEmpty()) {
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

    void resizePoints(int const capacity) override
    {
        Owned<id<MTLBuffer>> const buffer([device newBufferWithLength:capacity * sizeof(VZPathPoint) options:MTLResourceStorageModeShared]);
        movePoints(static_cast<VZPathPoint*>([buffer contents]), capacity);
        pointBuffer = buffer;
    }

    std::pair<Uniforms&, int> addUniforms(Batch&) override
    {
        auto& uniforms = *frame->uniforms.add(device, 1);
        return { uniforms, frame->uniforms.size - 1 };
    }

    void setScissor(VZRectangle<int> const area) override
    {
        [encoder setScissorRect:{ static_cast<NSUInteger>(area.getX()), static_cast<NSUInteger>(area.getY()), static_cast<NSUInteger>(area.getWidth()), static_cast<NSUInteger>(area.getHeight()) }];
    }

    void drawOpaque(int const firstPoint, int const numAreas) override
    {
        [encoder setRenderPipelineState:getPipelines(VZBlendMode::source).opaque];
        if (usesDepth)
            [encoder setDepthStencilState:writeDepth];
        [encoder setVertexBytes:&firstPoint length:sizeof(int) atIndex:FirstChunk];
        [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:static_cast<NSUInteger>(numAreas * 6) indexType:MTLIndexTypeUInt16 indexBuffer:indexBuffer indexBufferOffset:getFirstIndex({ .chunkSize = maxChunkSize }) * sizeof(uint16_t)];
        if (usesDepth)
            [encoder setDepthStencilState:testDepth];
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
        if (batch.shader) {
            id<MTLRenderPipelineState> const pipeline = getCustomPipeline(batch.shader);
            if (!pipeline)
                return;
            [encoder setRenderPipelineState:pipeline];
        } else if (auto const& c = batch.solidColour) {
            auto const colour = getPremultiplied(*c);
            [encoder setRenderPipelineState:activePipelines->solid];
            [encoder setFragmentBytes:colour.data() length:sizeof(colour) atIndex:SingleCall];
        } else if (batch.effect >= 0) {
            auto& effectPipeline = effectPipelines[usesDepth];
            if (!effectPipeline) {
                auto* descriptor = createPipelineDescriptor();
                descriptor.fragmentFunction = effectFunction;
                effectPipeline = createPipeline(descriptor);
            }
            auto const& effect = effects[batch.effect];
            auto const* secondImage = findImage(effect.secondImage);
            [encoder setRenderPipelineState:effectPipeline];
            [encoder setFragmentTexture:(secondImage ? *secondImage : emptyTexture).texture atIndex:1];
            [encoder setFragmentBytes:effect.values.data() length:effect.numValues * sizeof(effect.values[0]) atIndex:SingleCall];
        } else if (batch.singleCall >= 0) {
            [encoder setRenderPipelineState:batch.isSimple ? activePipelines->simpleSingle : activePipelines->single];
            [encoder setFragmentBytes:frame->uniforms.data + batch.singleCall length:sizeof(Uniforms) atIndex:SingleCall];
        } else {
            auto const& p = *activePipelines;
            // Intel draws lines faster with the normal one, so there the simple one is only for layers and tiles
            [encoder setRenderPipelineState:batch.hasPaths ? (batch.isSimple ? p.simplePath : p.path) : batch.isSimple && (batch.image != 0 || isAppleGPU) ? p.simple : p.normal];
        }
        for (int i = 0; i < batch.numChunks; i += chunksPerDraw) {
            auto const firstChunk = batch.firstChunk + i, numIndices = std::min(batch.numChunks - i, chunksPerDraw) * batch.chunkSize * 6;
            [encoder setVertexBytes:&firstChunk length:sizeof(int) atIndex:FirstChunk];
            [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:static_cast<NSUInteger>(numIndices) indexType:MTLIndexTypeUInt16 indexBuffer:indexBuffer indexBufferOffset:getFirstIndex(batch) * sizeof(uint16_t)];
        }
    }

    CAMetalLayer* const layer;
    Owned<id<MTLDevice>> const device;
    Owned<id<MTLCommandQueue>> const commandQueue;
    Function vertexFunction, fragmentFunction, pathFragmentFunction, singleFragmentFunction, simpleFragmentFunction, simplePathFragmentFunction, simpleSingleFragmentFunction, solidFragmentFunction, opaqueVertexFunction, opaqueFragmentFunction;
    Function effectFunction;
    Owned<id<MTLBuffer>> pointBuffer, indexBuffer;
    Pipelines pipelines[2][static_cast<size_t>(VZBlendMode::maximum) + 1]; // without and with a depth buffer
    Pipeline effectPipelines[2]; // compiling these can take a while, so it only happens when something needs them
    struct CustomShader {
        Function function;
        Pipeline pipelines[2];
    };
    std::map<std::weak_ptr<VZShader::Source const>, CustomShader, std::owner_less<>> customShaders;
    static constexpr auto depthFormat = MTLPixelFormatDepth32Float;
    Owned<id<MTLDepthStencilState>> testDepth, writeDepth;
    Owned<id<MTLTexture>> depthTexture;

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
    bool isAppleGPU = false;
    bool usesDepth = false;
    int boundImage = -1;
};
