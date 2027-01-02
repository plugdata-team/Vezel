#include <vezel_juce/vezel_juce.mm>

#include "OffscreenBackend.h"
#include "TestBackend.h"
#include "SharedTests.h"
#include "TestMain.h"

#include <thread>

namespace {
void testImageUploads()
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto& backend = static_cast<TestBackend&>(renderer->getBackend());
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    auto const drawImage = [&](Image const& image) {
        context.beginFrame(g, 1.0f);
        g.drawImageTransformed(image, {});
    };
    auto const getColour = [&] {
        renderer->runTasks();
        return Colour(backend.firstPixel);
    };

    Image image(Image::ARGB, 300, 300, true, SoftwareImageType());
    image.clear(image.getBounds(), Colours::red);
    drawImage(image);
    image.clear(image.getBounds(), Colours::blue);
    expect(getColour() == Colours::red, "An image changed after it was drawn");
    drawImage(image);
    expect(getColour() == Colours::blue, "A changed image has its old pixels");

    drawImage(image.getClippedImage({ 0, 0, 280, 280 }));
    image.clear(image.getBounds(), Colours::lime);
    expect(getColour() == Colours::blue, "A part of an image changed after it was drawn");

    drawImage(image.createCopy());
    expect(getColour() == Colours::lime, "A deleted image wasn't drawn");

    drawImage(image);
    renderer->runTasks();
    context.beginFrame(g, 1.0f);
    expect(image.getReferenceCount() == 1, "An image is still in use after its upload");

    // The renderer reads it on another thread, every image has to arrive with a single colour
    std::atomic<bool> isDone = false;
    std::thread thread([&] {
        while (!isDone)
            renderer->runTasks();
    });
    for (int i = 0; i < 500; ++i) {
        image.clear(image.getBounds(), Colour(static_cast<uint8>(i), 0, 0));
        drawImage(image);
        if (i % 3 == 0)
            drawImage(image.createCopy());
    }
    isDone = true;
    thread.join();
    renderer->runTasks();
    expect(Colour(backend.firstPixels.begin()->second) == Colour(static_cast<uint8>(499), 0, 0), "The last change of an image got lost");
}

void testReusedTextures()
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto& backend = static_cast<TestBackend&>(renderer->getBackend());
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    auto const createImage = [] {
        Image image(Image::ARGB, 10, 10, true, SoftwareImageType());
        image.clear(image.getBounds(), Colours::red);
        return image;
    };

    // The image in the recording is deleted right away, and the other one has the same pixels
    Component component;
    VZComponentPainter painter(component, VZComponentPainter::CacheUntilRepaint, [&](VZGraphics& target) { target.drawImageTransformed(createImage(), {}); });
    auto image = createImage();
    auto const drawFrame = [&] {
        context.beginFrame(g, 1.0f);
        painter.draw(g);
        renderer->runTasks();
        auto const recorded = backend.firstPixels.rbegin()->first;
        g.drawImageTransformed(image, {});
        renderer->runTasks();
        return recorded;
    };
    auto const recorded = drawFrame();
    image.clear(image.getBounds(), Colours::blue);
    drawFrame();
    expect(Colour(backend.firstPixel) == Colours::blue, "A changed image has its old pixels");
    expect(Colour(backend.firstPixels[recorded]) == Colours::red, "A recording shows the pixels of another image");
}

