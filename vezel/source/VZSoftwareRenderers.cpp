/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <mutex>
#include <unordered_map>

// Renderers that don't use the GPU

// The sizes come from the fragment shader. The dashes are in the middle of every period, including their round ends
template<typename Renderer>
static void drawDashes(Renderer& renderer, Line<float> const line, float const thickness, float const dashLength)
{
    Path path;
    path.startNewSubPath(line.getStart());
    path.lineTo(line.getEnd());

    auto const width = thickness * 0.9f;
    auto const dash = jmax(0.01f, dashLength - width);
    renderer.strokeDashes(path, width, dash, 2.0f * dashLength - dash);
}

// Turns text into paths. JUCE's software renderer can't draw text on more than one thread, but this can
class VZTextOutlines final {
public:
    struct Outline {
        Path path;
        std::vector<std::pair<VZGraphics::GlyphShape const*, AffineTransform>> images; // of emoji
    };

    // Accepts both VZGraphics::Text and GlyphRun. The outline stays valid until the next frame
    Outline const& get(auto const& text)
    {
        Key key { getContents(text), text.font, text.font.getTypefacePtr() };
        auto& entry = getEntry(std::move(key));

        // Tiles can lay out different labels in parallel. Only tiles sharing this label need to wait.
        std::call_once(entry.ready, [&] {
            auto& outline = entry.outline;
            std::vector<VZGraphics::GlyphShape const*> glyphOutlines;
            auto const layout = text.layout([&](Typeface const& typeface, uint32_t const fontId, int const number) {
                glyphOutlines.push_back(&getGlyph(typeface, fontId, number));
                return static_cast<int>(glyphOutlines.size() - 1);
            });
            for (auto const& [index, x, y, scaleX, scaleY] : layout) {
                AffineTransform const transform(scaleX, 0.0f, x, 0.0f, scaleY, y);
                auto const& shape = *glyphOutlines[index];
                outline.path.addPath(shape.outline, transform);
                if (shape.image.isValid())
                    outline.images.emplace_back(&shape, transform);
            }
        });
        return entry.outline;
    }

    // Most text stays the same, so this only makes space by removing what the last frame didn't draw
    void beginFrame()
    {
        if (texts.size() > maxTexts)
            std::erase_if(texts, [this](auto const& text) { return text.second.lastFrame != frame; });
        frame++;
    }

private:
    struct Key {
        std::string contents;
        Font font;
        Typeface::Ptr typeface; // equal fonts can have different ones, if the default typeface changes

        bool operator==(Key const&) const = default;
    };

    struct KeyHash {
        size_t operator()(Key const& key) const
        {
            return std::hash<std::string>()(key.contents);
        }
    };

    struct Entry {
        Outline outline;
        std::once_flag ready;
        uint64_t lastFrame = 0;
    };

    // Rehashing preserves references, and beginFrame() only removes entries between jobs.
    Entry& getEntry(Key&& key)
    {
        ScopedLock const sl(lock);
        auto& entry = texts[std::move(key)];
        entry.lastFrame = frame;
        return entry;
    }

    static std::string getBytes(auto const& values)
    {
        auto const bytes = std::as_bytes(std::span(values));
        return { reinterpret_cast<char const*>(bytes.data()), bytes.size() };
    }

    static std::string getContents(VZGraphics::Text const& text)
    {
        auto const& area = text.area;
        return getBytes(std::array { area.getX(), area.getY(), area.getWidth(), area.getHeight(), static_cast<float>(text.justification.getFlags()), text.useEllipsis ? 1.0f : 0.0f }) + text.text.toStdString();
    }

    static std::string getContents(VZGraphics::GlyphRun const& run)
    {
        return getBytes(run.numbers) + getBytes(run.positions);
    }

    VZGraphics::GlyphShape const& getGlyph(Typeface const& typeface, uint32_t const fontId, int const number)
    {
        ScopedLock const sl(lock);
        auto const [it, isNew] = glyphs.try_emplace(static_cast<uint64_t>(fontId) << 32 | static_cast<uint32_t>(number));
        if (isNew)
            it->second = VZGraphics::getGlyphShape(typeface, number);
        return it->second;
    }

    static constexpr size_t maxTexts = 2048;

    CriticalSection lock;
    std::unordered_map<uint64_t, VZGraphics::GlyphShape> glyphs;
    std::unordered_map<Key, Entry, KeyHash> texts;
    uint64_t frame = 0;
};

// Draws with juce::Graphics. Shapes that need a shader on the GPU are made of paths here, their sizes and shapes come from the fragment shader
class VZFallbackRenderer final {
public:
    // Pass the outlines when drawing on another thread than the message thread
    explicit VZFallbackRenderer(Graphics& g, VZTextOutlines* outlines = nullptr)
        : graphics(g)
        , textOutlines(outlines)
    {
    }

    void draw(VZGraphics const& commands)
    {
        commands.replay(*this);
    }

    void save()
    {
        graphics.saveState();
    }

    void restore()
    {
        graphics.restoreState();
    }

    void beginLayer(float const opacity, bool, Rectangle<float> const&)
    {
        graphics.beginTransparencyLayer(opacity);
    }

