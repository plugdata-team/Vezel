/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once

#include "VZShader.h"

#include <atomic>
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
        juce::Rectangle<int> bounds;
    };

    // Without a copy, the renderer reads from the image itself later. Then you have to call detach()
    VZTexture(std::shared_ptr<VZRenderer> const& renderer, juce::Image const& image, int flags, bool shouldCopy = true);
    ~VZTexture();

    // Replaces the pixels, with an image of the same size and format
    void update(juce::Image const& image, bool shouldCopy = true);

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

    bool isAlphaOnly() const
    {
        return alphaOnly;
    }

    // Images that are larger than the maximum texture size consist of multiple tiles
    std::vector<Tile> const& getTiles() const
    {
        return tiles;
    }

    juce::Rectangle<int> getBounds() const
    {
        return bounds;
    }

    // Only for when there is no renderer
    juce::Image const& getImage() const
    {
        return pixels->image;
    }

private:
    // The render thread uses this as well
    struct Pixels {
        std::mutex lock;
        juce::Image image;
        bool isCopy = false;
        std::atomic<bool> isNeeded = false; // until they're on the GPU
    };

    void setImage(juce::Image const& image, bool shouldCopy, std::optional<int> newFlags);

    std::weak_ptr<VZRenderer> const renderer;
    juce::Rectangle<int> const bounds;
    bool const alphaOnly;
    std::vector<Tile> tiles;
    std::shared_ptr<Pixels> const pixels = std::make_shared<Pixels>();

    JUCE_DECLARE_NON_COPYABLE(VZTexture)
};

// Has the same functions as juce::Graphics, and some extra ones for things that the GPU can draw quickly.
// It only writes down what to draw, so VZRenderer can draw it on the GPU, VZFallbackRenderer with JUCE, or VZSVGRenderer to an image
class VZGraphics final {
public:
    using DrawFunction = std::function<void(VZGraphics&)>;

    struct Glyph {
        int index; // the renderer decides which glyph this is
        float x, y, scaleX, scaleY; // from ems
    };

    // What a glyph looks like, in ems. Emoji have an image instead of an outline
    struct GlyphShape {
        juce::Path outline;
        juce::Image image;
        juce::Rectangle<float> imageArea;
    };

    static GlyphShape getGlyphShape(juce::Typeface const& typeface, int glyph);

    explicit VZGraphics(VZGraphicsContext& context);

    ~VZGraphics()
    {
        clear();
    }

    // This is what JUCE draws with, so they share the clip region and transform. Returns nothing if it doesn't draw on the GPU,
    // for example when making a snapshot of a component
    static VZGraphics* from(juce::Graphics const& g);

    // Draws without the GPU, for example to an image
    static void draw(juce::Graphics& g, DrawFunction const& draw);

    // Returns an SVG image that shows this area
    static juce::String createSVG(juce::Rectangle<int> area, DrawFunction const& draw);

    struct ScopedSaveState {
        explicit ScopedSaveState(VZGraphics& g)
            : graphics(g)
        {
            graphics.saveState();
        }

        ~ScopedSaveState()
        {
            graphics.restoreState();
        }

        VZGraphics& graphics;
        JUCE_DECLARE_NON_COPYABLE(ScopedSaveState)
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

    void setOrigin(juce::Point<int> const origin)
    {
        if (!origin.isOrigin())
            addTransform(juce::AffineTransform::translation(origin.toFloat()));
    }

    void setOrigin(int const x, int const y)
    {
        setOrigin({ x, y });
    }

    void addTransform(juce::AffineTransform const& transform)
    {
        state().transform = transform.followedBy(state().transform);
        add(DrawCall::AddTransform, transform);
    }

    // Rectangles and round corners are free, and a few rectangles at once are cheap. Every other clip region draws to a separate texture until the state gets restored
    bool reduceClipRegion(juce::Rectangle<int> const area)
    {
        return reduceClipRegion(area.toFloat());
    }

    bool reduceClipRegion(juce::Rectangle<float> const area, float const cornerSize = 0.0f)
    {
        state().clip = getVisiblePart(getTransformedBounds(area));
        add(DrawCall::ReduceClip, area, cornerSize);
        return !state().clip.isEmpty();
    }

    bool reduceClipRegion(juce::Path const& path, juce::AffineTransform const& transform = {});
    bool reduceClipRegion(juce::RectangleList<int> const& areas);
    void excludeClipRegion(juce::Rectangle<int> area);

