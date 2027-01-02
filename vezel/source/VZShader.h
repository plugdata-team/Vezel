/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once

#include "VZTypes.h"

#include <array>
#include <functional>
#include <memory>

class VZGraphics;

// A shader of your own, for VZGraphics::fillWithShader() and strokeWithShader(). You can make one at any time, and it gets compiled when
// it's drawn for the first time. docs/SHADERS.md explains how to write one
class VZShader final {
public:
    // What a shader gets for every draw. The colours already include the opacity of transparency layers
    struct Parameters {
        std::array<VZColour, 4> colours {};
        std::array<float, 8> values {};
    };

    // What the fallback has to draw
    struct Shape {
        VZRectangle<float> area; // of a path, this includes the thickness
        std::shared_ptr<VZPath const> path; // only for strokeWithShader()
        float thickness = 0.0f;
        float scale = 1.0f; // how much the current transform enlarges it, the same as getScale() in the shader
    };

    // Draws the same with normal functions, for SVG images, JUCE's renderers, and if there is no shader that works. Always runs on the
    // thread that calls VZGraphics
    using Fallback = std::function<void(VZGraphics&, Shape const&, Parameters const&)>;

    // The name is also that of the function in both sources, which can be empty if you don't have one
    VZShader(VZString const& name, VZString const& metalSource, VZString const& openGLSource, Fallback fallback);
    VZShader(VZShader const&) = delete;

    struct Source;

private:
    friend class VZGraphics;

    std::shared_ptr<Source const> const source; // the render thread can still use it after this is gone
    Fallback const fallback;
};