    void endLayer()
    {
        graphics.endTransparencyLayer();
    }

    void addTransform(AffineTransform const& transform)
    {
        graphics.addTransform(transform);
    }

    // Nothing can set one with JUCE 8
    void setBlendMode([[maybe_unused]] BlendMode const mode)
    {
#if JUCE_MAJOR_VERSION >= 9
        graphics.setImageBlendMode(mode);
#endif
    }

    void reduceClip(Rectangle<float> const area, float const radius)
    {
        // JUCE is a lot faster with whole rectangles
        auto const wholeArea = area.toNearestInt();
        if (radius <= 0.0f && wholeArea.toFloat() == area)
            graphics.reduceClipRegion(wholeArea);
        else
            graphics.reduceClipRegion(getRoundedRectangle(area, radius));
    }

    void clipToPath(Path const& path)
    {
        graphics.reduceClipRegion(path);
    }

    void clipToRectangles(RectangleList<int> const& areas)
    {
        graphics.reduceClipRegion(areas);
    }

    void excludeClip(Rectangle<float> const& area, Rectangle<float> const&)
    {
        graphics.excludeClipRegion(area.toNearestInt());
    }

    void clipToImage(VZTexture::Ptr const& texture, AffineTransform const& transform)
    {
        graphics.reduceClipRegion(texture->getImage(), transform);
    }

    void setColour(Colour const colour)
    {
        graphics.setColour(colour);
    }

    void setGradient(ColourGradient const& gradient, AffineTransform const& transform, float const opacity)
    {
        setFill(gradient, transform, opacity);
    }

    void setTiledImage(VZTexture::Ptr const& texture, AffineTransform const& transform, float const opacity)
    {
        setFill(FillType(texture->getImage(), AffineTransform()), transform, opacity);
    }

    void fillPath(Path const& path, AffineTransform const& transform)
    {
        graphics.fillPath(path, transform);
    }

    void strokePath(Path const& path, PathStrokeType const& type, AffineTransform const& transform)
    {
        if (!graphics.isClipEmpty())
            graphics.strokePath(path, type, transform);
    }

    void drawLine(Line<float> const line, float const thickness)
    {
        graphics.drawLine(line, thickness);
    }

    void drawDashedLine(Line<float> const line, float const thickness, float const dashLength)
    {
        drawDashes(*this, line, thickness, dashLength);
    }

    void fillRect(Rectangle<float> const area)
    {
        graphics.fillRect(area);
    }

    void strokeRect(Rectangle<float> const area, float const thickness)
    {
        graphics.drawRect(area, thickness);
    }

    void fillRoundedRect(Rectangle<float> const area, float const radius)
    {
        graphics.fillRoundedRectangle(area, radius);
    }

    void strokeRoundedRect(Rectangle<float> const area, float const radius, float const thickness)
    {
        if (canSeeOutline(area, thickness))
            graphics.drawRoundedRectangle(area, radius, thickness);
    }

    void fillEllipse(Rectangle<float> const area)
    {
        graphics.fillEllipse(area);
    }

    void strokeEllipse(Rectangle<float> const area, float const thickness)
    {
        if (canSeeOutline(area, thickness))
            graphics.drawEllipse(area, thickness);
    }

    void drawRoundedRect(Rectangle<float> const area, float const radius, Colour const fill, Colour const outline)
    {
        Graphics::ScopedSaveState const state(graphics);
        if (!clipToShape(area))
            return;

        // Goes on underneath an opaque outline, so you don't see a gap in between them
        auto const inset = fill == outline ? 0.0f : outline.isOpaque() ? 0.5f : 1.0f;
        graphics.setColour(fill);
        if (!fill.isTransparent())
            graphics.fillPath(getRoundedRectangle(area.reduced(inset), radius - inset));
        if (fill != outline && !outline.isTransparent()) {
            graphics.setColour(outline);
            graphics.strokePath(getRoundedRectangle(area.reduced(0.5f), radius - 0.5f), PathStrokeType(1.0f));
        }
    }

    void drawShadow(Rectangle<float> const area, float const radius, float const blur, Colour const colour)
    {
        // Layers rectangles on top of each other to blur the edge
        Graphics::ScopedSaveState const state(graphics);
        auto const feather = jmax(1.0f, blur);
        auto const numSteps = jlimit(4, 16, roundToInt(feather * getPixelScale()));

        auto currentAlpha = 0.0f;
        for (int i = numSteps - 1; i >= 0; i--) {
            auto const alpha = colour.getFloatAlpha() * (1.0f - (i + 0.5f) / numSteps);
            auto const distance = feather * ((i + 1.0f) / numSteps - 0.5f);

            // The layers behind this one already have some opacity, so only add what's missing
            graphics.setColour(colour.withAlpha(jlimit(0.0f, 1.0f, (alpha - currentAlpha) / (1.0f - currentAlpha))));
            graphics.fillPath(getRoundedRectangle(area.expanded(distance), radius + distance));
            currentAlpha = alpha;
        }
    }

