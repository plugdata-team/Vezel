/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <bit>
#include <unordered_map>

// Lets JUCE draw with VZGraphics, use this through juce::Graphics
class VZGraphicsContext final : public LowLevelGraphicsContext
    , private ImagePixelData::Listener {
public:
    // Without a renderer, images don't go to the GPU. Copy them if something else can change them before they get drawn
    explicit VZGraphicsContext(std::shared_ptr<VZRenderer> targetRenderer, bool const shouldCopyImages = false)
        : renderer(std::move(targetRenderer))
        , copyImages(shouldCopyImages)
    {
    }

    ~VZGraphicsContext() override
    {
        for (auto const& [pixelData, texture] : textures)
            pixelData->listeners.remove(this);
        for (auto const& texture : uploads)
            texture->detach();
    }

    // Clears the target, and draws to it after this. If you know which areas are visible, that saves drawing the rest
    void beginFrame(VZGraphics& target, float const newPixelScale, std::vector<Rectangle<int>> visibleAreas = {})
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
                if (item.second.lastFrame == frame || (renderer && item.second.texture->needsImage()))
                    return false;
                item.first->listeners.remove(this);
                return true;
            });

        pixelScale = newPixelScale;
        frame++;
        graphics = &target;
        graphics->clear();
        graphics->states.assign(1, { .font = defaultFont });
        graphics->visibleAreas = std::move(visibleAreas);
        if (!graphics->visibleAreas.empty())
            graphics->state().clip = graphics->getVisiblePart(graphics->state().clip);
        states.assign(1, {});
    }

    bool isVectorDevice() const override
    {
        return false;
    }

    float getPhysicalPixelScaleFactor() const override
    {
        auto const& transform = graphics->state().transform;
        return pixelScale * std::hypot(transform.mat00, transform.mat10);
    }

    uint64_t getFrameId() const override
    {
        return frame;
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
        graphics->saveState();
    }

    void restoreState() override
    {
        if (popState())
            graphics->restoreState();
    }

    void beginTransparencyLayer(float const opacity) override
    {
        states.push_back(state());
        graphics->beginTransparencyLayer(opacity);
    }

    void endTransparencyLayer() override
    {
        if (popState())
            graphics->endTransparencyLayer();
    }

    void setOrigin(Point<int> const origin) override
    {
        graphics->setOrigin(origin);
    }

    void addTransform(AffineTransform const& transform) override
    {
        graphics->addTransform(transform);
    }

    bool clipToRectangle(Rectangle<int> const& area) override
    {
        return graphics->reduceClipRegion(area);
    }

    bool clipToRectangleList(RectangleList<int> const& areas) override
    {
        return graphics->reduceClipRegion(areas);
    }

    void excludeClipRectangle(Rectangle<int> const& area) override
    {
        graphics->excludeClipRegion(area);
    }

    void clipToPath(Path const& path, AffineTransform const& transform) override
    {
        graphics->reduceClipRegion(path, transform);
    }

    void clipToImageAlpha(Image const& image, AffineTransform const& transform) override
    {
        if (state().mask)
            applyMask();
        if (!graphics->reduceClipRegion(image.getBounds().toFloat().transformedBy(transform)))
            return;

        state().mask = getTexture(image, 0, true);
        state().maskTransform = transform.followedBy(graphics->state().transform);
    }

    bool clipRegionIntersects(Rectangle<int> const& area) override
    {
        return graphics->clipRegionIntersects(area);
    }

    Rectangle<int> getClipBounds() const override
    {
        return graphics->getClipBounds();
    }

    bool isClipEmpty() const override
    {
        return graphics->state().clip.isEmpty();
    }

    void setFill(FillType const& fill) override
    {
        state().fill = fill;

        if (fill.isColour())
            graphics->setColour(fill.colour);
        else if (fill.isGradient())
            graphics->setGradientFill(*fill.gradient, fill.transform, fill.getOpacity());
        else
            graphics->setImageFill(fill.image, fill.transform, fill.getOpacity());
    }

    void setOpacity(float const opacity) override
    {
        auto fill = state().fill;
        fill.setOpacity(opacity);
        setFill(fill);
    }

    void setImageBlendMode(BlendMode const mode)
#if JUCE_MAJOR_VERSION >= 9
        override
#endif
    {
        graphics->add(VZGraphics::DrawCall::SetBlendMode, mode);
    }

    void setInterpolationQuality(Graphics::ResamplingQuality const quality) override
    {
        graphics->setImageResamplingQuality(quality);
    }

    void fillAll() override
    {
        // JUCE draws an image in the current colour by clipping to the image, and then filling everything
        if (state().mask && state().fill.isColour())
            graphics->drawTexture(state().mask, getMaskTransform(), Graphics::mediumResamplingQuality);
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
        graphics->setFont(font);
    }

    Font const& getFont() override
    {
        return graphics->state().font;
    }

    void drawGlyphs(Span<uint16_t const> const glyphs, Span<Point<float> const> const positions, AffineTransform const& transform) override
    {
        getTarget().drawGlyphs(glyphs, positions, transform);
    }

    // Whether a custom shader works, otherwise it needs its fallback
    bool supports(int const shader) const
    {
        return renderer && renderer->getBackend().supportsShader(shader);
    }

    std::shared_ptr<VZRenderer> const& getRenderer() const
    {
        return renderer;
    }