void testSharedPatterns()
{
    // Large tiles, because smaller ones are already shared
    auto const getNumImages = [](std::string const& shapes) {
        return getBackend(drawFrame([&](VZGraphics& g) {
            g.drawSVG("<svg width='400' height='400'><pattern id='a' patternUnits='userSpaceOnUse' width='300' height='300'><rect width='300' height='300'/></pattern>" + shapes + "</svg>");
        })).created;
    };
    std::string const shape = "<rect width='50' height='50' fill='url(#a)'/>";
    expect(getNumImages(shape + shape) == getNumImages(shape), "Shapes with the same pattern don't share its pixels");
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

void testHiddenDraws()
{
    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto const& backend = getBackend(renderer);
    renderer->getBackend().createFramebuffer(400, 400);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    Component component;
    VZComponentPainter painter(component, VZComponentPainter::CacheUntilRepaint, [](VZGraphics& graphics) {
        Path star;
        star.addStar({ 20.0f, 20.0f }, 5, 6.0f, 16.0f);
        for (int i = 0; i < 100; i++)
            graphics.fillPath(star, AffineTransform::translation(static_cast<float>(i % 10) * 40.0f, static_cast<float>(i / 10) * 40.0f));
    });
    auto const getNumShapes = [&](Rectangle<int> const area, auto const& clip) {
        context.beginFrame(g, 1.0f, { area });
        clip();
        painter.draw(g);
        renderer->beginFrame(400.0f, 400.0f, 1.0f, false, { area });
        renderer->draw(g);
        renderer->endFrame();
        return backend.chunks.size();
    };
    expect(getNumShapes({ 400, 400 }, [] { }) == 100, "A recording doesn't draw all of its shapes");
    expect(getNumShapes({ 50, 50, 20, 20 }, [] { }) == 1, "A recording draws shapes outside of the repainted area");
    expect(getNumShapes({ 400, 400 }, [&] { g.reduceClipRegion(Rectangle<int>(50, 50, 20, 20)); }) == 1, "A recording draws shapes outside of the clip region");

    Image const image(Image::ARGB, 10, 10, true, SoftwareImageType());
    auto const numImages = backend.created;
    context.beginFrame(g, 1.0f, { { 100, 100 } });
    g.drawImage(image, { 200.0f, 200.0f, 10.0f, 10.0f });
    renderer->runTasks();
    expect(backend.created == numImages, "An image that isn't visible gets uploaded");
    g.drawImage(image, { 95.0f, 95.0f, 10.0f, 10.0f });
    renderer->runTasks();
    expect(backend.created == numImages + 1, "An image that's partly visible doesn't get uploaded");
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

void testThreadedText()
{
    VZTextOutlines cache;
    VZGraphics::Text const label { Font(FontOptions(24.0f)), "Wave", { 4.3f, 4.0f, 88.0f, 40.0f }, Justification::centred, false, {} };
    RectangleList<int> clipRegion(Rectangle<int>(0, 0, 96, 48));
    clipRegion.subtract({ 40, 20, 4, 6 });

    auto moved = label;
    moved.area += Point<float>(3.3f, 40.0f);
    expect(&cache.get(moved) == &cache.get(label), "The outline of a label depends on its position");

    auto const draw = [&](Rectangle<int> const& area, Point<float> const position, FillType const& fill) {
        Image image(Image::ARGB, area.getWidth(), area.getHeight(), true, SoftwareImageType());
        VZSoftwareContext context(image, -area.getPosition(), image.getBounds());
        Graphics graphics(context);
        graphics.fillAll(Colours::darkblue);
        graphics.addTransform(AffineTransform::scale(2.0f));
        VZFallbackRenderer renderer(graphics, &cache);
        renderer.addTransform(AffineTransform::translation(position));
        renderer.clipToRectangles(clipRegion);
        renderer.excludeClip({ 55.0f, 10.0f, 9.0f, 30.0f }, {});
        if (fill.isGradient())
            renderer.setGradient(*fill.gradient, {}, 1.0f);
        else
            renderer.setColour(fill.colour);
        renderer.drawString(label);
        return image;
    };

    struct Frame {
        Point<float> position;
        FillType fill;
    };
    std::array const frames {
        Frame { {}, Colours::white },
        Frame { {}, Colours::orange.withAlpha(0.6f) },
        Frame { {}, ColourGradient(Colours::red, 0.0f, 0.0f, Colours::lime, 96.0f, 0.0f, false) },
        Frame { { 5.2f, 1.5f }, Colours::white },
    };
    for (auto const& frame : frames) {
        cache.beginFrame();
        // The label crosses the edges of all four tiles
        std::array const tiles { Rectangle<int>(0, 0, 100, 50), Rectangle<int>(100, 0, 100, 50), Rectangle<int>(0, 50, 100, 50), Rectangle<int>(100, 50, 100, 50) };
        std::array<Image, 4> images;
        std::vector<std::thread> threads;
        for (size_t i = tiles.size(); i-- > 0;)
            threads.emplace_back([&, i] { images[i] = draw(tiles[i], frame.position, frame.fill); });
        for (auto& thread : threads)
            thread.join();

        auto const whole = draw({ 200, 100 }, frame.position, frame.fill);
        int numDifferent = 0;
        for (size_t i = 0; i < tiles.size(); ++i)
            for (int y = 0; y < 50; ++y)
                for (int x = 0; x < 100; ++x) {
                    auto const expected = whole.getPixelAt(tiles[i].getX() + x, tiles[i].getY() + y), actual = images[i].getPixelAt(x, y);
                    numDifferent += std::max({ std::abs(expected.getRed() - actual.getRed()), std::abs(expected.getGreen() - actual.getGreen()), std::abs(expected.getBlue() - actual.getBlue()) }) > 4;
                }
        // JUCE itself can round a few pixels differently when an outline moves
        expect(numDifferent < 5, "Text in tiles doesn't look the same as in one image");
    }
}

void testImageClips()
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    context.beginFrame(g, 1.0f, { { 32, 32 } });
    VZLowLevelGraphicsContext juceContext(g);
    Graphics graphics(juceContext);
    {
        Graphics::ScopedSaveState const state(graphics);
        expect(!graphics.reduceClipRegion(Image(), {}), "An invalid mask must empty the clip");
    }
    {
        Graphics::ScopedSaveState const state(graphics);
        Image mask(Image::ARGB, 4, 4, true, SoftwareImageType());
        expect(!graphics.reduceClipRegion(mask, AffineTransform::translation(50.0f, 50.0f)), "An offscreen mask must empty the clip");
    }
    expect(!graphics.isClipEmpty(), "Restoring graphics state lost the original clip");
}

void testSmallShapes()
{
    // VZSoftwareContext only looks at the lines of a shape, that shouldn't change any pixels
    Path shape;
    shape.addStar({ 30.0f, 30.0f }, 5, 6.0f, 14.0f, 0.3f);
    shape.addEllipse(24.5f, 38.2f, 20.0f, 9.0f);
    auto const draw = [&](bool const isVezel, AffineTransform const& transform, bool const clips) {
        Image image(Image::ARGB, 100, 100, true, SoftwareImageType());
        std::unique_ptr<LowLevelGraphicsContext> context;
        if (isVezel)
            context = std::make_unique<VZSoftwareContext>(image, Point<int>(-7, -5), Rectangle<int>(4, 6, 80, 70));
        else
            context = std::make_unique<LowLevelGraphicsSoftwareRenderer>(image, Point<int>(-7, -5), Rectangle<int>(4, 6, 80, 70));
        Graphics g(*context);
        g.addTransform(AffineTransform::scale(1.5f));
        g.setGradientFill({ Colours::red, 0.0f, 0.0f, Colours::blue.withAlpha(0.5f), 60.0f, 60.0f, false });
        if (clips) {
            Graphics::ScopedSaveState const state(g);
            g.reduceClipRegion(shape, transform);
            g.reduceClipRegion(shape, transform.translated(3.0f, 2.0f));
            g.fillAll();
        } else {
            g.fillPath(shape, transform);
        }
        g.fillRect(50, 2, 5, 5); // the clip region has to be the same again
        return image;
    };
    for (auto const& transform : { AffineTransform(), AffineTransform::rotation(0.4f), AffineTransform::translation(-25.0f, -30.0f), AffineTransform::translation(20.3f, 12.7f), AffineTransform::translation(500.0f, 0.0f) }) {
        for (auto const clips : { false, true }) {
            auto const image = draw(true, transform, clips), expected = draw(false, transform, clips);
            bool same = true;
            for (int y = 0; y < image.getHeight(); ++y)
                for (int x = 0; x < image.getWidth(); ++x)
                    same = same && image.getPixelAt(x, y) == expected.getPixelAt(x, y);
            expect(same, "A small shape looks different than in JUCE");
        }
    }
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

    // From pixel 38.75 to 76.25, so the clip region is from 38 to 77
    VZComponentPainter panel(component, VZComponentPainter::CacheUntilRepaint, [](VZGraphics& g) {
        g.reduceClipRegion(Rectangle<int>(30, 20));
        g.fillAll();
    });
    auto const moved = drawFrame([&](VZGraphics& g) {
        g.addTransform(AffineTransform::translation(31.0f, 11.0f));
        panel.draw(g);
    }, 1.25f);
    auto const& filled = getBackend(moved).opaqueAreas;
    expect(filled.size() == 1 && filled[0].getX() == 38 && filled[0].getRight() == 77, "Filling a component in a recording leaves out a part of its edge");
}

void testClips()
{
    // Only the part inside the clip region is visible, the top left corner isn't
    Component component;
    VZComponentPainter cached(component, VZComponentPainter::CacheUntilRepaint, [](VZGraphics& g) { g.fillRect(Rectangle<int>(40, 40)); });
    for (auto const& [clip, origin] : { std::pair { Rectangle<int>(100, 100), Point<int>(-20, -20) }, std::pair { Rectangle<int>(20, 20, 30, 30), Point<int>() } }) {
        auto const drawn = drawFrame([&](VZGraphics& g) {
            g.reduceClipRegion(clip);
            g.setOrigin(origin);
            cached.draw(g);
        });
        expect(!getBackend(drawn).opaqueAreas.empty(), "A cached component that's partly outside the clip region disappears");
    }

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
    expect(getBackend(separate).opaqueAreas == std::vector { left, right }, "Clipping to two rectangles doesn't draw in each of them");
    auto const nested = drawClipped([&](VZGraphics& g) {
        g.reduceClipRegion(areas);
        g.excludeClipRegion({ 0, 0, 100, 30 });
        g.excludeClipRegion({ 0, 40, 100, 5 });
    });
    expect(getBackend(nested).opaqueAreas.size() == 4, "Rectangles inside of each other aren't combined");

    // Just like in JUCE, only the pixels that are completely covered by an excluded rectangle are left out
    auto const rounded = drawFrame([](VZGraphics& g) {
        g.reduceClipRegion(Rectangle<int>(7, 9, 143, 181));
        g.excludeClipRegion({ 21, 21, 71, 31 });
        g.excludeClipRegion({ 34, 76, 71, 31 });
        g.fillAll();
    }, 1.5f);
    auto const isDrawn = [&](int x, int y) { return std::ranges::count_if(getBackend(rounded).opaqueAreas, [&](auto const& area) { return area.contains(x, y); }) == 1; };
    expect(isDrawn(31, 31) && !isDrawn(32, 32) && !isDrawn(137, 77) && isDrawn(138, 77) && isDrawn(157, 159) && !isDrawn(156, 159), "An excluded rectangle isn't rounded like in JUCE");

    // The edges don't change if only one of the rectangles gets drawn again
    auto const drawList = [&](Rectangle<int> const visible) {
        return getBackend(drawFrame([&](VZGraphics& g) {
            g.reduceClipRegion(visible);
            RectangleList<int> list(Rectangle<int>(11, 11, 20, 15));
            list.add(Rectangle<int>(51, 11, 20, 15));
            g.reduceClipRegion(list);
            g.fillAll();
        }, 1.5f)).layerPixels > 0;
    };
    expect(drawList({ 0, 0, 200, 200 }) == drawList({ 0, 0, 40, 40 }), "The edges of a clip region depend on what is visible");

    // If it's rotated, that needs a texture
    auto const drawRotated = [](auto const& clip) {
        auto const renderer = drawFrame([&](VZGraphics& g) {
            g.addTransform(AffineTransform::rotation(0.2f));
            g.reduceClipRegion(Rectangle<int>(30, 10, 100, 80));
            clip(g);
            g.fillAll();
        });
        return getBackend(renderer).drawn;
    };
    auto const excluded = drawRotated([](VZGraphics& g) { g.excludeClipRegion({ 50, 30, 20, 20 }); });
    auto const expected = drawRotated([](VZGraphics& g) {
        RectangleList<int> remaining(g.getClipBounds());
        remaining.subtract(Rectangle<int>(50, 30, 20, 20));
        g.reduceClipRegion(remaining);
    });
    expect(excluded.size() > 8 && std::ranges::equal(excluded, expected, [](VZPathPoint const& a, VZPathPoint const& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }), "Excluding a rectangle from a rotated clip region goes wrong");

    auto const usesTexture = [&](Rectangle<float> const& inside, float const cornerSize) {
        return getBackend(drawClipped([&](VZGraphics& g) {
            g.reduceClipRegion(Rectangle<float>(10.0f, 10.0f, 100.0f, 80.0f), 20.0f);
            g.reduceClipRegion(inside, cornerSize);
        })).layerPixels > 0;
    };
    expect(usesTexture({ 12.0f, 12.0f, 96.0f, 76.0f }, 5.0f) && usesTexture({ 50.0f, 20.0f, 100.0f, 80.0f }, 20.0f), "A round clip that sticks out of another one isn't cut off");

    auto const skipsClip = [](Rectangle<float> const& area) {
        return getBackend(drawFrame([&](VZGraphics& g) {
            Path path;
            path.addTriangle(area.getTopLeft(), area.getTopRight(), area.getBottomLeft());
            g.reduceClipRegion(Rectangle<float>(10.0f, 10.0f, 100.0f, 80.0f), 20.0f);
            g.fillPath(path);
        })).uniforms.scissorRadius < 0.0f;
    };
    expect(!skipsClip({ 11.0f, 11.0f, 30.0f, 30.0f }) && !skipsClip({ 30.0f, 30.0f, 90.0f, 30.0f }), "A path that sticks out of the clip region isn't cut off");
}

// Draws on a real GPU, and the same with JUCE. White on black, so the colour says how much of a pixel is filled
class PixelTest {
public:
    explicit PixelTest(OffscreenBackend target)
        : offscreen(std::move(target))
        , renderer(std::make_shared<VZRenderer>(std::move(offscreen.backend)))
    {
        renderer->getBackend().createFramebuffer(size, size);
    }

    ~PixelTest()
    {
        offscreen.activate();
    }

    // Repaints these areas one by one, or everything if there are none
    Image drawWithGPU(auto const& draw, float const alpha = 1.0f, std::vector<Rectangle<int>> const& areas = {})
    {
        Image image;
        withAutoreleasePool([&] {
            offscreen.activate();
            for (auto const& area : areas.empty() ? std::vector { Rectangle<int>(size, size) } : areas) {
                context.beginFrame(graphics, 1.0f, { area });
                drawOnBlack(graphics, draw, alpha);
                renderer->runTasks();
                renderer->beginFrame(size, size, 1.0f, areas.empty(), { area });
                renderer->draw(graphics);
                renderer->endFrame();
            }
            offscreen.finish();
            image = offscreen.capture(size, size);
        });
        return image;
    }

    bool usesGPU() const
    {
        return !renderer->getBackend().wantsEdges();
    }

    struct Difference {
        int numMissing = 0; // pixels that JUCE fills completely
        int numExtra = 0; // pixels that JUCE leaves empty, or that get drawn twice
        int numDifferent = 0; // by more than 3%
        double brightness = 0.0; // of everything together, 1 is the same as JUCE
    };

    // The edges can be a bit different
    Difference compareWithJUCE(auto const& draw, float const alpha = 1.0f)
    {
        Image expected(Image::ARGB, size, size, true, SoftwareImageType());
        {
            Graphics g(expected);
            drawOnBlack(g, draw, alpha);
        }
        auto const image = drawWithGPU(draw, alpha);
        Difference result;
        double sum = 0.0, expectedSum = 0.0;
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                auto const value = image.getPixelAt(x, y).getRed() / alpha, expectedValue = expected.getPixelAt(x, y).getRed() / alpha;
                result.numMissing += expectedValue > 252.0f && value < 191.0f;
                result.numExtra += value > (expectedValue == 0.0f ? 64.0f : 280.0f);
                result.numDifferent += std::abs(value - expectedValue) > 8.0f;
                sum += value;
                expectedSum += expectedValue;
            }
        }
        result.brightness = sum / expectedSum;
        return result;
    }