    void drawDotGrid(Rectangle<float> const area, float const spacing, float const majorInterval, float const radius, Colour const background, Colour const dots, Colour const majorDots)
    {
        Graphics::ScopedSaveState const state(graphics);
        graphics.setColour(background);
        graphics.fillRect(area);

        auto const interval = static_cast<int>(majorInterval);
        auto const visible = area.getIntersection(graphics.getClipBounds().toFloat()).expanded(radius) / spacing;
        for (int y = static_cast<int>(std::ceil(visible.getY())); y <= visible.getBottom(); y++) {
            for (int x = static_cast<int>(std::ceil(visible.getX())); x <= visible.getRight(); x++) {
                auto const isMajorColumn = x % interval == 0, isMajorRow = y % interval == 0;
                if (isMajorColumn || isMajorRow) {
                    graphics.setColour(isMajorColumn && isMajorRow ? majorDots : dots);
                    graphics.fillEllipse(Rectangle<float>(radius * 2.0f, radius * 2.0f).withCentre({ x * spacing, y * spacing }));
                }
            }
        }
    }

    // The fallback already drew these while recording
    void fillWithShader(size_t, Rectangle<float>, Rectangle<float>, VZShader::Parameters const&) { }
    void strokeWithShader(size_t, std::shared_ptr<Path const> const&, float, VZShader::Parameters const&) { }

    void drawTexture(VZTexture::Ptr const& texture, AffineTransform const& transform, Colour const colour, Graphics::ResamplingQuality const quality)
    {
        auto const& image = texture->getImage();

        // JUCE's software renderer is very slow at clipping a big region to an image
        Graphics::ScopedSaveState const state(graphics);
        if (texture->isAlphaOnly())
            graphics.reduceClipRegion(image.getBounds().toFloat().transformedBy(transform).getSmallestIntegerContainer());

        graphics.setColour(colour);
        graphics.setImageResamplingQuality(quality);
        graphics.drawImageTransformed(image, transform, texture->isAlphaOnly());
    }

    void drawString(VZGraphics::Text const& text)
    {
        if (textOutlines) {
            // Every tile replays the whole recording. Skip distant labels before doing any layout,
            // leaving room for glyphs that extend past the text area.
            auto const margin = text.font.getHeight();
            if (graphics.clipRegionIntersects(text.area.expanded(margin * text.font.getHorizontalScale(), margin).getSmallestIntegerContainer()))
                drawOutline(text, {});
            return;
        }

        graphics.setFont(text.font);
        graphics.drawText(text.text, text.area, text.justification, text.useEllipsis);
    }

    void drawGlyphRun(VZGraphics::GlyphRun const& run, AffineTransform const& transform)
    {
        if (textOutlines) {
            drawOutline(run, transform);
            return;
        }

        graphics.setFont(run.font);
        graphics.getInternalContext().drawGlyphs({ run.numbers.data(), run.numbers.size() }, { run.positions.data(), run.positions.size() }, transform);
    }

    // For drawDashes()
    float getPixelScale() const
    {
        return graphics.getInternalContext().getPhysicalPixelScaleFactor();
    }

    void setFill(FillType const& fill)
    {
        graphics.setFillType(fill);
    }

    void strokeDashes(Path const& path, float const width, float const dashLength, float const gapLength)
    {
        float const lengths[] = { 0.0f, gapLength * 0.5f, dashLength, gapLength * 0.5f };
        Path dashes;
        PathStrokeType(width, PathStrokeType::curved, PathStrokeType::rounded).createDashedStroke(dashes, path, lengths, 4, {}, getPixelScale());
        graphics.fillPath(dashes);
    }

private:
    // JUCE uses less memory and time for a shape if the clip region is small. Returns false if you can't see the shape at all
    bool clipToShape(Rectangle<float> const area)
    {
        return graphics.reduceClipRegion(area.getSmallestIntegerContainer());
    }

    // JUCE calculates the whole outline before it looks at the clip region. Sharp corners can stick out by about 3 times the thickness
    bool canSeeOutline(Rectangle<float> const area, float const thickness) const
    {
        return graphics.clipRegionIntersects(area.expanded(thickness * 4.0f).getSmallestIntegerContainer());
    }

    void drawOutline(auto const& text, AffineTransform const& transform)
    {
        if (graphics.isClipEmpty())
            return;

        auto const& [outline, images] = textOutlines->get(text);
        Graphics::ScopedSaveState const state(graphics);
        for (auto const& [shape, position] : images)
            graphics.drawImageTransformed(shape->image, RectanglePlacement(RectanglePlacement::stretchToFit).getTransformToFit(shape->image.getBounds().toFloat(), shape->imageArea).followedBy(position).followedBy(transform));
        if (clipToShape(outline.getBoundsTransformed(transform)))
            graphics.fillPath(outline, transform);
    }

    void setFill(FillType fill, AffineTransform const& transform, float const opacity)
    {
        fill.transform = transform;
        fill.setOpacity(opacity);
        graphics.setFillType(fill);
    }

    static Path getRoundedRectangle(Rectangle<float> const area, float const radius)
    {
        Path path;
        if (radius > 0.0f)
            path.addRoundedRectangle(area, radius);
        else
            path.addRectangle(area);
        return path;
    }

