/*
 // Copyright (c) 2021-2025 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

// Draws a component and everything inside it on the GPU, similar to juce::OpenGLContext. The component gets painted as usual,
// but there's a VZGraphics behind the juce::Graphics. If the GPU doesn't work, it draws with JUCE instead
class VZSurface final : public juce::Component {
public:
    enum class RendererType {
        Default, // the first one of getAvailableRenderers() that works
        VezelMetal,
        VezelGL,
        // Fallbacks that draw with juce::Graphics
        JUCESoftwareThreaded,
        JUCECoreGraphics,
        JUCEDirect2D,
        JUCESoftware
    };

    VZSurface();
    ~VZSurface() override;

    // Covers the component with a native view unless JUCE draws it, until detach() gets called
    void attachTo(juce::Component& component);
    void detach();

    // Frees everything that the renderer uses, it gets created again for the next frame
    void releaseContext();

    // The renderers that exist on this system, from the best to the worst one
    static std::vector<RendererType> getAvailableRenderers();
    static char const* getRendererName(RendererType type);

    // If this one doesn't work, it uses the best one that does
    void setPreferredRenderer(RendererType type);
    RendererType getCurrentRenderer() const;
    bool usesJUCE() const;

    // Waits for the display before it shows a frame, which prevents tearing but can add latency. By default, only Metal does this.
    // It never draws more frames than the display can show, even without this. JUCE's renderers and iOS ignore it
    void setVsyncEnabled(bool shouldBeEnabled);

    // Shows how long the last frames took, for debugging
    void setFrameTimeOverlayVisible(bool shouldBeVisible);

    // Cuts the bottom corners out of a transparent window
    void setBottomCornerRadius(float radius);

    // Returns an opaque image of a part of the component, in logical pixels. The CPU can't read what the GPU drew, so this draws it
    // again with JUCE's software renderer. Your own shaders use their fallback. Only call this from the message thread
    juce::Image renderToImage(juce::Rectangle<int> logicalArea);

    // Optional, if this returns false it stops drawing on the GPU. X11 plugin hosts can hide a window without telling JUCE. Call
    // repaint() on the component when it is visible again
    std::function<bool()> isWindowVisible;

private:
    void resized() override;
    void parentSizeChanged() override;
    void parentHierarchyChanged() override;
    void lookAndFeelChanged() override;

    struct Impl;
    std::unique_ptr<Impl> const impl;
};

// Draws a component with a function that uses VZGraphics, instead of with paint()
class VZComponentPainter final : public juce::CachedComponentImage {
public:
    using DrawFunction = VZGraphics::DrawFunction;

    enum Caching {
        NoCaching,
        CacheUntilRepaint
    };

    // Without a function, it paints the component as usual
    explicit VZComponentPainter(juce::Component& componentToDraw, Caching cachingMode, DrawFunction draw = nullptr);

    void draw(VZGraphics& g);

    // JUCE calls this instead of painting the component
    void paint(juce::Graphics& g) override;
    bool invalidate(juce::Rectangle<int> const& area) override;
    bool invalidateAll() override;
    void releaseResources() override;

private:
    void drawUncached(VZGraphics& g);

    juce::Component& component;
    Caching const caching;
    DrawFunction const drawFunction;

    std::shared_ptr<VZGraphics const> recording;
    std::weak_ptr<VZRenderer> recordedRenderer;
    int recordedBrokenShaders = 0;
    float recordedScale = 0.0f; // 0 if it needs to be drawn again, also if it got repainted while drawing
};
