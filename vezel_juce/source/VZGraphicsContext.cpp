/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <algorithm>
#include <array>
#include <bit>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>

// The textures of images, until those change
struct VZGraphicsContext::ImageCache final : private ImagePixelData::Listener {
    explicit ImageCache(VZGraphicsContext const& graphicsContext)
        : context(graphicsContext)
    {
    }

    ~ImageCache() override
    {
        for (auto const& [pixelData, texture] : textures)
            pixelData->listeners.remove(this);
        for (auto const& texture : uploads)
            texture->detach();
    }

    void releaseUnused()
    {
        std::erase_if(uploads, [](auto const& texture) {
            if (texture->needsImage() && texture.use_count() > 1)
                return false;
            texture->detach();
            return true;
        });

        // Keep the previous frame's textures. Sweeping on each lookup would evict them before they can be reused.
        if (textures.size() >= maxTextures)
            std::erase_if(textures, [this](auto const& item) {
                if (item.second.lastFrame == context.frame || (context.renderer && item.second.texture->needsImage()))
                    return false;
                item.first->listeners.remove(this);
                return true;
            });
    }

    VZTexture::Ptr get(Image const& image, int const flags, bool const alphaOnly)
    {
        auto const [it, isNew] = textures.try_emplace(image.getPixelData().get());
        auto& cached = it->second;
        if (isNew) {
            it->first->listeners.add(this);

            // Every time JUCE draws a part of an image, that is a new image. So look if we already had one with the same pixels
            if (context.renderer && image.getWidth() * image.getHeight() <= maxDeletedImageSize) {
                cached.hash = getHash(image);
                if (auto const deleted = deletedImages.extract(cached.hash)) {
                    cached = deleted.mapped();
                    cached.isReused = true;
                    if (!cached.texture->belongsTo(context.renderer))
                        cached.texture = nullptr;
                }
            }
        }

        bool const needsNewTexture = !cached.texture || cached.flags != flags || cached.texture->isAlphaOnly() != (alphaOnly || image.isSingleChannel());
        if (needsNewTexture || cached.isOutdated) {
            auto const source = alphaOnly && !image.isSingleChannel() ? image.convertedToFormat(Image::SingleChannel) : image;
            auto const isUsed = cached.lastFrame == context.frame || cached.isReused; // an earlier command, or a recording of the deleted image, needs the old pixels
            auto const shouldCopy = context.renderer ? !canUploadLater(source) : context.copyImages;
            if (needsNewTexture || context.copyImages || isUsed) {
                if (context.renderer && cached.texture)
                    cached.texture->detach();
                cached.texture = std::make_shared<VZTexture>(context.renderer, source, flags, shouldCopy);
            } else {
                cached.texture->update(source, shouldCopy);
            }
            if (context.renderer && !shouldCopy)
                uploads.push_back(cached.texture);
        }

        if (cached.isOutdated) {
            cached.hash = 0;
            cached.isReused = false;
        }
        cached.flags = flags;
        cached.isOutdated = false;
        cached.lastFrame = context.frame;
        return cached.texture;
    }

private:
    struct CachedTexture {
        std::shared_ptr<VZTexture> texture;
        int flags = 0;
        bool isOutdated = false;
        bool isReused = false; // from a deleted image
        uint64_t lastFrame = 0;
        uint64_t hash = 0; // of the pixels, or 0 if we didn't look at them
    };

    void imageDataChanged(ImagePixelData* pixelData) override
    {
        auto const it = textures.find(pixelData);
        if (it == textures.end())
            return;

        // The texture can share its pixels with the image. This gets called before they change
        auto& cached = it->second;
        if (context.renderer || (!context.copyImages && cached.lastFrame == context.frame))
            cached.texture->detach();
        cached.isOutdated = true;
    }

    void imageDataBeingDeleted(ImagePixelData* pixelData) override
    {
        auto const texture = textures.extract(pixelData);
        if (!texture || texture.mapped().hash == 0 || texture.mapped().isOutdated)
            return;

        if (deletedImages.size() >= maxDeletedImages)
            deletedImages.clear();
        deletedImages[texture.mapped().hash] = std::move(texture.mapped());
    }