    Graphics& graphics;
    VZTextOutlines* const textOutlines;

    JUCE_DECLARE_NON_COPYABLE(VZFallbackRenderer)
};

// Draws with JUCE's software renderer on a few threads, in tiles that the message thread shows when all of them are finished
class VZThreadedRenderer final : private AsyncUpdater {
public:
    // Calls the function on the message thread when there is something new to show, with the time it took in milliseconds
    explicit VZThreadedRenderer(std::function<void(double)> onFinish)
        : finished(std::move(onFinish))
    {
    }

    ~VZThreadedRenderer() override
    {
        pool.removeAllJobs(true, -1);
        cancelPendingUpdate();
    }

    bool isBusy() const
    {
        return !newTiles.empty();
    }

    Rectangle<int> getBounds() const
    {
        return bounds;
    }

    // Everything is in physical pixels. The graphics have to stay the same until it's finished
    void draw(VZGraphics const& graphics, float const scale, Rectangle<int> const newBounds, std::vector<Rectangle<int>> const& damage)
    {
        jassert(!isBusy() && (newBounds == bounds || damage.front() == newBounds));
        bounds = newBounds;

        // With smaller tiles, too many shapes have to be drawn more than once
        auto const tileSize = roundToInt(512 * scale);
        for (int y = 0; y < bounds.getHeight(); y += tileSize) {
            for (int x = 0; x < bounds.getWidth(); x += tileSize) {
                Tile tile { .bounds = Rectangle<int>(x, y, tileSize, tileSize).getIntersection(bounds) };
                for (auto const& area : damage)
                    tile.damage.add(area.getIntersection(tile.bounds));
                if (tile.damage.isEmpty())
                    continue;

                // Keep the pixels that don't change
                auto const old = std::ranges::find(tiles, tile.bounds, &Tile::bounds);
                if (old != tiles.end() && !tile.damage.containsRectangle(tile.bounds))
                    tile.image = old->image;
                newTiles.push_back(std::move(tile));
            }
        }

        textOutlines.beginFrame();
        nextTile = 0;
        auto const numJobs = jmin(pool.getNumThreads(), static_cast<int>(newTiles.size()));
        numActiveJobs = numJobs;
        auto const startTime = Time::getMillisecondCounterHiRes();
        for (int i = 0; i < numJobs; i++) {
            pool.addJob([this, &graphics, scale, startTime] {
                for (size_t tile = nextTile++; tile < newTiles.size(); tile = nextTile++)
                    drawTile(newTiles[tile], graphics, scale);
                if (--numActiveJobs == 0) {
                    renderTime = Time::getMillisecondCounterHiRes() - startTime;
                    triggerAsyncUpdate();
                }
            });
        }
    }

    // Shows the last finished tiles, in physical pixels
    void paint(Graphics& g) const
    {
        g.setImageResamplingQuality(Graphics::lowResamplingQuality);
        for (auto const& tile : tiles)
            if (g.clipRegionIntersects(tile.bounds))
                g.drawImageAt(tile.image, tile.bounds.getX(), tile.bounds.getY());
    }

private:
    struct Tile {
        Rectangle<int> bounds;
        RectangleList<int> damage;
        Image image;
    };

    void drawTile(Tile& tile, VZGraphics const& graphics, float const scale)
    {
        tile.image = tile.image.isValid() ? tile.image.createCopy() : Image(Image::ARGB, tile.bounds.getWidth(), tile.bounds.getHeight(), true, SoftwareImageType());

        auto const origin = -tile.bounds.getPosition();
        tile.damage.offsetAll(origin);
        LowLevelGraphicsSoftwareRenderer context(tile.image, origin, tile.damage);
        Graphics g(context);
        g.addTransform(AffineTransform::scale(scale));
        VZFallbackRenderer(g, &textOutlines).draw(graphics);
    }

    void handleAsyncUpdate() override
    {
        std::erase_if(tiles, [this](Tile const& tile) {
            return !bounds.contains(tile.bounds) || std::ranges::any_of(newTiles, [&](Tile const& newTile) { return newTile.bounds.intersects(tile.bounds); });
        });
        std::ranges::move(newTiles, std::back_inserter(tiles));
        newTiles.clear();
        finished(renderTime);
    }

    std::function<void(double)> const finished;
    double renderTime = 0.0;
    Rectangle<int> bounds;
    std::vector<Tile> tiles, newTiles; // on the screen, and the ones that are being drawn
    VZTextOutlines textOutlines;
    std::atomic<size_t> nextTile = 0;
    std::atomic<int> numActiveJobs = 0;
    ThreadPool pool { ThreadPoolOptions().withThreadName("Vezel Software Renderer").withNumberOfThreads(jlimit(1, 4, SystemStats::getNumCpus() / 2)) };
};

// Turns everything into SVG code
class VZSVGRenderer final {
public:
    // The image shows this area
    explicit VZSVGRenderer(Rectangle<int> const area)
        : documentArea(area)
    {
        states.push_back({ .clip = area.toFloat() });
    }