private:
    static void drawOnBlack(auto& g, auto const& draw, float const alpha)
    {
        g.setColour(Colours::black);
        g.fillRect(Rectangle<int>(size, size));
        g.setColour(Colours::white.withAlpha(alpha));
        draw(g);
    }

    static constexpr int size = 400;
    OffscreenBackend offscreen;
    std::shared_ptr<VZRenderer> renderer;
    VZGraphicsContext context { renderer };
    VZGraphics graphics { context };
};

void testUnevenStrokes(PixelTest& test)
{
    auto const isSame = [&](Path const& path, PathStrokeType const& type, AffineTransform const& scale = AffineTransform::scale(1.0f, 1.03f)) {
        return std::ranges::all_of(std::array { 1.0f, 0.5f }, [&](float const alpha) {
            auto const difference = test.compareWithJUCE([&](auto& g) {
                g.addTransform(scale);
                g.strokePath(path, type);
            }, alpha);
            return difference.numMissing + difference.numExtra <= 8; // in very sharp curves, also without a scale
        });
    };

    Path ellipse, corner;
    ellipse.addEllipse(50.0f, 50.0f, 200.0f, 140.0f);
    corner.startNewSubPath(50.0f, 50.0f);
    corner.lineTo(120.0f, 130.0f);
    corner.lineTo(190.0f, 50.0f);
    for (auto const joint : { PathStrokeType::mitered, PathStrokeType::curved, PathStrokeType::beveled }) {
        expect(isSame(ellipse, PathStrokeType(10.0f, joint)), "A curve with an uneven scale is too thick or thin");
        for (auto const cap : { PathStrokeType::butt, PathStrokeType::square, PathStrokeType::rounded })
            expect(isSame(corner, PathStrokeType(20.0f, joint, cap), AffineTransform::scale(1.5f, 1.0f)), "The corners or ends of a line with an uneven scale are wrong");
    }

    Random random(1);
    for (int i = 0; i < 40; ++i) {
        auto const getPoint = [&] { return Point<float>(50.0f + random.nextFloat() * 300.0f, 50.0f + random.nextFloat() * 300.0f); };
        Path crossed;
        crossed.startNewSubPath(getPoint());
        for (int j = 0; j < 3; ++j) {
            auto const control1 = getPoint(), control2 = getPoint();
            crossed.cubicTo(control1, control2, getPoint());
        }
        crossed.closeSubPath();
        expect(isSame(crossed, PathStrokeType(10.0f, PathStrokeType::curved)), "A closed line that crosses itself is too thick or thin with an uneven scale");
    }

    // These go back over themselves
    auto const scale = AffineTransform::scale(1.0f, 1.25f);
    auto const isFilled = [&](Path const& path, PathStrokeType const& type, std::vector<Point<float>> const& points) {
        auto const image = test.drawWithGPU([&](auto& g) {
            g.addTransform(scale);
            g.strokePath(path, type);
        });
        return std::ranges::all_of(points, [&](Point<float> const& point) {
            auto const pixel = point.transformedBy(scale).toInt();
            return image.getPixelAt(pixel.x, pixel.y).getRed() == 255;
        });
    };
    Path dot;
    dot.startNewSubPath(200.0f, 200.0f);
    dot.lineTo(200.4f, 200.0f);
    dot.closeSubPath();
    expect(isFilled(dot, PathStrokeType(20.0f, PathStrokeType::curved), { { 194.0f, 200.0f }, { 206.0f, 200.0f } }), "Half of a dot is missing");

    for (int i = 0; i < 200; ++i) {
        Line<float> const line(Point(200.0f, 160.0f), Point(200.0f, 160.0f).getPointOnCircumference(100.0f, random.nextFloat() * MathConstants<float>::twoPi));
        Path back;
        back.startNewSubPath(line.getStart());
        back.lineTo(line.getEnd());
        back.closeSubPath();
        std::vector<Point<float>> points;
        for (float along = 0.05f; along < 1.0f; along += 0.1f)
            for (float const across : { -3.0f, 0.1f, 3.0f })
                points.push_back(line.getPointAlongLine(100.0f * along, across));
        expect(isFilled(back, PathStrokeType(10.0f), points), "A line that goes straight back has a hole with an uneven scale");
    }

    // Thinner than a pixel, so they become transparent instead
    Path zigzag;
    zigzag.startNewSubPath(20.0f, 20.0f);
    for (int i = 1; i < 8; i++)
        zigzag.lineTo(20.0f + 25.0f * static_cast<float>(i), i % 2 == 0 ? 20.0f : 120.0f);
    for (auto const& transform : { AffineTransform::scale(1.0f, 1.5f), AffineTransform::scale(1.0f, 0.25f), AffineTransform::scale(1.8f, 0.6f), AffineTransform::scale(1.0f, 2.0f).rotated(0.4f, 100.0f, 100.0f) }) {
        for (float const width : { 0.25f, 0.5f, 1.0f }) {
            auto const path = test.compareWithJUCE([&](auto& g) {
                g.addTransform(transform);
                g.strokePath(zigzag, PathStrokeType(width));
            });
            auto const line = test.compareWithJUCE([&](auto& g) {
                g.addTransform(transform);
                g.drawLine(20.0f, 20.0f, 180.0f, 150.0f, width);
            });
            expect(std::abs(path.brightness - 1.0) < 0.2 && std::abs(line.brightness - 1.0) < 0.2, "A thin line with an uneven scale has the wrong opacity");
        }
    }
}