    static uint64_t getHash(Image const& image)
    {
        constexpr uint64_t multiplier = 0x9e3779b97f4a7c15;
        Image::BitmapData const pixels(image, Image::BitmapData::readOnly);
        auto const bytesPerRow = static_cast<size_t>(pixels.width) * pixels.pixelStride;

        // The CPU can calculate four of them at once, that's a lot faster than uploading the image
        std::array<uint64_t, 4> hashes { static_cast<uint64_t>(pixels.width), static_cast<uint64_t>(pixels.height), static_cast<uint64_t>(pixels.pixelFormat) };
        auto const add = [&hashes](std::array<uint64_t, 4> const& values) {
            for (size_t i = 0; i < 4; i++)
                hashes[i] = std::rotl((hashes[i] ^ values[i]) * multiplier, 31);
        };
        for (int y = 0; y < pixels.height; y++) {
            auto const* row = pixels.getLinePointer(y);
            for (size_t x = 0; x + 32 <= bytesPerRow; x += 32) {
                std::array<uint64_t, 4> block;
                std::memcpy(block.data(), row + x, 32);
                add(block);
            }
            if (auto const rest = bytesPerRow % 32) {
                std::array<uint64_t, 4> block {};
                std::memcpy(block.data(), row + bytesPerRow - rest, rest);
                add(block);
            }
        }

        uint64_t result = 0;
        for (auto const hash : hashes)
            result = std::rotl((result ^ hash) * multiplier, 31);
        return result;
    }

    // Not for small images, because those need to be deleted quickly to find them back in deletedImages
    static bool canUploadLater(Image const& image)
    {
        // Nothing tells us when a part of another image changes
        auto const pixels = image.getPixelData();
        if (pixels->getSharedCount() != pixels->getReferenceCount())
            return false;
#if JUCE_WINDOWS
        if (pixels->createType()->getTypeID() != SoftwareImageType().getTypeID())
            return false;
#endif
        return image.getWidth() * image.getHeight() > maxDeletedImageSize;
    }

    static constexpr size_t maxTextures = 256, maxDeletedImages = 64;
    static constexpr int maxDeletedImageSize = 256 * 256;

    VZGraphicsContext const& context;
    std::unordered_map<ImagePixelData*, CachedTexture> textures;
    std::unordered_map<uint64_t, CachedTexture> deletedImages; // by the hash of their pixels
    std::vector<std::shared_ptr<VZTexture>> uploads; // that read from the image itself, until the next frame after they're done
};

VZTexture::Ptr VZGraphicsContext::getTexture(Image const& image, int const flags, bool const alphaOnly)
{
    if (!images)
        images = std::make_shared<ImageCache>(*this);
    return images->get(image, flags, alphaOnly);
}

void VZGraphicsContext::releaseUnusedTextures()
{
    if (images)
        images->releaseUnused();
}

// Lets JUCE draw with VZGraphics, use this through juce::Graphics
class VZLowLevelGraphicsContext final : public LowLevelGraphicsContext {
public:
    explicit VZLowLevelGraphicsContext(VZGraphics& g)
        : graphics(g)
    {
        states.push_back({ .fill = g.state().colour });
    }

    bool isVectorDevice() const override
    {
        return false;
    }

    float getPhysicalPixelScaleFactor() const override
    {
        auto const& transform = graphics.state().transform;
        return graphics.getPhysicalPixelScaleFactor() * std::hypot(transform.mat00, transform.mat10);
    }

    uint64_t getFrameId() const override
    {
        return graphics.context.frame;
    }

    std::unique_ptr<ImageType> getPreferredImageTypeForTemporaryImages() const override
    {
#if JUCE_WINDOWS
        // These are Direct2D images, which we would have to read back from the GPU to make a texture
        return std::make_unique<SoftwareImageType>();
#else
        return std::make_unique<NativeImageType>();
#endif
    }

    void saveState() override
    {
        states.push_back(state());
        graphics.saveState();
    }

    void restoreState() override
    {
        if (popState())
            graphics.restoreState();
    }

    void beginTransparencyLayer(float const opacity) override
    {
        states.push_back(state());
        graphics.beginTransparencyLayer(opacity);
    }

    void endTransparencyLayer() override
    {
        if (popState())
            graphics.endTransparencyLayer();
    }

    void setOrigin(Point<int> const origin) override
    {
        graphics.setOrigin(origin);
    }

    void addTransform(AffineTransform const& transform) override
    {
        graphics.addTransform(transform);
    }

    bool clipToRectangle(Rectangle<int> const& area) override
    {
        return graphics.reduceClipRegion(area);
    }

    bool clipToRectangleList(RectangleList<int> const& areas) override
    {
        return graphics.reduceClipRegion(areas);
    }

    void excludeClipRectangle(Rectangle<int> const& area) override
    {
        graphics.excludeClipRegion(area);
    }

    void clipToPath(Path const& path, AffineTransform const& transform) override
    {
        graphics.reduceClipRegion(path, transform);
    }

    void clipToImageAlpha(Image const& image, AffineTransform const& transform) override
    {
        if (state().mask)
            applyMask();
        if (!graphics.reduceClipRegion(image.getBounds().toFloat().transformedBy(transform)))
            return;

        state().mask = graphics.context.getTexture(image, 0, true);
        state().maskTransform = transform.followedBy(graphics.state().transform);
    }

