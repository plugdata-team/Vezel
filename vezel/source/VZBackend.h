/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on NanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once

#include "VZShader.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <span>
#include <vector>

#if JUCE_MAJOR_VERSION < 9
namespace juce {
enum class BlendMode { sourceOver, source, destinationIn, destinationOut };
}
#endif

// Sharp corners become flat if they are longer than this from the inside to the outside, in line thicknesses
inline float getMiterLimit([[maybe_unused]] juce::PathStrokeType const& type)
{
#if JUCE_MAJOR_VERSION >= 9
    return std::max(1.0f, type.getMiterLimit());
#else
    return 6.08f; // JUCE 8 always uses this
#endif
}

// The middle and the radius of the circle where a radial gradient ends
inline std::pair<juce::Point<float>, float> getGradientCircle(juce::ColourGradient const& gradient)
{
#if JUCE_MAJOR_VERSION >= 9
    // Gradients from an SVG image. The first point is where they start, but that's almost always the middle as well
    if (gradient.endRadius >= 0.0f)
        return { gradient.point2, gradient.endRadius };
#endif
    return { gradient.point1, gradient.point1.getDistanceFrom(gradient.point2) };
}

// These are also the values that the fragment shaders switch on
enum class VZPaintType : uint8_t {
    Gradient,
    Image,
    AlphaImage,
    Text,
    RoundedRect,
    Colour,
    DotGrid,
    Rect, // everything is in pixels
    DashedLine,

    // The shaders get these as an image, with the actual type as the last colour
    GradientText,
    ColourRamp, // any other gradient, `ramp` is the row of its image
    PixelImage, // without smoothing
    Layer, // everything is in pixels

    Custom // the first VZShader, the next one is Custom + 1
};

// The shaders get the same few fields for every type, the unions have a name for each use of them
struct VZPaint {
    VZPaintType type = VZPaintType::Gradient;
    juce::AffineTransform transform;
    union {
        float extent[2] = { 0.0f, 0.0f }; // from the centre to the edges
        float imageSize[2];
        float dotSpacing;
    };
    union {
        float radius = 0.0f;
        float dashLength; // with the space after it, in line widths
    };
    union {
        float feather = 0.0f;
        float majorInterval;
    };
    juce::Colour innerColour;
    union {
        juce::Colour outerColour {};
        juce::Colour outlineColour;
        juce::Colour backgroundColour;
        uint32_t ramp;
    };
    juce::Colour majorDotColour;
    int image = 0;

    static VZPaint colour(juce::Colour const c) { return { .type = VZPaintType::Colour, .innerColour = c }; }
};

namespace VZImageFlags {
enum {
    GenerateMipmaps = 1 << 0,
    Repeat = 1 << 1,
    RenderTarget = 1 << 2
};
}

// Keeps the strongest colour of everything that gets drawn to a pixel, JUCE doesn't have this one
static constexpr auto maximumBlendMode = static_cast<juce::BlendMode>(static_cast<int>(juce::BlendMode::destinationOut) + 1);

struct VZScissor {
    static constexpr float unlimited = 1.0e6f;

    juce::AffineTransform transform;
    float extent[2] = { unlimited, unlimited }; // from the centre to the edges, negative if it's empty
    float radius = 0.0f;

    // Cuts off a part without rounding the new corners, in physical pixels
    juce::Rectangle<int> cut { -1'000'000, -1'000'000, 2'000'000, 2'000'000 };

    // Everything gets drawn once for each of these, also in physical pixels. There is no limit if this is null
    std::shared_ptr<juce::RectangleList<int> const> parts;
};

struct VZBounds {
    float x1 = 1e6f, y1 = 1e6f, x2 = -1e6f, y2 = -1e6f; // empty

    void include(auto const& points)
    {
        for (auto const& p : points)
            *this = { std::min(x1, p.x), std::min(y1, p.y), std::max(x2, p.x), std::max(y2, p.y) };
    }
};

// The texture coordinates are fixed point, with 1.0 as 1 << 14
struct VZVertex {
    float x, y;
    int16_t u, v, s, t;
};

