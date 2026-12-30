#include <vezel/vezel.h>

using namespace juce;
JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wsign-conversion", "-Wfloat-equal")
#if JUCE_CLANG
JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wimplicit-int-float-conversion")
#endif
#include <vezel/source/VZGraphicsContext.h>
#include <vezel/source/VZSoftwareRenderers.h>
#if JUCE_CLANG
JUCE_END_IGNORE_WARNINGS_GCC_LIKE
#endif
JUCE_END_IGNORE_WARNINGS_GCC_LIKE

#include <iostream>
#include <thread>

namespace {
int failures = 0;

void expect(bool condition, char const* message)
{
    if (!condition) {
        std::cerr << message << '\n';
        ++failures;
    }
}

// Exercise the real recorder and renderer without a GPU or a window.
struct TestBackend final : VZBackend {
    int created = 0, updated = 0, deleted = 0;
    int combinedLines = 0; // batches that keep the strongest colour of every pixel
    int layerPixels = 0; // in the textures of layers
    std::vector<Rectangle<int>> scissors;
    Uniforms uniforms {};
    std::vector<VZVertex> vertices;

    void createImage(int, Image::PixelFormat, int, int, int, void const*) override { ++created; }
    void updateImage(int, int, int, int, int, int, void const*) override { ++updated; }
    void deleteImage(int) override { ++deleted; }

    bool createFramebuffer(int width, int height) override
    {
        framebufferBounds = { width, height };
        return true;
    }
    void present(int, int, float, Colour) override { }
    void beginFrame(float, float, bool) override { }
    void endFrame(std::span<Rectangle<int> const>) override
    {
        for (auto const& pass : passes) {
            combinedLines += static_cast<int>(std::ranges::count(pass.batches, maximumBlendMode, &Batch::blendMode));
            layerPixels += pass.nextX * pass.rowHeight;
            drawBatches(pass, framebufferBounds);
        }
        clearBatches();
    }
    void beginTimer() override { }
    void endTimer() override { }
    std::optional<double> getTimerResult() override { return {}; }

    uint32_t addVertices(std::span<VZVertex const> added) override
    {
        vertices.insert(vertices.end(), added.begin(), added.end());
        return 0;
    }
    std::pair<Uniforms&, int> addUniforms(Batch&) override { return { uniforms, 0 }; }
    void setScissor(Rectangle<int> area) override { scissors.push_back(area); }
    void prepareToDraw(Batch const&) override { }
    void draw(Batch const&) override { }
    void drawStencilFills(Batch const&) override { }
};

void testTextureCache()
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto& backend = static_cast<TestBackend&>(renderer->getBackend());
    VZGraphicsContext context(renderer);
    VZGraphics g(context);

    constexpr int count = 300;
    std::vector<Image> images;
    for (int i = 0; i < count; ++i)
        images.emplace_back(Image::ARGB, 4, 4, true, SoftwareImageType());

    for (int frame = 0; frame < 3; ++frame) {
        context.beginFrame(g, 1.0f);
        for (auto const& image : images)
            g.drawImageTransformed(image, {});
        renderer->runTasks();
    }
    expect(backend.created == count && backend.deleted == 0, "Unchanged images were uploaded again");

    images.front().setPixelAt(0, 0, Colours::red);
    context.beginFrame(g, 1.0f);
    g.drawImageTransformed(images.front(), {});
    renderer->runTasks();
    expect(backend.updated == 1, "A changed image wasn't updated");

    context.beginFrame(g, 1.0f);
    renderer->runTasks();
    expect(backend.deleted == count - 1, "Unused textures weren't released");
}