    bool clipRegionIntersects(Rectangle<int> const& area) override
    {
        return graphics.clipRegionIntersects(area);
    }

    Rectangle<int> getClipBounds() const override
    {
        return graphics.getClipBounds();
    }

    bool isClipEmpty() const override
    {
        return graphics.state().clip.isEmpty();
    }

    void setFill(FillType const& fill) override
    {
        state().fill = fill;

        if (fill.isColour())
            graphics.setColour(fill.colour);
        else if (fill.isGradient())
            graphics.setGradientFill(*fill.gradient, fill.transform, fill.getOpacity());
        else
            graphics.setImageFill(fill.image, fill.transform, fill.getOpacity());
    }

    void setOpacity(float const opacity) override
    {
        auto fill = state().fill;
        fill.setOpacity(opacity);
        setFill(fill);
    }

#if JUCE_MAJOR_VERSION >= 9
    void setImageBlendMode(BlendMode const mode) override
    {
        graphics.add(VZGraphics::DrawCall::SetBlendMode, static_cast<VZBlendMode>(mode));
    }
#endif

    void setInterpolationQuality(Graphics::ResamplingQuality const quality) override
    {
        graphics.setImageResamplingQuality(quality);
    }

    void fillAll() override
    {
        // JUCE draws an image in the current colour by clipping to the image, and then filling everything
        if (state().mask && state().fill.isColour())
            graphics.drawTexture(state().mask, getMaskTransform(), VZImageQuality::smooth);
        else
            getTarget().fillAll();
    }

    void fillRect(Rectangle<int> const& area, bool) override
    {
        getTarget().fillRect(area);
    }

    void fillRect(Rectangle<float> const& area) override
    {
        getTarget().fillRect(area);
    }

    void fillRectList(RectangleList<float> const& areas) override
    {
        for (auto const& area : areas)
            getTarget().fillRect(area);
    }

    void drawRect(Rectangle<float> const& area, float const thickness) override
    {
        getTarget().drawRect(area, thickness);
    }

    void fillRoundedRectangle(Rectangle<float> const& area, float const cornerSize) override
    {
        getTarget().fillRoundedRectangle(area, cornerSize);
    }

    void drawRoundedRectangle(Rectangle<float> const& area, float const cornerSize, float const thickness) override
    {
        getTarget().drawRoundedRectangle(area, cornerSize, thickness);
    }

    void fillEllipse(Rectangle<float> const& area) override
    {
        getTarget().fillEllipse(area);
    }

    void drawEllipse(Rectangle<float> const& area, float const thickness) override
    {
        getTarget().drawEllipse(area, thickness);
    }

    void fillPath(Path const& path, AffineTransform const& transform) override
    {
        getTarget().fillPath(path, transform);
    }

    void strokePath(Path const& path, PathStrokeType const& type, AffineTransform const& transform) override
    {
        getTarget().strokePath(path, type, transform);
    }

    void drawLine(Line<float> const& line) override
    {
        getTarget().drawLine(line);
    }

    void drawLineWithThickness(Line<float> const& line, float const thickness) override
    {
        getTarget().drawLine(line, thickness);
    }

    // For single-channel images, this uses the current colour
    void drawImage(Image const& image, AffineTransform const& transform) override
    {
        getTarget().drawImageTransformed(image, transform);
    }

    void setFont(Font const& font) override
    {
        graphics.setFont(font);
    }

    Font const& getFont() override
    {
        return graphics.state().font;
    }

    void drawGlyphs(Span<uint16_t const> const glyphs, Span<Point<float> const> const positions, AffineTransform const& transform) override
    {
        getTarget().drawGlyphs({ glyphs.data(), glyphs.size() }, { positions.data(), positions.size() }, transform);
    }

    // Use this for everything that draws, so it stays inside of the clip region
    VZGraphics& getTarget()
    {
        if (state().mask)
            applyMask();
        return graphics;
    }

private:
    // VZGraphics keeps track of everything else
    struct State {
        FillType fill { Colours::black };

        // Set by clipToImageAlpha() until something needs it. The transform is relative to the component that we're drawing to
        VZTexture::Ptr mask;
        AffineTransform maskTransform;
    };

    State& state()
    {
        return states.back();
    }

    AffineTransform getMaskTransform() const
    {
        return states.back().maskTransform.followedBy(graphics.state().transform.inverted());
    }