private:
    friend class VZGraphics;

    // VZGraphics keeps track of everything else
    struct State {
        FillType fill { Colours::black };

        // Set by clipToImageAlpha() until something needs it. The transform is relative to the component that we're drawing to
        VZTexture::Ptr mask;
        AffineTransform maskTransform;
    };

    struct CachedTexture {
        std::shared_ptr<VZTexture> texture;
        int flags = 0;
        bool isOutdated = false;
        uint64_t lastFrame = 0;
        uint64_t hash = 0; // of the pixels, or 0 if we didn't look at them
    };

    State& state()
    {
        return states.back();
    }

    AffineTransform getMaskTransform() const
    {
        return states.back().maskTransform.followedBy(graphics->state().transform.inverted());
    }

    void applyMask()
    {
        graphics->add(VZGraphics::DrawCall::ClipToImage, state().mask, getMaskTransform());
        state().mask = nullptr;
    }

    // Use this for everything that draws, so it stays inside of the clip region
    VZGraphics& getTarget()
    {
        if (state().mask)
            applyMask();
        return *graphics;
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

    // Everything that the function draws with JUCE goes to g, with the clip region and transform of g
    void drawWith(VZGraphics& g, std::function<void(Graphics&)> const& draw)
    {
        auto* previousGraphics = std::exchange(graphics, &g);
        states.push_back({ .fill = g.state().colour });
        Graphics juceGraphics(*this);
        draw(juceGraphics);
        states.pop_back();
        graphics = previousGraphics;
    }

    void imageDataChanged(ImagePixelData* pixelData) override
    {
        auto const it = textures.find(pixelData);
        if (it == textures.end())
            return;

        // The texture can share its pixels with the image. This gets called before they change
        auto& cached = it->second;
        if (renderer || (!copyImages && cached.lastFrame == frame))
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

    VZTexture::Ptr getTexture(Image const& image, int const flags, bool const alphaOnly)
    {
        auto const [it, isNew] = textures.try_emplace(image.getPixelData().get());
        auto& cached = it->second;
        if (isNew) {
            it->first->listeners.add(this);

            // Every time JUCE draws a part of an image, that is a new image. So look if we already had one with the same pixels
            if (renderer && image.getWidth() * image.getHeight() <= maxDeletedImageSize) {
                cached.hash = getHash(image);
                if (auto const deleted = deletedImages.extract(cached.hash)) {
                    cached = deleted.mapped();
                    if (!cached.texture->belongsTo(renderer))
                        cached.texture = nullptr;
                }
            }
        }

        bool const needsNewTexture = !cached.texture || cached.flags != flags || cached.texture->isAlphaOnly() != (alphaOnly || image.isSingleChannel());
        if (needsNewTexture || cached.isOutdated) {
            auto const source = alphaOnly && !image.isSingleChannel() ? image.convertedToFormat(Image::SingleChannel) : image;
            auto const isUsed = cached.lastFrame == frame; // by an earlier command, which needs the old pixels
            auto const shouldCopy = renderer ? !canUploadLater(source) : copyImages;
            if (needsNewTexture || copyImages || isUsed) {
                if (renderer && cached.texture)
                    cached.texture->detach();
                cached.texture = std::make_shared<VZTexture>(renderer, source, flags, shouldCopy);
            } else {
                cached.texture->update(source, shouldCopy);
            }
            if (renderer && !shouldCopy)
                uploads.push_back(cached.texture);
        }

        if (cached.isOutdated)
            cached.hash = 0;
        cached.flags = flags;
        cached.isOutdated = false;
        cached.lastFrame = frame;
        return cached.texture;
    }

    // Not for small images, because those need to be deleted quickly to find them back in deletedImages. And not for a part of another
    // image, because nothing tells us when that changes
    static bool canUploadLater(Image const& image)
    {
        auto const pixels = image.getPixelData();
#if JUCE_WINDOWS
        if (pixels->createType()->getTypeID() != SoftwareImageType().getTypeID())
            return false;
#endif
        return image.getWidth() * image.getHeight() > maxDeletedImageSize && pixels->getSharedCount() == pixels->getReferenceCount();
    }

    static constexpr size_t maxTextures = 256, maxDeletedImages = 64;
    static constexpr int maxDeletedImageSize = 256 * 256;

    std::shared_ptr<VZRenderer> const renderer;
    bool const copyImages;
    float pixelScale = 1.0f;
    uint64_t frame = 0;

    VZGraphics* graphics = nullptr; // what JUCE draws with right now
    std::vector<State> states = { State() };

    std::unordered_map<ImagePixelData*, CachedTexture> textures;
    std::unordered_map<uint64_t, CachedTexture> deletedImages; // by the hash of their pixels
    std::vector<std::shared_ptr<VZTexture>> uploads; // that read from the image itself, until the next frame after they're done

    // VZGraphics uses this, so it doesn't need to allocate one every time
    Font const defaultFont { FontOptions() };
};