void testTransparentLines()
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto& backend = static_cast<TestBackend&>(renderer->getBackend());
    backend.createFramebuffer(100, 100);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);

    // Also draws it a second time, with the triangles from the cache
    auto const countCombinedLines = [&](Colour colour, bool crossesItself, float thickness) {
        Path path;
        path.startNewSubPath(10.0f, 10.0f);
        path.cubicTo(30.0f, 20.0f, 60.0f, 30.0f, 90.0f, 40.0f);
        if (crossesItself)
            path.cubicTo(60.0f, 30.0f, 30.0f, 20.0f, 10.0f, 10.0f);

        backend.combinedLines = 0;
        for (int frame = 0; frame < 2; ++frame) {
            context.beginFrame(g, 1.0f);
            g.setColour(colour);
            g.strokePath(path, PathStrokeType(thickness));
            renderer->runTasks();
            renderer->beginFrame(100.0f, 100.0f, 1.0f, true, { { 100, 100 } });
            renderer->draw(g);
            renderer->endFrame();
        }
        return backend.combinedLines;
    };
    auto const transparent = Colours::white.withAlpha(0.5f);
    expect(countCombinedLines(transparent, true, 4.0f) == 2, "A transparent line gets brighter where it crosses itself");
    expect(countCombinedLines(transparent, true, 1.0f) == 2, "A thin transparent line gets brighter where it crosses itself");
    expect(countCombinedLines(transparent, false, 4.0f) == 0, "A line that doesn't cross itself uses a texture");
    expect(countCombinedLines(Colours::white, true, 4.0f) == 0, "An opaque line uses a texture");
}

void testRecordingReuse()
{
    VZGraphicsContext context(nullptr);
    VZGraphics g(context);
    for (int frame = 0; frame < 3; ++frame) {
        context.beginFrame(g, 1.0f);
        // Fill several blocks with header-only commands, then check state and layer replay.
        for (int i = 0; i < 512; ++i) {
            g.saveState();
            g.restoreState();
        }
        g.setColour(Colours::red);
        g.beginTransparencyLayer(0.5f);
        g.setColour(Colours::blue);
        g.fillRect(Rectangle<int>(1, 1));
        g.endTransparencyLayer();
        g.fillRect(Rectangle<int>(1, 0, 1, 1));

        Image image(Image::ARGB, 2, 1, true, SoftwareImageType());
        {
            Graphics graphics(image);
            VZFallbackRenderer(graphics).draw(g);
        }
        auto const pixel = image.getPixelAt(0, 0);
        expect(pixel.getBlue() == 255 && std::abs(pixel.getAlpha() - 128) <= 1, "Incorrect layer opacity");
        expect(image.getPixelAt(1, 0) == Colours::red, "Layer didn't restore the fill colour");
    }
}

void testParallelText()
{
    VZTextOutlines cache;
    cache.beginFrame();

    // Tiles share some labels and encounter others in a different order.
    Font const font(FontOptions(14.0f));
    std::array<std::array<Path, 128>, 4> paths;
    std::vector<std::thread> threads;
    for (size_t tile = 0; tile < paths.size(); ++tile) {
        threads.emplace_back([&, tile] {
            auto& results = paths[tile];
            for (size_t i = 0; i < results.size(); ++i) {
                auto const index = tile % 2 == 0 ? i : results.size() - i - 1;
                VZGraphics::Text const label { font, "osc~ " + String(static_cast<int>(index)), { 0, 0, 100, 20 }, Justification::centredLeft, false, {} };
                results[index] = cache.get(label).path;
            }
        });
    }
    for (auto& thread : threads)
        thread.join();

    for (auto const& path : paths.front())
        expect(!path.isEmpty(), "Missing text outline");
    for (auto const& tile : paths)
        expect(tile == paths.front(), "Tiles got different outlines for the same text");
}

void testTextAcrossTiles()
{
    VZGraphicsContext context(nullptr);
    VZGraphics g(context);
    context.beginFrame(g, 1.0f);
    g.setFont(FontOptions(24.0f));
    g.setColour(Colours::white);
    // The text box starts on the second tile, but the tops of the letters are on the first.
    g.drawText("ABC", { 0.0f, 32.0f, 96.0f, 2.0f }, Justification::centred);

    VZTextOutlines cache;
    cache.beginFrame();
    auto const draw = [&](int tileHeight) {
        Image image(Image::ARGB, 96, 64, true, SoftwareImageType());
        for (int y = 0; y < image.getHeight(); y += tileHeight) {
            Graphics graphics(image);
            graphics.reduceClipRegion(0, y, image.getWidth(), tileHeight);
            VZFallbackRenderer(graphics, &cache).draw(g);
        }
        return image;
    };

    auto const whole = draw(64);
    auto const tiled = draw(32);
    bool hasOverhang = false;
    bool same = true;
    for (int y = 0; y < whole.getHeight(); ++y) {
        for (int x = 0; x < whole.getWidth(); ++x) {
            auto const pixel = whole.getPixelAt(x, y);
            if (y < 32 && !pixel.isTransparent())
                hasOverhang = true;
            if (pixel != tiled.getPixelAt(x, y))
                same = false;
        }
    }
    expect(hasOverhang && same, "A tile clipped part of a label");
}