// Repainting a part of a recording shouldn't change any pixels, also not next to shapes that stick out of their path or text area
void testPartialRecordings(PixelTest& test)
{
    Component component;
    VZComponentPainter painter(component, VZComponentPainter::CacheUntilRepaint, [](VZGraphics& g) {
        Path star;
        star.addStar({}, 5, 6.0f, 16.0f);
        for (int i = 0; i < 64; i++) {
            VZGraphics::ScopedSaveState const state(g);
            g.addTransform(AffineTransform::rotation(static_cast<float>(i % 7) * 0.2f).translated(static_cast<float>(i % 8) * 48.0f + 24.3f, static_cast<float>(i / 8) * 48.0f + 24.7f));
            switch (i % 8) {
            case 0: g.fillPath(star); break;
            case 1: g.strokePath(star, PathStrokeType(3.0f)); break;
            case 2: g.setFont(FontOptions(40.0f)); g.drawText("fjÅ", { -8.0f, -5.0f, 16.0f, 10.0f }, Justification::centred, false); break;
            case 3: g.drawShadow({ -8.0f, -8.0f, 16.0f, 16.0f }, 4.0f, 8.0f, Colours::white); break;
            case 4: g.drawLine(-15.0f, -12.0f, 15.0f, 12.0f, 5.0f); break;
            case 5: g.reduceClipRegion(star); g.fillRect(Rectangle<float>(-20.0f, -20.0f, 30.0f, 30.0f)); break;
            case 6:
                g.beginTransparencyLayer(0.5f);
                g.fillPath(star);
                g.fillEllipse({ -8.0f, -8.0f, 24.0f, 16.0f });
                g.endTransparencyLayer();
                break;
            default: g.drawRoundedRectangle({ -15.0f, -10.0f, 30.0f, 20.0f }, 5.0f, 2.0f); break;
            }
        }
    });
    std::vector<Rectangle<int>> areas;
    for (int i = 0; i < 256; i++)
        areas.emplace_back(i % 16 * 25, i / 16 * 25, 25, 25);
    for (auto const& transform : { AffineTransform(), AffineTransform::scale(0.7f, 1.2f).translated(20.5f, -30.0f), AffineTransform::rotation(0.5f, 200.0f, 200.0f) }) {
        auto const draw = [&](VZGraphics& g) {
            g.addTransform(transform);
            painter.draw(g);
        };
        test.drawWithGPU(draw);
        auto const expected = test.drawWithGPU(draw);
        auto const image = test.drawWithGPU(draw, 1.0f, areas);
        int numDifferent = 0;
        for (int y = 0; y < image.getHeight(); ++y)
            for (int x = 0; x < image.getWidth(); ++x)
                numDifferent += std::abs(image.getPixelAt(x, y).getRed() - expected.getPixelAt(x, y).getRed()) > 2;
        expect(numDifferent == 0, "Repainting parts of a recording changes pixels");
    }
}

