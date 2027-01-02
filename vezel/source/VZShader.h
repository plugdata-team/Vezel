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
#include <string>
#include <vector>

class VZGraphics;

// A shader of your own, for VZGraphics::fillWithShader() and strokeWithShader(). All of them get compiled together with the built-in
// one, so they have to exist before the first VZSurface or VZContext: make them global or static. SHADERS.md explains how to write one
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

    // If this is false, it was made too late, so it always uses the fallback
    bool isRegistered() const
    {
        return index >= 0;
    }

private:
    friend class VZGraphics;
    friend class VZBackend;
    friend class VZSurface;
    friend class VZContext;

    struct Source {
        std::string name, metal, openGL;
    };

    struct Registry {
        std::vector<Source> sources;
        bool isClosed = false;
    };

    static Registry& getRegistry();
    static constexpr size_t maxShaders = 200; // the type of a paint has to fit in a byte

    int index = -1;
    Fallback const fallback;
};
