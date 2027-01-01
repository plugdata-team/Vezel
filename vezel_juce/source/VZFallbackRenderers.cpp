/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <unordered_map>

// Renderers that don't use the GPU

static double getMillisecondsSince(std::chrono::steady_clock::time_point const start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// Turns text into paths. JUCE's software renderer can't draw text on more than one thread, but this can
class VZTextOutlines final {
public:
    struct Outline {
        Path path;
        std::vector<std::pair<VZGraphics::GlyphShape const*, AffineTransform>> images; // of emoji
    };

    // Accepts both VZGraphics::Text and GlyphRun. The outline stays valid until the next frame, and starts at the position of the text
    Outline const& get(auto const& text)
    {
        Key key { getContents(text), text.font, text.font.getTypefacePtr() };
        auto& entry = getEntry(std::move(key));

        // Tiles can lay out different labels in parallel. Only tiles sharing this label need to wait.
        std::call_once(entry.ready, [&] {
            auto& outline = entry.outline;
            Point<float> origin;
            if constexpr (std::is_same_v<std::decay_t<decltype(text)>, VZGraphics::Text>)
                origin = text.area.getPosition();
            std::vector<VZGraphics::GlyphShape const*> glyphOutlines;
            auto const layout = text.layout([&](Font const& font, uint32_t const fontId, int const number) {
                glyphOutlines.push_back(&getGlyph(font, fontId, number));
                return static_cast<int>(glyphOutlines.size() - 1);
            });
            for (auto const& [index, x, y, scaleX, scaleY] : layout) {
                AffineTransform const transform(scaleX, 0.0f, x - origin.x, 0.0f, scaleY, y - origin.y);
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
        if (glyphSize > maxGlyphSize) {
            texts.clear();
            glyphs.clear();
            glyphSize = 0;
        }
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
        std::scoped_lock const sl(lock);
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
        return getBytes(std::array { area.getWidth(), area.getHeight(), static_cast<float>(text.justification.getFlags()), text.useEllipsis ? 1.0f : 0.0f }) + text.text.toStdString();
    }

    static std::string getContents(VZGraphics::GlyphRun const& run)
    {
        return getBytes(run.numbers) + getBytes(run.positions);
    }

    VZGraphics::GlyphShape const& getGlyph(Font const& font, uint32_t const fontId, int const number)
    {
        std::scoped_lock const sl(lock);
        auto const [it, isNew] = glyphs.try_emplace(static_cast<uint64_t>(fontId) << 32 | static_cast<uint32_t>(number));
        if (isNew) {
            it->second = VZGraphics::getGlyphShape(font, number);
            glyphSize += 4096 + static_cast<size_t>(it->second.image.getWidth()) * static_cast<size_t>(it->second.image.getHeight()) * 4; // outlines need about 4 KB
        }
        return it->second;
    }

    static constexpr size_t maxTexts = 2048;
    static constexpr size_t maxGlyphSize = 128 * 1024 * 1024; // in bytes

    std::mutex lock;
    std::unordered_map<uint64_t, VZGraphics::GlyphShape> glyphs;
    std::unordered_map<Key, Entry, KeyHash> texts;
    uint64_t frame = 0;
    size_t glyphSize = 0;
};

// JUCE's software renderer makes a table of every line of the clip region, also for tiny shapes. That's slow, and threads wait for each other to get the memory. This only uses the lines of the shape
class VZSoftwareContext final : public RenderingHelpers::StackBasedLowLevelGraphicsContext<RenderingHelpers::SoftwareRendererSavedState> {
public:
    VZSoftwareContext(Image const& image, Point<int> const origin, RectangleList<int> const& clip)
#if JUCE_VERSION >= 0x8000d
        : StackBasedLowLevelGraphicsContext(std::make_unique<SavedState>(image, clip, origin))
#else
        : StackBasedLowLevelGraphicsContext(new SavedState(image, clip, origin))
#endif
    {
    }

    std::unique_ptr<ImageType> getPreferredImageTypeForTemporaryImages() const override
    {
        return std::make_unique<SoftwareImageType>();
    }

    void fillPath(Path const& path, AffineTransform const& transform) override
    {
        auto const area = getVisibleArea(path, transform);
        if (area.isEmpty())
            return;

        auto* const shape = new SavedState::EdgeTableRegionType(area, path, stack->transform.getTransformWith(transform));
#if JUCE_MAJOR_VERSION >= 9
        stack->fillShape(*shape);
#else
        stack->fillShape(*shape, false);
#endif
    }

    void clipToPath(Path const& path, AffineTransform const& transform) override
    {
        if (stack->clip) {
            auto const area = getVisibleArea(path, transform);
            stack->cloneClipIfMultiplyReferenced();
            stack->clip = stack->clip->clipToRectangle(area);
        }
        stack->clipToPath(path, transform);
    }

private:
    using SavedState = RenderingHelpers::SoftwareRendererSavedState;

    // The part of the clip region with the path, in physical pixels
    Rectangle<int> getVisibleArea(Path const& path, AffineTransform const& transform) const
    {
        if (!stack->clip)
            return {};
        auto const bounds = path.getBoundsTransformed(stack->transform.getTransformWith(transform)).expanded(1.0f); // for rounding errors
        return bounds.getSmallestIntegerContainer().getIntersection(stack->clip->getClipBounds());
    }
};

// Keeps shadows as images that don't have to be scaled, because copying pixels is what JUCE does fastest
class VZShadowImages final {
public:
    struct Shadow {
        VZShadowMask mask;
        Colour colour;
        int imageType;
        Image pieces[3][3]; // rows of a rectangle, without the one in the middle. A path only has the first one
    };

    static constexpr int stretchedSize = 128; // of the pieces that repeat

    std::shared_ptr<Shadow const> get(std::span<VZGraphics::ShadowLayer const> const layers, float const cornerSize, Path const& path, float const scale, Colour const colour, ImageType const& type)
    {
        std::scoped_lock const sl(lock);
        auto const existing = std::ranges::find_if(shadows, [&](auto const& s) { return s->colour == colour && s->imageType == type.getTypeID() && s->mask.isFor(layers, cornerSize, path, scale); });
        if (existing != shadows.end())
            return *existing;

        auto const shadow = std::make_shared<Shadow>(Shadow { { layers, cornerSize, path, scale, false }, colour, type.getTypeID(), {} });
        auto& mask = shadow->mask;
        auto const columns = mask.getColumns(0.0f, static_cast<float>(mask.getWidth())), rows = mask.getRows(0.0f, static_cast<float>(mask.getHeight())); // large enough for all of it
        for (size_t row = 0; row < rows.size(); row++)
            for (size_t column = 0; column < columns.size(); column++)
                if (row != 1 || column != 1)
                    shadow->pieces[row][column] = createPiece(mask, columns[column], rows[row], colour, type);
        mask.clearPixels();

        auto const oldPixels = numPixels;
        for (auto const& row : shadow->pieces)
            for (auto const& piece : row)
                numPixels += static_cast<size_t>(piece.getWidth()) * piece.getHeight() + 2048; // for the image itself
        if (numPixels > maxPixels) {
            shadows.clear();
            numPixels -= oldPixels;
        }
        shadows.push_back(shadow);
        return shadow;
    }

private:
    static constexpr size_t maxPixels = 1 << 22; // 16 MB

    static Image createPiece(VZShadowMask const& mask, VZShadowMask::Part const& x, VZShadowMask::Part const& y, Colour const colour, ImageType const& type)
    {
        auto const getSize = [](VZShadowMask::Part const& part) { return part.maskStart != part.maskEnd ? static_cast<int>(part.maskEnd - part.maskStart) : part.start == part.end ? 0 : stretchedSize; };
        auto const getPixel = [](VZShadowMask::Part const& part, int const i) { return static_cast<int>(part.maskStart) + (part.maskStart == part.maskEnd ? 0 : i); };
        auto const width = getSize(x), height = getSize(y);
        if (width == 0 || height == 0)
            return {};

        Image image(Image::ARGB, width, height, false, type);
        Image::BitmapData const pixels(image, Image::BitmapData::writeOnly);
        for (int row = 0; row < height; row++) {
            auto const* source = mask.getPixels().data() + static_cast<size_t>(getPixel(y, row)) * mask.getWidth();
            for (int column = 0; column < width; column++)
                reinterpret_cast<PixelARGB*>(pixels.getPixelPointer(column, row))->set(colour.withAlpha(source[getPixel(x, column)]).getPixelARGB());
        }
        return image;
    }

    std::mutex lock;
    std::vector<std::shared_ptr<Shadow const>> shadows;
    size_t numPixels = 0;
};

// Draws with juce::Graphics. Shapes that need a shader on the GPU are made of paths here, their sizes and shapes come from the fragment shader
class VZFallbackRenderer final {
public:
    // Pass the outlines when drawing on another thread than the message thread
    explicit VZFallbackRenderer(Graphics& g, VZTextOutlines* outlines = nullptr)
        : graphics(g)
        , textOutlines(outlines)
        , transforms(1, AffineTransform::scale(getPixelScale()))
        , target(getVisiblePixels())
    {
    }

    VZFallbackRenderer(VZFallbackRenderer const&) = delete;

    void draw(VZGraphics const& commands)
    {
        commands.replay(*this);
    }

    void save()
    {
        graphics.saveState();
        transforms.push_back(transforms.back());
    }

    void restore()
    {
        graphics.restoreState();
        transforms.pop_back();
    }

    void beginLayer(float const opacity, bool, Rectangle<float> const&)
    {
        save();
        graphics.beginTransparencyLayer(opacity);
    }

    void endLayer()
    {
        graphics.endTransparencyLayer();
        restore();
    }

    void addTransform(AffineTransform const& transform)
    {
        graphics.addTransform(transform);
        transforms.back() = transform.followedBy(transforms.back());
    }

    void drawEffects(std::shared_ptr<VZEffectDrawing const> const& effects)
    {
        auto const& toPixels = transforms.back();
        auto const visible = getVisiblePixels().getIntersection(target).getSmallestIntegerContainer();
        auto const [passes, sourceTransform] = effects->getPlan(toPixels, visible, std::max({ 4096, 2 * visible.getWidth(), 2 * visible.getHeight() }), std::max(int64_t(4000000), int64_t(4) * visible.getWidth() * visible.getHeight()));
        if (passes.empty() || passes.back().area.isEmpty())
            return;

        auto const drawSource = [&](VZGraphics const& source, Rectangle<int> area) {
            Image image(Image::ARGB, area.getWidth(), area.getHeight(), true, SoftwareImageType());
            Graphics g(image);
            g.addTransform(sourceTransform.translated(-area.getPosition()));
            VZFallbackRenderer renderer(g, textOutlines);
            source.replay(renderer);
            return image;
        };

        Image const image(Image::ARGB, passes.back().area.getWidth(), passes.back().area.getHeight(), false, SoftwareImageType());
        VZEffectDrawing::render(passes, drawSource, image);
        Graphics::ScopedSaveState const state(graphics);
        graphics.setOpacity(1.0f);
        graphics.drawImageTransformed(image, AffineTransform::translation(passes.back().area.getPosition()).followedBy(toPixels.inverted()));
    }

    // Nothing can set one with JUCE 8
    void setBlendMode([[maybe_unused]] VZBlendMode const mode)
    {
#if JUCE_MAJOR_VERSION >= 9
        graphics.setImageBlendMode(static_cast<BlendMode>(mode));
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

    void clipToRectangles(std::span<Rectangle<int> const> const areas)
    {
        RectangleList<int> list;
        for (auto const& area : areas)
            list.add(area);
        graphics.reduceClipRegion(list);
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
        setFill(colour);
    }

    void setGradient(ColourGradient const& gradient, AffineTransform const& transform, float const opacity)
    {
#if JUCE_MAJOR_VERSION >= 9
        if (!gradient.isRadial && gradient.spreadMethod != ColourGradient::SpreadMethod::pad) {
            setFill(getRepeated(gradient, graphics.getClipBounds().toFloat().transformedBy(transform.inverted()), gradient.spreadMethod == ColourGradient::SpreadMethod::reflect), transform, opacity);
            return;
        }
#endif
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

    void strokePath(Path const& path, VZStroke const& stroke, AffineTransform const& transform)
    {
        if (!canSeeOutline(path.getBoundsTransformed(transform), stroke.getExtent()))
            return;

        PathStrokeType type(stroke.thickness, static_cast<PathStrokeType::JointStyle>(stroke.joint), static_cast<PathStrokeType::EndCapStyle>(stroke.cap));
#if JUCE_MAJOR_VERSION >= 9
        type.setMiterLimit(stroke.miterLimit);
#endif
        graphics.strokePath(path, type, transform);
    }

    void drawLine(Point<float> const start, Point<float> const end, float const thickness)
    {
        graphics.drawLine({ start, end }, thickness);
    }

    void drawDashedLine(Point<float> const start, Point<float> const end, float const thickness, float const dashLength)
    {
        drawDashes(*this, start, end, thickness, dashLength);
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
        if (canSeeOutline(area, thickness * 4.0f))
            graphics.drawRoundedRectangle(area, radius, thickness);
    }

    void fillEllipse(Rectangle<float> const area)
    {
        graphics.fillEllipse(area);
    }

    void strokeEllipse(Rectangle<float> const area, float const thickness)
    {
        if (canSeeOutline(area, thickness * 4.0f))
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

    void drawShadow(Rectangle<float> const area, float const cornerSize, std::span<VZGraphics::ShadowLayer const> const layers, Colour const colour)
    {
        drawShadowPieces(area, cornerSize, {}, layers, colour, {});
    }

    void drawPathShadow(Path const& path, std::span<VZGraphics::ShadowLayer const> const layers, Colour const colour, AffineTransform const& transform)
    {
        drawShadowPieces(path.getBounds(), 0.0f, path, layers, colour, transform);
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

    void drawTexture(VZTexture::Ptr const& texture, AffineTransform const& transform, Colour const colour, VZImageQuality const quality)
    {
        auto const& image = texture->getImage();

        // JUCE's software renderer is very slow at clipping a big region to an image
        Graphics::ScopedSaveState const state(graphics);
        if (texture->isAlphaOnly())
            graphics.reduceClipRegion(image.getBounds().toFloat().transformedBy(transform).getSmallestIntegerContainer());

        graphics.setColour(colour);
        graphics.setImageResamplingQuality(static_cast<Graphics::ResamplingQuality>(quality));
        graphics.drawImageTransformed(image, transform, texture->isAlphaOnly());
    }

    void drawString(VZGraphics::Text const& text)
    {
        if (textOutlines) {
            // Every tile replays the whole recording. Skip distant labels before doing any layout,
            // leaving room for glyphs that extend past the text area.
            auto const margin = text.font.getHeight();
            if (graphics.clipRegionIntersects(text.area.expanded(margin * text.font.getHorizontalScale(), margin).getSmallestIntegerContainer()))
                drawOutline(text, AffineTransform::translation(text.area.getPosition()));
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
        if (!canSeeOutline(path.getBounds(), width))
            return;

        float const lengths[] = { 0.0f, gapLength * 0.5f, dashLength, gapLength * 0.5f };
        Path dashes;
        PathStrokeType(width, PathStrokeType::curved, PathStrokeType::rounded).createDashedStroke(dashes, path, lengths, 4, {}, getPixelScale());
        graphics.fillPath(dashes);
    }

private:
    Rectangle<float> getVisiblePixels() const { return graphics.getClipBounds().toFloat().transformedBy(transforms.back()); }

    // JUCE uses less memory and time for a shape if the clip region is small. Returns false if you can't see the shape at all
    bool clipToShape(Rectangle<float> const area)
    {
        return graphics.reduceClipRegion(area.getSmallestIntegerContainer());
    }

    // JUCE calculates the whole outline before it looks at the clip region
    bool canSeeOutline(Rectangle<float> const area, float const extent) const
    {
        return graphics.clipRegionIntersects(area.expanded(extent).getSmallestIntegerContainer());
    }

    void drawShadowPieces(Rectangle<float> const area, float const cornerSize, Path const& path, std::span<VZGraphics::ShadowLayer const> const layers, Colour const colour, AffineTransform const& transform)
    {
        if (!graphics.clipRegionIntersects(VZGraphics::getShadowBounds(area, layers).transformedBy(transform).getSmallestIntegerContainer()))
            return;

        Graphics::ScopedSaveState const state(graphics);
        graphics.addTransform(transform);
        auto const shadow = shadowImages->get(layers, cornerSize, path, getPixelScale(), colour.withAlpha(1.0f), *graphics.getInternalContext().getPreferredImageTypeForTemporaryImages());
        auto const& mask = shadow->mask;

        // After this, everything is in pixels of the shadow
        graphics.addTransform(AffineTransform::scale(1.0f / mask.getScale()));
        graphics.setImageResamplingQuality(Graphics::lowResamplingQuality);
        graphics.setOpacity(colour.getFloatAlpha());
        auto const pixels = (area * mask.getScale()).toNearestIntEdges().toFloat();
        auto const columns = mask.getColumns(pixels.getX(), pixels.getRight()), rows = mask.getRows(pixels.getY(), pixels.getBottom());
        for (size_t row = 0; row < rows.size(); row++) {
            for (size_t column = 0; column < columns.size(); column++) {
                auto const target = Rectangle<float>::leftTopRightBottom(columns[column].start, rows[row].start, columns[column].end, rows[row].end).toNearestIntEdges();
                auto const& piece = shadow->pieces[row][column];
                if (piece.isNull() || target.isEmpty() || !graphics.clipRegionIntersects(target))
                    continue;

                // If the last ones don't fit completely, their other side does
                auto const x = column == 2 ? target.getRight() - piece.getWidth() : target.getX();
                auto const y = row == 2 ? target.getBottom() - piece.getHeight() : target.getY();
                for (int offsetY = y; offsetY < target.getBottom(); offsetY += piece.getHeight()) {
                    for (int offsetX = x; offsetX < target.getRight(); offsetX += piece.getWidth()) {
                        auto const visible = target.getIntersection(piece.getBounds() + Point<int>(offsetX, offsetY));
                        graphics.drawImageAt(piece.getClippedImage(visible - Point<int>(offsetX, offsetY)), visible.getX(), visible.getY());
                    }
                }
            }
        }
    }

    void drawOutline(auto const& text, AffineTransform const& transform)
    {
        if (graphics.isClipEmpty())
            return;

        auto const& [outline, images] = textOutlines->get(text);
        for (auto const& [shape, position] : images)
            graphics.drawImageTransformed(shape->image, RectanglePlacement(RectanglePlacement::stretchToFit).getTransformToFit(shape->image.getBounds().toFloat(), shape->imageArea).followedBy(position).followedBy(transform));

        Graphics::ScopedSaveState const state(graphics);
        if (clipToShape(outline.getBoundsTransformed(transform)))
            graphics.fillPath(outline, transform);
    }

    void setFill(FillType fill, AffineTransform const& transform, float const opacity)
    {
        fill.transform = transform;
        fill.setOpacity(opacity);
        setFill(fill);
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
    SharedResourcePointer<VZShadowImages> const shadowImages;
    std::vector<AffineTransform> transforms; // to pixels
    Rectangle<float> const target; // everything that we can draw to, in pixels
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
        auto const tileSize = static_cast<int>(std::lrint(512 * scale));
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
        auto const numJobs = std::min(pool.getNumThreads(), static_cast<int>(newTiles.size()));
        numActiveJobs = numJobs;
        auto const startTime = std::chrono::steady_clock::now();
        for (int i = 0; i < numJobs; i++) {
            pool.addJob([this, &graphics, scale, startTime] {
                for (size_t tile = nextTile++; tile < newTiles.size(); tile = nextTile++)
                    drawTile(newTiles[tile], graphics, scale);
                if (--numActiveJobs == 0) {
                    renderTime = getMillisecondsSince(startTime);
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
        VZSoftwareContext context(tile.image, origin, tile.damage);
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
    ThreadPool pool { ThreadPoolOptions().withThreadName("Vezel Software Renderer").withNumberOfThreads(std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 4)) };
};
