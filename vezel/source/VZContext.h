/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once

#include <memory>

// Draws to your own window without JUCE. Use everything on the same thread
class VZContext final {
public:
#if VEZEL_GL
    // For the current OpenGL context, which also has to be the current one for everything below. Returns nullptr if that doesn't work
    static std::unique_ptr<VZContext> createGL();
#endif
#if VEZEL_METAL
    // For a CAMetalLayer. Every frame starts empty
    static std::unique_ptr<VZContext> createMetal(void* metalLayer);
#endif

    // Draws on the CPU, without custom shaders. Needs setFramebuffer() before the first frame. With 0 threads it uses half of the processor, up to 4 threads.
    // They only run while endFrame() draws something large, and this thread is one of them
    static std::unique_ptr<VZContext> createSoftware(int numThreads = 0);

    // For createSoftware(): your own pixels, as BGRA with premultiplied alpha. The top row comes first, and frames draw on top of what's there
    void setFramebuffer(void* pixels, int width, int height, int bytesPerRow);

    ~VZContext();

    // The size is in logical pixels, and the pixel ratio is the number of physical pixels in each of them
    VZGraphics& beginFrame(float width, float height, float pixelRatio);

    // Metal shows the frame right away. OpenGL draws on top of what is in the current framebuffer, and leaves its own state behind
    void endFrame();

private:
    struct Impl;
    explicit VZContext(std::unique_ptr<Impl> implementation);
    std::unique_ptr<Impl> const impl;
};
