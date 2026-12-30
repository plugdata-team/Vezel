/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on NanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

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
        uint32_t ramp;
    };
    juce::Colour majorDotColour;
    int image = 0;

    static VZPaint colour(juce::Colour const c)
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

    juce::Rectangle<float> getBounds() const
    {
        return juce::Rectangle<float>().expanded(extent[0], extent[1]).transformedBy(transform);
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
//   their left side, and VZCellFlags. Curves have two for their start, control and end point
// - Lines for custom shaders have four for every 16 parts, see VZWideLineEncoder
struct VZPoint {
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
inline constexpr float Overlaps = 8; // the winding of its curves changes by more than one
}

// A shape in the memory of the GPU, from VZBackend::store(). The shaders move it to where it gets drawn
struct VZGeometry {
    enum class Kind : uint8_t { Quads, Line, Cells, WideLine };

    Kind kind = Kind::Quads;
    int numParts = 0; // quads, points of a line, cells, or straight parts of a wide line
    int numCurvePoints = 0; // these are before the cells
    int numInnerParts = 0; // the last cells, which don't have curves
    float innerArea = 0.0f; // of those
    uint64_t address = 0;
    VZBounds bounds; // without the width of a line

    int getFirstPoint(int const part) const
    {
        return kind == Kind::Line ? part : kind == Kind::WideLine ? part / 4 : numCurvePoints + part * 2;
    }

    int getNumPoints() const
    {
        return getFirstPoint(numParts);
    }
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

// How a frame gets to the screen:
//
// 1. store() copies the points of new shapes to the memory of the GPU. Shapes that are still there from an earlier frame skip this
// 2. draw() adds a call: which points to use, and the uniforms with the transform, paint and clip region. Calls that need the same
//    settings on the GPU go in one batch, also if there's something in between that they don't overlap with
// 3. arrange() cuts every shape into chunks of up to 16 parts
// 4. Every batch is one instanced draw, with a chunk per instance. There are no vertex buffers: the vertex shader finds the chunk, and
//    then reads the points to know where its corners are
// 5. Textures for layers get drawn before the framebuffer that uses them. present() copies what changed to the window
//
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
    int reserveImage()
    {
        return ++lastImage;
    }

    // Only supports ARGB and SingleChannel. The rows of single-channel images need to be padded to 4 bytes
    virtual void createImage(int image, juce::Image::PixelFormat format, int width, int height, int flags, void const* data) = 0;
    virtual void updateImage(int image, int x, int y, int width, int height, int bytesPerRow, void const* data) = 0;
    virtual void deleteImage(int image) = 0;

    // Larger ones have to be split up. This is safe to call from any thread
    int getMaxImageSize() const
    {
        return maxImageSize;
    }

    static int getBytesPerRow(juce::Image::PixelFormat const format, int const width)
    {
        return format == juce::Image::SingleChannel ? (width + 3) & ~3 : width * 4;
    }

    // The size of the window at the start of a frame, or nothing if present() can choose it
    virtual juce::Rectangle<int> getWindowBounds() const
    {
        return {};
    }

    // Everything gets drawn to the framebuffer, which stays the same until the next frame. Only the GPU can use it. If this fails,
    // the old one is still there
    virtual bool createFramebuffer(int width, int height) = 0;

    juce::Rectangle<int> getFramebufferBounds() const
    {
        return framebufferBounds;
    }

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

    // Puts small images next to each other in a larger one
    struct Rows {
        // Returns nothing if there is no space
        std::optional<juce::Point<int>> add(int const width, int const height, int const maxWidth, int const maxHeight)
        {
            if (next.x + width > maxWidth) {
                next = { 0, getHeight() };
                rowHeight = 0;
            }
            if (next.y + height > maxHeight)
                return std::nullopt;

            auto const position = next;
            next.x += width;
            rowHeight = std::max(rowHeight, height);
            return position;
        }

        int getHeight() const
        {
            return next.y + rowHeight;
        }

        juce::Point<int> next;
        int rowHeight = 0;
    };

    // Everything until endLayer() goes to a separate texture, but only what is inside of this area, in physical pixels
    void beginLayer(juce::Rectangle<int> const area)
    {
        auto const maxHeight = std::min(8192, maxImageSize);

        // If a texture is full, it goes in a deeper one
        for (auto index = getCurrentPass() + 1;; index++) {
            if (passes.size() == index)
                passes.push_back({ .image = reserveImage() });

            auto& pass = passes[index];
            auto const position = pass.rows.add(area.getWidth(), area.getHeight(), framebufferBounds.getWidth(), std::max(maxHeight, area.getHeight()));
            if (!position)
                continue;

            layers.push_back({ area, *position - area.getPosition(), calls.size(), index });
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

    // Copies the points to the memory of the GPU, `address` gets filled in. They stay there until a lot of others need the space
    void store(VZGeometry& geometry, std::span<VZPoint const> const first, std::span<VZPoint const> const second = {})
    {
        if (first.size() + second.size() > static_cast<size_t>(maxPointCapacity / 8)) {
            jassertfalse; // this is much too large to draw
            geometry = {};
            return;
        }

        auto* const target = addPoints(first.size() + second.size(), geometry.address);
        std::ranges::copy(first, target);
        std::ranges::copy(second, target + first.size());
    }

    // Returns false if it isn't there anymore. Otherwise it stays there for at least this frame
    bool keep(VZGeometry& geometry)
    {
        if (geometry.address < oldestPoint || geometry.address + static_cast<uint64_t>(pointCapacity) <= nextPoint)
            return false;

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

    struct Style {
        VZPaint const& paint;
        VZScissor const& scissor;
        juce::BlendMode blendMode;
        VZShader::Parameters const* parameters = nullptr; // only for custom shaders
        bool opaque = false; // if it fully covers every pixel it touches (or only on the inside of a path), so it doesn't need blending
        bool evenOdd = false; // only for cells
        float lineWidth = 0.0f; // after the transform, just like the length
        float lineLength = 0.0f; // only for custom shaders, how many line widths fit in one unit of the path
        float miterLimit = 0.0f;
        int lineStyle = 0; // VZLineStyle
    };

    void draw(Style const& style, VZGeometry const& geometry, juce::AffineTransform const& transform)
    {
        if (geometry.numParts == 0 || transform.isSingularity())
            return;

        Batch newBatch { .image = style.paint.image, .blendMode = style.blendMode, .cut = style.scissor.cut, .parts = style.scissor.parts };
        if (!layers.empty()) {
            newBatch.partsOffset = layers.back().offset;
            newBatch.cut = newBatch.cut.getIntersection(layers.back().area) + newBatch.partsOffset;
        }
        auto const& b = geometry.bounds;
        auto const isUpright = transform.mat01 == 0.0f && transform.mat10 == 0.0f && transform.mat00 > 0.0f && transform.mat11 > 0.0f;
        auto area = juce::Rectangle<float>::leftTopRightBottom(b.x1, b.y1, b.x2, b.y2);
        area = isUpright ? juce::Rectangle<float>(area.getX() * transform.mat00 + transform.mat02, area.getY() * transform.mat11 + transform.mat12, area.getWidth() * transform.mat00, area.getHeight() * transform.mat11) : area.transformedBy(transform);
        if (geometry.kind == VZGeometry::Kind::Line || geometry.kind == VZGeometry::Kind::WideLine)
            area = area.expanded(style.lineWidth * 0.5f * std::max(1.5f, style.miterLimit) + getPixelWidth());
        VZBounds const bounds { area.getX(), area.getY(), area.getRight(), area.getBottom() };

        auto const [uniforms, uniformIndex] = addUniforms(newBatch);
        writeUniforms(uniforms, style, transform);

        auto const isLarge = [&](float const size) { return size * std::abs(transform.getDeterminant()) > singleFillArea; };
        auto isSingle = geometry.kind == VZGeometry::Kind::Quads && geometry.numParts <= 2 && isLarge((b.x2 - b.x1) * (b.y2 - b.y1))
            && style.paint.type != VZPaintType::DashedLine; // which is long, but doesn't cover much

        // The inside of a large path doesn't need the shader for its edges. That one has to find the pixels of every cell if it's rotated
        auto rest = geometry;
        auto const isTurned = (transform.mat01 != 0.0f || transform.mat10 != 0.0f) && (transform.mat00 != 0.0f || transform.mat11 != 0.0f);
        if (!isTurned && isLarge(geometry.innerArea)) {
            rest.numParts -= geometry.numInnerParts;
            addCall({ .geometry = rest, .bounds = bounds, .uniforms = uniformIndex }, newBatch);
            rest.numCurvePoints += rest.numParts * 2;
            rest.numParts = geometry.numInnerParts;
            isSingle = true;
        }

        if (isSingle) {
            newBatch.singleCall = uniformIndex;
            if (style.opaque) {
                newBatch.blendMode = juce::BlendMode::source;
                newBatch.cut = newBatch.cut.getIntersection((style.scissor.getBounds() / getPixelWidth()).toNearestInt() + newBatch.partsOffset); // because that ignores the clip region
                if (style.paint.type == VZPaintType::Colour)
                    newBatch.solidColour = style.paint.innerColour;
            }
        }

        addCall({ .geometry = rest, .bounds = bounds, .uniforms = uniformIndex }, newBatch);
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
        float transform[6], layerOffset[2]; // from the coordinates of the shape to the view
    };
    static_assert(sizeof(Uniforms) == 160);

    // One or more calls that can be drawn at once
    struct Batch {
        int singleCall = -1; // set if this is a single big fill
        bool hasPaths = false; // if it draws cells
        std::optional<juce::Colour> solidColour; // set if that is the colour of every pixel
        int image = 0;
        juce::BlendMode blendMode = juce::BlendMode::sourceOver;
        juce::Rectangle<int> cut;
        std::shared_ptr<juce::RectangleList<int> const> parts;
        juce::Point<int> partsOffset;
        int uniformBlock = 0; // only for OpenGL
        int firstChunk = 0, numChunks = 0;
        int chunkSize = 0; // the number of parts in the largest one

        // In the list of calls
        int firstCall = 0, lastCall = 0;
        int numCalls = 0;
        VZBounds bounds;

        // Calls without an image can be in a batch with any image
        bool matches(Batch const& other) const
        {
            return singleCall < 0 && other.singleCall < 0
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
        Rows rows; // of the layers in it
        int numUnusedFrames = 0;
    };

    // The GPU draws this many parts of a shape at once, so that it needs fewer instances
    static constexpr int maxChunkSize = 16;

    // The triangles of a chunk. Every part has four corners: the left and right one at the start, and then those at the end
    static constexpr auto chunkIndices = [] {
        std::array<uint16_t, maxChunkSize * 6> indices {};
        for (size_t i = 0; i < indices.size(); i++)
            indices[i] = static_cast<uint16_t>(i / 6 * 4 + std::array { 0, 1, 2, 2, 1, 3 }[i % 6]);
        return indices;
    }();

    // When the buffer grows, each contiguous range in the old one must still fit without wrapping in the new one
    void limitPointCapacity(int const limit)
    {
        maxPointCapacity = static_cast<int>(std::bit_floor(static_cast<unsigned>(std::min(maxPointCapacity, limit))));
    }

    // Has to call movePoints() with new memory for this many points
    virtual void growPoints(int capacity) = 0;

    // Returns the uniforms to write to and the index of the call, and fills in where they are
    virtual std::pair<Uniforms&, int> addUniforms(Batch& batch) = 0;

    virtual void setScissor(juce::Rectangle<int> area) = 0;
    virtual void prepareToDraw(Batch const& batch) = 0;
    virtual void draw(Batch const& batch) = 0;

    bool hasBatches() const
    {
        return !calls.empty();
    }

    // Calls the function for every pass that isn't empty, except for the first one. Starts with the deepest one, because the others use it
    void drawLayers(auto const& drawPass)
    {
        for (auto i = passes.size() - 1; i > 0; i--) {
            auto& pass = passes[i];
            if (pass.batches.empty())
                continue;

            auto const width = framebufferBounds.getWidth(), height = pass.rows.getHeight();
            if (pass.width != width || pass.height < height) {
                deleteImage(pass.image);
                pass.width = width;
                pass.height = (height + 255) & ~255;
                createImage(pass.image, juce::Image::ARGB, pass.width, pass.height, VZImageFlags::RenderTarget, nullptr);
            }
            drawPass(pass);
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

    // Moves everything that is still there to a larger piece of memory
    void movePoints(VZPoint* const target, int const capacity)
    {
        jassert(std::has_single_bit(static_cast<unsigned>(capacity)) && capacity > pointCapacity);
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

    // Makes the chunks of every batch. Those are also points: the call, the first part, the kind with the number of parts, and the first curve
    void arrange()
    {
        auto const numChunks = std::accumulate(calls.begin(), calls.end(), 0, [](int const sum, Call const& call) { return sum + (call.geometry.numParts + maxChunkSize - 1) / maxChunkSize; });
        if (numChunks == 0)
            return;

        uint64_t address = 0;
        auto* chunk = addPoints(static_cast<size_t>(numChunks), address);
        auto index = getIndex(address);
        for (auto& pass : passes) {
            for (auto& batch : pass.batches) {
                batch.firstChunk = index;
                for (int i = batch.firstCall; i >= 0; i = calls[static_cast<size_t>(i)].next) {
                    auto const& [geometry, bounds, uniforms, next] = calls[static_cast<size_t>(i)];
                    auto const firstPoint = getIndex(geometry.address);
                    for (int part = 0; part < geometry.numParts; part += maxChunkSize, index++) {
                        auto const size = std::min(geometry.numParts - part, maxChunkSize);
                        *chunk++ = { static_cast<float>(uniforms), static_cast<float>(firstPoint + geometry.getFirstPoint(part)), static_cast<float>(static_cast<int>(geometry.kind) + size * 4), static_cast<float>(firstPoint) };
                        batch.chunkSize = std::max(batch.chunkSize, size);
                    }
                }
                batch.numChunks = index - batch.firstChunk;
            }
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
            pass.rows = {};
        }
        calls.clear();
        firstPointOfFrame = nextPoint;
    }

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
    int maxPointCapacity = 1 << 24; // the shaders can't count further with floats
    int pointCapacity = 0;

private:
    // Batches with more calls than this stay where they are, to limit the number of overlap checks
    static constexpr int maxCallsToCheck = 64;

    struct Call {
        VZGeometry geometry;
        VZBounds bounds;
        int uniforms;
        int next = -1; // in the same batch
    };

    struct Layer {
        juce::Rectangle<int> area;
        juce::Point<int> offset; // from the framebuffer to the texture
        size_t firstCall;
        size_t pass;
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
    VZPoint* addPoints(size_t const n, uint64_t& address)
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
            growPoints(std::min(std::max(pointCapacity * 2, 1 << 16), maxPointCapacity));
        }
        nextPoint = address + n;
        return points + getIndex(address);
    }

    size_t getCurrentPass() const
    {
        return layers.empty() ? 0 : layers.back().pass;
    }

    void addCall(Call const& call, Batch newBatch)
    {
        auto const index = newBatch.firstCall = static_cast<int>(calls.size());
        auto& batches = passes[getCurrentPass()].batches;

        // Large batches never get checked for overlaps
        auto* batch = !batches.empty() && batches.back().matches(newBatch) ? &batches.back() : nullptr;
        if (!batch || batch->numCalls <= maxCallsToCheck)
            batch = findBatch(batches, newBatch, call.bounds);

        if (batch)
            calls[batch->lastCall].next = index;
        else
            batch = &batches.emplace_back(newBatch);

        if (newBatch.image != 0)
            batch->image = newBatch.image;
        batch->hasPaths = batch->hasPaths || call.geometry.kind == VZGeometry::Kind::Cells;
        batch->lastCall = index;
        batch->numCalls++;
        batch->bounds.include(call.bounds);
        calls.push_back(call);
    }

    void writeUniforms(Uniforms& uniforms, Style const& style, juce::AffineTransform const& transform)
    {
        auto const& paint = style.paint;
        auto const& scissor = style.scissor;
        auto const fringe = getPixelWidth();

        uniforms = {};
        uniforms.type = static_cast<int>(paint.type);
        std::memcpy(uniforms.extent, paint.extent, sizeof(paint.extent));
        uniforms.strokeMultiplier = (std::max(style.lineWidth, fringe) + fringe) * 0.5f / fringe; // the slope of the antialiasing
        uniforms.lineLength = style.evenOdd ? 1.0f : style.lineLength;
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
            uniforms.values0[2] = style.miterLimit;
            uniforms.values0[3] = static_cast<float>(style.lineStyle);
            if (paint.type >= VZPaintType::GradientText) {
                uniforms.type = static_cast<int>(VZPaintType::Image);
                uniforms.colours[3] = juce::Colour(static_cast<uint32_t>(paint.type));
            }
        }

        // Most calls have the same scissor as the one before
        if (scissor.transform != lastScissorTransform) {
            lastScissorTransform = scissor.transform;
            toLastScissor = scissor.transform.inverted();
        }
        std::memcpy(uniforms.scissorTransform, &toLastScissor, sizeof(toLastScissor));
        if (paint.type != VZPaintType::Colour && paint.type != VZPaintType::Text) {
            auto const toPaint = paint.transform.inverted();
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
        constexpr size_t maxDistance = 4;
        auto const numToCheck = std::min(batches.size(), maxDistance);
        Batch* result = nullptr;
        for (size_t distance = 1; distance <= numToCheck; distance++) {
            // The calls in a batch can overlap, because they get drawn in order
            auto& batch = batches[batches.size() - distance];
            if (batch.matches(newBatch))
                result = &batch;

            if (distance == numToCheck || batch.numCalls > maxCallsToCheck)
                break;

            // If something overlaps, this has to be drawn after it
            if (batch.bounds.intersects(bounds))
                for (int c = batch.firstCall; c >= 0; c = calls[c].next)
                    if (calls[c].bounds.intersects(bounds))
                        return result;
        }
        return result;
    }

    std::vector<bool> shaders; // which custom ones work
    std::vector<Layer> layers; // the ones that we're in now
    std::vector<Call> calls;
    juce::AffineTransform lastScissorTransform, toLastScissor;

    // The GPU can still be reading the points of earlier frames while we write new ones, so those can't end up in the same place. Nothing
    // has to wait for that, because there's always enough distance between them:
    // - One frame adds at most 1/8 of the capacity, otherwise the buffer grows (until maxPointCapacity)
    // - keep() copies a shape that is still in use to the front once it's half of the capacity behind, long before it gets overwritten
    VZPoint* points = nullptr; // a ring buffer, the addresses keep counting
    uint64_t nextPoint = 1, oldestPoint = 1, uploadedPoint = 1, firstPointOfFrame = 1;
    std::vector<VZPoint> keptPoints;

    std::atomic<int> lastImage = 0;

    std::array<std::vector<juce::Rectangle<int>>, 8> damage; // what changed before each of the last presents, the next one is first
};
