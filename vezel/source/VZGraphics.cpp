/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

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
    static CriticalSection fontLock;
    static std::vector<FontIdentity> fonts; // the id is the index in this list
    static std::vector<std::pair<Typeface::Ptr, uint32_t>> ids; // keeps the typefaces alive, so that another one can't get the same address

    ScopedLock const lock(fontLock);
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
        result.push_back({ findGlyph(*typeface, fontId, glyph.getGlyphIndex()), glyph.getLeft(), glyph.getBaselineY(), size * glyphFont.getHorizontalScale(), size });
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
        result.push_back({ findGlyph(*typeface, fontId, numbers[i]), positions[i].x, positions[i].y, width, size });
    return result;
}

#if JUCE_MAC || JUCE_IOS
static Path getSystemOutline(Typeface const& typeface, int glyph); // in VZSystemOutlines.mm
#endif

// EdgeTable::iterate() calls these
struct EdgeTableFiller {
    void setEdgeTableYPos(int const newY)
    {
        y = newY;
    }

    void handleEdgeTablePixel(int const x, int const alpha) const
    {
        reinterpret_cast<PixelARGB*>(pixels.getPixelPointer(x, y))->blend(colour, static_cast<uint32>(alpha));
    }

    void handleEdgeTablePixelFull(int const x) const
    {
        handleEdgeTablePixel(x, 255);
    }

