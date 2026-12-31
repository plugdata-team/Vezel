/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once

#include "VZShader.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <tuple>
#include <typeinfo>
#include <vector>

class VZGraphicsContext;
class VZRenderer;

// A copy of an image on the GPU. If there is no renderer, this only holds on to the image. Commands that draw it keep it alive, so you can let go of it at any time
class VZTexture {
public:
    using Ptr = std::shared_ptr<VZTexture const>;

    struct Tile {
        int image;
        VZRectangle<int> bounds;
    };

    // Without a copy, the renderer reads from the image itself later. Then you have to call detach()
    VZTexture(std::shared_ptr<VZRenderer> const& renderer, VZImage const& image, int flags, bool shouldCopy = true);
    VZTexture(VZTexture const&) = delete;
    ~VZTexture();

    // Replaces the pixels, with an image of the same size and format
    void update(VZImage const& image, bool shouldCopy = true);

    // Lets go of the image, with a copy if it's still necessary. Do that on the message thread before the image changes, and after needsImage() is false
    void detach();

    bool needsImage() const
    {
        return pixels->isNeeded;
    }

    // Textures are lost when their renderer gets deleted, for example when the window closes
    bool belongsTo(std::shared_ptr<VZRenderer> const& other) const
    {
        return !renderer.owner_before(other) && !other.owner_before(renderer);
    }

    bool isLost() const
    {
        return renderer.expired();
    }

    bool isAlphaOnly() const
    {
        return alphaOnly;
    }

    // Images that are larger than the maximum texture size consist of multiple tiles
    std::vector<Tile> const& getTiles() const
    {
        return tiles;
    }

    VZRectangle<int> getBounds() const
    {
        return bounds;
    }

    // Only for when there is no renderer
    VZImage const& getImage() const
    {
        return pixels->image;
    }

private:
    // The render thread uses this as well
    struct Pixels {
        std::mutex lock;
        VZImage image;
        bool isCopy = false;
        std::atomic<bool> isNeeded = false; // until they're on the GPU
    };

    void setImage(VZImage const& image, bool shouldCopy, std::optional<int> newFlags);

    std::weak_ptr<VZRenderer> const renderer;
    VZRectangle<int> const bounds;
    bool const alphaOnly;
    std::vector<Tile> tiles;
    std::shared_ptr<Pixels> const pixels = std::make_shared<Pixels>();
};

struct VZStroke {
    enum Joint {
        mitered,
        curved,
        beveled
    };
    enum Cap {
        butt,
        square,
        rounded
    };

    explicit VZStroke(float const lineThickness, Joint const lineJoint = mitered, Cap const lineCap = butt, float const limit = 4.0f)
        : thickness(lineThickness)
        , joint(lineJoint)
        , cap(lineCap)
        , miterLimit(std::max(1.0f, limit))
    {
    }

    // How far it can stick out of the bounds of its path
    float getExtent() const
    {
        return thickness * (joint == mitered ? std::max(1.0f, miterLimit * 0.5f) : 1.0f);
    }

    float thickness;
    Joint joint;
    Cap cap;
    float miterLimit; // sharp corners become flat if they are longer than this from the inside to the outside, in line thicknesses
};

enum class VZImageQuality {
    pixelated,
    smooth,
    mipmapped // also looks good if the image gets much smaller
};

// Has the same functions as juce::Graphics, and some extra ones for things that the GPU can draw quickly.
// It only writes down what to draw, so VZRenderer can draw it on the GPU, VZSVGRenderer to an image, or VZFallbackRenderer with JUCE
class VZGraphics final {
public:
    using DrawFunction = std::function<void(VZGraphics&)>;

    struct Glyph {
        int index; // the renderer decides which glyph this is
        float x, y, scaleX, scaleY; // from ems
    };

    // What a glyph looks like, in ems. Emoji have an image instead of an outline
    struct GlyphShape {
        VZPath outline;
        VZImage image;
        VZRectangle<float> imageArea;
    };

    static GlyphShape getGlyphShape(VZFont const& font, int glyph);
    static VZFont getDefaultFont();

    // One of the shadows behind a shape, in most designs there are a few on top of each other
    struct ShadowLayer {
        float radius; // how far the edge fades out, to both sides
        float opacity = 1.0f;
        VZPoint<float> offset {};
        float spread = 0.0f; // how much larger the shadow is than the shape, on every side
    };

