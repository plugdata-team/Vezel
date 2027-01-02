/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on NanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <span>
#include <vector>

// The first ones are in the same order as juce::BlendMode
enum class VZBlendMode {
    sourceOver,
    source,
    destinationIn,
    destinationOut,
    maximum // keeps the strongest colour of everything that gets drawn to a pixel
};

static void writeToLog(std::string const& message)
{
#if JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED
    juce::Logger::writeToLog(message);
#else
    std::fprintf(stderr, "%s\n", message.c_str());
#endif
}

// What is left of the rectangles without this area
static std::vector<VZRectangle<int>> subtract(std::span<VZRectangle<int> const> const rectangles, VZRectangle<int> const& area)
{
    std::vector<VZRectangle<int>> result;
    for (auto const& r : rectangles) {
        auto const hidden = r.getIntersection(area);
        if (hidden.isEmpty()) {
            result.push_back(r);
            continue;
        }
        auto const addPart = [&](int const left, int const top, int const right, int const bottom) {
            if (left < right && top < bottom)
                result.push_back(VZRectangle<int>::leftTopRightBottom(left, top, right, bottom));
        };
        addPart(hidden.getRight(), r.getY(), r.getRight(), r.getBottom());
        addPart(hidden.getX(), hidden.getBottom(), hidden.getRight(), r.getBottom());
        addPart(hidden.getX(), r.getY(), hidden.getRight(), hidden.getY());
        addPart(r.getX(), r.getY(), hidden.getX(), r.getBottom());
    }
    return result;
}

// The middle and the radius of the circle where a radial gradient ends
inline std::pair<VZPoint<float>, float> getGradientCircle(VZGradient const& gradient)
{
#if JUCE_MAJOR_VERSION != 8
    // Gradients from an SVG image. The first point is where they start, but that's almost always the middle as well
    if (gradient.endRadius >= 0.0f)
        return { gradient.point2, gradient.endRadius };
#endif
    return { gradient.point1, gradient.point1.getDistanceFrom(gradient.point2) };
}

// SVG gradients can also have a nonzero start radius at the same centre
inline bool hasStartCircle([[maybe_unused]] VZGradient const& gradient)
{
#if JUCE_MAJOR_VERSION != 8
    return gradient.isRadial && gradient.endRadius >= 0.0f && (gradient.point1.getDistanceFrom(gradient.point2) > 0.001f || gradient.startRadius > 0.0f) && std::abs(gradient.startRadius - gradient.endRadius) > 0.001f;
#else
    return false;
#endif
}

// JUCE can't repeat every gradient, so this adds the colours of all repetitions inside of the area
inline VZGradient getRepeated(VZGradient const& gradient, VZRectangle<float> const& area, bool const isMirrored)
{
    auto const direction = gradient.point2 - gradient.point1;
    auto const lengthSquared = direction.getDotProduct(direction);
    if (lengthSquared <= 0.0f)
        return gradient;

    auto first = 0, last = 1;
    for (auto const& corner : { area.getTopLeft(), area.getTopRight(), area.getBottomLeft(), area.getBottomRight() }) {
        auto const offset = corner - gradient.point1;
        auto const position = std::clamp(gradient.isRadial ? offset.getDistanceFromOrigin() / std::sqrt(lengthSquared) : offset.getDotProduct(direction) / lengthSquared, -500.0f, 500.0f);
        first = std::min(first, static_cast<int>(std::floor(position)));
        last = std::max(last, static_cast<int>(std::ceil(position)));
    }

    VZGradient result;
    result.isRadial = gradient.isRadial;
    result.point1 = gradient.point1 + direction * static_cast<float>(first);
    result.point2 = gradient.point1 + direction * static_cast<float>(last);
    auto const numColours = gradient.getNumColours();
    for (int i = first; i < last; i++) {
        auto const isReversed = isMirrored && i % 2 != 0;
        for (int c = 0; c < numColours; c++) {
            auto const index = isReversed ? numColours - 1 - c : c;
            auto const position = gradient.getColourPosition(index);
            result.addColour((i - first + (isReversed ? 1.0 - position : position)) / (last - first), gradient.getColour(index));
        }
    }
    return result;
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
    ConicalRamp, // the same, between two circles. The extent is from the first to the second centre
    PixelImage, // without smoothing
    Layer, // everything is in pixels
    Shadow, // the texture coordinates are a position in the image

    Custom // a VZShader
};

// The shaders get the same few fields for every type, the unions have a name for each use of them
struct VZPaint {
    VZPaintType type = VZPaintType::Gradient;
    VZTransform transform;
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
    VZColour innerColour;
    union {
        VZColour outerColour {};
        uint32_t ramp;
    };
    union {
        VZColour majorDotColour {};
        uint32_t spread; // what a colour ramp does outside of its area: 0 stays the same, 1 mirrors and 2 repeats
    };
    int image = 0;

    static VZPaint colour(VZColour const c)
    {
        return { .type = VZPaintType::Colour, .innerColour = c };
    }
};

namespace VZImageFlags {
enum {
    GenerateMipmaps = 1 << 0,
    Repeat = 1 << 1,
    RenderTarget = 1 << 2
};
}

inline bool hasUprightScale(VZTransform const& t)
{
    return t.mat01 == 0.0f && t.mat10 == 0.0f && t.mat00 > 0.0f && t.mat11 > 0.0f;
}

// The same as transformedBy(), but faster if it isn't rotated or mirrored
forcedinline VZRectangle<float> transformBounds(VZRectangle<float> const& area, VZTransform const& t)
{
    return hasUprightScale(t) ? VZRectangle<float>(area.getX() * t.mat00 + t.mat02, area.getY() * t.mat11 + t.mat12, area.getWidth() * t.mat00, area.getHeight() * t.mat11) : area.transformedBy(t);
}

struct VZScissor {
    static constexpr float unlimited = 1.0e6f;

    VZTransform transform;
    float extent[2] = { unlimited, unlimited }; // from the centre to the edges, negative if it's empty
    float radius = 0.0f;

    // Cuts off a part without rounding the new corners, in physical pixels
    VZRectangle<int> cut { -1'000'000, -1'000'000, 2'000'000, 2'000'000 };

    // Everything gets drawn once for each of these, also in physical pixels. There is no limit if this is null
    std::shared_ptr<std::vector<VZRectangle<int>> const> parts;

    VZRectangle<float> getBounds() const
    {
        return transformBounds(VZRectangle<float>().expanded(extent[0], extent[1]), transform);
    }
};

struct VZBounds {
    float x1 = 1e30f, y1 = 1e30f, x2 = -1e30f, y2 = -1e30f; // empty

    void include(VZBounds const& other)
    {
        *this = { std::min(x1, other.x1), std::min(y1, other.y1), std::max(x2, other.x2), std::max(y2, other.y2) };
    }

    bool intersects(VZBounds const& other) const
    {
        return x1 < other.x2 && x2 > other.x1 && y1 < other.y2 && y2 > other.y1;
    }
};

// The shaders read all shapes from these:
// - Quads have two: the position of the left, top, right and bottom side, and then the texture coordinates there
// - Lines have one for each part, see VZLineFlags
// - Cells of a path also have two: their position in the same way, and then the first curve, the number of curves, the winding on
//   their left side, and VZCellFlags. Curves have two for their start, control and end point. The fragment shader gets 24 bits for the
//   first curve and 16 for the others: it skips curves after the first 65535 in a cell, and the winding starts over past 32767
// - Lines for custom shaders have four for every 16 parts, see VZWideLineEncoder
struct VZPathPoint {
    float x, y, z, w;
};