#if JUCE_MAJOR_VERSION >= 9
void testStartCircles(PixelTest& test)
{
    struct Circle {
        float x, y, radius;
    };
    // Inside of each other, touching, next to each other, and then the same with the largest one first
    for (auto const& [start, end] : { std::pair<Circle, Circle> { { 160, 180, 20 }, { 200, 200, 150 } }, { { 200, 200, 0 }, { 280, 200, 80 } }, { { 100, 100, 20 }, { 280, 260, 60 } }, { { 200, 200, 150 }, { 160, 180, 20 } }, { { 280, 260, 60 }, { 100, 100, 20 } } }) {
        auto const difference = test.compareWithJUCE([&](auto& g) {
            ColourGradient gradient(Colours::white, start.x, start.y, Colour(0xff202020), end.x, end.y, true);
            gradient.addColour(0.4, Colour(0xff808080));
            gradient.startRadius = start.radius;
            gradient.endRadius = end.radius;
            g.setGradientFill(gradient);
            g.fillRect(Rectangle<int>(0, 0, 400, 400));
        });
        expect(difference.numDifferent < 800, "A gradient with a start circle looks different in JUCE");
    }
}
#endif

// JUCE adds up areas that overlap too, so this compares with a larger picture
void testCrossingEdges(PixelTest& test)
{
    constexpr int size = 400, scale = 4;
    Random random(1);
    auto const next = [&](float const low, float const high) { return low + (high - low) * random.nextFloat(); };
    for (bool const isNonZero : { true, false }) {
        int numWrong = 0;
        for (int i = 0; i < 20; i++) {
            Path path;
            path.setUsingNonZeroWinding(isNonZero);
            for (int j = 0; j < 4; j++) {
                auto const x1 = next(0.0f, 60.0f), y1 = next(40.0f, 360.0f), x2 = next(340.0f, 400.0f), y2 = y1 + next(-25.0f, 25.0f), x3 = next(0.0f, 400.0f), y3 = next(0.0f, 400.0f);
                path.addTriangle(j % 2 ? x1 : x2, y1, j % 2 ? x2 : x1, y2, x3, y3);
            }
            path.addRectangle(Rectangle<float> { next(50.0f, 250.0f), next(0.0f, 150.0f), next(50.0f, 140.0f), next(100.0f, 240.0f) }); // braces keep the order the same in every compiler

            Image large(Image::RGB, size * scale, size * scale, true, SoftwareImageType());
            {
                Graphics g(large);
                g.setColour(Colours::white);
                g.fillPath(path, AffineTransform::scale(scale));
            }
            auto const image = test.drawWithGPU([&](auto& g) { g.fillPath(path); });
            Image::BitmapData const pixels(image, Image::BitmapData::readOnly), expected(large, Image::BitmapData::readOnly);
            for (int y = 0; y < size; y++) {
                for (int x = 0; x < size; x++) {
                    int sum = 0;
                    for (int j = 0; j < scale * scale; j++)
                        sum += expected.getPixelColour(x * scale + j % scale, y * scale + j / scale).getRed();
                    numWrong += std::abs(pixels.getPixelColour(x, y).getRed() - sum / (scale * scale)) > 64;
                }
            }
        }
        expect(numWrong < 45, "Edges that cross have the wrong colour");
    }
}