    bool clipRegionIntersects(juce::Rectangle<int> const area) const
    {
        return !getVisiblePart(getTransformedBounds(area.toFloat())).isEmpty();
    }

    juce::Rectangle<int> getClipBounds() const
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
        layers.push_back({ add(DrawCall::BeginLayer, opacity, false, juce::Rectangle<float>()), drawnAreas.size() });
    }

    void endTransparencyLayer();

    void setColour(juce::Colour const colour)
    {
        state().colour = colour;
        add(DrawCall::SetColour, colour);
    }

    void setGradientFill(juce::ColourGradient const& gradient)
    {
        setGradientFill(gradient, {}, 1.0f);
    }

    void setTiledImageFill(juce::Image const& image, int const x, int const y, float const opacity)
    {
        setImageFill(image, juce::AffineTransform::translation(juce::Point(x, y).toFloat()), opacity);
    }

    void fillAll()
    {
        fillRect(getClipBounds());
    }

    void fillRect(juce::Rectangle<int> const area)
    {
        fillRect(area.toFloat());
    }

    void fillRect(juce::Rectangle<float> const area)
    {
        addDraw(area, DrawCall::FillRect, area);
    }

    void drawRect(juce::Rectangle<float> const area, float const thickness = 1.0f)
    {
        addDraw(area, DrawCall::StrokeRect, area, thickness);
    }

    void fillRoundedRectangle(juce::Rectangle<float> const area, float const cornerSize)
    {
        addDraw(area, DrawCall::FillRoundedRect, area, cornerSize);
    }

    void drawRoundedRectangle(juce::Rectangle<float> const area, float const cornerSize, float const thickness)
    {
        addDraw(area.expanded(thickness * 0.5f), DrawCall::StrokeRoundedRect, area, cornerSize, thickness);
    }

    void fillEllipse(juce::Rectangle<float> const area)
    {
        addDraw(area, DrawCall::FillEllipse, area);
    }

    void drawEllipse(juce::Rectangle<float> const area, float const thickness)
    {
        addDraw(area.expanded(thickness * 0.5f), DrawCall::StrokeEllipse, area, thickness);
    }

    void drawLine(juce::Line<float> const line, float const thickness = 1.0f)
    {
        addDraw(getLineBounds(line, thickness), DrawCall::DrawLine, line, thickness);
    }

    void drawLine(float const x1, float const y1, float const x2, float const y2, float const thickness = 1.0f)
    {
        drawLine({ x1, y1, x2, y2 }, thickness);
    }

    void fillPath(juce::Path const& path, juce::AffineTransform const& transform = {})
    {
        addDraw(path.getBoundsTransformed(transform), DrawCall::FillPath, path, transform);
    }

    void strokePath(juce::Path const& path, juce::PathStrokeType const& type, juce::AffineTransform const& transform = {});

    void setFont(juce::Font const& font)
    {
        state().font = font;
    }

    // The render thread figures out where the glyphs go, so this is faster than going through juce::Graphics
    void drawText(juce::String const& text, juce::Rectangle<float> area, juce::Justification justification, bool useEllipsis = true);

    void setImageResamplingQuality(juce::Graphics::ResamplingQuality const quality)
    {
        state().quality = quality;
    }

    // Images only get uploaded to the GPU when they are new, or when their pixels have changed
    void drawImage(juce::Image const& image, juce::Rectangle<float> const area, bool const fillAlphaChannelWithCurrentBrush = false)
    {
        if (!image.isValid())
            return;

        auto const scale = juce::AffineTransform::scale(area.getWidth() / static_cast<float>(image.getWidth()), area.getHeight() / static_cast<float>(image.getHeight()));
        drawImageTransformed(image, scale.translated(area.getPosition()), fillAlphaChannelWithCurrentBrush);
    }

    void drawImageTransformed(juce::Image const& image, juce::AffineTransform const& transform, bool fillAlphaChannelWithCurrentBrush = false);

    // Not in juce::Graphics:

    // Fills it and draws an outline with a thickness of 1 at once
    void fillRoundedRectangle(juce::Rectangle<float> const area, float const cornerSize, juce::Colour const fill, juce::Colour const outline)
    {
        addDraw(area, DrawCall::DrawRoundedRect, area, cornerSize, fill, outline);
    }

    void drawShadow(juce::Rectangle<float> const area, float const cornerSize, float const blur, juce::Colour const colour)
    {
        addDraw(area.expanded(blur), DrawCall::DrawShadow, area, cornerSize, blur, colour);
    }