    void applyMask()
    {
        graphics.add(VZGraphics::DrawCall::ClipToImage, state().mask, getMaskTransform());
        state().mask = nullptr;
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

    VZGraphics& graphics;
    std::vector<State> states;
};

// The functions of VZGraphics that need JUCE. Without JUCE, the ones for text are in VZFonts.cpp

// What makes two typefaces the same font. JUCE often makes a new one, for example every time that you look up an embedded font by its name
struct FontIdentity {
    explicit FontIdentity(Typeface const& typeface)
        : name(typeface.getName())
        , style(typeface.getStyle())
    {
#if JUCE_MAJOR_VERSION >= 9
        for (auto const& variable : typeface.getConfiguredVariables())
            variables.emplace_back(variable.tag.getTag(), variable.value);
#endif

        // Two versions of a font can have the same name, but then they don't have the same glyphs at every index
        for (size_t i = 0; i < glyphBounds.size(); i++) {
            auto const glyph = 1 << i;
#if JUCE_VERSION < 0x8000d
            glyphBounds[i] = typeface.getGlyphBounds(TypefaceMetricsKind::portable, glyph);
#else
            glyphBounds[i] = typeface.getGlyphBounds(glyph);
#endif
        }
    }

    bool operator==(FontIdentity const&) const = default;

    String name, style;
    std::vector<std::pair<uint32_t, float>> variables;
    std::array<Rectangle<float>, 12> glyphBounds;
};

// The glyphs of a font are cached by its id
static uint32_t getFontId(Typeface::Ptr const& typeface)
{
    static std::mutex fontLock;
    static std::vector<FontIdentity> fonts; // the id is the index in this list
    static std::vector<std::pair<Typeface::Ptr, uint32_t>> ids; // keeps the typefaces alive, so that another one can't get the same address

    std::scoped_lock const lock(fontLock);
    auto const entry = std::ranges::find(ids, typeface, &std::pair<Typeface::Ptr, uint32_t>::first);
    if (entry != ids.end())
        return entry->second;

    FontIdentity const identity(*typeface);
    auto const id = static_cast<uint32_t>(std::ranges::find(fonts, identity) - fonts.begin());
    if (id == fonts.size())
        fonts.push_back(identity);

    std::erase_if(ids, [](auto const& item) { return item.first->getReferenceCount() == 1; });
    return ids.emplace_back(typeface, id).second;
}

// Characters that the font doesn't have come from another font. Only plugdata's version of JUCE tells which one it used
template<typename PositionedGlyph>
static Font getGlyphFont(PositionedGlyph const& glyph, Font const& font)
{
    if constexpr (requires { glyph.getFont(); }) {
        return glyph.getFont();
    } else {
        auto const typeface = font.getTypefacePtr();
        auto const hasGlyph = !typeface || typeface->getNominalGlyphForCodepoint(glyph.getCharacter()).has_value();
        return hasGlyph ? font : font.findSuitableFontForText(String::charToString(glyph.getCharacter()));
    }
}

void VZGraphics::strokePath(Path const& path, PathStrokeType const& type, AffineTransform const& transform)
{
#if JUCE_MAJOR_VERSION >= 9
    auto const miterLimit = type.getMiterLimit();
#else
    auto const miterLimit = 6.08f; // what JUCE 8 uses
#endif
    strokePath(path, VZStroke(type.getStrokeThickness(), static_cast<VZStroke::Joint>(type.getJointStyle()), static_cast<VZStroke::Cap>(type.getEndStyle()), miterLimit), transform);
}

std::vector<VZGraphics::Glyph> VZGraphics::Text::layout(FindGlyph const& findGlyph) const
{
    GlyphArrangement arrangement;
    arrangement.addCurtailedLineOfText(font, text, 0.0f, 0.0f, area.getWidth(), useEllipsis);
    arrangement.justifyGlyphs(0, arrangement.getNumGlyphs(), area.getX(), area.getY(), area.getWidth(), area.getHeight(), justification);

    std::vector<Glyph> result;
    result.reserve(static_cast<size_t>(arrangement.getNumGlyphs()));
    Typeface::Ptr lastTypeface;
    uint32_t fontId = 0;
    for (auto const& glyph : arrangement) {
        if (glyph.isWhitespace())
            continue;

        auto const glyphFont = getGlyphFont(glyph, font);
        auto const typeface = glyphFont.getTypefacePtr();
        if (typeface == nullptr)
            continue;

        // Only look up the id under the font lock when switching typefaces, e.g. for a fallback glyph.
        if (typeface != lastTypeface) {
            lastTypeface = typeface;
            fontId = getFontId(typeface);
        }

        auto const size = glyphFont.getHeightInPoints();
        result.push_back({ findGlyph(glyphFont, fontId, glyph.getGlyphIndex()), glyph.getLeft(), glyph.getBaselineY(), size * glyphFont.getHorizontalScale(), size });
    }
    return result;
}

std::vector<VZGraphics::Glyph> VZGraphics::GlyphRun::layout(FindGlyph const& findGlyph) const
{
    std::vector<Glyph> result;
    auto const typeface = font.getTypefacePtr();
    if (typeface == nullptr)
        return result;

    auto const fontId = getFontId(typeface);
    auto const size = font.getHeightInPoints();
    auto const width = size * font.getHorizontalScale();
    result.reserve(numbers.size());
    for (size_t i = 0; i < numbers.size(); i++)
        result.push_back({ findGlyph(font, fontId, numbers[i]), positions[i].x, positions[i].y, width, size });
    return result;
}

#if JUCE_MAC || JUCE_IOS
static Path getSystemOutline(Typeface const& typeface, int glyph); // in vezel_juce.mm
#endif

// EdgeTable::iterate() calls these
struct EdgeTableFiller {
    void setEdgeTableYPos(int const newY)
    {
        y = newY;
    }

