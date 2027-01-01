/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

// What VZGraphics needs to record a frame
class VZGraphicsContext final {
public:
    // Without a renderer, images don't go to the GPU. Copy them if something else can change them before they get drawn
    explicit VZGraphicsContext(std::shared_ptr<VZRenderer> targetRenderer, bool const shouldCopyImages = false)
        : renderer(std::move(targetRenderer))
        , copyImages(shouldCopyImages)
    {
    }

    // Clears the target, and draws to it after this. If you know which areas are visible, that saves drawing the rest
    void beginFrame(VZGraphics& target, float const newPixelScale, std::vector<VZRectangle<int>> visibleAreas = {})
    {
#if JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED
        releaseUnusedTextures();
#endif
        pixelScale = newPixelScale;
        frame++;
        target.clear();
        target.states.assign(1, { .font = defaultFont });
        target.visibleAreas = std::move(visibleAreas);
        if (!target.visibleAreas.empty())
            target.state().clip = target.getVisiblePart(target.state().clip);

        for (auto& recording : replacedRecordings)
            target.add(VZGraphics::DrawCall::Data, std::move(recording));
        replacedRecordings.clear();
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
    friend class VZLowLevelGraphicsContext;
    friend class VZComponentPainter;

    // These go into the next frame, so they get freed together with it
    std::vector<std::shared_ptr<VZGraphics const>> replacedRecordings;

    VZTexture::Ptr getTexture(VZImage const& image, int flags, bool alphaOnly);

    std::shared_ptr<VZRenderer> const renderer;
    bool const copyImages;
    float pixelScale = 1.0f;
    uint64_t frame = 0;

#if JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED
    // Images of JUCE can't keep their own texture, see VZGraphicsContext.cpp in vezel_juce
    struct ImageCache;
    void releaseUnusedTextures();
    std::shared_ptr<ImageCache> images;
#endif

    // VZGraphics uses this, so it doesn't need to allocate one every time
    VZFont const defaultFont = VZGraphics::getDefaultFont();
};

VZGraphics::VZGraphics(VZGraphicsContext& graphicsContext)
    : context(graphicsContext)
{
    states.reserve(8);
    states.push_back({ .font = graphicsContext.defaultFont });
}

float VZGraphics::getPhysicalPixelScaleFactor() const
{
    return context.pixelScale;
}

void VZGraphics::addBounds(VZRectangle<float> const& area, VZRectangle<float> const& bounds)
{
    if (!layers.empty())
        addToLayers(area, bounds);
    if (canMove) {
        add(DrawCall::Bounds, bounds); // we don't know yet which part will be visible
        drawnBounds = drawnBounds.getUnion(bounds.transformedBy(state().transform));
    }
}

void VZGraphics::addToLayers(VZRectangle<float> const& area, VZRectangle<float> const& bounds)
{
    auto const getVisible = [&](VZRectangle<float> const& r) {
        return r.transformedBy(state().transform).expanded(0.5f / context.pixelScale).getIntersection(state().clip.toFloat()); // with space for the antialiasing
    };
    drawnAreas.push_back(getVisible(area));
    auto const visibleBounds = getVisible(bounds);
    for (auto& layer : layers)
        layer.bounds = layer.bounds.getUnion(visibleBounds);
}

static bool hasOverlap(std::span<VZRectangle<float> const> const areas)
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
static std::optional<float> getCornerSize(VZPath const& path)
{
    VZPath::Iterator a(path);
    if (!a.next())
        return std::nullopt;

    auto const area = path.getBounds();
    auto const isRectangle = a.y1 == area.getBottom();
    auto const cornerSize = isRectangle ? 0.0f : a.y1 - area.getY();
    VZPath shape;
    if (isRectangle)
        shape.addRectangle(area);
    else
        shape.addRoundedRectangle(area, cornerSize);

    auto const isEqual = [tolerance = std::max(area.getWidth(), area.getHeight()) * 1.0e-4f](float const x, float const y) { return std::abs(x - y) <= tolerance; };
    VZPath::Iterator b(shape);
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

bool VZGraphics::reduceClipRegion(VZPath const& path, VZTransform const& transform)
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

bool VZGraphics::reduceClipRegion(std::span<VZRectangle<int> const> const areas)
{
    auto const clip = getClipBounds();
    std::vector<VZRectangle<int>> visible;
    VZRectangle<int> bounds;
    for (auto const& area : areas)
        if (auto const part = area.getIntersection(clip); !part.isEmpty()) {
            visible.push_back(part);
            bounds = bounds.getUnion(part);
        }
    if (areas.size() <= 1 || visible.empty()) // a single one has other edges, so that can't depend on what is visible
        return reduceClipRegion(bounds);

    state().clip = getVisiblePart(getTransformedBounds(bounds.toFloat()));
    add(DrawCall::ClipToRectangles, copy<VZRectangle<int>>(visible));
    return !state().clip.isEmpty();
}

void VZGraphics::excludeClipRegion(VZRectangle<int> const area)
{
    auto const bounds = getClipBounds();
    if (!area.intersects(bounds))
        return;

    auto const remaining = subtract({ &bounds, 1 }, area);
    if (remaining.size() <= 1) {
        reduceClipRegion(remaining);
        return;
    }

    // If there's more than one part left, they reach all edges
    state().clip = getVisiblePart(getTransformedBounds(bounds.toFloat()));
    add(DrawCall::ExcludeClip, area.toFloat(), bounds.toFloat());
}

void VZGraphics::setImageFill(VZImage const& image, VZTransform const& transform, float const opacity)
{
    state().colour = VZColours::black.withAlpha(opacity);
    if (image.isValid())
        add(DrawCall::SetTiledImage, context.getTexture(image, VZImageFlags::Repeat, false), transform, opacity);
    else
        add(DrawCall::SetColour, state().colour);
}

void VZGraphics::strokePath(VZPath const& path, VZStroke const& stroke, VZTransform const& transform)
{
    addDraw(path.getBoundsTransformed(transform).expanded(stroke.getExtent()), DrawCall::StrokePath, path, stroke, transform);
}

VZRectangle<float> VZGraphics::getShadowBounds(VZRectangle<float> const area, std::span<ShadowLayer const> const layers)
{
    VZRectangle<float> bounds;
    for (auto const& layer : layers)
        bounds = bounds.getUnion((area + layer.offset).expanded(layer.spread + layer.radius + 1.0f));
    return bounds;
}

void VZGraphics::drawShadow(VZRectangle<float> const area, float const cornerSize, std::span<ShadowLayer const> const layers, VZColour const colour)
{
    if (area.isEmpty() || layers.empty() || colour.isTransparent())
        return;

    // Then both sides of the blur are on top of each other
    auto const size = std::min(area.getWidth(), area.getHeight());
    auto const corners = std::clamp(cornerSize, 0.0f, size * 0.5f);
    if (std::ranges::any_of(layers, [size](ShadowLayer const& layer) { return size + 2.0f * std::min(0.0f, layer.spread) < layer.radius; })) {
        VZPath path;
        path.addRoundedRectangle(area.withZeroOrigin(), corners);
        drawShadow(path, layers, colour, VZTransform::translation(area.getPosition()));
        return;
    }

    addDraw(getShadowBounds(area, layers), DrawCall::DrawShadow, area, corners, copy(layers), colour);
}

void VZGraphics::drawShadow(VZPath const& path, std::span<ShadowLayer const> const layers, VZColour const colour, VZTransform const& transform)
{
    if (!path.isEmpty() && path.getBounds().isFinite() && !layers.empty() && !colour.isTransparent())
        addDraw(getShadowBounds(path.getBounds(), layers).transformedBy(transform), DrawCall::DrawPathShadow, path, copy(layers), colour, transform);
}

void VZGraphics::fillWithShader(VZShader const& shader, VZRectangle<float> const area, VZShader::Parameters const& parameters, VZRectangle<float> const hole)
{
    if (context.supports(shader.index))
        addDraw(area, DrawCall::FillWithShader, static_cast<size_t>(shader.index), area, hole, parameters);
    else
        drawFallback(shader, { .area = area }, parameters);
}

void VZGraphics::strokeWithShader(VZShader const& shader, std::shared_ptr<VZPath const> path, float const thickness, VZShader::Parameters const& parameters)
{
    auto const area = path->getBounds().expanded(thickness * 0.5f);
    if (context.supports(shader.index))
        addDraw(area.expanded(thickness * 1.5f), DrawCall::StrokeWithShader, static_cast<size_t>(shader.index), std::move(path), thickness, parameters); // sharp corners stick out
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

void VZGraphics::drawText(VZString const& text, VZRectangle<float> const area, VZJustification const justification, bool const useEllipsis)
{
    if (text[0] == 0 || !clipRegionIntersects(area.getSmallestIntegerContainer()))
        return;

    auto const& font = state().font;
    if (font.isUnderlined()) {
        drawUnderlinedText(text, area, justification, useEllipsis);
        return;
    }

    if (!layers.empty() || canMove) {
        auto const line = justification.appliedToRectangle(area.withHeight(font.getHeight()), area);
        addBounds(line, line.expanded(font.getHeight()));
    }
    add(DrawCall::DrawString, Text { font, text, area, justification, useEllipsis, {} });
}

void VZGraphics::drawGlyphs(std::span<uint16_t const> const glyphs, std::span<VZPoint<float> const> const positions, VZTransform const& transform)
{
    if (glyphs.empty())
        return;

    auto const& font = state().font;
    if (!layers.empty() || canMove) {
        // The position is on the left of the baseline
        auto const height = font.getHeight(), width = height * std::max(1.0f, font.getHorizontalScale());
        auto const points = VZRectangle<float>::findAreaContainingPoints(positions.data(), static_cast<int>(positions.size()));
        auto const line = points.withTrimmedRight(-width).withTrimmedTop(-font.getAscent()).withTrimmedBottom(-font.getDescent());
        addBounds(line.transformedBy(transform), line.expanded(width, height).transformedBy(transform));
    }
    add(DrawCall::DrawGlyphRun, GlyphRun { font, copy(glyphs), copy(positions), {} }, transform);
}

void VZGraphics::drawImageTransformed(VZImage const& image, VZTransform const& transform, bool const fillAlphaChannelWithCurrentBrush)
{
    // Checks this first, because a new texture gets uploaded even if nothing draws it
    if (!image.isValid() || !isVisible(image.getBounds().toFloat().transformedBy(transform)))
        return;

    // Making an image smaller only looks good with mipmaps, the other qualities don't need another texture
    auto const flags = state().quality == VZImageQuality::mipmapped && !fillAlphaChannelWithCurrentBrush ? VZImageFlags::GenerateMipmaps : 0;
    drawTexture(context.getTexture(image, flags, fillAlphaChannelWithCurrentBrush || image.isSingleChannel()), transform);
}

bool VZGraphics::drawTexture(VZTexture::Ptr& texture, VZPoint<float> const position, std::function<VZImage()> const& loadImage)
{
    if (!texture || !texture->belongsTo(context.renderer)) {
        auto const image = loadImage();
        texture = image.isValid() ? std::make_shared<VZTexture>(context.renderer, image, VZImageFlags::GenerateMipmaps, context.renderer != nullptr) : nullptr;
    }
    if (texture) {
        ScopedSaveState const savedState(*this);
        setColour(VZColours::white);
        // Without a renderer, this is an image like any other
        drawTexture(context.renderer ? texture : context.getTexture(texture->getImage(), VZImageFlags::GenerateMipmaps, false), VZTransform::translation(position), VZImageQuality::mipmapped);
    }
    return texture != nullptr;
}

VZString VZGraphics::createSVG(VZRectangle<int> const area, DrawFunction const& draw)
{
    VZGraphicsContext context(nullptr);
    VZGraphics g(context);
    context.beginFrame(g, 1.0f, { area });
    draw(g);
    VZSVGRenderer renderer(area);
    renderer.draw(g);
    return renderer.toString();
}

// The initial transform tells the drawing code its scale. The renderer supplies it on replay.
std::shared_ptr<VZGraphics const> VZGraphics::record(DrawFunction const& draw, VZTransform const& transform)
{
    auto source = std::make_shared<VZGraphics>(context);
    source->canMove = true;
    source->state().transform = transform;
    source->saveState();
    draw(*source);
    source->restoreState();
    source->states = {};
    return source;
}

// Recordings track the painted bounds, including strokes, text overhang and nested effects.
VZEffectDrawing::Node VZEffectDrawing::recordSource(VZGraphics& g, VZGraphics::DrawFunction const& draw)
{
    auto const transform = g.state().transform;
    auto source = g.record([&](VZGraphics& target) {
        target.setFont(g.state().font);
        target.setImageQuality(g.state().quality);
        target.setColour(g.state().colour);
        draw(target);
    }, transform);
    auto const& drawn = source->drawnBounds;
    auto const bounds = drawn.isEmpty() ? VZRectangle<float>() : drawn.expanded(1.0f / g.getPhysicalPixelScaleFactor()).transformedBy(transform.inverted());
    return { Node::Source { std::move(source) }, -1, -1, bounds };
}

VZEffectDrawing::VZEffectDrawing(VZGraphics& g, VZGraphics::DrawFunction const& draw, VZEffects effects)
    : VZEffects(std::move(effects))
{
    nodes.front() = recordSource(g, draw);
    area = nodes.front().area;
}

void VZGraphics::drawWithEffects(VZEffects effects, DrawFunction const& draw)
{
    auto const last = static_cast<int>(effects.nodes.size()) - 1;
    drawWithEffects(std::move(effects), VZEffects::Result(last), draw);
}

void VZGraphics::drawWithEffects(VZEffects effects, VZEffects::Result const output, DrawFunction const& draw)
{
    if (output.index < 0 || output.index >= static_cast<int>(effects.nodes.size())) {
        jassertfalse;
        return;
    }
    VZEffectDrawing graph(*this, draw, std::move(effects));
    if (output.index == 0) {
        addDraw(graph.area, DrawCall::DrawRecording, graph.drawing(0));
        return;
    }
    graph.output = output.index;
    // The filter must also cover intermediate results, for instance the original pixels of an offset.
    for (int i = 1; i <= graph.output; ++i) {
        auto& node = graph.nodes[i];
        if (node.input >= 0 && !node.is<VZEffectDrawing::Node::Tile>()) {
            auto bounds = graph.areaOf(node.input);
            if (node.second >= 0)
                bounds = bounds.getUnion(graph.areaOf(node.second));
            node.area = VZEffectDrawing::getBounds(node, bounds);
        }
        graph.area = graph.area.getUnion(node.area);
    }
    drawEffects(std::move(graph));
}

void VZGraphics::drawMasked(DrawFunction const& draw, DrawFunction const& mask, VZRectangle<float> const area, bool const useLuminance)
{
    VZEffectDrawing graph(*this, draw);
    graph.add(VZEffectDrawing::recordSource(*this, mask));
    graph.kind = VZEffectDrawing::Kind::Mask;
    graph.area = graph.area.getIntersection(area).getIntersection(graph.areaOf(1));
    graph.add({ VZEffectDrawing::Node::Mask { useLuminance }, 0, 1, graph.area });
    drawEffects(std::move(graph));
}

void VZGraphics::drawBlended(DrawFunction const& draw, DrawFunction const& backdrop, VZEffects::BlendMode const mode)
{
    VZEffectDrawing graph(*this, draw);
    graph.add(VZEffectDrawing::recordSource(*this, backdrop));
    graph.kind = VZEffectDrawing::Kind::Blend;
    graph.area = graph.area.getUnion(graph.areaOf(1));
    graph.add({ mode, 0, 1, graph.area });
    drawEffects(std::move(graph));
}

void VZGraphics::drawEffects(VZEffectDrawing effects)
{
    auto const area = effects.area;
    addDraw(area, DrawCall::DrawEffects, std::make_shared<VZEffectDrawing const>(std::move(effects)));
}