    explicit VZGraphics(VZGraphicsContext& context);
    VZGraphics(VZGraphics const&) = delete;

    ~VZGraphics()
    {
        clear();
    }

#if JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED // these are in vezel_juce
    // This is what JUCE draws with, so they share the clip region and transform. Returns nothing if it doesn't draw on the GPU,
    // for example when making a snapshot of a component
    static VZGraphics* from(juce::Graphics const& g);

    // Draws without the GPU, for example to an image
    static void draw(juce::Graphics& g, DrawFunction const& draw);

    void drawTextLayout(juce::TextLayout const& layout, VZRectangle<float> area, bool clipToArea = true);

    void strokePath(VZPath const& path, juce::PathStrokeType const& type, VZTransform const& transform = {});
    void drawLine(juce::Line<float> const& line, float const thickness = 1.0f) { drawLine(line.getStart(), line.getEnd(), thickness); }
    void drawDashedLine(juce::Line<float> const& line, float const thickness, float const dashLength) { drawDashedLine(line.getStart(), line.getEnd(), thickness, dashLength); }
    void setImageResamplingQuality(juce::Graphics::ResamplingQuality const quality) { setImageQuality(static_cast<VZImageQuality>(quality)); }

    // Paints a component at the current origin
    void drawComponent(juce::Component& component);
#endif

    // Returns an SVG image that shows this area
    static VZString createSVG(VZRectangle<int> area, DrawFunction const& draw);

    struct ScopedSaveState {
        explicit ScopedSaveState(VZGraphics& g)
            : graphics(g)
        {
            graphics.saveState();
        }

        ScopedSaveState(ScopedSaveState const&) = delete;

        ~ScopedSaveState()
        {
            graphics.restoreState();
        }

        VZGraphics& graphics;
    };

    float getPhysicalPixelScaleFactor() const;

    void saveState()
    {
        states.push_back(state());
        add(DrawCall::Save);
    }

    void restoreState()
    {
        if (popState())
            add(DrawCall::Restore);
    }

    void setOrigin(VZPoint<int> const origin)
    {
        if (!origin.isOrigin())
            addTransform(VZTransform::translation(origin.toFloat()));
    }

    void setOrigin(int const x, int const y)
    {
        setOrigin({ x, y });
    }

    void addTransform(VZTransform const& transform)
    {
        state().transform = transform.followedBy(state().transform);
        add(DrawCall::AddTransform, transform);
    }

    // Rectangles and round corners are free, and a few rectangles at once are cheap. Every other clip region draws to a separate texture until the state gets restored
    bool reduceClipRegion(VZRectangle<int> const area)
    {
        return reduceClipRegion(area.toFloat());
    }

    bool reduceClipRegion(VZRectangle<float> const area, float const cornerSize = 0.0f)
    {
        state().clip = getVisiblePart(getTransformedBounds(area));
        add(DrawCall::ReduceClip, area, cornerSize);
        return !state().clip.isEmpty();
    }

    bool reduceClipRegion(VZPath const& path, VZTransform const& transform = {});
    bool reduceClipRegion(std::span<VZRectangle<int> const> areas); // also takes a juce::RectangleList
    void excludeClipRegion(VZRectangle<int> area);

    bool clipRegionIntersects(VZRectangle<int> const area) const
    {
        return !getVisiblePart(getTransformedBounds(area.toFloat())).isEmpty();
    }

    VZRectangle<int> getClipBounds() const
    {
        if (state().clip.isEmpty() || state().transform.isSingularity())
            return {};

        // Clip regions get rounded to whole pixels, so their edges can be a bit further away. The tolerance is for rounding errors
        auto const scale = getPhysicalPixelScaleFactor();
        auto const margin = canMove && scale > std::floor(scale) ? 1 : 0;
        auto const pixels = (state().clip.toFloat() * scale).reduced(0.01f).getSmallestIntegerContainer().expanded(margin).toFloat() / scale;
        return pixels.transformedBy(state().transform.inverted()).reduced(0.0001f).getSmallestIntegerContainer();
    }

    void beginTransparencyLayer(float const opacity)
    {
        states.push_back(state());
        layers.push_back({ add(DrawCall::BeginLayer, opacity, false, VZRectangle<float>()), drawnAreas.size() });
    }

    void endTransparencyLayer();