    String toString() const
    {
        auto const viewBox = String(documentArea.getX()) + " " + String(documentArea.getY()) + " " + String(documentArea.getWidth()) + " " + String(documentArea.getHeight());
        return "<svg xmlns=\"http://www.w3.org/2000/svg\"" + attribute("width", String(documentArea.getWidth())) + attribute("height", String(documentArea.getHeight())) + attribute("viewBox", viewBox) + ">\n"
            + "<defs>\n" + glyphs.toString() + "</defs>\n" + elements.toString() + String::repeatedString("</g>\n", static_cast<int>(numOpenGroups)) + "</svg>\n";
    }

    void draw(VZGraphics const& graphics)
    {
        graphics.replay(*this);
    }

    void save()
    {
        states.push_back(state());
    }

    void restore()
    {
        states.pop_back();
        while (groups.size() > state().numGroups) {
            // Groups without anything in them were never opened
            if (numOpenGroups == groups.size()) {
                elements << "</g>\n";
                numOpenGroups--;
            }
            groups.pop_back();
        }
    }

    void addTransform(AffineTransform const& transform)
    {
        if (transform.isIdentity())
            return;

        state().transform = transform.followedBy(state().transform);
        addGroup("<g" + getTransform(transform) + ">");
    }

    void beginLayer(float const opacity, bool, Rectangle<float> const&)
    {
        states.push_back(state());
        addGroup("<g" + attribute("opacity", number(opacity, 3)) + ">");
    }

    void endLayer()
    {
        restore();
    }

    void setBlendMode(BlendMode)
    {
    }

    void reduceClip(Rectangle<float> const area, float const radius)
    {
        state().clip = state().clip.getIntersection(area.transformedBy(state().transform));
        addClip("<rect" + getRoundedArea(area, radius) + "/>");
    }

    void clipToPath(Path const& path)
    {
        state().clip = state().clip.getIntersection(path.getBounds().transformedBy(state().transform));
        addClip("<path" + getPathData(path) + (path.isUsingNonZeroWinding() ? "" : " clip-rule=\"evenodd\"") + "/>");
    }

    void clipToRectangles(RectangleList<int> const& areas)
    {
        clipToPath(areas.toPath());
    }

    void excludeClip(Rectangle<float> const& area, Rectangle<float> const& clipBounds)
    {
        RectangleList<int> remaining(clipBounds.toNearestInt());
        remaining.subtract(area.toNearestInt());
        clipToRectangles(remaining);
    }

    void clipToImage(VZTexture::Ptr const& texture, AffineTransform const& transform)
    {
        auto const id = getId("mask");
        auto const area = texture->getImage().getBounds().toFloat().transformedBy(transform);
        addGroup("<mask" + attribute("id", id) + getArea(area) + " maskUnits=\"userSpaceOnUse\">" + getImage(getColoured(texture->getImage(), Colours::white), transform, 1.0f)
            + "</mask><g" + attribute("mask", "url(#" + id + ")") + ">");
    }

    void setColour(Colour const colour)
    {
        setFill(colour);
    }

    void setGradient(ColourGradient gradient, AffineTransform const& transform, float const opacity)
    {
        gradient.multiplyOpacity(opacity);
        FillType fill(gradient);
        fill.transform = transform;
        setFill(fill);
    }

    void setTiledImage(VZTexture::Ptr const& texture, AffineTransform const& transform, float const opacity)
    {
        FillType fill(texture->getImage(), transform);
        fill.setOpacity(opacity);
        setFill(fill);
    }

    void fillPath(Path const& path, AffineTransform const& transform)
    {
        if (!path.isEmpty())
            fill("<path" + getPathData(path, transform) + (path.isUsingNonZeroWinding() ? "" : " fill-rule=\"evenodd\""));
    }

    void strokePath(Path const& path, PathStrokeType const& type, AffineTransform const& transform)
    {
        stroke("<path" + getPathData(path, transform), type);
    }

    void drawLine(Line<float> const line, float const thickness)
    {
        Path path;
        path.startNewSubPath(line.getStart());
        path.lineTo(line.getEnd());
        strokePath(path, PathStrokeType(thickness), {});
    }

    void drawDashedLine(Line<float> const line, float const thickness, float const dashLength)
    {
        drawDashes(*this, line, thickness, dashLength);
    }

    void fillRect(Rectangle<float> const area)
    {
        fill("<rect" + getArea(area));
    }

    void strokeRect(Rectangle<float> const area, float const thickness)
    {
        stroke("<rect" + getArea(area.reduced(thickness * 0.5f)), PathStrokeType(thickness));
    }

    void fillRoundedRect(Rectangle<float> const area, float const radius)
    {
        fill("<rect" + getRoundedArea(area, radius));
    }

    void strokeRoundedRect(Rectangle<float> const area, float const radius, float const thickness)
    {
        stroke("<rect" + getRoundedArea(area, radius), PathStrokeType(thickness));
    }

    void fillEllipse(Rectangle<float> const area)
    {
        fill("<ellipse" + getEllipse(area));
    }

    void strokeEllipse(Rectangle<float> const area, float const thickness)
    {
        stroke("<ellipse" + getEllipse(area), PathStrokeType(thickness));
    }