// The shaders are green and their fallbacks are red. They're made while the window already exists, and can have the same names
void testCustomShaders(PixelTest& test)
{
    auto const makeShader = [](String const& result) {
        auto const source = "float getGreen() { return " + result + "; }\nvec4 test() { return vec4(0.0, getGreen(), 0.0, 1.0); }";
        return std::make_unique<VZShader>("test", source, source, [](VZGraphics& g, VZShader::Shape const& shape, VZShader::Parameters const&) {
            g.setColour(Colours::red);
            g.fillRect(shape.area);
        });
    };
    Path line;
    line.startNewSubPath(210.0f, 300.0f);
    line.lineTo(390.0f, 300.0f);
    auto const path = std::make_shared<Path const>(line);
    auto const draw = [&](VZGraphics& g, VZShader const& first, VZShader const& second) {
        g.fillWithShader(first, { 0.0f, 0.0f, 200.0f, 200.0f }, {});
        g.fillRect(Rectangle<int>(50, 50, 100, 100));
        for (int i = 0; i < 20; i++)
            g.fillWithShader(i % 2 == 0 ? first : second, { 200.0f + static_cast<float>(i) * 10.0f, 0.0f, 10.0f, 10.0f }, {});
        g.fillWithShader(second, { 0.0f, 200.0f, 200.0f, 200.0f }, {}, { 50.0f, 250.0f, 100.0f, 100.0f });
        g.strokeWithShader(second, path, 50.0f, {});
    };
    auto const isSame = [&](Image const& image, int const x, int const y, Colour const expected) {
        auto const colour = image.getPixelAt(x, y);
        return std::abs(colour.getRed() - expected.getRed()) < 3 && std::abs(colour.getGreen() - expected.getGreen()) < 3 && std::abs(colour.getBlue() - expected.getBlue()) < 3;
    };
    auto const green = test.usesGPU() ? Colour(0, 255, 0) : Colours::red, darkGreen = test.usesGPU() ? Colour(0, 128, 0) : Colours::red;
    for (int i = 0; i < 3; i++) {
        auto const first = makeShader("1.0"), second = makeShader("0.5");
        auto const image = test.drawWithGPU([&](auto& g) { draw(g, *first, *second); });
        expect(isSame(image, 20, 20, green) && isSame(image, 100, 100, Colours::white) && isSame(image, 205, 5, green) && isSame(image, 215, 5, darkGreen) && isSame(image, 20, 220, darkGreen) && isSame(image, 300, 300, darkGreen), "A custom shader has the wrong colour");
        expect(!test.usesGPU() || isSame(image, 100, 300, Colours::black), "A custom shader draws in its hole");
    }

    // The first frame finds out that it doesn't work, and after that a cached recording also needs the fallback
    auto const working = makeShader("1.0"), broken = makeShader("missing");
    Component component;
    VZComponentPainter painter(component, VZComponentPainter::CacheUntilRepaint, [&](VZGraphics& g) { draw(g, *working, *broken); });
    auto const drawCached = [&](auto& g) { painter.draw(g); };
    auto const image = test.drawWithGPU(drawCached);
    expect(isSame(image, 20, 20, green) && isSame(image, 20, 220, test.usesGPU() ? Colours::black : Colours::red), "A broken shader also breaks others");
    auto const next = test.drawWithGPU(drawCached);
    expect(isSame(next, 20, 20, green) && isSame(next, 20, 220, Colours::red), "A broken shader doesn't use its fallback");
}

