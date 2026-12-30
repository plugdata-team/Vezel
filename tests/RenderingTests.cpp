#include <vezel_juce/vezel_juce.mm>

#include "TestBackend.h"
#include "SharedTests.h"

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
    auto const& filled = getBackend(moved).drawn.at(0);
    auto const& t = getBackend(moved).uniforms.transform;
    expect(std::min(filled.x, filled.z) * t[0] + t[2] <= 38.01f / 1.25f && std::max(filled.x, filled.z) * t[0] + t[2] >= 76.99f / 1.25f, "Filling a component in a recording leaves out a part of its edge");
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
    expect(getBackend(separate).scissors == std::vector { left, right }, "Clipping to two rectangles doesn't draw in each of them");
    auto const nested = drawClipped([&](VZGraphics& g) {
        g.reduceClipRegion(areas);
        g.excludeClipRegion({ 0, 0, 100, 30 });
        g.excludeClipRegion({ 0, 40, 100, 5 });
    });
    expect(getBackend(nested).scissors.size() == 4, "Rectangles inside of each other aren't combined");

    // Just like in JUCE, only the pixels that are completely covered by an excluded rectangle are left out
    auto const rounded = drawFrame([](VZGraphics& g) {
        g.reduceClipRegion(Rectangle<int>(7, 9, 143, 181));
        g.excludeClipRegion({ 21, 21, 71, 31 });
        g.excludeClipRegion({ 34, 76, 71, 31 });
        g.fillAll();
    }, 1.5f);
    auto const isDrawn = [&](int x, int y) { return std::ranges::count_if(getBackend(rounded).scissors, [&](auto const& area) { return area.contains(x, y); }) == 1; };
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

void testUnevenStrokes()
{
    // Everything inside of the line should be at most half of its width away from the path
    auto const isTooThick = [](Path const& path, PathStrokeType::JointStyle const joint) {
        auto const scale = AffineTransform::scale(1.0f, 1.03f);
        auto const line = drawFrame([&](VZGraphics& g) {
            g.addTransform(scale);
            g.strokePath(path, PathStrokeType(10.0f, joint));
        });
        auto const& cells = getBackend(line).drawn;
        auto const& t = getBackend(line).uniforms.transform;
        AffineTransform const toView(t[0], t[1], t[2], t[3], t[4], t[5]);

        int numInside = 0;
        for (size_t i = 0; i < cells.size(); i += 2) {
            if (cells[i + 1].y > 0.0f) // it has curves, so not all of it is inside
                continue;

            numInside++;
            for (auto const& corner : { Point(cells[i].x, cells[i].y), Point(cells[i].z, cells[i].y), Point(cells[i].x, cells[i].w), Point(cells[i].z, cells[i].w) }) {
                Point<float> nearest;
                auto const point = corner.transformedBy(toView);
                path.getNearestPoint(point, nearest, scale, 0.1f);
                if (point.getDistanceFrom(nearest) > 5.5f)
                    return true;
            }
        }
        expect(numInside > 0, "A line with an uneven scale has no inside");
        return false;
    };

    Path ellipse;
    ellipse.addEllipse(50.0f, 50.0f, 200.0f, 140.0f);
    for (auto const joint : { PathStrokeType::mitered, PathStrokeType::curved, PathStrokeType::beveled })
        expect(!isTooThick(ellipse, joint), "A curve with an uneven scale is too thick");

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
        expect(!isTooThick(crossed, PathStrokeType::curved), "A closed line that crosses itself is too thick with an uneven scale");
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
    VZGraphics::ShadowLayer const below[] = { { .radius = 8.0f, .opacity = 0.6f, .offset = { 0.0f, 6.0f } } }, sharp[] = { { .radius = 0.0f, .opacity = 0.5f, .offset = { 5.0f, 5.0f } } }, far[] = { { .radius = 4.0f, .opacity = 0.5f, .offset = { 14.0f, 14.0f } } };
    expect(getDifference({ 30.0f, 30.0f, 300.0f, 45.0f }, 10.0f, layers, 1.0f) <= 5, "The shadow of a rectangle has seams");
    expect(getDifference({ 32.0f, 32.0f, 280.0f, 48.0f }, 10.0f, layers, 1.25f) <= 5, "The shadow of a rectangle has seams if the scale isn't a whole number");
    expect(getDifference({ 30.0f, 30.0f, 100.0f, 40.0f }, 20.0f, below, 1.0f) <= 5, "The shadow of a round shape with an offset has a step in the middle");
    expect(getDifference({ 30.0f, 30.0f, 100.0f, 40.0f }, 0.0f, sharp, 1.0f) == 0, "A shadow without a blur isn't a rectangle");
    expect(getDifference({ 30.0f, 30.0f, 100.0f, 40.0f }, 12.0f, far, 1.0f) <= 5, "A shadow with a large offset is missing next to a round corner");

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

int main()
{
    ScopedJuceInitialiser_GUI juce;
    runSharedTests();
    testRecordingReuse();
    testImageUploads();
    testImageClips();
    testParallelText();
    testTextAcrossTiles();
    testThreadedText();
    testSmallShapes();
    testLayers();
    testClips();
    testUnevenStrokes();
    testFonts();
    testTextCache();
    testRenderToImage();
    testShadows();
    return failures == 0 ? 0 : 1;
}