void testImageClips()
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    context.beginFrame(g, 1.0f, { { 32, 32 } });
    Graphics graphics(context);
    {
        Graphics::ScopedSaveState const state(graphics);
        expect(!graphics.reduceClipRegion(Image(), {}), "An invalid mask must empty the clip");
    }
    {
        Graphics::ScopedSaveState const state(graphics);
        Image mask(Image::ARGB, 4, 4, true, SoftwareImageType());
        expect(!graphics.reduceClipRegion(mask, AffineTransform::translation(50.0f, 50.0f)), "An offscreen mask must empty the clip");
    }
    renderer->runTasks();
    expect(static_cast<TestBackend&>(renderer->getBackend()).created == 0, "An invisible mask was uploaded");
    expect(!graphics.isClipEmpty(), "Restoring graphics state lost the original clip");
}

// Draws one frame with a new renderer
std::shared_ptr<VZRenderer> drawFrame(std::function<void(VZGraphics&)> const& draw)
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    renderer->getBackend().createFramebuffer(400, 400);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    context.beginFrame(g, 1.0f);
    draw(g);
    renderer->runTasks();
    renderer->beginFrame(400.0f, 400.0f, 1.0f, true, { { 400, 400 } });
    renderer->draw(g);
    renderer->endFrame();
    return renderer;
}

TestBackend const& getBackend(std::shared_ptr<VZRenderer> const& renderer)
{
    return static_cast<TestBackend const&>(renderer->getBackend());
}

void testLayers()
{
    auto const getLayerPixels = [](std::function<void(VZGraphics&)> const& draw) { return getBackend(drawFrame(draw)).layerPixels; };
    auto const drawLayer = [](VZGraphics& g, float const opacity, float const distance) {
        g.beginTransparencyLayer(opacity);
        g.fillRect(Rectangle<float>(10.0f, 10.0f, 20.0f, 20.0f));
        g.fillEllipse({ 10.0f + distance, 10.0f, 20.0f, 20.0f });
        g.endTransparencyLayer();
    };
    expect(getLayerPixels([&](VZGraphics& g) { drawLayer(g, 0.5f, 30.0f); }) == 0, "Shapes next to each other use a texture");
    expect(getLayerPixels([&](VZGraphics& g) { drawLayer(g, 1.0f, 10.0f); }) == 0, "An opaque layer uses a texture");
    auto const size = getLayerPixels([&](VZGraphics& g) { drawLayer(g, 0.5f, 10.0f); });
    expect(size >= 30 * 20 && size <= 36 * 26, "The texture of a layer isn't as large as its contents");

    // The layer is somewhere else when the recording gets drawn
    Component component;
    VZComponentPainter painter(component, VZComponentPainter::CacheUntilRepaint, [&](VZGraphics& g) { drawLayer(g, 0.5f, 10.0f); });
    auto const recordedSize = getLayerPixels([&](VZGraphics& g) {
        g.reduceClipRegion(Rectangle<int>(200, 200, 200, 200));
        g.addTransform(AffineTransform::scale(2.0f).translated(200.0f, 200.0f));
        painter.draw(g);
    });
    expect(recordedSize >= 60 * 40 && recordedSize <= 66 * 46, "A layer in a recording is in the wrong place");
}