// A contiguous part of a flattened path, with the triangle fan that fills it and the triangle strip of its outline
struct VZSubpath {
    int first = 0;
    int numPoints = 0;
    int numBevels = 0;
    std::span<VZVertex const> fill;
    std::span<VZVertex const> stroke;
    bool reversed = false;
    bool closed = false;
    bool convex = false;
};

class VZBackend;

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

    virtual ~VZBackendContext() = default;

    // Calls renderFrame() for the next refresh of the screen
    virtual void triggerRender() = 0;

    // Only for the message thread, returns 0 if it isn't known yet
    virtual float getScale() = 0;

    // Only for the message thread
    virtual void setVsyncEnabled(bool shouldBeEnabled) = 0;
};

// Draws shapes with Metal or OpenGL, and combines them into as few draws as possible.
// Everything in here has to be called from the render thread, except for creating a context
class VZBackend {
public:
#if VEZEL_METAL
    static std::unique_ptr<VZBackendContext> createMetalContext(juce::Component& component, VZBackendContext::Callbacks& callbacks);
#endif
#if VEZEL_GL
    static std::unique_ptr<VZBackendContext> createGLContext(juce::Component& component, VZBackendContext::Callbacks& callbacks);
#endif

    virtual ~VZBackend() = default;

    // Gives an id for a new image, this is safe to call from any thread
    int reserveImage() { return ++lastImage; }

    // Only supports ARGB and SingleChannel. The rows of single-channel images need to be padded to 4 bytes
    virtual void createImage(int image, juce::Image::PixelFormat format, int width, int height, int flags, void const* data) = 0;
    virtual void updateImage(int image, int x, int y, int width, int height, int bytesPerRow, void const* data) = 0;
    virtual void deleteImage(int image) = 0;

    // Larger ones have to be split up. This is safe to call from any thread
    int getMaxImageSize() const { return maxImageSize; }

    static int getBytesPerRow(juce::Image::PixelFormat const format, int const width)
    {
        return format == juce::Image::SingleChannel ? (width + 3) & ~3 : width * 4;
    }

    // The size of the window at the start of a frame, or nothing if present() can choose it
    virtual juce::Rectangle<int> getWindowBounds() const { return {}; }

    // Everything gets drawn to the framebuffer, which stays the same until the next frame. Only the GPU can use it. If this fails,
    // the old one is still there
    virtual bool createFramebuffer(int width, int height) = 0;
    juce::Rectangle<int> getFramebufferBounds() const { return framebufferBounds; }

    // Puts the framebuffer on the screen, or a plain colour if there isn't one yet. If the window's buffer still has an older
    // frame in it, this only copies what changed since then
    virtual void present(int width, int height, float cornerRadius, juce::Colour background) = 0;

    virtual void beginFrame(float width, float height, bool clear) = 0;

    // Draws everything, but only inside of these areas, in physical pixels
    virtual void endFrame(std::span<juce::Rectangle<int> const> areas) = 0;

    // Areas that are far apart stay separate, so that everything in between doesn't have to be updated. They get combined if that
    // adds fewer pixels than maxExtraSize
    static void addArea(std::vector<juce::Rectangle<int>>& areas, juce::Rectangle<int> area, int64_t const maxExtraSize)
    {
        constexpr size_t maxAreas = 8;

        auto const getExtraSize = [&area](juce::Rectangle<int> const& other) {
            auto const getSize = [](juce::Rectangle<int> const& r) { return static_cast<int64_t>(r.getWidth()) * r.getHeight(); };
            return getSize(area.getUnion(other)) - getSize(area) - getSize(other);
        };

        while (!areas.empty()) {
            auto const closest = std::ranges::min_element(areas, {}, getExtraSize);
            if (areas.size() < maxAreas && getExtraSize(*closest) > maxExtraSize)
                break;

            area = area.getUnion(*closest);
            areas.erase(closest);
        }
        areas.push_back(area);
    }