void testPixels()
{
    std::vector<std::pair<char const*, std::function<OffscreenBackend()>>> const backends {
        { "Software", [] { return createSoftwareBackend(); } },
#if VEZEL_METAL
        { "Metal", [] { return createMetalBackend(); } },
#endif
#if VEZEL_GL
        { "OpenGL", [] {
             auto backend = createGLBackend();
             if (backend.finishShaders)
                 backend.finishShaders();
             return backend;
         } },
        { "OpenGL while the driver makes the shaders", [] { return createGLBackend(); } },
#endif
    };
    for (auto const& [name, create] : backends) {
        auto backend = create();
        if (!backend.backend) {
            std::cerr << name << " doesn't work here, so its pixels aren't tested\n";
            continue;
        }
        auto const numFailures = failures;
        PixelTest test(std::move(backend));
        testUnevenStrokes(test);
        testCrossingEdges(test);
        testPartialRecordings(test);
        testCustomShaders(test);
#if JUCE_MAJOR_VERSION >= 9
        testStartCircles(test);
#endif
        if (failures > numFailures)
            std::cerr << "That was with " << name << '\n';
    }
}

void testFonts()
{
    // JUCE often makes a new typeface for the same font
    auto const getFontId = [](Font const& font) {
        std::optional<uint32_t> result;
        VZGraphics::Text const label { font, "a", { 0, 0, 100, 20 }, Justification::centredLeft, false, {} };
        label.layout([&](Font const&, uint32_t const fontId, int) {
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

void testTextCache()
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto& backend = static_cast<TestBackend&>(renderer->getBackend());
    backend.createFramebuffer(200, 100);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    auto const getNumUploaded = [&](String const& text, Rectangle<float> const area, float const fontHeight) {
        context.beginFrame(g, 1.0f);
        g.setFont(FontOptions(fontHeight));
        g.drawText(text, area, Justification::centred);
        renderer->runTasks();
        renderer->beginFrame(200, 100, 1.0f, true, { { 0, 0, 200, 100 } });
        renderer->draw(g);
        renderer->endFrame();
        return backend.numUploaded;
    };

    auto const first = getNumUploaded("Some text", { 0, 0, 100, 20 }, 14.0f);
    expect(getNumUploaded("Some text", { 30, 40, 90, 20 }, 14.0f) == first, "Text has the layout of another area");
    expect(getNumUploaded("Some text", { 30, 40, 100, 20 }, 15.0f) == first, "Text has the layout of another font");

    auto const moved = getNumUploaded("Some text", { 0, 0, 100, 20 }, 14.0f);
    auto& look = LookAndFeel::getDefaultLookAndFeel();
    look.setDefaultSansSerifTypeface(Font(FontOptions(14.0f, Font::bold)).getTypefacePtr());
    expect(getNumUploaded("Some text", { 0, 0, 100, 20 }, 14.0f) > moved, "Text still has the old default font");
    look.setDefaultSansSerifTypeface(nullptr);

    auto const getNumDrawn = [&](String const& text) {
        context.beginFrame(g, 1.0f);
        GlyphArrangement glyphs;
        glyphs.addLineOfText(FontOptions(24.0f), text, 10.0f, 50.0f);
        VZLowLevelGraphicsContext juceContext(g);
        Graphics graphics(juceContext);
        glyphs.draw(graphics);
        renderer->beginFrame(200, 100, 1.0f, true, { { 0, 0, 200, 100 } });
        renderer->draw(g);
        renderer->endFrame();
        return backend.drawn.size();
    };
    auto const emoji = String::fromUTF8("\xF0\x9F\x98\x80");
    expect(getNumDrawn(emoji + " " + emoji) == getNumDrawn(emoji) * 2, "An emoji after a space is missing");
}

void testSVGImages()
{
    auto const drawImage = [](int const width, int const height, std::function<void(VZGraphics&)> const& draw) {
        Image const image(Image::ARGB, width, height, true, SoftwareImageType());
        Graphics graphics(image);
        VZGraphics::draw(graphics, draw);
        return [image](int const x, int const y) { return image.getPixelAt(x, y); };
    };
    runSVGTests(drawImage, 1.5f);
    testSVGText(drawImage, Font(FontOptions()));

    // Every character that the font doesn't have can come with its own typeface, but they share one underline
    auto const japanese = drawImage(120, 40, [](VZGraphics& g) {
        g.drawSVG(R"svg(<svg width="120" height="40"><text x="3.3" y="28" font-size="24" fill="white" text-decoration="underline">&#x65e5;&#x672c;&#x65e5;&#x672c;</text></svg>)svg");
    });
    auto const getUnderline = [&](int const x) {
        int alpha = 0;
        for (int y = 29; y < 40; ++y)
            alpha = std::max<int>(alpha, japanese(x, y).getAlpha());
        return alpha;
    };
    expect(getUnderline(4) > 0, "Text from another font isn't underlined");
    for (int x = 5; x < 95; ++x)
        expect(getUnderline(x) >= getUnderline(4), "An underline has a seam between characters from another font");
}

void testRenderToImage()
{
    struct Content final : Component {
        Content()
        {
            setSize(100, 80);
        }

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

void testShadows()
{
    VZGraphics::ShadowLayer const layers[] = { { .radius = 4.0f, .opacity = 0.5f, .offset = { 0.0f, 1.0f } }, { .radius = 9.0f, .opacity = 0.5f, .offset = { 2.0f, 3.0f }, .spread = 1.0f } };

    // The software renderer repeats parts of the shadow and leaves out the middle, and that has to look like blurring all of it. The edges are only a bit lighter
    auto const getDifference = [](Rectangle<float> const area, float const corners, std::span<VZGraphics::ShadowLayer const> const shadow, float const scale) {
        auto const draw = [&](VZGraphics::DrawFunction const& function) {
            Image image(Image::ARGB, roundToInt(360.0f * scale), roundToInt(110.0f * scale), true, SoftwareImageType());
            Graphics graphics(image);
            graphics.addTransform(AffineTransform::scale(scale));
            VZGraphics::draw(graphics, function);
            graphics.setColour(Colours::white);
            graphics.fillRoundedRectangle(area, corners);
            return image;
        };
        auto const parts = draw([&](VZGraphics& g) { g.drawShadow(area, corners, shadow); });
        auto const whole = draw([&](VZGraphics& g) {
            Path path;
            path.addRoundedRectangle(area, corners);
            g.drawShadow(path, shadow);
        });
        int difference = 0;
        for (int y = 0; y < parts.getHeight(); ++y)
            for (int x = 0; x < parts.getWidth(); ++x)
                difference = std::max(difference, std::abs(parts.getPixelAt(x, y).getAlpha() - whole.getPixelAt(x, y).getAlpha()));
        return difference;
    };
    VZGraphics::ShadowLayer const below[] = { { .radius = 8.0f, .opacity = 0.6f, .offset = { 0.0f, 6.0f } } }, sharp[] = { { .radius = 0.0f, .opacity = 0.5f, .offset = { 5.0f, 5.0f } } }, distant[] = { { .radius = 4.0f, .opacity = 0.5f, .offset = { 14.0f, 14.0f } } };
    expect(getDifference({ 30.0f, 30.0f, 300.0f, 45.0f }, 10.0f, layers, 1.0f) <= 5, "The shadow of a rectangle has seams");
    expect(getDifference({ 32.0f, 32.0f, 280.0f, 48.0f }, 10.0f, layers, 1.25f) <= 5, "The shadow of a rectangle has seams if the scale isn't a whole number");
    expect(getDifference({ 30.0f, 30.0f, 100.0f, 40.0f }, 20.0f, below, 1.0f) <= 5, "The shadow of a round shape with an offset has a step in the middle");
    expect(getDifference({ 30.0f, 30.0f, 100.0f, 40.0f }, 0.0f, sharp, 1.0f) == 0, "A shadow without a blur isn't a rectangle");
    expect(getDifference({ 30.0f, 30.0f, 100.0f, 40.0f }, 12.0f, distant, 1.0f) <= 5, "A shadow with a large offset is missing next to a round corner");

    VZGraphics::ShadowLayer const smaller[] = { { .radius = 10.0f, .opacity = 0.5f, .offset = { 0.0f, 20.0f }, .spread = -18.0f } };
    expect(getDifference({ 30.0f, 30.0f, 100.0f, 40.0f }, 0.0f, smaller, 1.0f) <= 5, "A shadow that is much smaller than its rectangle is too dark");

    drawFrame([&](VZGraphics& g) {
        Path infinite;
        infinite.addTriangle(10.0f, 10.0f, std::numeric_limits<float>::infinity(), 50.0f, 10.0f, 90.0f);
        g.drawShadow(infinite, layers);
    });

    auto const inLayer = drawFrame([&](VZGraphics& g) {
        g.beginTransparencyLayer(0.5f);
        g.drawShadow({ 50.0f, 50.0f, 40.0f, 60.0f }, 10.0f, below);
        g.fillRect(Rectangle<float>(50.0f, 50.0f, 40.0f, 60.0f));
        g.endTransparencyLayer();
    });
    expect(getBackend(inLayer).layerPixels >= 56 * 83, "A transparency layer cuts off the shadow");
}
}

int runMain(ArgumentList const&)
{
    runSharedTests();
    testRecordingReuse();
    testHiddenDraws();
    testImageUploads();
    testReusedTextures();
    testSharedPatterns();
    testImageClips();
    testParallelText();
    testTextAcrossTiles();
    testThreadedText();
    testSmallShapes();
    testLayers();
    testClips();
    testPixels();
    testFonts();
    testTextCache();
    testSVGImages();
    testRenderToImage();
    testShadows();
    return failures == 0 ? 0 : 1;
}