    void setColour(VZColour const colour)
    {
        state().colour = colour;
        add(DrawCall::SetColour, colour);
    }

    void setGradientFill(VZGradient const& gradient)
    {
        setGradientFill(gradient, {}, 1.0f);
    }

    void setTiledImageFill(VZImage const& image, int const x, int const y, float const opacity)
    {
        setImageFill(image, VZTransform::translation(VZPoint<int>(x, y)), opacity);
    }

    void fillAll()
    {
        fillRect(getClipBounds());
    }

    void fillRect(VZRectangle<int> const area)
    {
        fillRect(area.toFloat());
    }

    void fillRect(VZRectangle<float> const area)
    {
        addDraw(area, DrawCall::FillRect, area);
    }

    void drawRect(VZRectangle<float> const area, float const thickness = 1.0f)
    {
        addDraw(area, DrawCall::StrokeRect, area, thickness);
    }

    void fillRoundedRectangle(VZRectangle<float> const area, float const cornerSize)
    {
        addDraw(area, DrawCall::FillRoundedRect, area, cornerSize);
    }

    void drawRoundedRectangle(VZRectangle<float> const area, float const cornerSize, float const thickness)
    {
        addDraw(area.expanded(thickness * 0.5f), DrawCall::StrokeRoundedRect, area, cornerSize, thickness);
    }

    void fillEllipse(VZRectangle<float> const area)
    {
        addDraw(area, DrawCall::FillEllipse, area);
    }

    void drawEllipse(VZRectangle<float> const area, float const thickness)
    {
        addDraw(area.expanded(thickness * 0.5f), DrawCall::StrokeEllipse, area, thickness);
    }

    void drawLine(VZPoint<float> const start, VZPoint<float> const end, float const thickness = 1.0f)
    {
        addDraw(getLineBounds(start, end, thickness), DrawCall::DrawLine, start, end, thickness);
    }

    void drawLine(float const x1, float const y1, float const x2, float const y2, float const thickness = 1.0f)
    {
        drawLine({ x1, y1 }, { x2, y2 }, thickness);
    }

    void fillPath(VZPath const& path, VZTransform const& transform = {})
    {
        addDraw(path.getBoundsTransformed(transform), DrawCall::FillPath, path, transform);
    }

    void strokePath(VZPath const& path, VZStroke const& stroke, VZTransform const& transform = {});

    void setFont(VZFont const& font)
    {
        state().font = font;
    }

    // The render thread figures out where the glyphs go, so this is faster than going through juce::Graphics
    void drawText(VZString const& text, VZRectangle<float> area, VZJustification justification, bool useEllipsis = true);

    void setImageQuality(VZImageQuality const quality)
    {
        state().quality = quality;
    }

    // Images only get uploaded to the GPU when they are new, or when their pixels have changed
    void drawImage(VZImage const& image, VZRectangle<float> const area, bool const fillAlphaChannelWithCurrentBrush = false)
    {
        if (!image.isValid())
            return;

        auto const scale = VZTransform::scale(area.getWidth() / static_cast<float>(image.getWidth()), area.getHeight() / static_cast<float>(image.getHeight()));
        drawImageTransformed(image, scale.translated(area.getPosition()), fillAlphaChannelWithCurrentBrush);
    }

    void drawImageTransformed(VZImage const& image, VZTransform const& transform, bool fillAlphaChannelWithCurrentBrush = false);

    // Not in juce::Graphics:

    // Fills it and draws an outline with a thickness of 1 at once
    void fillRoundedRectangle(VZRectangle<float> const area, float const cornerSize, VZColour const fill, VZColour const outline)
    {
        addDraw(area, DrawCall::DrawRoundedRect, area, cornerSize, fill, outline);
    }

    // A shadow or glow around a rounded rectangle. Draw something opaque on top, because it leaves out the middle
    void drawShadow(VZRectangle<float> const area, float const cornerSize, float const radius, VZColour const colour)
    {
        ShadowLayer const layer { radius };
        drawShadow(area, cornerSize, { &layer, 1 }, colour);
    }

    // All layers get drawn at once, so this is faster than one shadow for each of them
    void drawShadow(VZRectangle<float> area, float cornerSize, std::span<ShadowLayer const> layers, VZColour colour = VZColours::black);

    // The shadow gets kept until you change the path, so pass the transform if it only moves
    void drawShadow(VZPath const& path, std::span<ShadowLayer const> layers, VZColour colour = VZColours::black, VZTransform const& transform = {});