    void handleEdgeTablePixel(int const x, int const alpha) const
    {
        reinterpret_cast<PixelARGB*>(pixels.getPixelPointer(x, y))->blend(colour, static_cast<uint32_t>(alpha));
    }

    void handleEdgeTablePixelFull(int const x) const
    {
        handleEdgeTablePixel(x, 255);
    }

    void handleEdgeTableLine(int const x, int const width, int const alpha) const
    {
        for (int i = 0; i < width; i++)
            handleEdgeTablePixel(x + i, alpha);
    }

    Image::BitmapData const& pixels;
    PixelARGB colour;
    int y = 0;
};

#if JUCE_VERSION < 0x8000d
// These versions measure glyphs in font heights, this turns them into ems
static AffineTransform getEmTransform(Typeface const& typeface)
{
    return AffineTransform::scale(1.0f / typeface.getMetrics(TypefaceMetricsKind::portable).heightToPoints);
}

static std::vector<GlyphLayer> getLayers(Typeface const& typeface, int const glyph, AffineTransform const& transform)
{
    return typeface.getLayersForGlyph(TypefaceMetricsKind::portable, glyph, getEmTransform(typeface).followedBy(transform));
}

static void getOutline(Typeface const& typeface, int const glyph, Path& outline)
{
    typeface.getOutlineForGlyph(TypefaceMetricsKind::portable, glyph, outline);
    outline.applyTransform(getEmTransform(typeface));
}
#else
static std::vector<GlyphLayer> getLayers(Typeface const& typeface, int const glyph, AffineTransform const& transform)
{
    return typeface.getLayersForGlyph(glyph, transform);
}

static void getOutline(Typeface const& typeface, int const glyph, Path& outline)
{
    typeface.getOutlineForGlyph(glyph, outline);
}
#endif

VZGraphics::GlyphShape VZGraphics::getGlyphShape(Font const& font, int const glyph)
{
    auto const typefacePtr = font.getTypefacePtr();
    auto const& typeface = *typefacePtr;
    GlyphShape shape;
    if (typeface.getColourGlyphFormats() != 0) {
        constexpr float pixelsPerEm = 128.0f;
        std::vector<GlyphLayer> layers;
        Rectangle<int> bounds;
        for (auto& layer : getLayers(typeface, glyph, AffineTransform::scale(pixelsPerEm))) {
            if (auto const* bitmap = std::get_if<ImageLayer>(&layer.layer)) {
                shape.image = SoftwareImageType().convert(bitmap->image);
                shape.imageArea = bitmap->image.getBounds().toFloat().transformedBy(bitmap->transform) / pixelsPerEm;
                return shape;
            }
            bounds = bounds.getUnion(std::get<ColourLayer>(layer.layer).clip.getMaximumBounds());
            layers.push_back(std::move(layer));
        }

        // Without a colour, it's a normal glyph
        auto const hasColour = std::ranges::any_of(layers, [](auto const& layer) { return std::get<ColourLayer>(layer.layer).colour.has_value(); });
        if (hasColour && !bounds.isEmpty()) {
            shape.image = Image(Image::ARGB, bounds.getWidth(), bounds.getHeight(), true, SoftwareImageType());
            shape.imageArea = bounds.toFloat() / pixelsPerEm;
            Image::BitmapData const pixels(shape.image, Image::BitmapData::readWrite);
            for (auto& layer : layers) {
                auto& [clip, colour] = std::get<ColourLayer>(layer.layer);
                clip.translate(static_cast<float>(-bounds.getX()), -bounds.getY());
                EdgeTableFiller filler { pixels, colour.value_or(Colours::black).getPixelARGB() };
                clip.iterate(filler);
            }
            return shape;
        }
    }

    getOutline(typeface, glyph, shape.outline);
#if JUCE_MAC || JUCE_IOS
    if (shape.outline.isEmpty())
        shape.outline = getSystemOutline(typeface, glyph);
#endif
    return shape;
}

Font VZGraphics::getDefaultFont()
{
    return FontOptions();
}

// Everything that the function draws with JUCE goes to g, with the clip region and transform of g
static void drawWith(VZGraphics& g, std::function<void(Graphics&)> const& draw)
{
    VZLowLevelGraphicsContext context(g);
    Graphics juceGraphics(context);
    draw(juceGraphics);
}

// Only JUCE knows where the line goes
void VZGraphics::drawUnderlinedText(String const& text, Rectangle<float> const area, Justification const justification, bool const useEllipsis)
{
    drawWith(*this, [&](Graphics& g) { g.drawText(text, area, justification, useEllipsis); });
}

void VZGraphics::drawTextLayout(TextLayout const& layout, Rectangle<float> const area, bool const clipToArea)
{
    ScopedSaveState const savedState(*this);
    if (clipToArea && (layout.getWidth() > area.getWidth() || layout.getHeight() > area.getHeight()))
        reduceClipRegion(area);
    drawWith(*this, [&](Graphics& g) { layout.draw(g, area); });
}

void VZGraphics::drawComponent(Component& component)
{
    ScopedSaveState const savedState(*this);
    reduceClipRegion(component.getLocalBounds());
    drawWith(*this, [&](Graphics& g) { component.paintEntireComponent(g, true); });
}

VZGraphics* VZGraphics::from(Graphics const& g)
{
    auto* const context = dynamic_cast<VZLowLevelGraphicsContext*>(&g.getInternalContext());
    return context ? &context->getTarget() : nullptr;
}

void VZGraphics::draw(Graphics& target, DrawFunction const& draw)
{
    VZGraphicsContext context(nullptr);
    VZGraphics g(context);
    context.beginFrame(g, target.getInternalContext().getPhysicalPixelScaleFactor(), { target.getClipBounds() });
    draw(g);
    VZFallbackRenderer(target).draw(g);
}

// For VZEffects.cpp
static Image rasterize(Path const& path, AffineTransform const& transform, int const width, int const height)
{
    Image image(Image::SingleChannel, width, height, true, SoftwareImageType());
    Graphics g(image);
    g.setColour(Colours::white);
    g.fillPath(path, transform);
    return image;
}

// For VZSVGRenderer.cpp
static std::string encodePNG(Image const& image)
{
    MemoryOutputStream png;
    PNGImageFormat().writeImageToStream(image, png);
    return { static_cast<char const*>(png.getData()), png.getDataSize() };
}

// For VZSVG.cpp
static String toString(std::string_view const text)
{
    return String::fromUTF8(text.data(), static_cast<int>(text.size()));
}

std::optional<std::string> VZSVGPainter::loadFile(std::string const& path) const
{
    MemoryBlock data;
    auto const file = options.folder.getChildFile(toString(path));
    if (options.folder == File() || !file.isAChildOf(options.folder) || !file.loadFileAsData(data))
        return std::nullopt;
    return std::string(static_cast<char const*>(data.getData()), data.getSize());
}

Image VZSVGPainter::loadImage(std::string const& data) const
{
    return ImageFileFormat::loadFrom(data.data(), data.size());
}

// Draws the tile to an image with the size that it has on the screen
void VZSVGPainter::fillWithPattern(VZGraphics& g, VZImage& image, Rect const& area, Transform const& transform, float const opacity, DrawFunction const& drawTile, DrawFunction const& draw)
{
    auto const t = transform.followedBy(g.state().transform).scaled(g.getPhysicalPixelScaleFactor());
    auto const getSize = [](float const size) { return jlimit(1, 2048, roundToInt(size)); };
    auto width = getSize(area.getWidth() * std::hypot(t.mat00, t.mat10)), height = getSize(area.getHeight() * std::hypot(t.mat01, t.mat11));
    auto const isNew = image.getWidth() != width || image.getHeight() != height;
    if (isNew && patternPixels > 100'000'000)
        width = height = 1; // otherwise a small file can use all memory
    auto const toImage = Transform::scale(static_cast<float>(width) / area.getWidth(), static_cast<float>(height) / area.getHeight());
    if (isNew) {
        image = Image(Image::ARGB, width, height, true, SoftwareImageType());
        patternPixels += width * height;
        Graphics graphics(image);
        VZGraphics::draw(graphics, [&](VZGraphics& target) {
            target.addTransform(toImage);
            drawTile(target);
        });
    }
    g.setImageFill(image, toImage.inverted().translated(area.getPosition()).followedBy(transform), opacity);
    draw(g);
}

#if JUCE_MAJOR_VERSION >= 9
// The public function also uses the font for the rest of the app, and crashes if the system can't read it. This is how you can call the private one
template<auto Function>
struct VZTypefaceLoader {
    friend Typeface::Ptr createTypeface(Span<std::byte const> const data) { return Function(data); }
};
Typeface::Ptr createTypeface(Span<std::byte const> data);
template struct VZTypefaceLoader<&Typeface::createFromDataImpl>;
#else
static Typeface::Ptr createTypeface(Span<std::byte const> const data) { return Typeface::createSystemTypefaceFor(data); }
#endif

// The typefaces of SVG images
struct VZEmbeddedFonts final : DeletedAtShutdown {
    static Typeface::Ptr get(size_t const hash, int const weight, auto const& create)
    {
        std::scoped_lock const guard(lock);
        if (!instance)
            instance = new VZEmbeddedFonts();
        if (instance->typefaces.size() > 100)
            instance->typefaces.clear();

        auto [it, isNew] = instance->typefaces.try_emplace({ hash, weight });
        if (isNew)
            it->second = create();
        return it->second;
    }