    // Everything until endLayer() goes to a separate texture, but only what is inside of this area, in physical pixels
    void beginLayer(juce::Rectangle<int> const area)
    {
        auto const maxHeight = std::min(8192, maxImageSize);

        // If a texture is full, it goes in a deeper one
        for (auto index = getCurrentPass() + 1;; index++) {
            if (passes.size() == index)
                passes.push_back({ .image = reserveImage() });

            auto& pass = passes[index];
            if (pass.nextX + area.getWidth() > framebufferBounds.getWidth()) {
                pass.nextX = 0;
                pass.nextY += pass.rowHeight;
                pass.rowHeight = 0;
            }
            if (pass.nextY > 0 && pass.nextY + area.getHeight() > maxHeight)
                continue;

            layers.push_back({ area, juce::Point(pass.nextX, pass.nextY) - area.getPosition(), calls.size(), index });
            pass.nextX += area.getWidth();
            pass.rowHeight = std::max(pass.rowHeight, area.getHeight());
            return;
        }
    }

    // Returns the paint that draws the layer, and its area in the coordinates of the paint. Returns nothing if the layer is empty
    std::optional<std::pair<VZPaint, juce::Rectangle<float>>> endLayer()
    {
        auto const layer = layers.back();
        layers.pop_back();
        if (layer.firstCall == calls.size())
            return std::nullopt;

        VZPaint paint { .type = VZPaintType::Layer, .innerColour = juce::Colours::white, .image = passes[layer.pass].image };
        paint.transform = juce::AffineTransform::translation(-layer.offset.toFloat()).scaled(getPixelWidth(), getPixelHeight());
        return std::pair(paint, (layer.area + layer.offset).toFloat());
    }

    // If this is false, a custom shader has no source for this backend or it doesn't compile. Safe to call from any thread
    bool supportsShader(int const index) const
    {
        return index >= 0 && shaders[static_cast<size_t>(index)];
    }

    // Measures how long the GPU takes for the frames in between, in milliseconds
    virtual void beginTimer() = 0;
    virtual void endTimer() = 0;
    virtual std::optional<double> getTimerResult() = 0;

    // A fill that covers more than this many points gets its own draw, so the GPU can load its uniforms ahead of time
    static constexpr float singleFillArea = 150.0f * 150.0f;

    struct Style {
        VZPaint const& paint;
        VZScissor const& scissor;
        juce::BlendMode blendMode;
        float fringeWidth;
        VZShader::Parameters const* parameters = nullptr; // only for custom shaders
        bool opaque = false; // if it fully covers every pixel it touches, so it doesn't need blending
        bool evenOdd = false; // only for fills
    };

    void drawFill(Style const& style, std::span<VZSubpath const> const subpaths, VZBounds const& bounds, juce::AffineTransform const& transform = {})
    {
        auto const fringe = style.fringeWidth;
        auto const stencil = subpaths.size() != 1 || !subpaths[0].convex;
        auto const single = !stencil && (bounds.x2 - bounds.x1) * (bounds.y2 - bounds.y1) > singleFillArea;

        Call call;
        call.offsets[0] = numIndices;
        for (auto const& subpath : subpaths)
            addFan(subpath.fill);
        call.offsets[1] = numIndices;
        for (auto const& subpath : subpaths)
            addStrip(subpath.stroke);
        call.offsets[2] = numIndices;
        if (stencil)
            addCover(bounds);
        call.offsets[3] = numIndices;

        addCall(style, fringe, 0.0f, transform, call, stencil, single, [&] {
            return VZBounds { bounds.x1 - fringe, bounds.y1 - fringe, bounds.x2 + fringe, bounds.y2 + fringe };
        });
    }

    void drawStroke(Style const& style, std::span<VZSubpath const> const subpaths, float const width, float const lineLength, juce::AffineTransform const& transform = {})
    {
        Call call;
        call.offsets[0] = numIndices;
        for (auto const& subpath : subpaths)
            addStrip(subpath.stroke);
        call.offsets[3] = numIndices;

        addCall(style, width, lineLength, transform, call, false, false, [&] {
            VZBounds bounds;
            for (auto const& subpath : subpaths)
                bounds.include(subpath.stroke);
            return bounds;
        });
    }