    static VZRectangle<float> getShadowBounds(VZRectangle<float> area, std::span<ShadowLayer const> layers);

    // The space in between the dashes has the same length
    void drawDashedLine(VZPoint<float> const start, VZPoint<float> const end, float const thickness, float const dashLength)
    {
        addDraw(getLineBounds(start, end, thickness), DrawCall::DrawDashedLine, start, end, thickness, dashLength);
    }

    // Fills the area with a background, and dots around the origin. Leaves out the dots that aren't on a major row or column, so an interval of 1 shows all of them
    void drawDotGrid(VZRectangle<float> const area, float const spacing, int const majorInterval, float const radius, VZColour const background, VZColour const dots, VZColour const majorDots)
    {
        addDraw(area, DrawCall::DrawDotGrid, area, spacing, static_cast<float>(std::max(1, majorInterval)), radius, background, dots, majorDots);
    }

    // Fills an area with your own shader. It doesn't draw in the hole, which makes shapes that are empty in the middle faster
    void fillWithShader(VZShader const& shader, VZRectangle<float> area, VZShader::Parameters const& parameters, VZRectangle<float> hole = {});

    // Draws a line along a path with your own shader. The line sticks out by half of its thickness at both ends, so the shader can
    // draw its own line ends. It shares the path instead of copying it, because there can be thousands of these. The render thread can be the one that frees it
    void strokeWithShader(VZShader const& shader, std::shared_ptr<VZPath const> path, float thickness, VZShader::Parameters const& parameters);

    // Draws an image that only stays on the GPU, always at full opacity. The function loads it, if that didn't happen yet or if the texture is lost. Returns false if that fails
    bool drawTexture(VZTexture::Ptr& texture, VZPoint<float> position, std::function<VZImage()> const& loadImage);

    enum class DrawCall : uint8_t {
        Save,
        Restore,
        BeginLayer, // everything until the end of the layer gets this opacity. The other arguments tell if that needs a texture, and where it draws
        EndLayer,
        AddTransform,
        ReduceClip,
        ClipToPath,
        ClipToRectangles,
        ExcludeClip, // the other argument is what the clip region was before
        ClipToImage,
        SetBlendMode,

        // Everything below uses the last one of these, unless it has its own colours
        SetColour,
        SetGradient,
        SetTiledImage,

        FillPath,
        StrokePath,
        DrawLine,
        DrawDashedLine,
        FillRect,
        StrokeRect,
        FillRoundedRect,
        StrokeRoundedRect,
        FillEllipse,
        StrokeEllipse,
        DrawRoundedRect,
        DrawShadow,
        DrawPathShadow,
        DrawDotGrid,
        FillWithShader,
        StrokeWithShader,
        DrawTexture, // images that only have an alpha channel get this colour, others only use its alpha
        DrawString,
        DrawGlyphRun,
        DrawRecording,
        Data, // something that the next command uses
        Bounds // of the next command, only in recordings
    };