    ~VZEmbeddedFonts() override { instance = nullptr; }

    static inline std::mutex lock;
    static inline VZEmbeddedFonts* instance = nullptr;
    std::map<std::pair<size_t, int>, Typeface::Ptr> typefaces;
};

void VZSVGPainter::loadTypeface(EmbeddedFont& font, std::string const& data)
{
    font.typeface = VZEmbeddedFonts::get(font.hash, 0, [&] { return createTypeface({ reinterpret_cast<std::byte const*>(data.data()), data.size() }); });
}

Font VZSVGPainter::getFont(Style const& style) const
{
    auto const size = jmax(0.01f, style.getFontSize());
    auto const weight = getWeight(style.fontWeight);
    auto const create = [&](String const& name) {
        return Font(FontOptions(name, 16.0f, (weight >= 600 ? Font::bold : 0) | (isItalicStyle(style.fontStyle) ? Font::italic : 0)).withPointHeight(size));
    };

    for (auto const family : split(style.fontFamily, ",")) {
        auto const name = toString(unquote(family));
        if (auto const* embedded = findEmbeddedFont(unquote(family), style)) {
            auto typeface = embedded->typeface;
#if JUCE_MAJOR_VERSION >= 9
            if (FontVariableSetting const setting("wght", static_cast<float>(weight)); typeface->getDefaultValueForVariable(setting.tag))
                typeface = VZEmbeddedFonts::get(embedded->hash, weight, [&] { return typeface->cloneWithVariableSettings({ &setting, 1 }); });
#endif
            return Font(FontOptions(typeface).withPointHeight(size));
        }

        if (name == "serif") return create(Font::getDefaultSerifFontName());
        if (name == "monospace" || name == "ui-monospace") return create(Font::getDefaultMonospacedFontName());
        if (name == "sans-serif" || name == "system-ui") break;

        // JUCE returns another font if it doesn't exist
        auto const font = create(name);
        if (auto const typeface = font.getTypefacePtr(); typeface && typeface->getName().equalsIgnoreCase(name))
            return font;
    }
    for (auto const* name : { "Helvetica", "Arial" }) // what browsers use
        if (auto const font = create(name); font.getTypefacePtr() && font.getTypefacePtr()->getName() == name)
            return font;
    return create(Font::getDefaultSansSerifFontName());
}

float VZSVGPainter::addGlyphs(std::vector<Glyph>& glyphs, Font const& font, std::string const& text)
{
    GlyphArrangement arrangement;
    arrangement.addLineOfText(font, toString(text), 0.0f, 0.0f);
    auto width = 0.0f;
    for (auto const& glyph : arrangement) {
        width = glyph.getRight();
        auto glyphFont = getGlyphFont(glyph, font);

        // Only equal fonts are drawn together, but JUCE can make a new typeface for every character that the font doesn't have
        if (glyphFont != font && !glyphs.empty()) {
            auto const& last = glyphs.back().font;
            auto const typeface = glyphFont.getTypefacePtr(), lastTypeface = last.getTypefacePtr();
            if (typeface && lastTypeface && getFontId(typeface) == getFontId(lastTypeface) && glyphFont.getHeightInPoints() == last.getHeightInPoints())
                glyphFont = last;
        }
        glyphs.push_back({ nullptr, glyphFont, glyph.getGlyphIndex(), { glyph.getLeft(), glyph.getBaselineY() }, width - glyph.getLeft(), 0.0f, glyph.isWhitespace() });
    }
    return width;
}

void VZSVGPainter::drawHTML(VZGraphics& g, Element const& e, Style const& parentStyle)
{
    auto area = getArea(parentStyle);
    VZGraphics::ScopedSaveState const state(g);
    if (parentStyle.clipsOverflow())
        g.reduceClipRegion(area);

    // Follow single-child HTML containers to the text block.
    auto const* box = &e;
    auto style = parentStyle;
    auto horizontal = static_cast<int>(Justification::left), vertical = static_cast<int>(Justification::top);
    auto canWrap = true;
    View lineHeight;
    for (int i = 0; i < maxDepth; i++) {
        for (auto const& [name, value] : box == &e ? Properties() : getDeclarations(box->get("style"))) {
            auto const isWidth = name == "width" || name.ends_with("-left");
            auto const length = value == "auto" || contains(value, "content") ? 0.0f : getLength(value, style.getFontSize(), isWidth ? area.getWidth() : area.getHeight());
            if (name == "margin-left" || name == "padding-left")
                area.setX(area.getX() + length);
            else if (name == "margin-top" || name == "padding-top")
                area.setY(area.getY() + length);
            else if (name == "width" && length > 0.0f)
                area.setWidth(length);
            else if (name == "height" && length > 0.0f)
                area.setHeight(length);
            else if (name == "text-align" || name == "justify-content")
                horizontal = contains(value, "center") ? Justification::horizontallyCentred : contains(value, "right") || contains(value, "end") ? Justification::right : Justification::left;
            else if (name == "align-items" || name == "vertical-align")
                vertical = contains(value, "center") || value == "middle" ? Justification::verticallyCentred : contains(value, "end") || value == "bottom" ? Justification::bottom : Justification::top;
            else if (name == "white-space")
                canWrap = !value.starts_with("nowrap");
            else if (name == "line-height")
                lineHeight = value;
        }

        auto children = box->children | std::views::filter([](Element const& child) { return !child.isText() || !trim(child.text).empty(); });
        auto const first = children.begin();
        if (first == children.end() || first->isText() || std::next(first) != children.end())
            break;
        box = &*first;
        style = getStyle(*box, style);
    }

    AttributedString text;
    auto needsLine = false;
    auto const addText = [&](auto const& self, Element const& element, Style elementStyle) -> void {
        if (!canContinue() || elementStyle.display == "none") return;
        ScopedValue const scopedDepth(depth, depth + 1);

        auto const& tag = element.tag;
        auto const isBlock = isOneOf(tag, { "div", "p", "li", "ul", "ol", "tr", "table", "h1", "h2", "h3", "h4", "h5", "h6" });
        if (isOneOf(tag, { "style", "script", "title", "head" })) return;
        if (isOneOf(tag, { "b", "strong", "th" }) || (tag.size() == 2 && tag[0] == 'h' && isBlock))
            elementStyle.fontWeight = "bold";
        if (isOneOf(tag, { "i", "em" }))
            elementStyle.fontStyle = "italic";

        auto const font = getFont(elementStyle);
        auto const colour = getColour(elementStyle.colour, "black");
        needsLine = needsLine || isBlock;
        if (tag == "br")
            text.append("\n", font, colour);
        for (auto const& child : element.children) {
            if (!child.isText()) {
                self(self, child, getStyle(child, elementStyle));
                continue;
            }

            auto const& before = text.getText();
            std::string line;
            bool space = before.isEmpty() || before.endsWithChar(' ') || before.endsWithChar('\n') || needsLine;
            forEachCharacter(replace(child.text, '\r', ' '), space, false, [&](View const c) { line += c; });
            if (line.empty()) continue;
            if (needsLine && before.isNotEmpty() && !before.endsWithChar('\n'))
                text.append("\n", font, colour);
            text.append(toString(line), font, colour);
            needsLine = false;
        }
        needsLine = needsLine || isBlock;
    };
    addText(addText, *box, style);
    if (text.getText().trim().isEmpty())
        return;

    if (!canWrap) {
        auto const space = 1.0e4f;
        area = area.withLeft(area.getX() - (horizontal == Justification::left ? 0.0f : space)).withRight(area.getRight() + (horizontal == Justification::right ? 0.0f : space));
    }
    auto const font = getFont(style);
    auto const fontSize = font.getHeightInPoints();
    auto const isDefault = lineHeight.empty() || lineHeight == "normal", isFactor = lineHeight.find_first_not_of("0123456789.") == lineHeight.npos;
    auto const height = isDefault ? jmax(font.getHeight(), fontSize * 1.15f) : getLength(lineHeight, fontSize, fontSize) * (isFactor ? fontSize : 1.0f);
    text.setLineSpacing(height - font.getHeight());
    if (vertical == Justification::top)
        area.translate(0.0f, (height - font.getHeight()) * 0.5f);
    text.setJustification(horizontal | vertical);
    juce::TextLayout layout;
    layout.createLayout(text, jmax(1.0f, area.getWidth()));
    g.drawTextLayout(layout, area, false);
}