    // Every four vertices are a strip of two triangles
    void drawQuads(Style const& style, std::span<VZVertex const> const v)
    {
        Call call;
        call.offsets[0] = numIndices;
        addQuads(v);
        call.offsets[3] = numIndices;

        // The first triangle of a quad is half of it, also when it is rotated
        auto const area = v.size() == 4 ? std::abs((v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y)) : 0.0f;
        auto const single = area > singleFillArea && style.paint.type != VZPaintType::DashedLine; // which is long, but doesn't cover much
        addCall(style, style.fringeWidth, 0.0f, {}, call, false, single, [&] {
            VZBounds bounds;
            bounds.include(v);
            return bounds;
        });
    }

protected:
    // Adds the custom shaders to the built-in one and compiles them, without the ones that don't work. The function returns an error,
    // or nothing if it worked
    bool compileShaders(bool useMetal, std::function<juce::String(juce::String const& source)> const& compile);

    // What the shaders need to know about a call. This has the std140 layout that OpenGL requires. A custom shader has 8 values, of
    // which 4 are in the space after the transforms
    struct Uniforms {
        float scissorTransform[6], values4[2]; // from the view to the scissor
        float paintTransform[6], values6[2]; // from the view to the paint
        juce::Colour colours[4];
        float scissorExtent[2], scissorRadius;
        int type;
        float extent[2], strokeMultiplier, lineLength;
        float values0[4]; // the built-in shaders use two of these for the radius and feather
        float transform[6], layerOffset[2]; // is applied to all vertices, so we can draw a cached path in another place
    };
    static_assert(sizeof(Uniforms) == 160);

    // One or more calls that can be drawn at once
    struct Batch {
        bool stencil = false;
        bool evenOdd = false;
        int singleCall = -1; // set if this is a single big fill
        std::optional<juce::Colour> solidColour; // set if that is the colour of every pixel
        int image = 0;
        juce::BlendMode blendMode = juce::BlendMode::sourceOver;
        juce::Rectangle<int> cut;
        std::shared_ptr<juce::RectangleList<int> const> parts;
        juce::Point<int> partsOffset;
        int uniformBlock = 0; // only for OpenGL
        int offsets[4] {}; // where the shapes, the fringes and the rectangles that cover both start in the arranged indices, and the end. Only stencil fills have more than one part

        // In the list of calls
        int firstCall = 0, lastCall = 0;
        int numCalls = 0;

        // Calls without an image can be in a batch with any image
        bool matches(Batch const& other) const
        {
            return stencil == other.stencil && evenOdd == other.evenOdd && singleCall < 0 && other.singleCall < 0
                && uniformBlock == other.uniformBlock && blendMode == other.blendMode && cut == other.cut
                && parts == other.parts && partsOffset == other.partsOffset
                && (image == other.image || image == 0 || other.image == 0);
        }
    };

    // The layers in a pass share a texture, and are inside of layers from earlier passes. The first pass draws to the framebuffer
    struct Pass {
        std::vector<Batch> batches;
        int image = 0;
        int width = 0, height = 0;
        int nextX = 0, nextY = 0, rowHeight = 0; // where the next layer goes
        int numUnusedFrames = 0;
    };

    // Ends a triangle strip
    static constexpr uint32_t stripEnd = std::numeric_limits<uint32_t>::max();

    // Returns the index of the first one. They belong to the next call of addUniforms(), so add them before that
    virtual uint32_t addVertices(std::span<VZVertex const> vertices) = 0;

    // Returns the uniforms to write to and the index of the call, and fills in where they are
    virtual std::pair<Uniforms&, int> addUniforms(Batch& batch) = 0;

    virtual void setScissor(juce::Rectangle<int> area) = 0;
    virtual void prepareToDraw(Batch const& batch) = 0;
    virtual void draw(Batch const& batch) = 0;
    virtual void drawStencilFills(Batch const& batch) = 0;

    bool hasBatches() const
    {
        return !calls.empty();
    }

    bool hasStencilFills() const
    {
        return std::ranges::any_of(passes.front().batches, &Batch::stencil);
    }

    // Calls the function for every pass that isn't empty, except for the first one. Starts with the deepest one, because the others use it
    void drawLayers(auto const& drawPass)
    {
        for (auto i = passes.size() - 1; i > 0; i--) {
            auto& pass = passes[i];
            if (pass.batches.empty())
                continue;

            auto const width = framebufferBounds.getWidth(), height = pass.nextY + pass.rowHeight;
            if (pass.width != width || pass.height < height) {
                deleteImage(pass.image);
                pass.width = width;
                pass.height = (height + 255) & ~255;
                createImage(pass.image, juce::Image::ARGB, pass.width, pass.height, VZImageFlags::RenderTarget, nullptr);
            }
            drawPass(pass);
        }
    }