    void handleEdgeTableLineFull(int const x, int const width) const
    {
        handleEdgeTableLine(x, width, 255);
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

VZGraphics::GlyphShape VZGraphics::getGlyphShape(Typeface const& typeface, int const glyph)
{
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

VZGraphics::VZGraphics(VZGraphicsContext& graphicsContext)
    : context(graphicsContext)
{
    states.reserve(8);
    states.push_back({ .font = graphicsContext.defaultFont });
}

VZGraphics* VZGraphics::from(Graphics const& g)
{
    auto* graphicsContext = dynamic_cast<VZGraphicsContext*>(&g.getInternalContext());
    return graphicsContext ? &graphicsContext->getTarget() : nullptr;
}

float VZGraphics::getPhysicalPixelScaleFactor() const
{
    return context.pixelScale;
}

void VZGraphics::addToLayers(Rectangle<float> const& area, Rectangle<float> const& bounds)
{
    auto const getVisible = [&](Rectangle<float> const& r) {
        return r.transformedBy(state().transform).expanded(0.5f / context.pixelScale).getIntersection(state().clip.toFloat()); // with space for the antialiasing
    };
    drawnAreas.push_back(getVisible(area));
    auto const visibleBounds = getVisible(bounds);
    for (auto& layer : layers)
        layer.bounds = layer.bounds.getUnion(visibleBounds);
}

static bool hasOverlap(std::span<Rectangle<float> const> const areas)
{
    constexpr size_t maxAreas = 32; // comparing more of them isn't worth the time
    if (areas.size() > maxAreas)
        return true;

    for (size_t i = 1; i < areas.size(); i++)
        if (std::ranges::any_of(areas.first(i), [&](auto const& other) { return other.intersects(areas[i]); }))
            return true;
    return false;
}

void VZGraphics::endTransparencyLayer()
{
    if (!popState())
        return;

    if (!layers.empty()) {
        // If there is nothing on top of each other, the opacity can simply go in the colour of every shape
        auto const& layer = layers.back();
        auto& [opacity, needsTexture, bounds] = *layer.arguments;
        needsTexture = layer.needsTexture || (opacity > 0.0f && opacity < 1.0f && hasOverlap(std::span(drawnAreas).subspan(layer.firstArea)));
        bounds = layer.bounds.transformedBy(state().transform.inverted()); // a recording can be drawn in another place
        layers.pop_back();
        if (layers.empty())
            drawnAreas.clear();
    }
    add(DrawCall::EndLayer);
}

// Returns the size of the corners if this is a rectangle
static std::optional<float> getCornerSize(Path const& path)
{
    Path::Iterator a(path);
    if (!a.next())
        return std::nullopt;

    auto const area = path.getBounds();
    auto const isRectangle = a.y1 == area.getBottom();
    auto const cornerSize = isRectangle ? 0.0f : a.y1 - area.getY();
    Path shape;
    if (isRectangle)
        shape.addRectangle(area);
    else
        shape.addRoundedRectangle(area, cornerSize);

    auto const isEqual = [tolerance = jmax(area.getWidth(), area.getHeight()) * 1.0e-4f](float const x, float const y) { return std::abs(x - y) <= tolerance; };
    Path::Iterator b(shape);
    bool hasNext = b.next();
    while (hasNext) {
        if (a.elementType != b.elementType || !isEqual(a.x1, b.x1) || !isEqual(a.y1, b.y1) || !isEqual(a.x2, b.x2) || !isEqual(a.y2, b.y2) || !isEqual(a.x3, b.x3) || !isEqual(a.y3, b.y3))
            return std::nullopt;

        hasNext = b.next();
        if (a.next() != hasNext)
            return std::nullopt;
    }
    return cornerSize;
}

bool VZGraphics::reduceClipRegion(Path const& path, AffineTransform const& transform)
{
    if (!transform.isIdentity()) {
        auto transformed = path;
        transformed.applyTransform(transform);
        return reduceClipRegion(transformed);
    }

    if (auto const cornerSize = getCornerSize(path))
        return reduceClipRegion(path.getBounds(), *cornerSize);

    state().clip = getVisiblePart(getTransformedBounds(path.getBounds()));
    add(DrawCall::ClipToPath, path);
    return !state().clip.isEmpty();
}

bool VZGraphics::reduceClipRegion(RectangleList<int> const& areas)
{
    auto visible = areas;
    visible.clipTo(getClipBounds());
    if (areas.getNumRectangles() <= 1 || visible.isEmpty()) // a single one has other edges, so that can't depend on what is visible
        return reduceClipRegion(visible.getBounds());

    state().clip = getVisiblePart(getTransformedBounds(visible.getBounds().toFloat()));
    add(DrawCall::ClipToRectangles, visible);
    return !state().clip.isEmpty();
}

void VZGraphics::excludeClipRegion(Rectangle<int> const area)
{
    auto const bounds = getClipBounds();
    if (!area.intersects(bounds))
        return;

    RectangleList<int> remaining(bounds);
    remaining.subtract(area);
    if (remaining.getNumRectangles() <= 1) {
        reduceClipRegion(remaining);
        return;
    }

    state().clip = getVisiblePart(getTransformedBounds(remaining.getBounds().toFloat()));
    add(DrawCall::ExcludeClip, area.toFloat(), bounds.toFloat());
}

void VZGraphics::setImageFill(Image const& image, AffineTransform const& transform, float const opacity)
{
    state().colour = Colours::black.withAlpha(opacity);
    if (image.isValid())
        add(DrawCall::SetTiledImage, context.getTexture(image, VZImageFlags::Repeat, false), transform, opacity);
    else
        add(DrawCall::SetColour, state().colour);
}

void VZGraphics::strokePath(Path const& path, PathStrokeType const& type, AffineTransform const& transform)
{
    auto const extent = type.getStrokeThickness() * (type.getJointStyle() == PathStrokeType::mitered ? jmax(1.0f, getMiterLimit(type) * 0.5f) : 1.0f);
    addDraw(path.getBoundsTransformed(transform).expanded(extent), DrawCall::StrokePath, path, type, transform);
}

void VZGraphics::fillWithShader(VZShader const& shader, Rectangle<float> const area, VZShader::Parameters const& parameters, Rectangle<float> const hole)
{
    if (context.supports(shader.index))
        addDraw(area, DrawCall::FillWithShader, static_cast<size_t>(shader.index), area, hole, parameters);
    else
        drawFallback(shader, { .area = area }, parameters);
}

void VZGraphics::strokeWithShader(VZShader const& shader, std::shared_ptr<Path const> path, float const thickness, VZShader::Parameters const& parameters)
{
    auto const area = path->getBounds().expanded(thickness * 0.5f);
    if (context.supports(shader.index))
        addDraw(area, DrawCall::StrokeWithShader, static_cast<size_t>(shader.index), std::move(path), thickness, parameters);
    else
        drawFallback(shader, { .area = area, .path = std::move(path), .thickness = thickness }, parameters);
}

void VZGraphics::drawFallback(VZShader const& shader, VZShader::Shape shape, VZShader::Parameters const& parameters)
{
    if (!shader.fallback || !clipRegionIntersects(shape.area.getSmallestIntegerContainer()))
        return;

    shape.scale = std::hypot(state().transform.mat00, state().transform.mat10);
    ScopedSaveState const savedState(*this);
    shader.fallback(*this, shape, parameters);
}

void VZGraphics::drawText(String const& text, Rectangle<float> const area, Justification const justification, bool const useEllipsis)
{
    if (text.isEmpty() || !clipRegionIntersects(area.getSmallestIntegerContainer()))
        return;

    // Only JUCE knows where the line goes
    auto const& font = state().font;
    if (font.isUnderlined()) {
        context.drawWith(*this, [&](Graphics& g) { g.drawText(text, area, justification, useEllipsis); });
        return;
    }

    if (!layers.empty()) {
        auto const line = justification.appliedToRectangle(area.withHeight(font.getHeight()), area);
        addToLayers(line, line.expanded(font.getHeight()));
    }
    add(DrawCall::DrawString, Text { font, text, area, justification, useEllipsis, {} });
}

void VZGraphics::drawGlyphs(Span<uint16_t const> const glyphs, Span<Point<float> const> const positions, AffineTransform const& transform)
{
    if (glyphs.empty())
        return;

    auto const& font = state().font;
    if (!layers.empty()) {
        // The position is on the left of the baseline
        auto const height = font.getHeight(), width = height * jmax(1.0f, font.getHorizontalScale());
        auto const points = Rectangle<float>::findAreaContainingPoints(positions.data(), static_cast<int>(positions.size()));
        auto const line = points.withTrimmedRight(-width).withTrimmedTop(-font.getAscent()).withTrimmedBottom(-font.getDescent());
        addToLayers(line.transformedBy(transform), line.expanded(width, height).transformedBy(transform));
    }
    add(DrawCall::DrawGlyphRun, GlyphRun { font, copy<uint16_t>({ glyphs.data(), glyphs.size() }), copy<Point<float>>({ positions.data(), positions.size() }), {} }, transform);
}

void VZGraphics::drawTextLayout(TextLayout const& layout, Rectangle<float> const area, bool const clipToArea)
{
    ScopedSaveState const savedState(*this);
    if (clipToArea && (layout.getWidth() > area.getWidth() || layout.getHeight() > area.getHeight()))
        reduceClipRegion(area);
    context.drawWith(*this, [&](Graphics& g) { layout.draw(g, area); });
}

void VZGraphics::drawComponent(Component& component)
{
    ScopedSaveState const savedState(*this);
    reduceClipRegion(component.getLocalBounds());
    context.drawWith(*this, [&](Graphics& g) { component.paintEntireComponent(g, true); });
}

void VZGraphics::drawImageTransformed(Image const& image, AffineTransform const& transform, bool const fillAlphaChannelWithCurrentBrush)
{
    if (!image.isValid())
        return;

    // Making an image smaller only looks good with mipmaps, low quality doesn't need another texture
    auto const flags = state().quality == Graphics::highResamplingQuality && !fillAlphaChannelWithCurrentBrush ? VZImageFlags::GenerateMipmaps : 0;
    drawTexture(context.getTexture(image, flags, fillAlphaChannelWithCurrentBrush || image.isSingleChannel()), transform);
}

bool VZGraphics::drawTexture(VZTexture::Ptr& texture, Point<float> const position, std::function<Image()> const& loadImage)
{
    if (!texture || !texture->belongsTo(context.renderer)) {
        auto const image = loadImage();
        texture = image.isValid() ? std::make_shared<VZTexture>(context.renderer, image, VZImageFlags::GenerateMipmaps, context.renderer != nullptr) : nullptr;
    }
    if (texture) {
        ScopedSaveState const savedState(*this);
        setColour(Colours::white);
        // Without a GPU, this is an image like any other
        drawTexture(context.renderer ? texture : context.getTexture(texture->getImage(), VZImageFlags::GenerateMipmaps, false), AffineTransform::translation(position), Graphics::highResamplingQuality);
    }
    return texture != nullptr;
}

void VZGraphics::draw(Graphics& target, DrawFunction const& draw)
{
    VZGraphicsContext context(nullptr);
    VZGraphics g(context);
    context.beginFrame(g, target.getInternalContext().getPhysicalPixelScaleFactor(), { target.getClipBounds() });
    draw(g);
    VZFallbackRenderer(target).draw(g);
}

String VZGraphics::createSVG(Rectangle<int> const area, DrawFunction const& draw)
{
    VZGraphicsContext context(nullptr);
    VZGraphics g(context);
    context.beginFrame(g, 1.0f, { area });
    draw(g);
    VZSVGRenderer renderer(area);
    renderer.draw(g);
    return renderer.toString();
}

VZComponentPainter::VZComponentPainter(Component& componentToDraw, Caching const cachingMode, DrawFunction draw)
    : component(componentToDraw)
    , caching(cachingMode)
    , drawFunction(std::move(draw))
{
}

void VZComponentPainter::paint(Graphics& g)
{
    // Snapshots of the component use another kind of context
    auto* vz = VZGraphics::from(g);
    if (!vz && !drawFunction) {
        component.paintEntireComponent(g, false);
        return;
    }

    auto const alpha = component.getAlpha();
    if (alpha < 1.0f)
        g.beginTransparencyLayer(alpha);

    if (vz)
        draw(*vz);
    else
        VZGraphics::draw(g, drawFunction);

    if (alpha < 1.0f)
        g.endTransparencyLayer();
}

bool VZComponentPainter::invalidate(Rectangle<int> const&)
{
    return invalidateAll();
}

bool VZComponentPainter::invalidateAll()
{
    releaseResources();
    return true;
}

void VZComponentPainter::releaseResources()
{
    recording = nullptr;
    recordedScale = 0.0f;
}

void VZComponentPainter::drawUncached(VZGraphics& g)
{
    if (drawFunction)
        drawFunction(g);
    else
        g.drawComponent(component);
}

void VZComponentPainter::draw(VZGraphics& g)
{
    // Without a renderer it isn't drawn on the GPU, for example when exporting an SVG
    auto const& renderer = g.context.getRenderer();
    if (caching == NoCaching || !renderer) {
        VZGraphics::ScopedSaveState const state(g);
        drawUncached(g);
        return;
    }

    // A repaint sets recordedScale to 0, so that makes the recording invalid as well
    auto const scale = g.getPhysicalPixelScaleFactor();
    auto const isRecordingValid = recordedScale == scale && recordedRenderer.lock() == renderer;
    if (!isRecordingValid) {
        // Set these before recording, otherwise a repaint() while drawing gets lost
        recordedScale = scale;
        recordedRenderer = renderer;

        // Isn't affected by the current state
        auto const newRecording = std::make_shared<VZGraphics>(g.context);
        newRecording->canMove = true;
        newRecording->saveState();
        newRecording->setColour(Colours::black);
        drawUncached(*newRecording);
        newRecording->restoreState();
        newRecording->states = {}; // only needed while drawing
        recording = newRecording;
    }

    g.addDraw(g.getClipBounds().toFloat(), VZGraphics::DrawCall::DrawRecording, recording);
}
