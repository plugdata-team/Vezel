/*
 // Copyright (c) 2021-2025 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>
#include <random>

// Only plugdata's version of JUCE has this flag
template<typename Peer>
static bool skipsCoreGraphics(Peer const& peer)
{
    if constexpr (requires { Peer::windowSkipsCoreGraphicsRendering; })
        return (peer.getStyleFlags() & Peer::windowSkipsCoreGraphicsRendering) != 0;
    else
        return false;
}

// Shows what a backend draws on top of a component, and runs the render thread, until it gets deleted
class VZBackendContext {
public:
    // These get called on the render thread. OpenGL also uses the message thread at times, but never both at once
    struct Callbacks {
        virtual ~Callbacks() = default;

        // The backend is nullptr if this system doesn't support it, that can also come from the message thread
        virtual void contextCreated(std::unique_ptr<VZBackend> backend) = 0;

        // The scale is the number of physical pixels per logical pixel. With alwaysPresent, the last frame has to be presented
        // again if there's no new one
        virtual void renderFrame(float scale, bool alwaysPresent) = 0;

        // The backend has to be deleted before this returns. The context can be created again later, for example in another window
        virtual void contextClosing() = 0;
    };

#if VEZEL_METAL
    static std::unique_ptr<VZBackendContext> createMetal(Component& component, Callbacks& callbacks);
#endif
#if VEZEL_GL
    static std::unique_ptr<VZBackendContext> createGL(Component& component, Callbacks& callbacks);
#endif

    virtual ~VZBackendContext() = default;

    // Calls renderFrame() for the next refresh of the screen
    virtual void triggerRender() = 0;

    // Only for the message thread, returns 0 if it isn't known yet
    virtual float getScale() = 0;

    // Only for the message thread
    virtual void setVsyncEnabled(bool shouldBeEnabled) = 0;
};

struct VZSurface::Impl final : private VZBackendContext::Callbacks
    , private AsyncUpdater
    , private Timer {
    explicit Impl(VZSurface& s)
        : surface(s)
    {
    }

    void attachTo(Component& component)
    {
        detach();
        target = &component;
        component.addAndMakeVisible(surface, 0);
        component.setCachedComponentImage(new RepaintListener(*this));
        parentSizeChanged();
    }

    void detach()
    {
        if (target) {
            target->setCachedComponentImage(nullptr);
            target->removeChildComponent(&surface);
            target = nullptr;
        }

        releaseContext();
    }

    void releaseContext()
    {
        context.reset();
        threadedRenderer.reset();
        contextClosing(); // for when there was no context
        frameScale = 0.0f;
    }

    void setPreferredRenderer(RendererType const preferred)
    {
        releaseContext();
        renderers = getAvailableRenderers();
        if (auto const it = std::ranges::find(renderers, preferred); it != renderers.end())
            std::rotate(renderers.begin(), it, it + 1);
        invalidateAll();
    }

    RendererType getCurrentRenderer() const
    {
        return renderers.front();
    }

    bool usesJUCE() const
    {
        return getCurrentRenderer() != RendererType::VezelMetal && getCurrentRenderer() != RendererType::VezelGL;
    }

    void setVsyncEnabled(bool const shouldBeEnabled)
    {
        vsync = shouldBeEnabled;
        if (context)
            context->setVsyncEnabled(shouldBeEnabled);
    }

    void setFrameTimeOverlayVisible(bool const shouldBeVisible)
    {
        frameTimeOverlay.setVisible(shouldBeVisible);
        invalidateAll();
    }

    float getRenderScale() const
    {
        return frameScale > 0.0f ? frameScale : getApproximateScaleFactorForComponent(&surface);
    }

    void resized()
    {
        logicalWidth.store(std::max(1, surface.getWidth()));
        logicalHeight.store(std::max(1, surface.getHeight()));
        invalidateAll();
    }

    void parentSizeChanged()
    {
        if (target)
            surface.setBounds(target->getLocalBounds());
    }

    void invalidateArea(Rectangle<int> const area)
    {
        addInvalidArea(area);
        triggerAsyncUpdate();
    }

    void invalidateAll()
    {
        invalidateArea(surface.getLocalBounds());
    }

    Image renderToImage(Rectangle<int> logicalArea) const
    {
        JUCE_ASSERT_MESSAGE_THREAD;

        logicalArea = logicalArea.getIntersection(surface.getLocalBounds());
        if (!target || logicalArea.isEmpty())
            return {};

        // Uses the scale of the screen, because components can have cached images that only fit one scale
        auto const scale = getRenderScale();
        auto const size = getPixelSize(logicalArea.getWidth(), logicalArea.getHeight(), scale);
        Image image(Image::RGB, size.getWidth(), size.getHeight(), false, SoftwareImageType());
        {
            Graphics g(image);
            g.addTransform(AffineTransform::scale(scale));
            g.setOrigin(-logicalArea.getPosition());
            g.fillAll(Colour(backgroundColour.load()).withAlpha(1.0f));
            VZGraphics::draw(g, [this](VZGraphics& vz) { vz.drawComponent(*target); });
        }
        return image.rescaled(logicalArea.getWidth(), logicalArea.getHeight(), Graphics::mediumResamplingQuality);
    }

    std::atomic<float> bottomCornerRadius { 0.0f };

private:
    // Passes repaints of the component to the surface. On the GPU, the native view covers the component, so there's nothing left to paint normally
    struct RepaintListener final : public CachedComponentImage {
        explicit RepaintListener(Impl& i)
            : impl(i)
        {
        }

        void paint(Graphics& g) override
        {
            impl.paint(g);
        }

        bool invalidate(Rectangle<int> const& area) override
        {
            if (impl.isPaintedByJUCE()) {
                if (impl.frameTimeOverlay.isVisible() && !impl.isShowingFrame)
                    impl.showFrame(area); // also updates the overlay
                return true;
            }

            impl.invalidateArea(area);
            return false;
        }

        bool invalidateAll() override
        {
            return invalidate(impl.surface.getLocalBounds());
        }

        void releaseResources() override { }

        Impl& impl;
    };

    // Everything that the message thread drew at once. It only covers the damaged area, the framebuffer keeps the rest
    struct Frame {
        VZGraphics graphics;
        Rectangle<int> bounds, deviceBounds; // in logical and physical pixels
        std::vector<Rectangle<int>> damage, deviceDamage;
        std::vector<Rectangle<int>> undrawnDamage; // the part that no earlier frame draws
        float scale;

        bool isComplete() const
        {
            return damage.front() == bounds;
        }
    };

    static Rectangle<int> getPixelSize(int const width, int const height, float const scale)
    {
        return { std::max(1, static_cast<int>(std::lrint(width * scale))), std::max(1, static_cast<int>(std::lrint(height * scale))) };
    }

    void addInvalidArea(Rectangle<int> const area)
    {
        addInvalidArea(area, invalidAreas);
    }

    static void addInvalidArea(Rectangle<int> const area, std::vector<Rectangle<int>>& areas)
    {
        VZBackend::addArea(areas, area, 64 * 64);
    }

    std::unique_ptr<Frame> takeUnusedFrame()
    {
        std::scoped_lock const lock(frameLock);
        if (unusedFrames.empty())
            return std::unique_ptr<Frame>(new Frame { .graphics = VZGraphics(*graphicsContext) });

        auto frame = std::move(unusedFrames.back());
        unusedFrames.pop_back();
        return frame;
    }

    // These return false if we can't record a frame now
    bool prepareJUCE(Rectangle<int> const bounds)
    {
        if (!surface.getPeer())
            return false;

        prepareWindow();
        if (!isThreaded() || frameScale == 0.0f) {
            // paint() draws it, or finds out what the scale is
            invalidAreas.clear();
            showFrame(bounds);
            return false;
        }

        if (!threadedRenderer)
            threadedRenderer = std::make_unique<VZThreadedRenderer>([this](double const renderTime) { threadedFrameFinished(renderTime); });
        return !threadedRenderer->isBusy(); // threadedFrameFinished() continues with this
    }

    bool prepareGPU()
    {
        if (surface.isWindowVisible && !surface.isWindowVisible())
            return false;

        if (!renderer.load()) {
            // contextCreated() calls us again
            if (!context && surface.getPeer()) {
                prepareWindow();
                context = createContext();
                if (context && vsync)
                    context->setVsyncEnabled(*vsync);
            }
            return false;
        }

        frameScale = context->getScale();
        if (frameScale <= 0.0f)
            frameScale = getApproximateScaleFactorForComponent(&surface);
        return true;
    }

    // For the render thread
    void invalidateLater()
    {
        MessageManager::callAsync([_this = Component::SafePointer<VZSurface>(&surface)] {
            if (_this)
                _this->impl->invalidateAll();
        });
    }

    void timerCallback() override
    {
        stopTimer();
        invalidateAll();
    }

    std::unique_ptr<Frame> takePendingFrame()
    {
        std::scoped_lock const lock(frameLock);
        return std::move(pendingFrame);
    }

    void recycle(std::unique_ptr<Frame> frame)
    {
        if (frame) {
            std::scoped_lock const lock(frameLock);
            unusedFrames.push_back(std::move(frame));
        }
    }

    void handleAsyncUpdate() override
    {
        recordFrame();
    }

    bool isThreaded() const
    {
        return getCurrentRenderer() == RendererType::JUCESoftwareThreaded;
    }

    // If JUCE paints the component when it repaints, instead of us recording a frame
    bool isPaintedByJUCE() const
    {
        return isShowingFrame || (usesJUCE() && !isThreaded());
    }

    void paint(Graphics& g)
    {
        if (!usesJUCE())
            return;

        auto const scale = g.getInternalContext().getPhysicalPixelScaleFactor();
        if (isThreaded() && frameScale != scale) {
            frameScale = scale;
            invalidateAll();
        }

        if (!frameTimeOverlay.isVisible()) {
            drawWithJUCE(g);
            return;
        }

        auto const area = std::exchange(repaintedArea, {});
        {
            Graphics::ScopedSaveState const state(g);
            if (g.reduceClipRegion(area)) {
                auto const startTime = std::chrono::steady_clock::now();
                drawWithJUCE(g);
                if (!isThreaded())
                    frameTimeOverlay.addFrame(getMillisecondsSince(startTime));
            }
        }
        {
            // macOS repaints everything between the overlay and the area that changed, that doesn't count
            Graphics::ScopedSaveState const state(g);
            g.excludeClipRegion(area);
            drawWithJUCE(g);
        }
        VZGraphics::draw(g, [this](VZGraphics& vz) { frameTimeOverlay.draw(vz, FrameTimeOverlay::getArea(surface.getLocalBounds()), getCurrentRenderer()); });
    }

    void drawWithJUCE(Graphics& g)
    {
        Graphics::ScopedSaveState const state(g);
        if (auto const radius = bottomCornerRadius.load(); radius > 0.0f) {
            Path outline;
            outline.addRoundedRectangle(0.0f, 0.0f, surface.getWidth(), surface.getHeight(), radius, radius, false, false, true, true);
            g.reduceClipRegion(outline);
        }

        g.fillAll(Colour(backgroundColour.load()).withAlpha(1.0f));
        if (!isThreaded()) {
            VZGraphics::draw(g, [this](VZGraphics& vz) { vz.drawComponent(*target); });
        } else if (threadedRenderer) {
            g.addTransform(AffineTransform::scale(1.0f / threadedRenderer->getScale()));
            threadedRenderer->paint(g);
        }
    }

    // Has to happen again for every new window
    void prepareWindow()
    {
#if JUCE_MAC
        // Windows can only skip JUCE's own rendering if there's a native view on top
        auto* window = dynamic_cast<TopLevelWindow*>(surface.getTopLevelComponent());
        if (usesJUCE() && window && skipsCoreGraphics(*surface.getPeer()))
            window->addToDesktop();
        surface.getPeer()->setCurrentRenderingEngine(getCurrentRenderer() == RendererType::JUCESoftware ? 0 : 1);
#elif JUCE_WINDOWS
        surface.getPeer()->setCurrentRenderingEngine(getCurrentRenderer() == RendererType::JUCEDirect2D ? 1 : 0);
#endif
    }

    // Lets JUCE paint this part, without recording a new frame
    void showFrame(Rectangle<int> const area)
    {
        if (!target)
            return;

        ScopedValueSetter const setter(isShowingFrame, true);
        target->repaint(area);
        if (frameTimeOverlay.isVisible()) {
            repaintedArea = repaintedArea.getUnion(area);
            target->repaint(FrameTimeOverlay::getArea(surface.getLocalBounds()));
        }
    }

    void threadedFrameFinished(double const renderTime)
    {
        if (frameTimeOverlay.isVisible())
            frameTimeOverlay.addFrame(renderTime);

        auto frame = std::exchange(threadedFrame, nullptr);
        for (auto const& area : frame->damage)
            showFrame(area);
        unusedFrames.push_back(std::move(frame));

        if (!invalidAreas.empty())
            triggerAsyncUpdate();
    }

    void recordFrame()
    {
        JUCE_ASSERT_MESSAGE_THREAD;

        auto const bounds = surface.getLocalBounds();
        if (!target || bounds.isEmpty())
            return;

#if !(JUCE_LINUX || JUCE_BSD) // Wayland only knows that we asked for it, the window can still be visible
        // You can't see a minimised window. JUCE doesn't always tell us when it comes back, so check again later
        if (auto const* peer = surface.getPeer(); peer && peer->isMinimised()) {
            startTimer(200);
            return;
        }
#endif

        backgroundColour.store(surface.findColour(ResizableWindow::backgroundColourId).getARGB());
        if (usesJUCE() ? !prepareJUCE(bounds) : !prepareGPU())
            return;

        auto deviceBounds = getPixelSize(bounds.getWidth(), bounds.getHeight(), frameScale);
        {
            std::scoped_lock const lock(frameLock);
            if (windowSize.bounds == bounds && windowSize.scale == frameScale)
                deviceBounds = windowSize.deviceBounds;
        }
        // The GPU stretches everything to whole pixels, but the threads don't
        auto const toDevice = isThreaded() ? AffineTransform::scale(frameScale) : AffineTransform::scale(static_cast<float>(deviceBounds.getWidth()) / bounds.getWidth(), static_cast<float>(deviceBounds.getHeight()) / bounds.getHeight());

        auto const prepareStart = std::chrono::steady_clock::now();

        auto newDamage = invalidAreas;
        {
            // If the last frame wasn't drawn yet, the new one replaces it, so it needs to draw the same area
            std::scoped_lock const lock(frameLock);
            if (pendingFrame)
                for (auto const& area : pendingFrame->undrawnDamage)
                    addInvalidArea(area);
        }

        // The threads start over if the size changes
        if (threadedRenderer && threadedRenderer->getBounds() != deviceBounds)
            addInvalidArea(bounds);

        // Leaves out everything outside of the surface. This is before painting, because components can call repaint() while they paint
        std::vector<Rectangle<int>> damage;
        for (auto const& area : std::exchange(invalidAreas, {}))
            if (area.intersects(bounds))
                addInvalidArea(area.getIntersection(bounds), damage);
        if (damage.empty())
            return;

        if (!graphicsContext)
            graphicsContext = std::make_unique<VZGraphicsContext>(ownedRenderer, isThreaded());

        auto frame = takeUnusedFrame();
        frame->bounds = bounds;
        frame->deviceBounds = deviceBounds;
        frame->deviceDamage.clear();
        frame->scale = frameScale;

        std::vector<Rectangle<int>> visibleAreas;
        for (auto const& area : damage) {
            // Everything that touches the damaged pixels has to be drawn again
            auto const deviceArea = frame->deviceDamage.emplace_back(area.toFloat().transformedBy(toDevice).getSmallestIntegerContainer().getIntersection(deviceBounds));
            visibleAreas.push_back(deviceArea.toFloat().transformedBy(toDevice.inverted()).getSmallestIntegerContainer().getIntersection(bounds));
        }
        frame->damage = std::move(damage);

        graphicsContext->beginFrame(frame->graphics, frameScale, std::move(visibleAreas));
        VZLowLevelGraphicsContext juceContext(frame->graphics);
        Graphics g(juceContext);
        g.reduceClipRegion(bounds);

        // Erases the last frame, because the component might not cover it. A transparent window has to stay transparent
        if (!target->isOpaque()) {
            if (usesJUCE() || surface.getTopLevelComponent()->isOpaque()) {
                g.fillAll(Colour(backgroundColour.load()).withAlpha(1.0f));
            } else if (!frame->isComplete()) {
                VZGraphics::ScopedSaveState const state(frame->graphics);
                frame->graphics.add(VZGraphics::DrawCall::SetBlendMode, VZBlendMode::source);
                frame->graphics.drawImage(transparentImage, bounds.withZeroOrigin().toFloat());
            }
        }

        target->paintEntireComponent(g, false);

#if VEZEL_REPAINT_DEBUG
        static std::minstd_rand random;
        g.fillAll(Colour(static_cast<uint32_t>(0x50000000 | (random() & 0xffffff))));
#endif

        if (frameTimeOverlay.isVisible())
            frameTimeOverlay.setPrepareTime(getMillisecondsSince(prepareStart));

        if (threadedRenderer) {
            threadedFrame = std::move(frame);
            threadedRenderer->draw(threadedFrame->graphics, frameScale, deviceBounds, threadedFrame->deviceDamage);
            return;
        }

        {
            std::scoped_lock const lock(frameLock);
            // If the render thread took the last frame while we were painting, the next one doesn't have to draw its area again
            frame->undrawnDamage = pendingFrame ? frame->damage : std::move(newDamage);
            if (pendingFrame)
                unusedFrames.push_back(std::move(pendingFrame));
            pendingFrame = std::move(frame);
        }

        context->triggerRender();
    }

    std::unique_ptr<VZBackendContext> createContext()
    {
#if VEZEL_METAL
        if (getCurrentRenderer() == RendererType::VezelMetal)
            return VZBackendContext::createMetal(surface, *this);
#endif
#if VEZEL_GL
        if (getCurrentRenderer() == RendererType::VezelGL)
            return VZBackendContext::createGL(surface, *this);
#endif
        return nullptr;
    }

    // The rest happens on the render thread:

    void tryNextRendererLater()
    {
        // The window or the selected renderer may have changed before this reaches the message thread.
        MessageManager::callAsync([_this = Component::SafePointer<VZSurface>(&surface), generation = contextGeneration.load()] {
            if (!_this || _this->impl->contextGeneration.load() != generation)
                return;

            auto& impl = *_this->impl;
            writeToLog(std::string("Vezel: could not initialise ") + getRendererName(impl.getCurrentRenderer()));
            impl.releaseContext();
            impl.renderers.erase(impl.renderers.begin());
            impl.invalidateAll();
        });
    }

    void contextCreated(std::unique_ptr<VZBackend> backend) override
    {
        if (!backend) {
            if (!renderer.load())
                tryNextRendererLater();
            return;
        }

        ++contextGeneration;
        ownedRenderer = std::make_shared<VZRenderer>(std::move(backend));
        renderer.store(ownedRenderer.get());
        invalidateLater();
    }

    void contextClosing() override
    {
        // The message thread waits for this, so recordFrame() can't be running
        ++contextGeneration;
        failedFramebuffer = {};
        windowSize = {};
        renderer.store(nullptr);
        graphicsContext.reset();
        pendingFrame.reset();
        threadedFrame.reset();
        unusedFrames.clear();
        ownedRenderer.reset();
        frameTimeOverlay.clear();
    }

    void renderFrame(float const scale, bool const alwaysPresent) override
    {
        auto* currentRenderer = renderer.load();
        if (!currentRenderer)
            return;

        auto& backend = currentRenderer->getBackend();
        auto viewBounds = backend.getWindowBounds();
        if (viewBounds.isEmpty())
            viewBounds = getPixelSize(logicalWidth.load(), logicalHeight.load(), scale);
        auto const viewWidth = viewBounds.getWidth(), viewHeight = viewBounds.getHeight();

        // In this order, because the frame can only use textures that were created before it was finished
        auto frame = takePendingFrame();
        currentRenderer->runTasks();

        if (backend.getFramebufferBounds() != viewBounds || (frame && frame->deviceBounds != viewBounds)) {
            // We need a new framebuffer, which only works if we can fill all of it. Or the frame is for another size, then we need a new one
            auto const canFill = frame && frame->deviceBounds == viewBounds && frame->isComplete();
            auto const isCreated = canFill && backend.createFramebuffer(viewWidth, viewHeight);
            if (!isCreated) {
                if (frame) {
                    std::scoped_lock const lock(frameLock);
                    windowSize = { frame->bounds, viewBounds, scale };
                }
                recycle(std::move(frame));
                // A resize often needs another recording. Only count actual allocation failures,
                // and retry once at the same size before falling back instead of repainting forever.
                if (canFill && failedFramebuffer == viewBounds) {
                    tryNextRendererLater();
                } else {
                    if (canFill)
                        failedFramebuffer = viewBounds;
                    invalidateLater();
                }
                presentFramebuffer(viewWidth, viewHeight, scale);
                return;
            }
        }

        failedFramebuffer = {};

        if (frame) {
            auto const showFrameTimes = frameTimeOverlay.isVisible();
            if (showFrameTimes) {
                if (auto const gpuTimeMs = backend.getTimerResult())
                    frameTimeOverlay.setGpuTime(*gpuTimeMs);
                backend.beginTimer();
            }

            auto const startTime = std::chrono::steady_clock::now();
            currentRenderer->beginFrame(static_cast<float>(frame->bounds.getWidth()), static_cast<float>(frame->bounds.getHeight()), frame->scale, frame->isComplete(), frame->deviceDamage);
            currentRenderer->draw(frame->graphics);
            auto const numBroken = backend.getNumBrokenShaders();
            currentRenderer->endFrame();
            if (backend.getNumBrokenShaders() != numBroken)
                invalidateLater(); // to draw their fallback
            if (showFrameTimes) {
                backend.endTimer();
                frameTimeOverlay.addFrame(getMillisecondsSince(startTime));
                drawFrameTimeOverlay(viewWidth, viewHeight, scale);
            }
        } else if (!alwaysPresent) {
            return;
        }
        presentFramebuffer(viewWidth, viewHeight, scale);

        // Freeing the commands here saves the message thread that time
        if (frame) {
            frame->graphics.clear();
            recycle(std::move(frame));
        }
    }

    void presentFramebuffer(int const viewWidth, int const viewHeight, float const scale)
    {
        renderer.load()->getBackend().present(viewWidth, viewHeight, bottomCornerRadius.load() * scale, Colour(backgroundColour.load()).withAlpha(1.0f));
    }

    // Shows how long the last frames took, on top of every finished frame
    class FrameTimeOverlay final {
    public:
        explicit FrameTimeOverlay(Component& c)
            : surface(c)
        {
        }

        void setVisible(bool const shouldBeVisible)
        {
            visible.store(shouldBeVisible);
            vblank = shouldBeVisible ? VBlankAttachment(&surface, [this](double const timestamp) { addVBlank(timestamp); }) : VBlankAttachment();
        }

        bool isVisible() const
        {
            return visible.load();
        }

        static Rectangle<int> getArea(Rectangle<int> const surfaceBounds)
        {
            return surfaceBounds.reduced(10).removeFromBottom(228).removeFromRight(194);
        }

        void clear()
        {
            std::scoped_lock const sl(lock);
            timings = {};
        }

        // How long it took to draw a frame, in milliseconds
        void addFrame(double const time)
        {
            std::scoped_lock const sl(lock);
            timings.render[timings.numFrames++ % historySize] = static_cast<float>(time);
        }

        // How long the message thread took to record the last frame
        void setPrepareTime(double const time)
        {
            std::scoped_lock const sl(lock);
            timings.prepare = time;
        }

        void setGpuTime(double const time)
        {
            std::scoped_lock const sl(lock);
            timings.gpu[timings.numGpuTimes++ % historySize] = static_cast<float>(time);
        }

        void draw(VZGraphics& g, Rectangle<int> const area, RendererType const type) const
        {
            auto t = [this] {
                std::scoped_lock const sl(lock);
                return timings;
            }();
            auto const numTimes = static_cast<int>(std::min<uint64_t>(t.numFrames, historySize));
            if (numTimes == 0)
                return;

            auto const lastRender = static_cast<double>(t.render[(t.numFrames - 1) % historySize]);
            auto const [fastest, slowest] = std::minmax_element(t.render.begin(), t.render.begin() + numTimes);

            // The time of a single frame says little, because other apps use the GPU as well
            auto const gpuTimes = std::span(t.gpu).first(std::min<uint64_t>(t.numGpuTimes, historySize));
            std::sort(gpuTimes.begin(), gpuTimes.end());
            auto const gpuMedian = gpuTimes.empty() ? 0.0 : static_cast<double>(gpuTimes[gpuTimes.size() / 2]);

            auto bounds = area.toFloat();
            g.fillRoundedRectangle(bounds, 5.0f, Colour(0xff18181c), Colour(0xff3c3c42));
            bounds.reduce(8.0f, 6.0f);

            g.setFont(FontOptions(12.0f).withFeatureEnabled("tnum"));
            auto const drawRow = [&](String const& name, String const& value) {
                auto const row = bounds.removeFromTop(14.0f);
                g.setColour(Colour(0xffc8cad2));
                g.drawText(name, row, Justification::centredLeft, false);
                g.setColour(Colours::white);
                g.drawText(value, row, Justification::centredRight, false);
            };
            auto const milliseconds = [](double const time) { return String(time, 2) + " ms"; };
            auto const percentage = [&t](double const time) { return t.refresh > 0.0 ? String(std::lrint(time / t.refresh * 100.0)) + "%" : String("-"); };
            auto const framesPerSecond = [](double const time) { return time > 0.0 ? String(1000.0 / time, 1) + " fps" : String("-"); };

            drawRow("Backend", getRendererName(type));
            drawRow("Frame", String(t.numFrames));
            drawRow("Render", milliseconds(lastRender));
            drawRow("Render min", milliseconds(*fastest));
            drawRow("Render max", milliseconds(*slowest));
            drawRow("Render CPU", percentage(lastRender));
            drawRow("GPU median", gpuTimes.empty() ? "-" : milliseconds(gpuMedian));
            drawRow("GPU max", gpuTimes.empty() ? "-" : milliseconds(gpuTimes.back()));
            drawRow("GPU", gpuTimes.empty() ? "-" : percentage(gpuMedian));
            drawRow("Prepare", t.prepare ? milliseconds(*t.prepare) : "-");
            drawRow("Prepare CPU", t.prepare ? percentage(*t.prepare) : "-");
            drawRow("Vsync", framesPerSecond(t.refresh));
            drawRow("Max", framesPerSecond(std::max({ t.refresh, lastRender, gpuMedian })));

            auto const graph = bounds.withTrimmedTop(6.0f);
            g.setColour(Colour(0xff2a2a2f));
            g.fillRoundedRectangle(graph, 3.0f);

            auto const longest = std::max({ 8.0, t.refresh * 1.5, static_cast<double>(*slowest) });
            auto const getY = [&](double const time) { return graph.getBottom() - static_cast<float>(time / longest) * graph.getHeight(); };

            g.setColour(Colours::white);
            g.drawLine(graph.getX(), getY(t.refresh), graph.getRight(), getY(t.refresh));

            Path line;
            for (int i = 0; i < numTimes; i++) {
                Point<float> const point(graph.getX() + i * graph.getWidth() / (historySize - 1), getY(t.render[(t.numFrames - numTimes + i) % historySize]));
                if (i == 0)
                    line.startNewSubPath(point);
                else
                    line.lineTo(point);
            }
            g.setColour(Colour(0xfff0c96a));
            g.strokePath(line, PathStrokeType(1.0f));
        }

    private:
        void addVBlank(double const timestamp)
        {
            // Ignores the long ones, for example when the display was asleep
            auto const interval = (timestamp - lastVBlank) * 1000.0;
            lastVBlank = timestamp;
            if (interval <= 0.0 || interval > 200.0)
                return;

            std::scoped_lock const sl(lock);
            timings.refresh = timings.refresh > 0.0 ? timings.refresh * 0.9 + interval * 0.1 : interval;
        }

        static constexpr int historySize = 96;

        struct Timings {
            std::array<float, historySize> render {}, gpu {}; // the last ones, in a circle
            uint64_t numFrames = 0, numGpuTimes = 0; // not every renderer has GPU times
            double refresh = 0.0;
            std::optional<double> prepare; // not every renderer has this
        };

        Component& surface;
        std::atomic<bool> visible { false };
        mutable std::mutex lock;
        Timings timings;
        double lastVBlank = 0.0;
        VBlankAttachment vblank;
    };

    void drawFrameTimeOverlay(int const viewWidth, int const viewHeight, float const scale)
    {
        auto const area = Rectangle<int>(viewWidth, viewHeight).toFloat() / scale;
        auto const overlayArea = FrameTimeOverlay::getArea(area.toNearestInt());

        VZGraphicsContext context(ownedRenderer);
        VZGraphics g(context);
        context.beginFrame(g, scale);
        frameTimeOverlay.draw(g, overlayArea, getCurrentRenderer());

        auto& currentRenderer = *renderer.load();
        currentRenderer.beginFrame(area.getWidth(), area.getHeight(), scale, false, { (overlayArea.toFloat() * scale).getSmallestIntegerContainer().getIntersection({ viewWidth, viewHeight }) });
        currentRenderer.draw(g);
        currentRenderer.endFrame();
    }

    VZSurface& surface;
    Component::SafePointer<Component> target;
    std::vector<RendererType> renderers = getAvailableRenderers(); // we use the first one, and remove it if it doesn't work
    std::optional<bool> vsync; // if it's not set, the backend decides
    std::unique_ptr<VZBackendContext> context;
    std::unique_ptr<VZThreadedRenderer> threadedRenderer;
    std::unique_ptr<VZGraphicsContext> graphicsContext;
    std::shared_ptr<VZRenderer> ownedRenderer;  // created and deleted on the render thread
    std::atomic<VZRenderer*> renderer { nullptr };
    std::atomic<uint64_t> contextGeneration { 0 };
    Rectangle<int> failedFramebuffer; // render thread only

    // There are at most three frames: the one that the message thread draws, the pending one, and the one on the render thread.
    // If the message thread is faster, a new frame replaces the pending one
    std::mutex frameLock;
    std::unique_ptr<Frame> pendingFrame;
    std::vector<std::unique_ptr<Frame>> unusedFrames;
    std::unique_ptr<Frame> threadedFrame; // the one that threadedRenderer is busy with
    struct {
        Rectangle<int> bounds, deviceBounds;
        float scale = 0.0f;
    } windowSize; // from the last time that a frame didn't fit, because at a fractional scale the window can be a pixel larger or smaller
    bool isShowingFrame = false;

    std::vector<Rectangle<int>> invalidAreas; // everything that needs to be in the next frame
    Image const transparentImage { Image::ARGB, 1, 1, true, SoftwareImageType() }; // erases what is behind it

    float frameScale = 0.0f; // the render scale of the last recorded frame

    // Copies for the render thread, which can't use the component itself
    std::atomic<int> logicalWidth { 1 };
    std::atomic<int> logicalHeight { 1 };
    std::atomic<uint32_t> backgroundColour { 0xff000000 };

    FrameTimeOverlay frameTimeOverlay { surface };
    SharedResourcePointer<VZShadowImages> const shadowImages; // keeps them for the next time that JUCE paints
    Rectangle<int> repaintedArea; // without the overlay, if JUCE paints
};

VZSurface::VZSurface()
    : impl(std::make_unique<Impl>(*this))
{
    setInterceptsMouseClicks(false, false);
    setWantsKeyboardFocus(false);
}

VZSurface::~VZSurface()
{
    detach();
}

std::vector<VZSurface::RendererType> VZSurface::getAvailableRenderers()
{
    return {
#if VEZEL_METAL
        RendererType::VezelMetal,
#endif
#if VEZEL_GL
        RendererType::VezelGL,
#endif
#if JUCE_WINDOWS
        RendererType::JUCEDirect2D,
#endif
        RendererType::JUCESoftwareThreaded,
#if JUCE_MAC || JUCE_IOS
        RendererType::JUCECoreGraphics,
#endif
#if !JUCE_IOS
        RendererType::JUCESoftware
#endif
    };
}

char const* VZSurface::getRendererName(RendererType const type)
{
    switch (type) {
    case RendererType::VezelMetal: return "Vezel (Metal)";
    case RendererType::VezelGL: return "Vezel (GL)";
    case RendererType::JUCESoftwareThreaded: return "JUCE (threaded)";
    case RendererType::JUCECoreGraphics: return "JUCE (CoreGraphics)";
    case RendererType::JUCEDirect2D: return "JUCE (D2D)";
    case RendererType::JUCESoftware: return "JUCE (Software)";
    default: return "Default";
    }
}

void VZSurface::attachTo(Component& component)
{
    impl->attachTo(component);
}

void VZSurface::detach()
{
    impl->detach();
}

void VZSurface::releaseContext()
{
    impl->releaseContext();
}

void VZSurface::setPreferredRenderer(RendererType const type)
{
    impl->setPreferredRenderer(type);
}

VZSurface::RendererType VZSurface::getCurrentRenderer() const
{
    return impl->getCurrentRenderer();
}

bool VZSurface::usesJUCE() const
{
    return impl->usesJUCE();
}

void VZSurface::setVsyncEnabled(bool const shouldBeEnabled)
{
    impl->setVsyncEnabled(shouldBeEnabled);
}

void VZSurface::setFrameTimeOverlayVisible(bool const shouldBeVisible)
{
    impl->setFrameTimeOverlayVisible(shouldBeVisible);
}

void VZSurface::setBottomCornerRadius(float const radius)
{
    impl->bottomCornerRadius.store(radius);
}

Image VZSurface::renderToImage(Rectangle<int> const logicalArea)
{
    return impl->renderToImage(logicalArea);
}

void VZSurface::resized()
{
    impl->resized();
}

void VZSurface::parentSizeChanged()
{
    impl->parentSizeChanged();
}

void VZSurface::parentHierarchyChanged()
{
    impl->invalidateAll();
}

void VZSurface::lookAndFeelChanged()
{
    impl->invalidateAll();
}

VZComponentPainter::VZComponentPainter(Component& componentToDraw, Caching const cachingMode, DrawFunction draw)
    : component(componentToDraw)
    , caching(cachingMode)
    , drawFunction(std::move(draw))
{
}

void VZComponentPainter::paint(Graphics& g)
{
    // Snapshots of the component use another kind of context
    auto* vz = VZGraphics::from(g);
    if (!vz && !drawFunction) {
        component.paintEntireComponent(g, false);
        return;
    }

    auto const alpha = component.getAlpha();
    if (alpha < 1.0f)
        g.beginTransparencyLayer(alpha);

    if (vz)
        draw(*vz);
    else
        VZGraphics::draw(g, drawFunction);

    if (alpha < 1.0f)
        g.endTransparencyLayer();
}

bool VZComponentPainter::invalidate(Rectangle<int> const&)
{
    return invalidateAll();
}

bool VZComponentPainter::invalidateAll()
{
    // draw() replaces the recording, so that it doesn't get freed here
    recordedScale = 0.0f;
    return true;
}

void VZComponentPainter::releaseResources()
{
    recording = nullptr;
    recordedScale = 0.0f;
}

void VZComponentPainter::drawUncached(VZGraphics& g)
{
    if (drawFunction)
        drawFunction(g);
    else
        g.drawComponent(component);
}

void VZComponentPainter::draw(VZGraphics& g)
{
    // Without a renderer it isn't drawn on the GPU, for example when exporting an SVG
    auto const& renderer = g.context.getRenderer();
    if (caching == NoCaching || !renderer) {
        VZGraphics::ScopedSaveState const state(g);
        drawUncached(g);
        return;
    }

    // A repaint sets recordedScale to 0, so that makes the recording invalid as well
    auto const scale = g.getPhysicalPixelScaleFactor();
    // The same as recordedRenderer.lock() == renderer, without the atomic operations
    auto const numBrokenShaders = renderer->getBackend().getNumBrokenShaders();
    auto const isRecordingValid = recordedScale == scale && recordedBrokenShaders == numBrokenShaders && !recordedRenderer.owner_before(renderer) && !renderer.owner_before(recordedRenderer);
    if (!isRecordingValid) {
        // Set these before recording, otherwise a repaint() while drawing gets lost
        recordedScale = scale;
        recordedRenderer = renderer;
        recordedBrokenShaders = numBrokenShaders;

        // Isn't affected by the current state
        auto newRecording = g.record([&](VZGraphics& target) {
            target.setColour(Colours::black);
            drawUncached(target);
        });
        if (recording)
            g.context.replacedRecordings.push_back(std::move(recording));
        recording = std::move(newRecording);
    }

    g.addDraw(g.getClipBounds().toFloat(), VZGraphics::DrawCall::DrawRecording, recording);
}