    float getPixelWidth() const { return viewSize[0] / static_cast<float>(framebufferBounds.getWidth()); }
    float getPixelHeight() const { return viewSize[1] / static_cast<float>(framebufferBounds.getHeight()); }

    // Puts the indices of every batch in one piece
    void arrangeIndices(uint32_t* const target)
    {
        int size = 0;
        for (auto& pass : passes) {
            for (auto& batch : pass.batches)
                arrangeIndices(batch, target, size);
        }
    }

    void drawBatches(Pass const& pass, juce::Rectangle<int> const visibleArea)
    {
        juce::Rectangle<int> current;
        for (auto const& batch : pass.batches) {
            auto const area = visibleArea.getIntersection(batch.cut);
            if (area.isEmpty())
                continue;

            prepareToDraw(batch);
            auto const drawInside = [&](juce::Rectangle<int> const part) {
                if (part.isEmpty())
                    return;

                if (current != part) {
                    setScissor(part);
                    current = part;
                }
                if (batch.stencil)
                    drawStencilFills(batch);
                else
                    draw(batch);
            };
            if (batch.parts)
                for (auto const& part : *batch.parts)
                    drawInside(area.getIntersection(part + batch.partsOffset));
            else
                drawInside(area);
        }
    }

    void clearBatches()
    {
        for (auto& pass : passes) {
            // Keeps the textures of layers for a while, because not every frame has to draw them
            if (!pass.batches.empty()) {
                pass.numUnusedFrames = 0;
            } else if (pass.width > 0 && ++pass.numUnusedFrames == 120) {
                deleteImage(pass.image);
                pass.width = pass.height = 0;
            }
            pass.batches.clear();
            pass.nextX = pass.nextY = pass.rowHeight = 0;
        }
        calls.clear();
        numIndices = 0;
    }

    int getNumIndices() const { return numIndices; }

    // Has to be called for everything that changes in the framebuffer
    void addDamage(std::span<juce::Rectangle<int> const> const areas)
    {
        for (auto const& area : areas)
            addArea(damage.front(), area, 0);
    }

    // Returns what is out of date in the buffer that we're about to present. Its age is the number of presents since it was last on
    // the screen, or 0 if we don't know what is in it
    std::vector<juce::Rectangle<int>> takeDamage(int64_t const age, int64_t const maxExtraSize)
    {
        std::vector<juce::Rectangle<int>> areas;
        if (age < 1 || age > static_cast<int64_t>(damage.size())) {
            areas.push_back(framebufferBounds);
        } else {
            for (auto const& frame : std::span(damage).first(age))
                for (auto const& area : frame)
                    addArea(areas, area.getIntersection(framebufferBounds), maxExtraSize);
        }

        std::ranges::rotate(damage, damage.end() - 1);
        damage.front().clear();
        return areas;
    }

    juce::Rectangle<int> framebufferBounds; // empty if there is none
    float viewSize[2] {}; // of the framebuffer, in logical pixels
    int maxImageSize = 8192; // every GPU with Metal can do this, OpenGL tells us its own limit
    std::vector<Pass> passes { 1 };

private:
    // Batches with more calls than this stay where they are, to limit the number of overlap checks
    static constexpr int maxCallsToCheck = 64;

    struct Call {
        VZBounds bounds;
        int offsets[4] {}; // where the parts of a stencil fill start, and the end. Others only use the first and the last one
        int next = -1; // in the same batch
    };

    struct Layer {
        juce::Rectangle<int> area;
        juce::Point<int> offset; // from the framebuffer to the texture
        size_t firstCall;
        size_t pass;
    };

    void arrangeIndices(Batch& batch, uint32_t* const target, int& size) const
    {
        batch.offsets[0] = size;
        auto const numParts = batch.stencil ? 3 : 1;
        for (int part = 0; part < numParts; part++) {
            auto const nextPart = batch.stencil ? part + 1 : 3;
            int i = batch.firstCall;
            while (i >= 0) {
                // The indices of most calls directly follow those of the previous one, so copy them together
                auto const first = calls[i].offsets[part];
                auto end = first;
                while (i >= 0 && calls[i].offsets[part] == end) {
                    end = calls[i].offsets[nextPart];
                    i = calls[i].next;
                }
                std::copy_n(indices.data() + first, end - first, target + size);
                size += end - first;
            }
            batch.offsets[part + 1] = size;
        }
    }