    void drawRoundedRect(Rectangle<float> const area, float const radius, Colour const fillColour, Colour const outline)
    {
        auto const addRect = [&](float const inset, String const& colours) {
            add("<rect" + getRoundedArea(area.reduced(inset), radius - inset) + colours + "/>");
        };

        // The outline is on the inside, and has a thickness of 1. If it's transparent, you don't see the fill behind it
        if (fillColour == outline) {
            addRect(0.0f, getColour("fill", fillColour));
        } else if (outline.isOpaque() || fillColour.isTransparent()) {
            addRect(0.5f, getColour("fill", fillColour) + getColour("stroke", outline));
        } else {
            addRect(1.0f, getColour("fill", fillColour));
            if (!outline.isTransparent())
                addRect(0.5f, " fill=\"none\"" + getColour("stroke", outline));
        }
    }

    void drawShadow(Rectangle<float> const area, float const radius, float const blur, Colour const colour)
    {
        // This deviation gives the edge about the same slope as on the GPU, where it fades out over the length of the blur
        auto const id = getId("blur");
        add("<filter" + attribute("id", id) + getArea(area.expanded(blur)) + " filterUnits=\"userSpaceOnUse\"><feGaussianBlur" + attribute("stdDeviation", number(blur * 0.29f)) + "/></filter>");
        add("<rect" + getRoundedArea(area, radius) + getColour("fill", colour) + attribute("filter", "url(#" + id + ")") + "/>");
    }

    void drawDotGrid(Rectangle<float> const area, float const spacing, float const majorInterval, float const radius, Colour const background, Colour const dots, Colour const majorDots)
    {
        // The dots are in the middle of every cell, because a pattern cuts off what's outside of it
        auto const id = getId("dots");
        auto const size = spacing * majorInterval;
        auto pattern = "<pattern" + attribute("id", id) + getArea({ spacing * -0.5f, spacing * -0.5f, size, size }) + " patternUnits=\"userSpaceOnUse\">";
        auto const addDot = [&](int const x, int const y, Colour const colour) {
            pattern << "<circle" << attribute("cx", number((x + 0.5f) * spacing)) << attribute("cy", number((y + 0.5f) * spacing)) << attribute("r", number(radius)) << getColour("fill", colour) << "/>";
        };
        addDot(0, 0, majorDots);
        for (int i = 1; i < majorInterval; i++) {
            addDot(i, 0, dots);
            addDot(0, i, dots);
        }
        add("<rect" + getArea(area) + getColour("fill", background) + "/>");
        add(pattern + "</pattern>");
        add("<rect" + getArea(area) + attribute("fill", "url(#" + id + ")") + "/>");
    }

    // The fallback already drew these while recording
    void fillWithShader(size_t, Rectangle<float>, Rectangle<float>, VZShader::Parameters const&) { }
    void strokeWithShader(size_t, std::shared_ptr<Path const> const&, float, VZShader::Parameters const&) { }

    void drawTexture(VZTexture::Ptr const& texture, AffineTransform const& transform, Colour const colour, Graphics::ResamplingQuality const quality)
    {
        auto image = texture->getImage();
        auto const isAlphaOnly = texture->isAlphaOnly();
        if (isAlphaOnly)
            image = getColoured(image, colour);
        add(getImage(image, transform, isAlphaOnly ? 1.0f : colour.getFloatAlpha(), quality == Graphics::lowResamplingQuality));
    }

    // Text turns into outlines, so it looks the same without the font
    void drawString(VZGraphics::Text const& text)
    {
        drawGlyphs(text, {});
    }

    void drawGlyphRun(VZGraphics::GlyphRun const& run, AffineTransform const& transform)
    {
        drawGlyphs(run, transform);
    }

    void setFill(FillType const& fill)
    {
        state().fill = fill;
    }

    void strokeDashes(Path const& path, float const width, float const dashLength, float const gapLength)
    {
        stroke("<path" + getPathData(path), PathStrokeType(width, PathStrokeType::curved, PathStrokeType::rounded),
            attribute("stroke-dasharray", number(dashLength) + " " + number(gapLength)) + attribute("stroke-dashoffset", number(dashLength + gapLength * 0.5f)));
    }

private:
    struct State {
        Rectangle<float> clip; // in the coordinates of the image
        AffineTransform transform;
        FillType fill;
        size_t numGroups = 0;
    };

    State& state()
    {
        return states.back();
    }

    String getId(char const* type)
    {
        return type + String(++lastId);
    }

    static Image getColoured(Image const& alphaImage, Colour const colour)
    {
        Image filled(Image::ARGB, alphaImage.getWidth(), alphaImage.getHeight(), true);
        Graphics g(filled);
        g.setColour(colour);
        g.drawImageAt(alphaImage, 0, 0, true);
        return filled;
    }