// `w` of the points of a line
namespace VZLineFlags {
inline constexpr float Start = 1; // the line starts here
inline constexpr float End = 2; // the line ends at the next point
inline constexpr float Corner = 4; // there are extra points for this corner. The others are almost straight
inline constexpr float Part = 8; // this is one of those, or for a cap: `x` is how many points back the corner is. `y` is which part of it this is, or -1 for the inside
inline constexpr float Hidden = 16; // only for the points before and after it
inline constexpr float PartCount = 32; // the rest is how many parts the corner has
}

namespace VZLineStyle {
enum {
    Mitered = 1 << 0,
    RoundJoint = 1 << 1,
    SquareCap = 1 << 2,
    RoundCap = 1 << 3,
    Separate = 1 << 4 // none of its parts are on top of each other
};
}

namespace VZCellFlags {
inline constexpr float Visible = 1;
inline constexpr float Swapped = 2; // the curves have x and y the other way around
inline constexpr float OnlyLines = 4; // these have one point, for both ends
inline constexpr float Overlaps = 8; // the winding of its curves may change by more than one
}

// A shape in the memory of the GPU, from VZBackend::store(). The shaders move it to where it gets drawn
struct VZGeometry {
    enum class Kind : uint8_t { Quads, Line, Cells, WideLine, Edges };

    Kind kind = Kind::Quads;
    int numParts = 0; // quads, points of a line, cells, or straight parts of a wide line
    int numCurvePoints = 0; // these are before the cells
    int numInnerParts = 0; // the last cells, which don't have curves
    float innerArea = 0.0f; // of those
    uint64_t address = 0;
    VZBounds bounds; // without the width of a line

    int getFirstPoint(int const part) const
    {
        return kind == Kind::Line || kind == Kind::Edges ? part : kind == Kind::WideLine ? part / 4 : numCurvePoints + part * 2;
    }

    int getNumPoints() const
    {
        return getFirstPoint(numParts);
    }
};


// How a frame gets to the screen:
//
// 1. store() copies the points of new shapes to the memory of the GPU. Shapes that are still there from an earlier frame skip this
// 2. draw() adds a call: which points to use, and the uniforms with the transform, paint and clip region. Calls that need the same
//    settings on the GPU go in one batch, also if there's something in between that they don't overlap with
// 3. arrange() leaves out what is hidden, and cuts every shape into chunks of up to 16 parts. What is only partly hidden can stay: the
//    areas from fillOpaque() get drawn first, and then a depth test skips the pixels behind them
// 4. Every batch is one draw, or more if it has a lot of chunks. There are no vertex buffers: the vertex shader finds the chunk, and then
//    reads the points to know where its corners are. It doesn't use instances, because mobile GPUs are slow with a lot of small ones
// 5. Textures for tiles and layers get drawn before the framebuffer that uses them. present() copies what changed to the window
//
// Draws shapes with Metal or OpenGL, and combines them into as few draws as possible.
// Everything in here has to be called from the render thread
class VZBackend {
public:
    virtual ~VZBackend() = default;

    bool wantsEdges() const
    {
        return usesEdges;
    }

    // Gives an id for a new image, this is safe to call from any thread
    int reserveImage()
    {
        return ++lastImage;
    }

    // Only supports ARGB and SingleChannel. The rows of single-channel images need to be padded to 4 bytes
    virtual void createImage(int image, VZPixelFormat format, int width, int height, int flags, void const* data) = 0;
    virtual void updateImage(int image, int x, int y, int width, int height, int bytesPerRow, void const* data) = 0;
    virtual void deleteImage(int image) = 0;

    // Larger ones have to be split up. This is safe to call from any thread
    int getMaxImageSize() const
    {
        return maxImageSize;
    }

    static int getBytesPerRow(VZPixelFormat const format, int const width)
    {
        return format == VZPixelFormat::SingleChannel ? (width + 3) & ~3 : width * 4;
    }

    // The size of the window at the start of a frame, or nothing if present() can choose it
    virtual VZRectangle<int> getWindowBounds() const
    {
        return {};
    }

    // Everything gets drawn to the framebuffer, which stays the same until the next frame. Only the GPU can use it. If this fails,
    // the old one is still there
    virtual bool createFramebuffer(int width, int height) = 0;

    VZRectangle<int> getFramebufferBounds() const
    {
        return framebufferBounds;
    }

    // Puts the framebuffer on the screen, or a plain colour if there isn't one yet. If the window's buffer still has an older
    // frame in it, this only copies what changed since then
    virtual void present(int width, int height, float cornerRadius, VZColour background) = 0;

    virtual void beginFrame(float width, float height, bool clear) = 0;

    // Draws everything, but only inside of these areas, in physical pixels
    virtual void endFrame(std::span<VZRectangle<int> const> areas) = 0;

