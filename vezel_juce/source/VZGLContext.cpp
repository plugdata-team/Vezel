/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

class GLContext final : public VZBackendContext
    , private juce::OpenGLRenderer
    , private juce::Timer
    , private juce::AsyncUpdater {
public:
    GLContext(juce::Component& c, Callbacks& cb)
        : component(c)
        , callbacks(cb)
        , vblank(&c, [this](double) {
            hasDrawnThisRefresh = false;
            if (renderRequested) {
                // The other vblank callbacks and the repaints they cause go first, so that they end up in this frame
                numUpdatesToWait = 1;
                triggerAsyncUpdate();
            }
        })
    {
        context.setRenderer(this);
        context.setComponentPaintingEnabled(false);
        context.setPixelFormat(juce::OpenGLPixelFormat(8, 8, 0, 0));
#if !JUCE_OPENGL_ES && JUCE_MAJOR_VERSION >= 9
        context.setPreferredProfile(juce::OpenGLProfile::core);
        context.setPreferredVersion(juce::OpenGLVersion(3, 2));
#elif !JUCE_OPENGL_ES
        context.setOpenGLVersionRequired(juce::OpenGLContext::openGL3_2);
#endif
        contexts.push_back(this);
        attach();
    }

    ~GLContext() override
    {
        cancelPendingUpdate();
        std::erase(contexts, this);
        context.detach();
    }

    // Draws at most once for every vblank, because JUCE would also draw the frames that the screen can't show
    void triggerRender() override
    {
        JUCE_ASSERT_MESSAGE_THREAD;

        renderRequested = true;
        renderIfPossible();
    }

    float getScale() override
    {
        return scale;
    }

    void setVsyncEnabled(bool const shouldBeEnabled) override
    {
        swapInterval = shouldBeEnabled ? 1 : 0;
    }

private:
    void attach()
    {
        isCreated = false;
        numChecks = 0;
        context.attachTo(component);
        startTimer(100);
    }

    // On Linux, JUCE 9 ends the connection with EGL if one of its contexts closes. The other windows can't draw anymore then. Closing
    // theirs does the same, so they all have to be gone before any window can get a new one
    static void replaceContexts()
    {
        for (auto* const c : contexts)
            c->context.detach();
        for (auto* const c : contexts)
            c->attach();
    }

    bool isLost() const
    {
#if (JUCE_LINUX || JUCE_BSD) && JUCE_MAJOR_VERSION >= 9
        EGLint type = 0;
        auto const current = eglContext.load();
        return current != EGL_NO_CONTEXT && !eglQueryContext(eglDisplay, current, EGL_CONTEXT_CLIENT_TYPE, &type);
#else
        return false;
#endif
    }

    void renderIfPossible()
    {
        if (renderRequested && isLost())
            replaceContexts(); // this also draws a new frame
        if (renderRequested && !hasDrawnThisRefresh) {
            renderRequested = false;
            hasDrawnThisRefresh = true;
            context.triggerRepaint();
        }
    }

    void handleAsyncUpdate() override
    {
        if (numUpdatesToWait-- > 0)
            triggerAsyncUpdate();
        else
            renderIfPossible();
    }

    // JUCE doesn't tell us if it can't create a context
    void timerCallback() override
    {
        constexpr int maxChecks = 50;
        if (isCreated) {
            stopTimer();
        } else if (component.isShowing() && (!context.isAttached() || ++numChecks == maxChecks)) {
            stopTimer();
            callbacks.contextCreated(nullptr);
        }
    }

    void newOpenGLContextCreated() override
    {
        isCreated = true;
#if (JUCE_LINUX || JUCE_BSD) && JUCE_MAJOR_VERSION >= 9
        eglDisplay = eglGetCurrentDisplay();
        eglContext = eglGetCurrentContext();
#endif
        callbacks.contextCreated(createBackend());
    }

    void renderOpenGL() override
    {
        if (auto const interval = swapInterval.load(); context.getSwapInterval() != interval)
            context.setSwapInterval(interval);

        // JUCE only updates this right before it calls us
        if (auto const newScale = static_cast<float>(context.getRenderingScale()); newScale > 0.0f)
            scale = newScale;

        // JUCE swaps the buffers after every call, so there always has to be something in them
        callbacks.renderFrame(scale, true);
    }

    void openGLContextClosing() override
    {
#if (JUCE_LINUX || JUCE_BSD) && JUCE_MAJOR_VERSION >= 9
        eglContext = EGL_NO_CONTEXT;
#endif
        callbacks.contextClosing();
    }

    static bool isVersionSupported()
    {
        // These stay 0 on versions before 3.0
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        return major > 3 || (major == 3 && minor >= requiredMinorVersion);
    }

    static std::unique_ptr<VZBackend> createBackend()
    {
        if (!isVersionSupported())
            return nullptr;

        auto backend = std::make_unique<GLBackend>();
        return backend->isValid() ? std::move(backend) : nullptr;
    }

    juce::Component& component;
    Callbacks& callbacks;
    juce::OpenGLContext context;
    std::atomic<float> scale = 0.0f;
    std::atomic<bool> isCreated = false;
    std::atomic<int> swapInterval = 0;
    int numChecks = 0;
#if (JUCE_LINUX || JUCE_BSD) && JUCE_MAJOR_VERSION >= 9
    std::atomic<EGLDisplay> eglDisplay = EGL_NO_DISPLAY;
    std::atomic<EGLContext> eglContext = EGL_NO_CONTEXT;
#endif
    static inline std::vector<GLContext*> contexts; // of all windows, only for the message thread

    // Only for the message thread. If the render thread cleared the request, it could be the one for the next frame
    bool renderRequested = false;
    bool hasDrawnThisRefresh = false;
    int numUpdatesToWait = 0;

    juce::VBlankAttachment vblank;
};

std::unique_ptr<VZBackendContext> VZBackendContext::createGL(Component& component, Callbacks& callbacks)
{
    return std::make_unique<GLContext>(component, callbacks);
}