    String getFill(char const* property)
    {
        auto const& fill = state().fill;
        if (fill.isColour())
            return getColour(property, fill.colour);

        auto const id = getId("fill");
        if (fill.isGradient()) {
            auto const& gradient = *fill.gradient;
            auto const start = gradient.point1, end = gradient.point2; // often between 0 and 1, so these need more decimals
            auto const type = String(gradient.isRadial ? "radialGradient" : "linearGradient");
            auto definition = "<" + type + attribute("id", id) + " gradientUnits=\"userSpaceOnUse\"";
            if (auto const [centre, radius] = getGradientCircle(gradient); gradient.isRadial)
                definition << attribute("cx", number(centre.x, 5)) << attribute("cy", number(centre.y, 5)) << attribute("r", number(radius, 5)) << attribute("fx", number(start.x, 5)) << attribute("fy", number(start.y, 5));
            else
                definition << attribute("x1", number(start.x, 5)) << attribute("y1", number(start.y, 5)) << attribute("x2", number(end.x, 5)) << attribute("y2", number(end.y, 5));
            definition << (fill.transform.isIdentity() ? String() : getTransform(fill.transform, "gradientTransform")) << ">";
            for (int i = 0; i < gradient.getNumColours(); i++) {
                auto const colour = gradient.getColour(i);
                definition << "<stop" << attribute("offset", number(static_cast<float>(gradient.getColourPosition(i)), 3)) << attribute("stop-color", getHex(colour)) << attribute("stop-opacity", number(colour.getFloatAlpha(), 3)) << "/>";
            }
            add(definition + "</" + type + ">");
        } else {
            add("<pattern" + attribute("id", id) + getArea(fill.image.getBounds().toFloat()) + getTransform(fill.transform, "patternTransform") + " patternUnits=\"userSpaceOnUse\">" + getImage(fill.image, {}, fill.getOpacity()) + "</pattern>");
        }
        return attribute(property, "url(#" + id + ")");
    }

    void add(String const& element)
    {
        if (state().clip.isEmpty())
            return;

        for (; numOpenGroups < groups.size(); numOpenGroups++)
            elements << groups[numOpenGroups] << "\n";
        elements << element << "\n";
    }

    void addGroup(String const& group)
    {
        groups.push_back(group);
        state().numGroups++;
    }

    void addClip(String const& shape)
    {
        auto const id = getId("clip");
        addGroup("<clipPath" + attribute("id", id) + ">" + shape + "</clipPath><g" + attribute("clip-path", "url(#" + id + ")") + ">");
    }

    int getGlyphIndex(Typeface const& typeface, uint32_t const fontId, int const glyph)
    {
        auto const [it, isNew] = glyphIndices.try_emplace(static_cast<uint64_t>(fontId) << 32 | static_cast<uint32_t>(glyph), -1);
        if (isNew) {
            auto const [outline, image, imageArea] = VZGraphics::getGlyphShape(typeface, glyph);
            if (image.isValid()) {
                it->second = numGlyphs++;
                auto const transform = RectanglePlacement(RectanglePlacement::stretchToFit).getTransformToFit(image.getBounds().toFloat(), imageArea * glyphSize);
                glyphs << "<g" << attribute("id", "g" + String(it->second)) << ">" << getImage(image, transform, 1.0f) << "</g>\n";
            } else if (!outline.isEmpty()) {
                it->second = numGlyphs++;
                glyphs << "<path" << attribute("id", "g" + String(it->second)) << getPathData(outline, AffineTransform::scale(glyphSize), 0) << "/>\n";
            }
        }
        return it->second;
    }

    template<typename Text>
    void drawGlyphs(Text const& text, AffineTransform const& transform)
    {
        if (state().fill.isInvisible() || state().clip.isEmpty())
            return;

        // Every glyph moves the fill as well, so this only works with a colour
        if (!state().fill.isColour()) {
            fillPath(VZTextOutlines().get(text).path, transform);
            return;
        }

        auto const line = text.layout([this](Typeface const& typeface, uint32_t const fontId, int const glyph) { return getGlyphIndex(typeface, fontId, glyph); });
        size_t i = 0;
        while (i < line.size()) {
            // Glyphs of the same size go into one group. The size can change if a character comes from another font
            auto const& first = line[i];
            auto const scale = AffineTransform::scale(first.scaleX / glyphSize, first.scaleY / glyphSize);
            String uses;
            for (; i < line.size() && line[i].scaleX == first.scaleX && line[i].scaleY == first.scaleY; i++) {
                auto const& glyph = line[i];
                if (glyph.index < 0)
                    continue;

                auto const position = Point<float>(glyph.x, glyph.y).transformedBy(scale.inverted());
                uses << "<use" << attribute("href", "#g" + String(glyph.index)) << attribute("x", number(position.x, 0)) << attribute("y", number(position.y, 0)) << "/>";
            }
            if (uses.isNotEmpty())
                add("<g" + getFill("fill") + getTransform(scale.followedBy(transform)) + ">" + uses + "</g>");
        }
    }

    void fill(String const& element)
    {
        if (!state().fill.isInvisible())
            add(element + getFill("fill") + "/>");
    }