    // Areas that are far apart stay separate, so that everything in between doesn't have to be updated. They get combined if that
    // adds fewer pixels than maxExtraSize
    static void addArea(std::vector<VZRectangle<int>>& areas, VZRectangle<int> area, int64_t const maxExtraSize)
    {
        constexpr size_t maxAreas = 8;

        auto const getExtraSize = [&area](VZRectangle<int> const& other) {
            auto const getSize = [](VZRectangle<int> const& r) { return static_cast<int64_t>(r.getWidth()) * r.getHeight(); };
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

    // Puts small images next to each other in a larger one
    struct Rows {
        // Returns nothing if there is no space
        std::optional<VZPoint<int>> add(int const itemWidth, int const height, int const maxWidth, int const maxHeight)
        {
            if (next.x + itemWidth > maxWidth) {
                next = { 0, getHeight() };
                rowHeight = 0;
            }
            if (next.y + height > maxHeight)
                return std::nullopt;

            auto const position = next;
            next.x += itemWidth;
            width = std::max(width, next.x);
            rowHeight = std::max(rowHeight, height);
            return position;
        }

        int getHeight() const
        {
            return next.y + rowHeight;
        }

        VZPoint<int> next;
        int rowHeight = 0, width = 0; // of the last row, and of the widest one
    };

    // Everything until endLayer() goes to a separate texture, but only what is inside of this area, in physical pixels
    void beginLayer(VZRectangle<int> const area)
    {
        auto const maxHeight = std::min(8192, maxImageSize);

        // If a texture is full, it goes in a deeper one
        for (auto index = std::max(getCurrentPass(), tilePass) + 1;; index++) {
            if (passes.size() == index)
                passes.push_back({ .image = reserveImage() });

            auto& pass = passes[index];
            auto const position = pass.rows.add(area.getWidth(), area.getHeight(), framebufferBounds.getWidth(), std::max(maxHeight, area.getHeight()));
            if (!position)
                continue;

            layers.push_back({ area, *position - area.getPosition(), calls.size(), index, ++numLayers });
            return;
        }
    }

    // Returns the paint that draws the layer, and its area in the coordinates of the paint. Returns nothing if the layer is empty
    std::optional<std::pair<VZPaint, VZRectangle<float>>> endLayer()
    {
        auto const layer = layers.back();
        layers.pop_back();
        if (layer.isEmpty)
            return std::nullopt;

        return std::pair(getLayerPaint(layer.pass, layer.offset), (layer.area + layer.offset).toFloat());
    }

    // Draws a part of a texture with layers, with this offset from the framebuffer to the texture
    VZPaint getLayerPaint(size_t const pass, VZPoint<int> const offset) const
    {
        return { .type = VZPaintType::Layer, .transform = VZTransform::translation(-offset.toFloat()).scaled(getPixelWidth(), getPixelHeight()), .innerColour = VZColours::white, .image = passes[pass].image };
    }

    // Everything until endLayer() goes to a texture that stays the same until getTileGeneration() changes. Returns nothing if there is no space
    std::optional<VZPoint<int>> beginTile(int const width, int const height)
    {
        auto const position = passes[tilePass].rows.add(width, height, tilePassSize, passes[tilePass].height);
        if (position)
            layers.push_back({ { width, height }, *position, calls.size(), tilePass, ++numLayers });
        else
            areTilesFull = true;
        return position;
    }

    static constexpr size_t tilePass = 1;

    int getTileGeneration() const
    {
        return tileGeneration;
    }

    struct EffectInput {
        int image = 0;
        VZRectangle<float> area { 1.0f, 1.0f }; // in the pixels of the effects
        VZPoint<float> offset; // from there to the texture
    };

    // Fills an area of the current layer. The inputs have to be layers that are finished already, from inside of this one
    void drawEffect(VZEffectDrawing::Pass const& pass, std::array<EffectInput, 2> const& inputs)
    {
        auto& effect = effects.emplace_back(Effect { .secondImage = inputs[1].image });
        for (size_t i = 0; i < 2; i++) {
            auto const area = inputs[i].area.reduced(0.5f);
            effect.values[i] = { area.getX(), area.getY(), area.getRight(), area.getBottom() };
        }
        effect.values[2] = { inputs[0].offset.x, inputs[0].offset.y, inputs[1].offset.x, inputs[1].offset.y };
        effect.values[3].x = static_cast<float>(pass.type);
        effect.numValues = std::ranges::copy(pass.values, effect.values.begin() + 4).out - effect.values.begin();

        VZPaint const paint { .transform = VZTransform::scale(getPixelWidth(), getPixelHeight()), .image = inputs[0].image };
        auto const area = pass.area.toFloat().transformedBy(paint.transform);
        VZGeometry geometry { .numParts = 1, .bounds = { area.getX(), area.getY(), area.getRight(), area.getBottom() } };
        store(geometry, std::array { VZPathPoint { area.getX(), area.getY(), area.getRight(), area.getBottom() }, VZPathPoint {} });
        draw({ .paint = paint, .scissor = {}, .blendMode = VZBlendMode::source, .effect = static_cast<int>(effects.size()) - 1 }, geometry, {});
    }

    // If this is false, a custom shader has no source for this backend or it doesn't compile. Safe to call from any thread
    bool supportsShader(VZShader::Source const& shader) const
    {
        auto const* code = getCode(shader);
        return code && code->works;
    }

    // Everything that was recorded before this changes can have shaders that need their fallback
    int getNumBrokenShaders() const
    {
        return numBrokenShaders;
    }

    // Measures how long the GPU takes for the frames in between, in milliseconds
    virtual void beginTimer() = 0;
    virtual void endTimer() = 0;
    virtual std::optional<double> getTimerResult() = 0;

    // Copies the points to the memory of the GPU, `address` gets filled in. They stay there until a lot of others need the space
    void store(VZGeometry& geometry, std::span<VZPathPoint const> const first, std::span<VZPathPoint const> const second = {})
    {
        if (first.size() + second.size() > static_cast<size_t>(maxPointCapacity / 8)) {
            jassertfalse; // this is much too large to draw
            geometry = {};
            return;
        }

        auto* const target = addPoints(first.size() + second.size(), geometry.address);
        std::ranges::copy(first, target);
        if (!second.empty())
            std::ranges::copy(second, target + first.size());
    }

    // Returns false if it isn't there anymore. Otherwise it stays there for at least this frame
    bool keep(VZGeometry& geometry)
    {
        if (geometry.address < oldestPoint || geometry.address + static_cast<uint64_t>(pointCapacity) <= nextPoint)
            return false;

        numUsedPoints += static_cast<uint64_t>(geometry.getNumPoints());
        // It's about to be overwritten, so give it a new place
        if (geometry.address + static_cast<uint64_t>(pointCapacity / 2) <= nextPoint) {
            auto const* const source = points + getIndex(geometry.address);
            keptPoints.assign(source, source + geometry.getNumPoints());
            store(geometry, keptPoints);
        }
        return true;
    }

    // A shape that covers more than this many points gets its own draw, so the GPU can load its uniforms ahead of time
    static constexpr float singleFillArea = 150.0f * 150.0f;

    // Fills the pixels in this area, without a soft edge at the scissor. These get drawn before everything else, and then the GPU skips what is
    // behind them. If something else already draws exactly the same there, this is optional. Returns false if it's better to use draw()
    bool fillOpaque(VZRectangle<float> const& area, VZColour const colour, VZScissor const& scissor, bool const isOptional = false)
    {
        if (usesEdges)
            return false; // Draw in order with the other rectangles, without a depth buffer

        constexpr int minOptionalPixels = 256; // a smaller one costs more than it saves
        if (isOptional && area.getWidth() * area.getHeight() < minOptionalPixels * getPixelWidth() * getPixelHeight())
            return true;

        auto const getSize = [](VZRectangle<int> const& r) { return static_cast<float>(r.getWidth()) * static_cast<float>(r.getHeight()); };
        updateScissor(scissor);
        auto visible = getPixels(area.getIntersection(unclippedArea)).getIntersection(scissor.cut);
        if (!layers.empty())
            visible = visible.getIntersection(layers.back().area);
        if (area.isEmpty() || visible.isEmpty() || (isOptional && getSize(visible) < minOptionalPixels))
            return true;

        auto& pass = passes[getCurrentPass()];
        auto const isFirst = calls.size() == (layers.empty() ? 0 : layers.back().firstCall);
        if (!isFirst && !isOptional && !scissor.parts && area.getWidth() * area.getHeight() > singleFillArea)
            return false; // hideCovered() already does this for large ones, without a depth buffer
        numOpaque++;
        auto const add = [&](VZRectangle<int> const part) {
            if (part.isEmpty())
                return;
            if (!layers.empty())
                layers.back().isEmpty = false;
            pass.opaqueAreas.push_back({ part + (layers.empty() ? VZPoint<int>() : layers.back().offset), colour, numOpaque, isOptional });
            pass.numOptionalPixels += isOptional ? getSize(part) : 0.0f;
        };
        if (scissor.parts) {
            for (auto const& part : *scissor.parts)
                add(visible.getIntersection(part));
        } else {
            if (isFirst && layers.empty() && visible.contains(framebufferBounds)) {
                pass.opaqueAreas.clear();
                pass.background = colour;
            }
            addCover(visible, static_cast<int>(calls.size()) - (isOptional ? 1 : 0)); // which still has to draw the rest
            add(visible);
        }
        pass.usesDepth = pass.usesDepth || (!isFirst && !isOptional);
        return true;
    }

    struct CustomPaint {
        std::shared_ptr<VZShader::Source const> const& shader;
        VZShader::Parameters parameters;
    };

    struct Style {
        VZPaint const& paint;
        VZScissor const& scissor;
        VZBlendMode blendMode;
        CustomPaint const* custom = nullptr; // only for custom shaders
        bool opaque = false; // if it fully covers every pixel it touches (or only on the inside of a path), so it doesn't need blending
        VZRectangle<float> cover {}; // hides everything that was drawn here before, in the coordinates of the shape. Empty if nothing does
        bool evenOdd = false; // only for cells
        float lineWidth = 0.0f; // after the transform, just like the length
        float lineLength = 0.0f; // only for custom shaders, how many line widths fit in one unit of the path
        float miterLimit = 0.0f;
        int lineStyle = 0; // VZLineStyle
        int effect = -1;
    };

    void draw(Style const& style, VZGeometry const& geometry, VZTransform const& transform)
    {
        if (geometry.numParts == 0 || transform.isSingularity())
            return;

        Batch newBatch { .effect = style.effect, .image = style.paint.image, .blendMode = style.blendMode, .cut = style.scissor.cut, .parts = style.scissor.parts };
        if (!layers.empty()) {
            newBatch.partsOffset = layers.back().offset;
            newBatch.cut = newBatch.cut.getIntersection(layers.back().area) + newBatch.partsOffset;
        }
        if (style.custom)
            newBatch.shader = style.custom->shader;
        auto const& b = geometry.bounds;
        auto const isUpright = hasUprightScale(transform);
        auto area = transformBounds(VZRectangle<float>::leftTopRightBottom(b.x1, b.y1, b.x2, b.y2), transform);
        if (geometry.kind == VZGeometry::Kind::Line || geometry.kind == VZGeometry::Kind::WideLine)
            area = area.expanded(style.lineWidth * 0.5f * std::max(1.5f, style.miterLimit) + getPixelWidth());
        VZBounds const bounds { area.getX(), area.getY(), area.getRight(), area.getBottom() };

        newBatch.isWideLine = geometry.kind == VZGeometry::Kind::WideLine;
        newBatch.isSimple = (style.paint.type == VZPaintType::Colour || style.paint.type == VZPaintType::Layer);
        updateScissor(style.scissor);
        auto const [uniforms, uniformIndex] = addUniforms(newBatch);
        writeUniforms(uniforms, style, transform);
        auto const isUnclipped = unclippedArea.contains(area) || unclippedArea.contains(getPixelCentres(area));
        if (isUnclipped)
            uniforms.scissorRadius = -1.0f; // the shader can skip it

        auto const isLarge = [&](float const size) { return size * std::abs(transform.getDeterminant()) > singleFillArea; };
        auto isSingle = style.effect >= 0
            || (geometry.kind == VZGeometry::Kind::Quads && geometry.numParts <= 2 && isLarge((b.x2 - b.x1) * (b.y2 - b.y1))
                && style.paint.type != VZPaintType::DashedLine); // which is long, but doesn't cover much

        // The inside of a large path doesn't need the shader for its edges. That one has to find the pixels of every cell if it's rotated
        auto rest = geometry;
        auto const isTurned = (transform.mat01 != 0.0f || transform.mat10 != 0.0f) && (transform.mat00 != 0.0f || transform.mat11 != 0.0f);
        if (!isTurned && isLarge(geometry.innerArea)) {
            rest.numParts -= geometry.numInnerParts;
            addCall({ .geometry = rest, .bounds = bounds, .uniforms = uniformIndex, .layer = getCurrentLayer() }, newBatch);
            rest.numCurvePoints += rest.numParts * 2;
            rest.numParts = geometry.numInnerParts;
            isSingle = true;
        }

        if (isSingle) {
            newBatch.singleCall = uniformIndex;
            if (style.opaque) {
                newBatch.blendMode = VZBlendMode::source;
                newBatch.cut = newBatch.cut.getIntersection((style.scissor.getBounds() / getPixelWidth()).toNearestInt() + newBatch.partsOffset); // because that ignores the clip region
            }
            if (style.paint.type == VZPaintType::Colour && (style.opaque || isUnclipped))
                newBatch.solidColour = style.paint.innerColour;
        }

        if (!style.cover.isEmpty() && isUpright && !style.scissor.parts)
            addCover(getPixels(style.cover.transformedBy(transform).getIntersection(unclippedArea)).getIntersection(style.scissor.cut), static_cast<int>(calls.size()));

        auto const type = style.paint.type;
        auto const hasCoordinates = type == VZPaintType::Text || type == VZPaintType::GradientText || type == VZPaintType::Shadow; // of its own
        auto const canSplit = isUpright && isSingle && !hasCoordinates && rest.kind == VZGeometry::Kind::Quads && rest.numParts == 1;
        addCall({ .geometry = rest, .bounds = bounds, .uniforms = uniformIndex, .layer = getCurrentLayer(), .canSplit = canSplit }, newBatch);
    }

protected:
    // The version of a custom shader for this backend
    virtual VZShader::Source::Code const* getCode(VZShader::Source const&) const { return nullptr; }

    void addBrokenShader(VZShader::Source const& shader, std::string const& error)
    {
        writeToLog("Vezel: shader \"" + shader.name + "\" doesn't work, so it uses its fallback: " + error);
        getCode(shader)->works = false;
        numBrokenShaders++;
    }

    // What the shaders need to know about a call. This has the std140 layout that OpenGL requires. A custom shader has 8 values, of
    // which 4 are in the space after the transforms
    struct Uniforms {
        float scissorTransform[6], values4[2]; // from the view to the scissor
        float paintTransform[6], values6[2]; // from the view to the paint
        VZColour colours[4];
        float scissorExtent[2], scissorRadius;
        int type;
        float extent[2], strokeMultiplier, lineLength;
        float values0[4]; // the built-in shaders use two of these for the radius and feather
        float transform[6], layerOffset[2]; // from the coordinates of the shape to the view
    };
    static_assert(sizeof(Uniforms) == 160);

    static std::array<float, 4> getPremultiplied(VZColour const c)
    {
        auto const alpha = c.getFloatAlpha();
        return { c.getFloatRed() * alpha, c.getFloatGreen() * alpha, c.getFloatBlue() * alpha, alpha };
    }

    // One or more calls that can be drawn at once
    struct Batch {
        int singleCall = -1; // set if this is a single big fill
        int effect = -1; // in the list of effects, those are always a single fill
        std::shared_ptr<VZShader::Source const> shader; // if it's a custom one
        bool hasPaths = false; // if it draws cells
        bool isWideLine = false;
        bool isSimple = false; // if it only has colours, layers and tiles
        std::optional<VZColour> solidColour; // set if that is the colour of every pixel
        int image = 0;
        VZBlendMode blendMode = VZBlendMode::sourceOver;
        VZRectangle<int> cut;
        std::shared_ptr<std::vector<VZRectangle<int>> const> parts;
        VZPoint<int> partsOffset;
        int uniformBlock = 0; // only for OpenGL
        int firstChunk = 0, numChunks = 0;
        int chunkSize = 0; // the number of parts that every chunk has space for

        // In the list of calls
        int firstCall = 0, lastCall = 0;
        int numCalls = 0, numParts = 0;
        VZBounds bounds;

        // Calls without an image can be in a batch with any image
        bool matches(Batch const& other) const
        {
            return singleCall < 0 && other.singleCall < 0 && shader == other.shader && isWideLine == other.isWideLine
                && uniformBlock == other.uniformBlock && blendMode == other.blendMode && cut == other.cut
                && parts == other.parts && partsOffset == other.partsOffset
                && (image == other.image || image == 0 || other.image == 0);
        }
    };

    struct OpaqueArea {
        VZRectangle<int> pixels;
        VZColour colour;
        int order; // starts at 1
        bool isOptional;
    };

    // The layers in a pass share a texture, and are inside of layers from earlier passes. The first pass draws to the framebuffer
    struct Pass {
        std::vector<Batch> batches;
        std::vector<OpaqueArea> opaqueAreas;
        uint64_t opaqueAddress = 0;
        int numOpaque = 0;
        float numOptionalPixels = 0.0f;
        bool usesDepth = false; // for the areas that have something behind them
        std::optional<VZColour> background; // it starts with this colour everywhere
        int image = 0;
        int width = 0, height = 0;
        Rows rows; // of the layers in it
        int numUnusedFrames = 0;

        bool isEmpty() const
        {
            return batches.empty() && opaqueAreas.empty();
        }
    };

    struct Effect {
        int secondImage = 0;
        std::array<VZEffectDrawing::vec4, VZEffectDrawing::maxValues> values;
        ptrdiff_t numValues = 0;
    };

    // One draw call has the vertices of this many chunks, with space for 16 parts each. The last 16-bit index would be 0xFFFF, which Metal skips
    static constexpr int maxChunkSize = 16, chunksPerDraw = 1023;

    // The triangles of all those chunks, first with 1 part and then with 2, 4, 8 and 16. Every part has four corners: the left and right one
    // at the start, and then those at the end. Lines with custom shaders come last, where the end of a part is also the start of the next one
    static std::vector<uint16_t> getIndices()
    {
        std::vector<uint16_t> indices;
        auto const addChunks = [&](int const size, int const cornersPerPart) {
            for (int chunk = 0; chunk < chunksPerDraw; chunk++)
                for (int part = 0; part < size; part++)
                    for (auto const corner : { 0, 1, 2, 2, 1, 3 })
                        indices.push_back(static_cast<uint16_t>(chunk * maxChunkSize * 4 + part * cornersPerPart + corner));
        };
        for (int size = 1; size <= maxChunkSize; size *= 2)
            addChunks(size, 4);
        addChunks(maxChunkSize, 2);
        return indices;
    }

    static size_t getFirstIndex(Batch const& batch)
    {
        return static_cast<size_t>(((batch.isWideLine ? maxChunkSize * 2 : batch.chunkSize) - 1) * chunksPerDraw * 6);
    }

    // When the buffer grows, each contiguous range in the old one must still fit without wrapping in the new one
    void limitPointCapacity(int const limit)
    {
        maxPointCapacity = static_cast<int>(std::bit_floor(static_cast<unsigned>(std::min(maxPointCapacity, limit))));
    }

    // Has to call movePoints() with new memory for this many points
    virtual void resizePoints(int capacity) = 0;

    // Returns the uniforms to write to and the index of the call, and fills in where they are
    virtual std::pair<Uniforms&, int> addUniforms(Batch& batch) = 0;

    virtual void setScissor(VZRectangle<int> area) = 0;
    virtual void prepareToDraw(Batch const& batch) = 0;
    virtual void draw(Batch const& batch) = 0;

    // Draws opaque areas, with two points for each. Only this writes to the depth buffer
    virtual void drawOpaque(int firstPoint, int numAreas) = 0;

    bool isEmpty() const
    {
        return calls.empty() && numOpaque == 0;
    }

    // Calls the function for every pass that isn't empty, except for the first one, and whether to clear its texture. Starts with the
    // tiles and the deepest layers, because the others use them
    void drawLayers(auto const& drawPass)
    {
        if (!passes[tilePass].isEmpty())
            drawPass(passes[tilePass], std::exchange(clearTiles, false));

        for (auto i = passes.size() - 1; i > tilePass; i--) {
            auto& pass = passes[i];
            if (pass.isEmpty())
                continue;

            // Effects can need more than what's on the screen
            auto const width = pass.rows.width > framebufferBounds.getWidth() ? (pass.rows.width + 255) & ~255 : framebufferBounds.getWidth();
            auto const height = pass.rows.getHeight();
            if (pass.width != width || pass.height < height) {
                deleteImage(pass.image);
                pass.width = width;
                pass.height = (height + 255) & ~255;
                createImage(pass.image, VZPixelFormat::ARGB, pass.width, pass.height, VZImageFlags::RenderTarget, nullptr);
            }
            drawPass(pass, true);
        }
    }

    float getPixelWidth() const
    {
        return viewSize[0] / static_cast<float>(framebufferBounds.getWidth());
    }

    float getPixelHeight() const
    {
        return viewSize[1] / static_cast<float>(framebufferBounds.getHeight());
    }

    // Moves everything that is still there to another piece of memory
    void movePoints(VZPathPoint* const target, int const capacity)
    {
        jassert(std::has_single_bit(static_cast<unsigned>(capacity)) && (capacity > pointCapacity || oldestPoint == nextPoint));
        if (nextPoint > oldestPoint + static_cast<uint64_t>(pointCapacity))
            oldestPoint = nextPoint - static_cast<uint64_t>(pointCapacity);

        for (auto i = oldestPoint; i < nextPoint;) {
            auto const index = getIndex(i);
            auto const n = std::min(static_cast<uint64_t>(pointCapacity - index), nextPoint - i);
            std::copy_n(points + index, n, target + getIndex(i, capacity));
            i += n;
        }
        points = target;
        pointCapacity = capacity;
        uploadedPoint = oldestPoint;
    }

    // Uses less memory again if no frame needed much of it for a while. All shapes have to be stored again after that
    void shrinkPoints()
    {
        mostUsedPoints = std::max(mostUsedPoints, numUsedPoints + nextPoint - firstPointOfFrame);
        numUsedPoints = 0;
        if (++numFramesOfPoints < 600)
            return;

        // A frame can use 1/8 of it, so this leaves space for twice as much
        auto const capacity = std::max(std::bit_ceil(mostUsedPoints * 16), static_cast<uint64_t>(minPointCapacity));
        mostUsedPoints = 0;
        numFramesOfPoints = 0;
        if (capacity <= static_cast<uint64_t>(pointCapacity / 4)) {
            oldestPoint = nextPoint;
            resizePoints(static_cast<int>(capacity));
        }
    }

    // Calls the function with the first index and the number of points, for everything that was added since the last time
    void uploadPoints(auto const& upload)
    {
        while (uploadedPoint < nextPoint) {
            auto const index = getIndex(uploadedPoint);
            auto const n = static_cast<int>(std::min(static_cast<uint64_t>(pointCapacity - index), nextPoint - uploadedPoint));
            upload(index, n);
            uploadedPoint += static_cast<uint64_t>(n);
        }
    }

    // Visit visible shapes in draw order, resolving their locations after any buffer moves.
    void forEachGeometry(Batch const& batch, auto const& visit) const
    {
        for (int i = batch.firstCall; i >= 0;) {
            auto const& call = calls[static_cast<size_t>(i)];
            if (call.geometry.numParts > 0)
                visit(call.geometry, call.uniforms, getIndex(call.geometry.address));
            i = call.next;
        }
    }

    // Makes the chunks of every batch. Those are also points: the call, the first part, the kind with the number of parts, and the first curve
    void arrange(std::span<VZRectangle<int> const> const areas)
    {
        hideCovered();
        if (usesEdges)
            return; // The software backend reads the geometry directly

        for (auto& pass : passes)
            if (!pass.opaqueAreas.empty())
                arrangeOpaque(pass, areas);

        size_t maxChunks = 0;
        for (auto& pass : passes) {
            for (auto& batch : pass.batches) {
                // Every chunk draws the same number of vertices, so large ones waste a lot of them on small shapes
                auto const numParts = batch.singleCall >= 0 ? calls[static_cast<size_t>(batch.firstCall)].geometry.numParts : batch.numParts; // hideCovered() can cut it into more
                batch.chunkSize = batch.isWideLine ? maxChunkSize : std::min(std::bit_ceil(static_cast<unsigned>((numParts + batch.numCalls - 1) / batch.numCalls)), 16u); // those have points for every 16 parts
                // Every call needs one chunk. Each extra chunk takes another full chunk's worth of parts
                maxChunks += static_cast<size_t>(batch.numCalls + (numParts - batch.numCalls) / batch.chunkSize);
            }
        }
        if (maxChunks == 0)
            return;
        if (maxChunks > static_cast<size_t>(maxPointCapacity)) {
            jassertfalse; // even the chunks alone wouldn't fit
            return;
        }

        uint64_t address = 0;
        auto* chunk = addPoints(maxChunks, address);
        auto index = getIndex(address);
        for (auto& pass : passes) {
            for (auto& batch : pass.batches) {
                batch.firstChunk = index;
                forEachGeometry(batch, [&](VZGeometry const& geometry, int uniforms, int firstPoint) {
                    for (int part = 0; part < geometry.numParts; part += batch.chunkSize, index++) {
                        auto const size = std::min(geometry.numParts - part, batch.chunkSize);
                        *chunk++ = { static_cast<float>(uniforms), static_cast<float>(firstPoint + geometry.getFirstPoint(part)), static_cast<float>(static_cast<int>(geometry.kind) + size * 4), static_cast<float>(firstPoint) };
                    }
                });
                batch.numChunks = index - batch.firstChunk;
            }
        }
        jassert(index - getIndex(address) <= static_cast<int>(maxChunks));
        nextPoint = address + static_cast<uint64_t>(index - getIndex(address));
    }

    void drawBatches(Pass const& pass, VZRectangle<int> const visibleArea)
    {
        VZRectangle<int> current;
        if (pass.numOpaque > 0 && !visibleArea.isEmpty()) {
            constexpr int maxAreas = chunksPerDraw * maxChunkSize;
            // Adding the chunks can grow the buffer and move the points of the opaque areas
            auto const firstPoint = getIndex(pass.opaqueAddress);
            setScissor(current = visibleArea);
            for (int i = 0; i < pass.numOpaque; i += maxAreas)
                drawOpaque(firstPoint + i * 2, std::min(pass.numOpaque - i, maxAreas));
        }
        for (auto const& batch : pass.batches) {
            auto const area = visibleArea.getIntersection(batch.cut);
            if (area.isEmpty() || (!usesEdges && batch.numChunks == 0))
                continue;

            prepareToDraw(batch);
            auto const drawInside = [&](VZRectangle<int> const part) {
                if (part.isEmpty())
                    return;

                if (current != part) {
                    setScissor(part);
                    current = part;
                }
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
        // A larger texture for the tiles or an empty one, but not all the time if there are too many
        auto& tiles = passes[tilePass];
        auto const now = std::chrono::steady_clock::now();
        framesUntilTilesReset = now - lastTilesReset > std::chrono::seconds(1) ? 0 : std::max(framesUntilTilesReset - 1, 0);
        if (std::exchange(areTilesFull, false) && framesUntilTilesReset == 0) {
            if (tiles.height < tilePassSize) {
                deleteImage(tiles.image);
                tiles = { .image = reserveImage(), .width = tilePassSize, .height = std::max(tiles.height * 2, tilePassSize / 4) };
                createImage(tiles.image, VZPixelFormat::ARGB, tiles.width, tiles.height, VZImageFlags::RenderTarget, nullptr);
            }
            tiles.rows = {};
            clearTiles = true;
            tileGeneration++;
            framesUntilTilesReset = tiles.height < tilePassSize ? 0 : 60;
            lastTilesReset = now;
        }

        for (size_t i = 0; i < passes.size(); i++) {
            if (i == tilePass)
                continue;

            auto& pass = passes[i];
            // Keeps the textures of layers for a while, because not every frame has to draw them
            if (!pass.isEmpty()) {
                pass.numUnusedFrames = 0;
            } else if (pass.width > 0 && ++pass.numUnusedFrames == 120) {
                deleteImage(pass.image);
                pass.width = pass.height = 0;
            }
            pass.rows = {};
        }
        for (auto& pass : passes) {
            pass.batches.clear();
            pass.opaqueAreas.clear();
            pass.numOpaque = 0;
            pass.numOptionalPixels = 0.0f;
            pass.usesDepth = false;
            pass.background.reset();
        }
        numOpaque = 0;
        calls.clear();
        effects.clear();
        covers.clear();
        lastScissor.radius = std::numeric_limits<float>::quiet_NaN(); // the pixels can have another size in the next frame
        numLayers = 0;
        shrinkPoints();
        firstPointOfFrame = nextPoint;
    }

    // Has to be called for everything that changes in the framebuffer
    void addDamage(std::span<VZRectangle<int> const> const areas)
    {
        for (auto const& area : areas)
            addArea(damage.front(), area, 0);
    }

    // Returns what is out of date in the buffer that we're about to present. Its age is the number of presents since it was last on
    // the screen, or 0 if we don't know what is in it
    std::vector<VZRectangle<int>> takeDamage(int64_t const age, int64_t const maxExtraSize)
    {
        std::vector<VZRectangle<int>> areas;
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

    VZRectangle<int> framebufferBounds; // empty if there is none
    float viewSize[2] {}; // of the framebuffer, in logical pixels
    bool usesEdges = false;
    int maxImageSize = 8192; // every GPU with Metal can do this, OpenGL tells us its own limit
    std::vector<Pass> passes { 2 }; // the second one has the tiles
    std::vector<Effect> effects;
    static constexpr int tilePassSize = 2048;
    bool areTilesFull = false, clearTiles = false;
    int tileGeneration = 0, framesUntilTilesReset = 0;
    std::chrono::steady_clock::time_point lastTilesReset;
    int maxPointCapacity = 1 << 24; // the shaders can't count further with floats, or with the 24 bits that a cell has for it
    static constexpr int minPointCapacity = 1 << 16;
    int pointCapacity = 0;

private:
    // Batches with more calls than this stay where they are, to limit the number of overlap checks
    static constexpr int maxCallsToCheck = 64;

    struct Call {
        VZGeometry geometry;
        VZBounds bounds;
        int uniforms;
        int layer; // from getCurrentLayer()
        bool canSplit = false; // if it's a rectangle that stays the same after cutting it into pieces
        int next = -1; // in the same batch
    };

    // Hides all earlier calls in the same layer
    struct Cover {
        VZRectangle<float> area; // on whole pixels
        int layer;
        int call;
    };

    struct Layer {
        VZRectangle<int> area;
        VZPoint<int> offset; // from the framebuffer to the texture
        size_t firstCall;
        size_t pass;
        int id;
        bool isEmpty = true; // not about the layers inside of it
    };

    static int getIndex(uint64_t const address, int const capacity)
    {
        return static_cast<int>(address & static_cast<uint64_t>(capacity - 1));
    }

    int getIndex(uint64_t const address) const
    {
        return getIndex(address, pointCapacity);
    }

    // Returns where to write them, that's valid until the next call
    VZPathPoint* addPoints(size_t const n, uint64_t& address)
    {
        // The new ones overwrite the oldest ones. Until the GPU is done with this frame and the two before it, they can't reach
        // anything that keep() returned
        for (;;) {
            address = nextPoint;
            if (pointCapacity > 0) {
                if (auto const end = static_cast<size_t>(getIndex(address)) + n; end > static_cast<size_t>(pointCapacity))
                    address += static_cast<uint64_t>(pointCapacity - getIndex(address));
                if (address + n - firstPointOfFrame <= static_cast<uint64_t>(pointCapacity / 8) || pointCapacity == maxPointCapacity)
                    break;
            }
            resizePoints(std::min(std::max(pointCapacity * 2, minPointCapacity), maxPointCapacity));
        }
        nextPoint = address + n;
        return points + getIndex(address);
    }

    size_t getCurrentPass() const
    {
        return layers.empty() ? 0 : layers.back().pass;
    }

    int getCurrentLayer() const
    {
        return layers.empty() ? 0 : layers.back().id;
    }

    // The middle of every pixel that a shape draws to is in here
    VZRectangle<float> getPixelCentres(VZRectangle<float> const& area) const
    {
        auto const w = getPixelWidth(), h = getPixelHeight();
        return VZRectangle<float>::leftTopRightBottom((std::ceil(area.getX() / w - 0.5f) + 0.5f) * w, (std::ceil(area.getY() / h - 0.5f) + 0.5f) * h, (std::floor(area.getRight() / w - 0.5f) + 0.5f) * w, (std::floor(area.getBottom() / h - 0.5f) + 0.5f) * h);
    }

    // Upright transforms don't need the determinant
    static VZTransform getInverse(VZTransform const& t)
    {
        if (t.mat01 != 0.0f || t.mat10 != 0.0f || t.mat00 == 0.0f || t.mat11 == 0.0f)
            return t.inverted();
        VZTransform result;
        result.mat00 = 1.0f / t.mat00;
        result.mat11 = 1.0f / t.mat11;
        result.mat02 = -t.mat02 * result.mat00;
        result.mat12 = -t.mat12 * result.mat11;
        return result;
    }

    // Most calls have the same scissor as the one before
    void updateScissor(VZScissor const& scissor)
    {
        auto const hasChanged = [&](auto const& last, auto const& next) { return std::memcmp(&last, &next, sizeof(next)) != 0; };
        if (!hasChanged(lastScissor.transform, scissor.transform) && !hasChanged(lastScissor.extent, scissor.extent) && lastScissor.radius == scissor.radius)
            return;

        auto const& t = lastScissor.transform = scissor.transform;
        std::ranges::copy(scissor.extent, lastScissor.extent);
        lastScissor.radius = scissor.radius;
        toLastScissor = getInverse(t);

        // The scissor leaves a pixel as it is if its middle is in here. Empty if that isn't an upright rectangle
        unclippedArea = {};
        if (t.mat01 == 0.0f && t.mat10 == 0.0f) {
            // Only the middle of a round corner is far enough from the edge. That is half a pixel, with space for rounding errors
            auto const inset = scissor.radius * 0.3f;
            auto const x = std::max(0.0f, (scissor.extent[0] - inset) * std::abs(t.mat00) - getPixelWidth() * 0.49f), y = std::max(0.0f, (scissor.extent[1] - inset) * std::abs(t.mat11) - getPixelHeight() * 0.49f);
            unclippedArea = { t.mat02 - x, t.mat12 - y, x * 2.0f, y * 2.0f };
        }
    }

    // The pixels that have their middle in this area
    VZRectangle<int> getPixels(VZRectangle<float> const& area) const
    {
        auto const w = getPixelWidth(), h = getPixelHeight();
        return VZRectangle<float>(area.getX() / w, area.getY() / h, area.getWidth() / w, area.getHeight() / h).expanded(0.5f).getLargestIntegerWithin();
    }

    // Hides every call before this one
    void addCover(VZRectangle<int> const& pixels, int const call)
    {
        constexpr size_t maxCovers = 16; // more than this isn't worth the time
        auto const w = getPixelWidth(), h = getPixelHeight();
        auto const visible = pixels.toFloat();
        auto const cover = VZRectangle<float>(visible.getX() * w, visible.getY() * h, visible.getWidth() * w, visible.getHeight() * h);
        if (cover.getWidth() * cover.getHeight() < singleFillArea)
            return;

        if (covers.size() == maxCovers)
            covers.erase(std::ranges::min_element(covers, {}, [](Cover const& c) { return c.area.getWidth() * c.area.getHeight(); }));
        covers.push_back({ cover, getCurrentLayer(), call });
    }

    // Leaves out everything that is behind an opaque shape. Large rectangles only lose the part that you can't see
    void hideCovered()
    {
        if (covers.empty())
            return;

        for (int i = 0; i < covers.back().call; i++) {
            auto& call = calls[static_cast<size_t>(i)];
            auto const& [x1, y1, x2, y2] = call.bounds;
            auto const area = VZRectangle<float>::leftTopRightBottom(x1, y1, x2, y2);
            auto const hides = [&](Cover const& cover) { return cover.call > i && cover.layer == call.layer; };
            if (std::ranges::any_of(covers, [&](Cover const& cover) { return hides(cover) && cover.area.contains(area); })) {
                call.geometry.numParts = 0;
                continue;
            }
            if (!call.canSplit)
                continue;

            visibleParts.assign(1, call.bounds);
            auto isSplit = false;
            for (auto const& cover : covers)
                if (hides(cover) && cutOut(cover.area))
                    isSplit = true;
            if (!isSplit)
                continue;

            auto& geometry = call.geometry;
            auto const before = geometry.bounds; // the same area before the transform
            auto const scaleX = (before.x2 - before.x1) / area.getWidth(), scaleY = (before.y2 - before.y1) / area.getHeight();
            splitQuads.clear();
            for (auto const& r : visibleParts) {
                splitQuads.push_back({ before.x1 + (r.x1 - x1) * scaleX, before.y1 + (r.y1 - y1) * scaleY, before.x1 + (r.x2 - x1) * scaleX, before.y1 + (r.y2 - y1) * scaleY });
                splitQuads.push_back({ 0.5f, 1.0f, 0.5f, 1.0f });
            }
            geometry.numParts = static_cast<int>(visibleParts.size());
            store(geometry, splitQuads);
        }
    }

    // Only keeps the visible parts outside of this area, returns false if that is all of them. RectangleList<float> can get stuck here because
    // of rounding errors, before JUCE 9.0.5
    bool cutOut(VZRectangle<float> const& area)
    {
        auto const left = area.getX(), right = area.getRight();
        remainingParts.clear();
        auto isCut = false;
        for (auto const& part : visibleParts) {
            if (!part.intersects({ left, area.getY(), right, area.getBottom() })) {
                remainingParts.push_back(part);
                continue;
            }

            isCut = true;
            auto const [x1, y1, x2, y2] = part;
            auto const top = std::max(y1, area.getY()), bottom = std::min(y2, area.getBottom());
            if (y1 < top)
                remainingParts.push_back({ x1, y1, x2, top });
            if (x1 < left)
                remainingParts.push_back({ x1, top, left, bottom });
            if (right < x2)
                remainingParts.push_back({ right, top, x2, bottom });
            if (bottom < y2)
                remainingParts.push_back({ x1, bottom, x2, y2 });
        }
        visibleParts.swap(remainingParts);
        return isCut;
    }

    // Writes the points of the opaque areas. The optional ones have to cover enough pixels, otherwise a depth buffer costs more than it saves
    void arrangeOpaque(Pass& pass, std::span<VZRectangle<int> const> const areas)
    {
        auto numPixels = 0.0f;
        if (&pass != &passes.front())
            numPixels = static_cast<float>(framebufferBounds.getWidth()) * static_cast<float>(pass.rows.getHeight());
        else
            for (auto const& area : areas)
                numPixels += static_cast<float>(area.getWidth()) * static_cast<float>(area.getHeight());

        // Most GPUs have to clear all of it, also for a small repaint
        auto const size = &pass == &passes.front() ? framebufferBounds : VZRectangle<int>(framebufferBounds.getWidth(), pass.rows.getHeight());
        pass.usesDepth = pass.usesDepth || pass.numOptionalPixels > std::max(numPixels * 0.125f, static_cast<float>(size.getWidth()) * static_cast<float>(size.getHeight()) * 0.03f);
        if (areas.size() != 1 || areas.front() != framebufferBounds)
            pass.background.reset();
        // A full repaint already clears to the first colour. Skip it without moving the other rectangles
        auto const opaque = std::span(pass.opaqueAreas).subspan(pass.background ? 1 : 0);
        if (opaque.size() > static_cast<size_t>(maxPointCapacity / 2)) {
            jassertfalse; // two points per area have to fit in one contiguous range
            return;
        }

        auto* point = addPoints(opaque.size() * 2, pass.opaqueAddress);
        auto const write = [&](OpaqueArea const& area) {
            auto const pixels = area.pixels.toFloat();
            *point++ = { pixels.getX(), pixels.getY(), pixels.getRight(), pixels.getBottom() };
            *point++ = { static_cast<float>(area.colour.getARGB() & 0xFFFFFF), static_cast<float>(area.order), 0.0f, 0.0f };
            pass.numOpaque++;
        };
        if (pass.usesDepth) {
            // The ones in front first, so they hide the others
            for (auto it = opaque.rbegin(); it != opaque.rend(); ++it)
                write(*it);
        } else {
            for (auto const& area : opaque)
                if (!area.isOptional)
                    write(area);
        }
    }

    void addCall(Call const& call, Batch const& newBatch)
    {
        auto const index = static_cast<int>(calls.size());
        auto& batches = passes[getCurrentPass()].batches;

        // Large batches never get checked for overlaps
        auto* batch = !batches.empty() && batches.back().matches(newBatch) ? &batches.back() : nullptr;
        if (!batch || batch->numCalls <= maxCallsToCheck)
            batch = findBatch(batches, newBatch, call.bounds);

        if (batch) {
            calls[batch->lastCall].next = index;
        } else {
            batch = &batches.emplace_back(newBatch);
            batch->firstCall = index;
        }

        if (newBatch.image != 0)
            batch->image = newBatch.image;
        batch->isSimple = batch->isSimple && newBatch.isSimple;
        batch->hasPaths = batch->hasPaths || call.geometry.kind == VZGeometry::Kind::Cells;
        batch->lastCall = index;
        batch->numCalls++;
        batch->numParts += call.geometry.numParts;
        batch->bounds.include(call.bounds);
        calls.push_back(call);
        if (!layers.empty())
            layers.back().isEmpty = false;
    }

    void writeUniforms(Uniforms& uniforms, Style const& style, VZTransform const& transform)
    {
        auto const& paint = style.paint;
        auto const& scissor = style.scissor;
        auto const fringe = getPixelWidth();

        uniforms = {};
        auto type = paint.type;
        std::memcpy(uniforms.extent, paint.extent, sizeof(paint.extent));
        uniforms.strokeMultiplier = VEZEL_ACCURATE_EDGES && style.lineWidth <= 0.0f ? 0.0f : (std::max(style.lineWidth, fringe) + fringe) * 0.5f / fringe; // the slope of the antialiasing
        uniforms.lineLength = style.evenOdd ? 1.0f : style.lineLength;
        uniforms.scissorRadius = scissor.radius;
        std::memcpy(uniforms.scissorExtent, scissor.extent, sizeof(scissor.extent));

        if (style.custom) {
            auto const& [colours, values] = style.custom->parameters;
            std::ranges::copy(colours, uniforms.colours);
            std::memcpy(uniforms.values0, values.data(), sizeof(uniforms.values0));
            std::memcpy(uniforms.values4, values.data() + 4, sizeof(uniforms.values4));
            std::memcpy(uniforms.values6, values.data() + 6, sizeof(uniforms.values6));
        } else {
            uniforms.colours[0] = paint.innerColour;
            uniforms.colours[1] = paint.outerColour;
            uniforms.colours[2] = paint.majorDotColour;
            uniforms.values0[0] = paint.radius;
            uniforms.values0[1] = paint.feather;
            uniforms.values0[2] = style.miterLimit;
            uniforms.values0[3] = static_cast<float>(style.lineStyle);
            if (paint.type >= VZPaintType::GradientText) {
                type = VZPaintType::Image;
                uniforms.colours[3] = VZColour(static_cast<uint32_t>(paint.type));
            }
        }

        uniforms.type = static_cast<int>(type) | numOpaque << 8; // the opaque areas until now are behind this

        std::memcpy(uniforms.scissorTransform, &toLastScissor, sizeof(toLastScissor));
        if (paint.type != VZPaintType::Colour && paint.type != VZPaintType::Text) {
            auto const toPaint = getInverse(paint.transform);
            std::memcpy(uniforms.paintTransform, &toPaint, sizeof(toPaint));
        }
        std::memcpy(uniforms.transform, &transform, sizeof(transform));
        if (!layers.empty()) {
            uniforms.layerOffset[0] = static_cast<float>(layers.back().offset.x) * getPixelWidth();
            uniforms.layerOffset[1] = static_cast<float>(layers.back().offset.y) * getPixelHeight();
        }
    }

    // Finds the first batch that can draw this as well, if nothing after it overlaps. That way, knobs next to each other all use the same few
    Batch* findBatch(std::vector<Batch>& batches, Batch const& newBatch, VZBounds const& bounds)
    {
        constexpr ptrdiff_t maxDistance = 4;
        auto const matches = [&](Batch const& batch) { return batch.matches(newBatch); };
        auto const earliest = std::find_if(batches.end() - std::min(std::ssize(batches), maxDistance), batches.end(), matches);
        Batch* result = nullptr;
        for (auto batch = batches.end(); batch != earliest;) {
            // The calls in a batch can overlap, because they get drawn in order
            if (matches(*--batch))
                result = &*batch;

            if (batch == earliest || batch->numCalls > maxCallsToCheck)
                break;

            // If something overlaps, this has to be drawn after it
            if (batch->bounds.intersects(bounds))
                for (int c = batch->firstCall; c >= 0; c = calls[c].next)
                    if (calls[c].bounds.intersects(bounds))
                        return result;
        }
        return result;
    }

    std::atomic<int> numBrokenShaders = 0;
    std::vector<Layer> layers; // the ones that we're in now
    std::vector<Call> calls;
    std::vector<Cover> covers; // in the order of their calls
    std::vector<VZBounds> visibleParts, remainingParts; // of a rectangle
    std::vector<VZPathPoint> splitQuads;
    int numLayers = 0, numOpaque = 0; // in this frame
    VZScissor lastScissor { .radius = std::numeric_limits<float>::quiet_NaN() }; // of the last call, without its cut and parts
    VZTransform toLastScissor;
    VZRectangle<float> unclippedArea;

    // The GPU can still be reading the points of earlier frames while we write new ones, so those can't end up in the same place. Nothing
    // has to wait for that, because there's always enough distance between them:
    // - One frame adds at most 1/8 of the capacity, otherwise the buffer grows (until maxPointCapacity). shrinkPoints() starts with new memory
    // - keep() copies a shape that is still in use to the front once it's half of the capacity behind, long before it gets overwritten
    VZPathPoint* points = nullptr; // a ring buffer, the addresses keep counting
    uint64_t nextPoint = 1, oldestPoint = 1, uploadedPoint = 1, firstPointOfFrame = 1;
    uint64_t numUsedPoints = 0, mostUsedPoints = 0; // by shapes from earlier frames in this one, and by any of the last frames
    int numFramesOfPoints = 0;
    std::vector<VZPathPoint> keptPoints;

    std::atomic<int> lastImage = 0;

    std::array<std::vector<VZRectangle<int>>, 8> damage; // what changed before each of the last presents, the next one is first
};