    // Calls the function of the renderer that belongs to each command, with the arguments that add() got
    template<typename Renderer>
    void replay(Renderer& renderer) const
    {
        bool isNextVisible = true, isFullyVisible = false;
        if constexpr (requires { renderer.isFullyVisible(drawnBounds); })
            isFullyVisible = canMove && renderer.isFullyVisible(drawnBounds);
        for (auto const& block : std::span(blocks).first(numUsedBlocks)) {
            for (auto const *next = block.data.get(), *end = next + block.used; next != end;) {
                auto const& command = *reinterpret_cast<Command const*>(next);
                auto const call = [&](auto const function) { callWithArguments(renderer, function, command); };
                next += command.size;

                if (command.type == DrawCall::Data)
                    continue;
                if (command.type == DrawCall::Bounds) {
                    if constexpr (requires { renderer.isVisible(VZRectangle<float>()); })
                        isNextVisible = isFullyVisible || renderer.isVisible(std::get<0>(getArguments<VZRectangle<float>>(command)));
                    continue;
                }
                if (!std::exchange(isNextVisible, true))
                    continue;

                switch (command.type) {
                case DrawCall::Save: call(&Renderer::save); break;
                case DrawCall::Restore: call(&Renderer::restore); break;
                case DrawCall::BeginLayer: call(&Renderer::beginLayer); break;
                case DrawCall::EndLayer: call(&Renderer::endLayer); break;
                case DrawCall::AddTransform: call(&Renderer::addTransform); break;
                case DrawCall::ReduceClip: call(&Renderer::reduceClip); break;
                case DrawCall::ClipToPath: call(&Renderer::clipToPath); break;
                case DrawCall::ClipToRectangles: call(&Renderer::clipToRectangles); break;
                case DrawCall::ExcludeClip: call(&Renderer::excludeClip); break;
                case DrawCall::ClipToImage: call(&Renderer::clipToImage); break;
                case DrawCall::SetBlendMode: call(&Renderer::setBlendMode); break;
                case DrawCall::SetColour: call(&Renderer::setColour); break;
                case DrawCall::SetGradient: call(&Renderer::setGradient); break;
                case DrawCall::SetTiledImage: call(&Renderer::setTiledImage); break;
                case DrawCall::FillPath: call(&Renderer::fillPath); break;
                case DrawCall::StrokePath: call(&Renderer::strokePath); break;
                case DrawCall::DrawLine: call(&Renderer::drawLine); break;
                case DrawCall::DrawDashedLine: call(&Renderer::drawDashedLine); break;
                case DrawCall::FillRect: call(&Renderer::fillRect); break;
                case DrawCall::StrokeRect: call(&Renderer::strokeRect); break;
                case DrawCall::FillRoundedRect: call(&Renderer::fillRoundedRect); break;
                case DrawCall::StrokeRoundedRect: call(&Renderer::strokeRoundedRect); break;
                case DrawCall::FillEllipse: call(&Renderer::fillEllipse); break;
                case DrawCall::StrokeEllipse: call(&Renderer::strokeEllipse); break;
                case DrawCall::DrawRoundedRect: call(&Renderer::drawRoundedRect); break;
                case DrawCall::DrawShadow: call(&Renderer::drawShadow); break;
                case DrawCall::DrawPathShadow: call(&Renderer::drawPathShadow); break;
                case DrawCall::DrawDotGrid: call(&Renderer::drawDotGrid); break;
                case DrawCall::FillWithShader: call(&Renderer::fillWithShader); break;
                case DrawCall::StrokeWithShader: call(&Renderer::strokeWithShader); break;
                case DrawCall::DrawTexture: call(&Renderer::drawTexture); break;
                case DrawCall::DrawString: call(&Renderer::drawString); break;
                case DrawCall::DrawGlyphRun: call(&Renderer::drawGlyphRun); break;
                case DrawCall::DrawRecording: std::get<0>(getArguments<std::shared_ptr<VZGraphics const>>(command))->replay(renderer); break;
                case DrawCall::Data:
                case DrawCall::Bounds: break;
                }
            }
        }
    }

    struct GlyphCache;

    // Returns the index of a glyph
    using FindGlyph = std::function<int(VZFont const& font, uint32_t fontId, int glyph)>;

    struct Text {
        std::vector<Glyph> layout(FindGlyph const& findGlyph) const;

        // Whether it has the same layout, it can be in another place
        bool looksLike(Text const& other) const
        {
            return area.withZeroOrigin() == other.area.withZeroOrigin() && justification == other.justification && useEllipsis == other.useEllipsis
                && text == other.text && font == other.font && font.getTypefacePtr() == other.font.getTypefacePtr(); // the default typeface can change
        }

        VZFont font;
        VZString text;
        VZRectangle<float> area;
        VZJustification justification;
        bool useEllipsis;
        mutable std::shared_ptr<GlyphCache> cache; // for renderers that draw this more than once
    };

    struct GlyphRun {
        std::vector<Glyph> layout(FindGlyph const& findGlyph) const;

        VZFont font;
        std::span<uint16_t const> numbers;
        std::span<VZPoint<float> const> positions;
        mutable std::shared_ptr<GlyphCache> cache;
    };

private:
    friend class VZGraphicsContext;
    friend class VZLowLevelGraphicsContext;
    friend class VZComponentPainter;
    friend class VZSurface;

    struct State {
        VZRectangle<int> clip { -1'000'000, -1'000'000, 2'000'000, 2'000'000 };
        VZTransform transform;
        VZFont font;
        VZColour colour = VZColours::black; // images use the opacity, or the whole colour if they only have an alpha channel
        VZImageQuality quality = VZImageQuality::smooth;
    };

    State& state()
    {
        return states.back();
    }