    // The space in between the dashes has the same length
    void drawDashedLine(juce::Line<float> const line, float const thickness, float const dashLength)
    {
        addDraw(getLineBounds(line, thickness), DrawCall::DrawDashedLine, line, thickness, dashLength);
    }

    // Fills the area with a background, and dots around the origin. Leaves out the dots that aren't on a major row or column, so an interval of 1 shows all of them
    void drawDotGrid(juce::Rectangle<float> const area, float const spacing, int const majorInterval, float const radius, juce::Colour const background, juce::Colour const dots, juce::Colour const majorDots)
    {
        addDraw(area, DrawCall::DrawDotGrid, area, spacing, static_cast<float>(juce::jmax(1, majorInterval)), radius, background, dots, majorDots);
    }

    // Fills an area with your own shader. It doesn't draw in the hole, which makes shapes that are empty in the middle faster
    void fillWithShader(VZShader const& shader, juce::Rectangle<float> area, VZShader::Parameters const& parameters, juce::Rectangle<float> hole = {});

    // Draws a line along a path with your own shader. The line sticks out by half of its thickness at both ends, so the shader can
    // draw its own line ends. It shares the path instead of copying it, because there can be thousands of these
    void strokeWithShader(VZShader const& shader, std::shared_ptr<juce::Path const> path, float thickness, VZShader::Parameters const& parameters);

    void drawTextLayout(juce::TextLayout const& layout, juce::Rectangle<float> area, bool clipToArea = true);

    // Paints a component at the current origin
    void drawComponent(juce::Component& component);

    // Draws an image that only stays on the GPU, always at full opacity. The function loads it, if that didn't happen yet or if the texture is lost. Returns false if that fails
    bool drawTexture(VZTexture::Ptr& texture, juce::Point<float> position, std::function<juce::Image()> const& loadImage);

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
        DrawDotGrid,
        FillWithShader,
        StrokeWithShader,
        DrawTexture, // images that only have an alpha channel get this colour, others only use its alpha
        DrawString,
        DrawGlyphRun,
        DrawRecording,
        Data // something that the next command uses
    };

    // Calls the function of the renderer that belongs to each command, with the arguments that add() got
    template<typename Renderer>
    void replay(Renderer& renderer) const
    {
        for (auto const& block : std::span(blocks).first(numUsedBlocks)) {
            for (auto const *next = block.data.get(), *end = next + block.used; next != end;) {
                auto const& command = *reinterpret_cast<Command const*>(next);
                auto const call = [&](auto const function) { callWithArguments(renderer, function, command); };
                next += command.size;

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
                case DrawCall::DrawDotGrid: call(&Renderer::drawDotGrid); break;
                case DrawCall::FillWithShader: call(&Renderer::fillWithShader); break;
                case DrawCall::StrokeWithShader: call(&Renderer::strokeWithShader); break;
                case DrawCall::DrawTexture: call(&Renderer::drawTexture); break;
                case DrawCall::DrawString: call(&Renderer::drawString); break;
                case DrawCall::DrawGlyphRun: call(&Renderer::drawGlyphRun); break;
                case DrawCall::DrawRecording: std::get<0>(getArguments<std::shared_ptr<VZGraphics const>>(command))->replay(renderer); break;
                case DrawCall::Data: break;
                }
            }
        }
    }

    struct GlyphCache;

    // Returns the index of a glyph
    using FindGlyph = std::function<int(juce::Typeface const& typeface, uint32_t fontId, int glyph)>;

    struct Text {
        std::vector<Glyph> layout(FindGlyph const& findGlyph) const;

        // Whether it has the same layout, it can be in another place
        bool looksLike(Text const& other) const
        {
            return area.withZeroOrigin() == other.area.withZeroOrigin() && justification == other.justification && useEllipsis == other.useEllipsis
                && text == other.text && font == other.font && font.getTypefacePtr() == other.font.getTypefacePtr(); // the default typeface can change
        }

        juce::Font font;
        juce::String text;
        juce::Rectangle<float> area;
        juce::Justification justification;
        bool useEllipsis;
        mutable std::shared_ptr<GlyphCache> cache; // for renderers that draw this more than once
    };

    struct GlyphRun {
        std::vector<Glyph> layout(FindGlyph const& findGlyph) const;

        juce::Font font;
        std::span<uint16_t const> numbers;
        std::span<juce::Point<float> const> positions;
        mutable std::shared_ptr<GlyphCache> cache;
    };

