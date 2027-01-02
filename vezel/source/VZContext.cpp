/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

struct VZContext::Impl {
    static std::unique_ptr<VZContext> create(std::unique_ptr<VZBackend> backend, bool const isMetal = false, SoftwareBackend* const software = nullptr)
    {
        VZShader::getRegistry().isClosed = true;
        return std::unique_ptr<VZContext>(new VZContext(std::unique_ptr<Impl>(new Impl { std::make_shared<VZRenderer>(std::move(backend)), isMetal, software })));
    }

    std::shared_ptr<VZRenderer> const renderer;
    bool const isMetal;
    SoftwareBackend* const software; // the backend of the renderer, if it draws on the CPU
    VZGraphicsContext context { renderer };
    VZGraphics graphics { context };
    float width = 0.0f, height = 0.0f, pixelRatio = 1.0f;
};

VZContext::VZContext(std::unique_ptr<Impl> implementation)
    : impl(std::move(implementation))
{
}

VZContext::~VZContext() = default;

std::unique_ptr<VZContext> VZContext::createSoftware(int const numThreads)
{
    auto backend = std::make_unique<SoftwareBackend>(numThreads);
    auto* const software = backend.get();
    return Impl::create(std::move(backend), false, software);
}

void VZContext::setFramebuffer(void* const pixels, int const width, int const height, int const bytesPerRow)
{
    if (impl->software)
        impl->software->setFramebuffer(pixels, width, height, bytesPerRow);
}

#if VEZEL_GL
std::unique_ptr<VZContext> VZContext::createGL()
{
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (major * 10 + minor < (VEZEL_GLES ? 30 : 32))
        return nullptr;

    auto backend = std::make_unique<GLBackend>();
    return backend->isValid() ? Impl::create(std::move(backend)) : nullptr;
}
#endif

#if VEZEL_METAL
std::unique_ptr<VZContext> VZContext::createMetal(void* const metalLayer)
{
    @autoreleasepool {
        auto* const layer = static_cast<CAMetalLayer*>(metalLayer);
        if (!layer.device)
            layer.device = [MTLCreateSystemDefaultDevice() autorelease];
        if (!layer.device)
            return nullptr;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = NO;

        auto backend = std::make_unique<MetalBackend>(layer);
        return backend->isValid() ? Impl::create(std::move(backend), true) : nullptr;
    }
}
#endif

VZGraphics& VZContext::beginFrame(float const width, float const height, float const pixelRatio)
{
    impl->width = width;
    impl->height = height;
    impl->pixelRatio = pixelRatio;
    impl->context.beginFrame(impl->graphics, pixelRatio, { VZRectangle<float>(width, height).getSmallestIntegerContainer() });
    return impl->graphics;
}

void VZContext::endFrame()
{
    auto& renderer = *impl->renderer;
    auto& backend = renderer.getBackend();
    auto const bounds = (VZRectangle<float>(impl->width, impl->height) * impl->pixelRatio).toNearestInt();
    auto const width = bounds.getWidth(), height = bounds.getHeight();
    if (bounds.isEmpty())
        return;

    if (impl->software) {
        renderer.runTasks();
        auto const framebuffer = backend.getFramebufferBounds(); // can have another size than the frame
        renderer.beginFrame(framebuffer.getWidth() / impl->pixelRatio, framebuffer.getHeight() / impl->pixelRatio, impl->pixelRatio, false, { bounds.getIntersection(framebuffer) });
        renderer.draw(impl->graphics);
        renderer.endFrame();
        return;
    }

#if VEZEL_METAL
    if (impl->isMetal) {
        @autoreleasepool {
            renderer.runTasks();
            if (backend.getFramebufferBounds() != bounds && !backend.createFramebuffer(width, height))
                return;
            renderer.beginFrame(impl->width, impl->height, impl->pixelRatio, true, { bounds });
            renderer.draw(impl->graphics);
            renderer.endFrame();
            backend.present(width, height, 0.0f, VZColours::black);
        }
        return;
    }
#endif

#if VEZEL_GL
    GLint target = 0, own = 0, viewport[4] {};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
    glGetIntegerv(GL_VIEWPORT, viewport);

    renderer.runTasks();
    if (backend.getFramebufferBounds() != bounds && !backend.createFramebuffer(width, height))
        return;

    renderer.beginFrame(impl->width, impl->height, impl->pixelRatio, false, { bounds });
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &own);

    auto const copy = [&](GLint const from, GLint const to) {
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(from));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(to));
        glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(to));
    };

    // Transparent shapes need what is already there
    copy(target, own);
    renderer.draw(impl->graphics);
    renderer.endFrame();
    copy(own, target);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
#endif
}