    State const& state() const
    {
        return states.back();
    }

    bool popState()
    {
        if (states.size() == 1) {
            jassertfalse;
            return false;
        }

        states.pop_back();
        return true;
    }

    void drawFallback(VZShader const& shader, VZShader::Shape shape, VZShader::Parameters const& parameters);

    VZRectangle<int> getTransformedBounds(VZRectangle<float> const& area) const
    {
        if (area.isEmpty() || state().transform.isSingularity())
            return {};

        return area.transformedBy(state().transform).getSmallestIntegerContainer();
    }

    VZRectangle<int> getVisiblePart(VZRectangle<int> area) const
    {
        area = area.getIntersection(state().clip);
        if (visibleAreas.empty())
            return area;

        VZRectangle<int> result;
        for (auto const& visibleArea : visibleAreas)
            result = result.getUnion(visibleArea.getIntersection(area));
        return result;
    }

    // The margin is for the antialiasing of thin lines. As a function call, skipping a shape would take three times as long
    forcedinline bool isVisible(VZRectangle<float> const& area) const
    {
        auto const& t = state().transform;
        auto const bounds = (t.isOnlyTranslation() ? area.translated(t.mat02, t.mat12) : area.transformedBy(t)).expanded(1.0f); // the first one is much faster
        auto const isInside = [&](VZRectangle<int> const& visible) { return bounds.intersects(visible.toFloat()); };
        return isInside(state().clip) && (visibleAreas.size() < 2 || std::ranges::any_of(visibleAreas, isInside)); // the clip never gets larger than a single one
    }

    void setGradientFill(VZGradient const& gradient, VZTransform const& transform, float const opacity)
    {
        state().colour = VZColours::black.withAlpha(opacity);
        add(DrawCall::SetGradient, gradient, transform, opacity);
    }

    void setImageFill(VZImage const& image, VZTransform const& transform, float opacity);

    void drawGlyphs(std::span<uint16_t const> glyphs, std::span<VZPoint<float> const> positions, VZTransform const& transform);
    void drawUnderlinedText(VZString const& text, VZRectangle<float> area, VZJustification justification, bool useEllipsis);

    void drawTexture(VZTexture::Ptr const& texture, VZTransform const& transform)
    {
        drawTexture(texture, transform, state().quality);
    }

    void drawTexture(VZTexture::Ptr const& texture, VZTransform const& transform, VZImageQuality const quality)
    {
        addDraw(texture->getBounds().toFloat().transformedBy(transform), DrawCall::DrawTexture, texture, transform, state().colour, quality);
    }

    // The commands are behind each other in large blocks of memory that get reused, so adding one rarely allocates anything
    struct alignas(8) Command {
        DrawCall type;
        uint32_t size; // including the arguments, which come right after this
#ifndef NDEBUG
        std::type_info const* argumentTypes = nullptr;
#endif
    };

    struct Block {
        std::unique_ptr<std::byte[]> data;
        size_t size, used;
    };

    struct Destructor {
        void* arguments;
        void (*destroy)(void* arguments);
    };

    template<typename T, typename... Types>
    static constexpr bool isAnyOf = (std::is_same_v<T, Types> || ...);

    struct Layer {
        std::tuple<float, bool, VZRectangle<float>>* arguments; // of its command
        size_t firstArea; // in drawnAreas
        VZRectangle<float> bounds {};
        bool needsTexture = false;
    };

    // A command without arguments only has a header. Even an empty tuple would need storage.
    void add(DrawCall const type)
    {
        allocate(type, 0);
    }

    template<typename... Args>
    std::tuple<std::decay_t<Args>...>* add(DrawCall const type, Args&&... args)
    {
        static_assert(!(isAnyOf<std::decay_t<Args>, int, double, VZRectangle<int>, VZPoint<int>> || ...), "Renderers only take floats");
        using Arguments = std::tuple<std::decay_t<Args>...>;
        static_assert(alignof(Arguments) <= alignof(Command));
        auto* command = allocate(type, sizeof(Arguments));
        auto* arguments = new (command + 1) Arguments(std::forward<Args>(args)...);
        if constexpr (!std::is_trivially_destructible_v<Arguments>)
            destructors.push_back({ arguments, [](void* object) { std::destroy_at(static_cast<Arguments*>(object)); } });
#ifndef NDEBUG
        command->argumentTypes = &typeid(Arguments);
#endif
        if (type == DrawCall::DrawRecording || type == DrawCall::SetBlendMode)
            for (auto& layer : layers)
                layer.needsTexture = true;
        return arguments;
    }