void testClips()
{
    auto const drawClipped = [](std::function<void(VZGraphics&)> const& clip) {
        return drawFrame([&](VZGraphics& g) {
            clip(g);
            g.fillAll();
        });
    };

    Rectangle<int> const left(10, 10, 20, 50), right(40, 10, 20, 50);
    RectangleList<int> areas;
    areas.add(left);
    areas.add(right);
    auto const separate = drawClipped([&](VZGraphics& g) { g.reduceClipRegion(areas); });
    expect(getBackend(separate).layerPixels == 0 && getBackend(separate).scissors == std::vector { left, right }, "Clipping to two rectangles doesn't draw in each of them");
    auto const nested = drawClipped([&](VZGraphics& g) {
        g.reduceClipRegion(areas);
        g.excludeClipRegion({ 0, 0, 100, 30 });
        g.excludeClipRegion({ 0, 40, 100, 5 });
    });
    expect(getBackend(nested).layerPixels == 0 && getBackend(nested).scissors.size() == 4, "Rectangles inside of each other aren't combined");

    auto const usesTexture = [&](Rectangle<float> const& inside, float const cornerSize) {
        return getBackend(drawClipped([&](VZGraphics& g) {
            g.reduceClipRegion(Rectangle<float>(10.0f, 10.0f, 100.0f, 80.0f), 20.0f);
            g.reduceClipRegion(inside, cornerSize);
        })).layerPixels > 0;
    };
    expect(!usesTexture({ 10.0f, 10.0f, 100.0f, 80.0f }, 20.0f) && !usesTexture({ 12.0f, 12.0f, 96.0f, 76.0f }, 18.0f), "A round clip inside of another one uses a texture");
    expect(usesTexture({ 12.0f, 12.0f, 96.0f, 76.0f }, 5.0f) && usesTexture({ 50.0f, 20.0f, 100.0f, 80.0f }, 20.0f), "A round clip that sticks out of another one isn't cut off");
}

void testPaths()
{
    // Only gets the rectangle that would fill the stencil
    auto const flat = drawFrame([](VZGraphics& g) {
        Path path;
        path.addRectangle(10.0f, 10.0f, 100.0f, 0.0f);
        path.addRoundedRectangle(10.0f, 1.11f, 100.0f, 0.0f, 4.0f); // its curves have rounding errors
        g.fillPath(path);
    });
    expect(getBackend(flat).vertices.size() == 4, "A flat path is visible");

    // The first ones are the shape itself, the edges go around it
    auto const crossed = drawFrame([](VZGraphics& g) {
        Path path;
        path.startNewSubPath(100.0f, 50.0f);
        path.lineTo(300.0f, 150.0f);
        path.lineTo(300.0f, 50.0f);
        path.lineTo(100.0f, 150.0f);
        path.closeSubPath();
        g.fillPath(path);
    });
    for (auto const& vertex : std::span(getBackend(crossed).vertices).first(4))
        expect(vertex.x >= 100.0f && vertex.x <= 300.0f && vertex.y >= 50.0f && vertex.y <= 150.0f, "A shape that crosses itself leaves something in the stencil");

    // The first four vertices are the inside, the fringe has to use the same ones. Otherwise there are holes in between
    auto const narrow = drawFrame([](VZGraphics& g) {
        Path path;
        path.addLineSegment({ 10.0f, 10.0f, 100.0f, 50.0f }, 1.2f);
        g.fillPath(path);
    });
    auto const vertices = std::span(getBackend(narrow).vertices);
    for (auto const& inner : vertices.first(4))
        expect(std::ranges::any_of(vertices.subspan(4), [&](auto const& vertex) { return approximatelyEqual(vertex.x, inner.x) && approximatelyEqual(vertex.y, inner.y); }), "A thin shape has holes");

    auto const thin = drawFrame([](VZGraphics& g) {
        g.setColour(Colours::white);
        g.drawLine(10.0f, 10.0f, 100.0f, 50.0f, 0.5f);
    });
    expect(std::abs(getBackend(thin).uniforms.colours[0].getFloatAlpha() - 0.5f) < 0.01f, "A thin line has the wrong opacity");
}

void testPathCache()
{
    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    VZGraphicsContext context(renderer);
    Path star;
    star.addStar({}, 5, 20.0f, 50.0f);

    // Zooms in while it rotates, and then only rotates
    for (int i = 0; i < 100; ++i) {
        VZGraphics g(context);
        context.beginFrame(g, 1.0f);
        g.addTransform(AffineTransform::rotation(i * 0.1f).scaled(1.0f + std::min(i, 40) * 0.01f).translated(200.0f, 200.0f));
        g.fillPath(star);
        renderer->runTasks();
        renderer->beginFrame(400.0f, 400.0f, 1.0f, true, { { 400, 400 } });
        renderer->draw(g);
        renderer->endFrame();
        expect(i < 45 || !renderer->isBlurry(), "A path stays blurry while it rotates");
    }
}