private:
    friend class VZGraphicsContext;
    friend class VZComponentPainter;

    struct State {
        juce::Rectangle<int> clip { -1'000'000, -1'000'000, 2'000'000, 2'000'000 };
        juce::AffineTransform transform;
        juce::Font font;
        juce::Colour colour = juce::Colours::black; // images use the opacity, or the whole colour if they only have an alpha channel
        juce::Graphics::ResamplingQuality quality = juce::Graphics::mediumResamplingQuality;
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

    juce::Rectangle<int> getTransformedBounds(juce::Rectangle<float> const& area) const
    {
        if (area.isEmpty() || state().transform.isSingularity())
            return {};

        return area.transformedBy(state().transform).getSmallestIntegerContainer();
    }

    juce::Rectangle<int> getVisiblePart(juce::Rectangle<int> area) const
    {
        area = area.getIntersection(state().clip);
        if (visibleAreas.empty())
            return area;

        juce::Rectangle<int> result;
        for (auto const& visibleArea : visibleAreas)
            result = result.getUnion(visibleArea.getIntersection(area));
        return result;
    }

    void setGradientFill(juce::ColourGradient const& gradient, juce::AffineTransform const& transform, float const opacity)
    {
        state().colour = juce::Colours::black.withAlpha(opacity);
        add(DrawCall::SetGradient, gradient, transform, opacity);
    }

    void setImageFill(juce::Image const& image, juce::AffineTransform const& transform, float opacity);

    void drawGlyphs(juce::Span<uint16_t const> glyphs, juce::Span<juce::Point<float> const> positions, juce::AffineTransform const& transform);

    void drawTexture(VZTexture::Ptr const& texture, juce::AffineTransform const& transform)
    {
        drawTexture(texture, transform, state().quality);
    }

    void drawTexture(VZTexture::Ptr const& texture, juce::AffineTransform const& transform, juce::Graphics::ResamplingQuality const quality)
    {
        addDraw(texture->getBounds().toFloat().transformedBy(transform), DrawCall::DrawTexture, texture, transform, state().colour, quality);
    }

    // The commands are behind each other in large blocks of memory that get reused, so adding one rarely allocates anything
    struct alignas(8) Command {
        DrawCall type;
        uint32_t size; // including the arguments, which come right after this
#if JUCE_DEBUG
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
        std::tuple<float, bool, juce::Rectangle<float>>* arguments; // of its command
        size_t firstArea; // in drawnAreas
        juce::Rectangle<float> bounds {};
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
        static_assert(!(isAnyOf<std::decay_t<Args>, int, double, juce::Rectangle<int>, juce::Line<int>> || ...), "Renderers only take floats");
        using Arguments = std::tuple<std::decay_t<Args>...>;
        static_assert(alignof(Arguments) <= alignof(Command));
        auto* command = allocate(type, sizeof(Arguments));
        auto* arguments = new (command + 1) Arguments(std::forward<Args>(args)...);
        if constexpr (!std::is_trivially_destructible_v<Arguments>)
            destructors.push_back({ arguments, [](void* object) { std::destroy_at(static_cast<Arguments*>(object)); } });
#if JUCE_DEBUG
        command->argumentTypes = &typeid(Arguments);
#endif
        if (type == DrawCall::DrawRecording || type == DrawCall::SetBlendMode)
            for (auto& layer : layers)
                layer.needsTexture = true;
        return arguments;
    }

    // Use this for everything that draws, with the area that it draws to
    template<typename... Args>
    void addDraw(juce::Rectangle<float> const& area, DrawCall const type, Args&&... args)
    {
        if (!layers.empty())
            addToLayers(area, area);
        add(type, std::forward<Args>(args)...);
    }

    // The bounds can be larger than the area, for text with letters that stick out of the line
    void addToLayers(juce::Rectangle<float> const& area, juce::Rectangle<float> const& bounds);

    static juce::Rectangle<float> getLineBounds(juce::Line<float> const& line, float const thickness)
    {
        return juce::Rectangle<float>(line.getStart(), line.getEnd()).expanded(thickness * 0.5f);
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
#if JUCE_DEBUG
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
    std::vector<juce::Rectangle<float>> drawnAreas; // by everything in a layer, in the coordinates of the window
    std::vector<juce::Rectangle<int>> visibleAreas; // everything is visible if this is empty
    bool canMove = false; // this gets drawn in another place, so the edges can end up in between pixels

    JUCE_DECLARE_NON_COPYABLE(VZGraphics)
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
    float recordedScale = 0.0f; // 0 if it needs to be drawn again, also if it got repainted while drawing
};