    // Use this for everything that draws, with the area that it draws to
    template<typename... Args>
    void addDraw(VZRectangle<float> const& area, DrawCall const type, Args&&... args)
    {
        if (!isVisible(area))
            return;

        if (!layers.empty() || canMove)
            addBounds(area, area);
        add(type, std::forward<Args>(args)...);
    }

    // Layers and recordings need this right before something that draws. The bounds can be larger than the area, for text with letters that
    // stick out of the line
    void addBounds(VZRectangle<float> const& area, VZRectangle<float> const& bounds);

    void addToLayers(VZRectangle<float> const& area, VZRectangle<float> const& bounds);

    static VZRectangle<float> getLineBounds(VZPoint<float> const start, VZPoint<float> const end, float const thickness)
    {
        return VZRectangle<float>(start, end).expanded(thickness * 0.5f);
    }

    // Copies something that the next command needs, it stays valid until clear()
    template<typename T>
    std::span<T const> copy(std::span<T const> const values)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        auto* copies = reinterpret_cast<T*>(allocate(DrawCall::Data, values.size_bytes()) + 1);
        std::uninitialized_copy(values.begin(), values.end(), copies);
        return { copies, values.size() };
    }

    template<typename Renderer, typename... Args>
    static void callWithArguments(Renderer& renderer, void (Renderer::*function)(Args...), Command const& command)
    {
        if constexpr (sizeof...(Args) == 0)
            (renderer.*function)();
        else
            std::apply([&](auto const&... args) { (renderer.*function)(args...); }, getArguments<std::remove_cvref_t<Args>...>(command));
    }

    template<typename... Args>
    static std::tuple<Args...> const& getArguments(Command const& command)
    {
#ifndef NDEBUG
        jassert(*command.argumentTypes == typeid(std::tuple<Args...>)); // add() needs to get exactly the same types
#endif
        return *reinterpret_cast<std::tuple<Args...> const*>(&command + 1);
    }

    void clear()
    {
        for (auto const& [arguments, destroy] : destructors)
            destroy(arguments);
        destructors.clear();
        layers.clear();
        drawnAreas.clear();
        numUsedBlocks = 0;
    }

    // Adds a command with space for its arguments
    Command* allocate(DrawCall const type, size_t const argumentsSize)
    {
        // Rounds up, so the next command is aligned as well
        auto const size = (sizeof(Command) + argumentsSize + alignof(Command) - 1) & ~(alignof(Command) - 1);
        if (numUsedBlocks == 0 || blocks[numUsedBlocks - 1].size - blocks[numUsedBlocks - 1].used < size)
            useNextBlock(size);

        auto& block = blocks[numUsedBlocks - 1];
        auto* command = new (block.data.get() + block.used) Command { type, static_cast<uint32_t>(size) };
        block.used += size;
        return command;
    }

    void useNextBlock(size_t const size)
    {
        // Skips the ones that are too small
        for (; numUsedBlocks < blocks.size(); numUsedBlocks++) {
            blocks[numUsedBlocks].used = 0;
            if (blocks[numUsedBlocks].size >= size)
                break;
        }

        if (numUsedBlocks == blocks.size()) {
            auto const blockSize = std::max(size, blocks.empty() ? smallestBlock : std::min(blocks.back().size * 2, largestBlock));
            blocks.push_back({ std::make_unique_for_overwrite<std::byte[]>(blockSize), blockSize, 0 });
        }
        numUsedBlocks++;
    }

    static constexpr size_t smallestBlock = 512, largestBlock = 256 * 1024;

    std::vector<Block> blocks;
    size_t numUsedBlocks = 0;
    std::vector<Destructor> destructors; // only of arguments that need it

    // These are only for drawing
    VZGraphicsContext& context;
    std::vector<State> states;
    std::vector<Layer> layers;
    std::vector<VZRectangle<float>> drawnAreas; // by everything in a layer, in the coordinates of the window
    std::vector<VZRectangle<int>> visibleAreas; // everything is visible if this is empty
    bool canMove = false; // this gets drawn in another place, so the edges can end up in between pixels
    VZRectangle<float> drawnBounds; // if it can move, without the clip region
};