void testGradients()
{
#if JUCE_MAJOR_VERSION >= 9
    // How JUCE loads a radial gradient from an SVG image
    auto const radial = drawFrame([](VZGraphics& g) {
        ColourGradient gradient(Colours::red, 50.0f, 60.0f, Colours::blue, 50.0f, 60.0f, true);
        gradient.endRadius = 40.0f;
        g.setGradientFill(gradient);
        g.fillRect(Rectangle<int>(0, 0, 100, 100));
    });
    expect(std::abs(getBackend(radial).uniforms.extent[0] - 20.0f) < 0.01f, "A radial gradient has the wrong size");
#endif
}

void testFonts()
{
    // JUCE often makes a new typeface for the same font
    auto const getFontId = [](Font const& font) {
        std::optional<uint32_t> result;
        VZGraphics::Text const label { font, "a", { 0, 0, 100, 20 }, Justification::centredLeft, false, {} };
        label.layout([&](Typeface const&, uint32_t const fontId, int) {
            result = fontId;
            return 0;
        });
        return result;
    };
    Font const regular(FontOptions(14.0f)), bold(FontOptions(14.0f, Font::bold));
    Font const first(FontOptions(Font::getDefaultTypefaceForFont(regular))), second(FontOptions(Font::getDefaultTypefaceForFont(regular)));
    expect(first.getTypefacePtr() != second.getTypefacePtr() && getFontId(first) == getFontId(second), "The same font has two ids");
    if (bold.getTypefacePtr()->getStyle() != regular.getTypefacePtr()->getStyle())
        expect(getFontId(bold) != getFontId(regular), "Two fonts share an id");

    // Without a line, both would be the same
    auto const drawText = [&](bool const underlined) {
        VZGraphicsContext context(nullptr);
        VZGraphics g(context);
        context.beginFrame(g, 1.0f);
        g.setFont(regular.withHeight(24.0f).withStyle(underlined ? Font::underlined : Font::plain));
        g.drawText("ABC", { 0.0f, 0.0f, 96.0f, 40.0f }, Justification::centred);
        Image image(Image::ARGB, 96, 40, true, SoftwareImageType());
        Graphics graphics(image);
        VZTextOutlines cache;
        cache.beginFrame();
        VZFallbackRenderer(graphics, &cache).draw(g);
        int numPixels = 0;
        for (int y = 0; y < image.getHeight(); ++y)
            for (int x = 0; x < image.getWidth(); ++x)
                numPixels += image.getPixelAt(x, y).getAlpha() > 128;
        return numPixels;
    };
    expect(drawText(true) > drawText(false), "Text isn't underlined");
}

void testRenderToImage()
{
    struct Content final : Component {
        Content() { setSize(100, 80); }
        void paint(Graphics& g) override
        {
            g.setColour(Colours::red);
            g.fillRect(20, 10, 30, 40);
            if (auto* vz = VZGraphics::from(g))
                vz->fillRoundedRectangle({ 60.0f, 10.0f, 30.0f, 40.0f }, 4.0f, Colours::lime, Colours::blue);
        }
    } content;
    VZSurface surface;
    surface.attachTo(content);

    auto const image = surface.renderToImage({ 10, 5, 200, 50 });
    expect(image.getBounds() == Rectangle<int>(90, 50), "The image isn't cut off at the edge of the component");
    expect(image.getPixelAt(9, 20) == Colours::black && image.getPixelAt(10, 20) == Colours::red, "The image has an offset");
    expect(image.getPixelAt(65, 25) == Colours::lime, "The image leaves out what VZGraphics draws");
    expect(surface.renderToImage({ 100, 0, 10, 10 }).isNull(), "There's an image of nothing");
}
}

int main()
{
    ScopedJuceInitialiser_GUI juce;
    testRecordingReuse();
    testTextureCache();
    testTransparentLines();
    testImageClips();
    testParallelText();
    testTextAcrossTiles();
    testLayers();
    testClips();
    testPaths();
    testPathCache();
    testGradients();
    testFonts();
    testRenderToImage();
    return failures == 0 ? 0 : 1;
}