    void stroke(String const& element, PathStrokeType const& type, String const& dashes = {})
    {
        if (state().fill.isInvisible())
            return;

        auto const joint = type.getJointStyle();
        auto const end = type.getEndStyle();
        add(element + " fill=\"none\"" + getFill("stroke") + attribute("stroke-width", number(type.getStrokeThickness()))
            + (joint == PathStrokeType::curved ? " stroke-linejoin=\"round\"" : joint == PathStrokeType::beveled ? " stroke-linejoin=\"bevel\"" : attribute("stroke-miterlimit", number(getMiterLimit(type))))
            + (end == PathStrokeType::rounded ? " stroke-linecap=\"round\"" : end == PathStrokeType::square ? " stroke-linecap=\"square\"" : "") + dashes + "/>");
    }

    static String number(float const value, int const decimals = 2)
    {
        if (decimals == 0)
            return String(roundToInt(value));

        auto const text = String(value, decimals);
        return text.containsChar('.') ? text.trimCharactersAtEnd("0").trimCharactersAtEnd(".") : text;
    }

    static String attribute(String const& name, String const& value)
    {
        return " " + name + "=\"" + value + "\"";
    }

    static String getTransform(AffineTransform const& t, String const& name = "transform")
    {
        if (t.isOnlyTranslation())
            return attribute(name, "translate(" + number(t.mat02) + " " + number(t.mat12) + ")");

        // The origin of a canvas is far away, so rounding the scale would move everything
        StringArray values;
        for (auto const value : { t.mat00, t.mat10, t.mat01, t.mat11, t.mat02, t.mat12 })
            values.add(number(value, 7));
        return attribute(name, "matrix(" + values.joinIntoString(" ") + ")");
    }

    static String getArea(Rectangle<float> const area)
    {
        return attribute("x", number(area.getX())) + attribute("y", number(area.getY())) + attribute("width", number(area.getWidth())) + attribute("height", number(area.getHeight()));
    }

    static String getRoundedArea(Rectangle<float> const area, float const cornerSize)
    {
        return getArea(area) + (cornerSize > 0.0f ? attribute("rx", number(jmin(cornerSize, area.getWidth() * 0.5f, area.getHeight() * 0.5f))) : String());
    }

    static String getEllipse(Rectangle<float> const area)
    {
        return attribute("cx", number(area.getCentreX())) + attribute("cy", number(area.getCentreY())) + attribute("rx", number(area.getWidth() * 0.5f)) + attribute("ry", number(area.getHeight() * 0.5f));
    }

    static String getHex(Colour const colour)
    {
        return "#" + colour.toDisplayString(false).toLowerCase();
    }

    static String getColour(String const& property, Colour const colour)
    {
        if (colour.isTransparent())
            return attribute(property, "none");

        return attribute(property, getHex(colour)) + (colour.isOpaque() ? String() : attribute(property + "-opacity", number(colour.getFloatAlpha(), 3)));
    }

    static String getPathData(Path const& path, AffineTransform const& transform = {}, int const decimals = 2)
    {
        MemoryOutputStream data;
        auto const add = [&](char const* command, std::initializer_list<Point<float>> const points) {
            if (!std::ranges::all_of(points, [](auto const& point) { return point.isFinite(); }))
                return;

            data << command;
            for (auto const& point : points) {
                auto const position = point.transformedBy(transform);
                data << (&point == points.begin() ? "" : " ") << number(position.x, decimals) << " " << number(position.y, decimals);
            }
        };
        for (Path::Iterator i(path); i.next();) {
            Point<float> const p1(i.x1, i.y1), p2(i.x2, i.y2), p3(i.x3, i.y3);
            switch (i.elementType) {
            case Path::Iterator::startNewSubPath: add("M", { p1 }); break;
            case Path::Iterator::lineTo: add("L", { p1 }); break;
            case Path::Iterator::quadraticTo: add("Q", { p1, p2 }); break;
            case Path::Iterator::cubicTo: add("C", { p1, p2, p3 }); break;
            case Path::Iterator::closePath: data << "Z"; break;
            }
        }
        return attribute("d", data.toString());
    }

    static String getImage(Image const& image, AffineTransform const& transform, float const opacity, bool const isPixelated = false)
    {
        MemoryOutputStream png, base64;
        PNGImageFormat().writeImageToStream(image, png);
        Base64::convertToBase64(base64, png.getData(), png.getDataSize());
        return "<image" + attribute("width", String(image.getWidth())) + attribute("height", String(image.getHeight())) + getTransform(transform) + (isPixelated ? " image-rendering=\"pixelated\"" : "")
            + (opacity < 1.0f ? attribute("opacity", number(opacity, 3)) : String()) + attribute("href", "data:image/png;base64," + base64.toString()) + "/>";
    }

    static constexpr float glyphSize = 1000.0f; // the font size of the outlines, so that text of any size can use them

    Rectangle<int> const documentArea;
    MemoryOutputStream elements, glyphs;
    std::unordered_map<uint64_t, int> glyphIndices; // -1 if there is nothing to draw
    int numGlyphs = 0;
    std::vector<String> groups; // around everything that gets added next, they open when that happens
    size_t numOpenGroups = 0;
    int lastId = 0;
    std::vector<State> states;

    JUCE_DECLARE_NON_COPYABLE(VZSVGRenderer)
};
