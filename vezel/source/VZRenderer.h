/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on NanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once

#include "VZBackend.h"
#include "VZGraphics.h"

#include <functional>

// Draws everything from VZGraphics on the GPU, on the render thread
class VZRenderer final {
public:
    explicit VZRenderer(std::unique_ptr<VZBackend> backend);
    ~VZRenderer();

    VZBackend& getBackend();

    // Runs a function on the render thread before the next frame, for example to change a texture. This is safe to call from any thread
    void addTask(std::function<void(VZBackend&)> task);
    void runTasks();

    // Only draws inside of these areas, in physical pixels
    void beginFrame(float width, float height, float pixelRatio, bool clear, std::vector<juce::Rectangle<int>> areas);
    void endFrame();

    // While zooming, paths keep the triangles of an earlier scale. If the last frame did that, draw another one when the zooming stops
    bool isBlurry() const;

    void draw(VZGraphics const& graphics);

private:
    struct Impl;
    std::unique_ptr<Impl> const impl;
};