    uint32_t* addIndices(size_t const n)
    {
        if (numIndices + n > indices.size())
            indices.resize((numIndices + n) * 2 + 4096);

        numIndices += static_cast<int>(n);
        return indices.data() + numIndices - n;
    }

    // Everything is drawn as strips, so that calls of any kind fit in one draw. In a fan, every other triangle is empty
    void addFan(std::span<VZVertex const> const vertices)
    {
        if (vertices.size() <= 3) {
            addStrip(vertices);
            return;
        }

        auto const n = static_cast<uint32_t>(vertices.size());
        auto const first = addVertices(vertices);
        auto* index = addIndices(n * 2 - 3);
        *index++ = first + 1;
        *index++ = first + 2;
        for (uint32_t i = 3; i < n; i++) {
            *index++ = first;
            *index++ = first + i;
        }
        *index = stripEnd;
    }

    void addStrip(std::span<VZVertex const> const vertices)
    {
        if (vertices.size() < 3)
            return;

        auto const first = addVertices(vertices);
        auto* const index = addIndices(vertices.size() + 1);
        std::iota(index, index + vertices.size(), first);
        index[vertices.size()] = stripEnd;
    }

    // The rectangle that fills everything inside of the stencil
    void addCover(VZBounds const& bounds)
    {
        constexpr int16_t half = 1 << 13, one = 1 << 14;
        VZVertex const cover[4] = {
            { bounds.x2, bounds.y2, half, one, 0, 0 },
            { bounds.x2, bounds.y1, half, one, 0, 0 },
            { bounds.x1, bounds.y2, half, one, 0, 0 },
            { bounds.x1, bounds.y1, half, one, 0, 0 }
        };
        addStrip(cover);
    }

    void addQuads(std::span<VZVertex const> const vertices)
    {
        auto vertex = addVertices(vertices);
        auto* index = addIndices(vertices.size() / 4 * 5);
        for (size_t i = 0; i < vertices.size(); i += 4, index += 5) {
            for (int corner = 0; corner < 4; corner++)
                index[corner] = vertex++;
            index[4] = stripEnd;
        }
    }

    size_t getCurrentPass() const { return layers.empty() ? 0 : layers.back().pass; }

    void writeUniforms(Uniforms& uniforms, Style const& style, float const lineWidth, float const lineLength, juce::AffineTransform const& transform) const
    {
        auto const& paint = style.paint;
        auto const& scissor = style.scissor;
        auto const fringe = style.fringeWidth;

        uniforms = {};
        uniforms.type = static_cast<int>(paint.type);
        std::memcpy(uniforms.extent, paint.extent, sizeof(paint.extent));
        uniforms.strokeMultiplier = (lineWidth * 0.5f + fringe * 0.5f) / fringe; // the slope of the antialiasing
        uniforms.lineLength = lineLength;
        uniforms.scissorRadius = scissor.radius;
        std::memcpy(uniforms.scissorExtent, scissor.extent, sizeof(scissor.extent));

        if (auto const* parameters = style.parameters) {
            auto const& values = parameters->values;
            std::ranges::copy(parameters->colours, uniforms.colours);
            std::memcpy(uniforms.values0, values.data(), sizeof(uniforms.values0));
            std::memcpy(uniforms.values4, values.data() + 4, sizeof(uniforms.values4));
            std::memcpy(uniforms.values6, values.data() + 6, sizeof(uniforms.values6));
        } else {
            uniforms.colours[0] = paint.innerColour;
            uniforms.colours[1] = paint.outerColour;
            uniforms.colours[2] = paint.majorDotColour;
            uniforms.values0[0] = paint.radius;
            uniforms.values0[1] = paint.feather;
            if (paint.type >= VZPaintType::GradientText) {
                uniforms.type = static_cast<int>(VZPaintType::Image);
                uniforms.colours[3] = juce::Colour(static_cast<uint32_t>(paint.type));
            }
        }

        auto const scissorTransform = scissor.transform.inverted(), paintTransform = paint.transform.inverted();
        std::memcpy(uniforms.scissorTransform, &scissorTransform, sizeof(scissorTransform));
        std::memcpy(uniforms.paintTransform, &paintTransform, sizeof(paintTransform));
        std::memcpy(uniforms.transform, &transform, sizeof(transform));
        if (!layers.empty()) {
            uniforms.layerOffset[0] = static_cast<float>(layers.back().offset.x) * getPixelWidth();
            uniforms.layerOffset[1] = static_cast<float>(layers.back().offset.y) * getPixelHeight();
        }
    }

    // Finds a batch that can draw this as well, if nothing after it overlaps
    Batch* findBatch(std::vector<Batch>& batches, Batch const& newBatch, VZBounds const& bounds)
    {
        constexpr size_t maxDistance = 4;
        auto const numToCheck = std::min(batches.size(), maxDistance);
        for (size_t distance = 1; distance <= numToCheck; distance++) {
            auto& batch = batches[batches.size() - distance];

            // The calls in a batch can overlap, because they get drawn in order. Only stencil fills are drawn all at once
            auto const matches = batch.matches(newBatch);
            if (matches && !batch.stencil)
                return &batch;

            if (batch.numCalls > maxCallsToCheck)
                return nullptr;

            // If something overlaps, this has to be drawn after it
            for (int c = batch.firstCall; c >= 0; c = calls[c].next) {
                auto const& other = calls[c].bounds;
                if (bounds.x1 < other.x2 && bounds.x2 > other.x1 && bounds.y1 < other.y2 && bounds.y2 > other.y1)
                    return nullptr;
            }

            if (matches)
                return &batch;
        }
        return nullptr;
    }

    void addCall(Style const& style, float const lineWidth, float const lineLength, juce::AffineTransform const& transform, Call call, bool const stencil, bool const single, auto const& calculateBounds)
    {
        auto const index = static_cast<int>(calls.size());
        auto& batches = passes[getCurrentPass()].batches;
        Batch newBatch { .stencil = stencil, .evenOdd = stencil && style.evenOdd, .image = style.paint.image, .blendMode = style.blendMode, .cut = style.scissor.cut, .parts = style.scissor.parts, .firstCall = index };
        if (!layers.empty()) {
            newBatch.partsOffset = layers.back().offset;
            newBatch.cut = newBatch.cut.getIntersection(layers.back().area) + newBatch.partsOffset;
        }
        auto const [uniforms, uniformIndex] = addUniforms(newBatch);
        writeUniforms(uniforms, style, lineWidth, lineLength, transform);
        if (single) {
            newBatch.singleCall = uniformIndex;
            if (style.opaque) {
                newBatch.blendMode = juce::BlendMode::source;
                if (style.paint.type == VZPaintType::Colour)
                    newBatch.solidColour = style.paint.innerColour;
            }
        }

        // Most calls can go in the last batch. Large batches never get checked for overlaps, so then we don't need the bounds
        auto* batch = !batches.empty() && !stencil && batches.back().matches(newBatch) ? &batches.back() : nullptr;
        if (!batch || batch->numCalls <= maxCallsToCheck) {
            auto const [x1, y1, x2, y2] = calculateBounds();
            auto const area = juce::Rectangle<float>::leftTopRightBottom(x1, y1, x2, y2).transformedBy(transform);
            call.bounds = { area.getX(), area.getY(), area.getRight(), area.getBottom() };
        }
        if (!batch)
            batch = findBatch(batches, newBatch, call.bounds);

        if (batch)
            calls[batch->lastCall].next = index;
        else
            batch = &batches.emplace_back(newBatch);

        if (newBatch.image != 0)
            batch->image = newBatch.image;
        batch->lastCall = index;
        batch->numCalls++;
        calls.push_back(call);
    }

    std::vector<bool> shaders; // which custom ones work
    std::vector<Layer> layers; // the ones that we're in now
    std::vector<Call> calls;
    std::vector<uint32_t> indices; // in the order that they were added
    int numIndices = 0;
    std::atomic<int> lastImage = 0;

    std::array<std::vector<juce::Rectangle<int>>, 8> damage; // what changed before each of the last presents, the next one is first
};
