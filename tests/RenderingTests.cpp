#include <vezel/vezel.cpp>

#include <iostream>
#include <map>
#include <thread>

using namespace juce;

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
    int solidBatches = 0; // that don't need blending
    PixelARGB firstPixel; // of the last image
    std::map<int, PixelARGB> firstPixels; // of every image
    std::vector<Rectangle<int>> scissors;
    Uniforms uniforms {};
    int numUploaded = 0; // points, in the last frame
    std::vector<VZPoint> memory, drawn, chunks; // everything for the GPU, and the points and chunks of the shapes in the last frame

    using VZBackend::limitPointCapacity;

    void createImage(int id, Image::PixelFormat, int, int, int, void const* data) override
    {
        ++created;
        if (data)
            setFirstPixel(id, data);
    }
    void updateImage(int id, int, int, int, int, int, void const* data) override
    {
        ++updated;
        setFirstPixel(id, data);
    }
    void setFirstPixel(int id, void const* data)
    {
        std::memcpy(&firstPixel, data, sizeof(firstPixel));
        firstPixels[id] = firstPixel;
    }
    void deleteImage(int) override { ++deleted; }

    bool createFramebuffer(int width, int height) override
    {
        framebufferBounds = { width, height };
        return true;
    }
    void present(int, int, float, Colour) override { }
    void beginFrame(float width, float height, bool) override
    {
        viewSize[0] = width;
        viewSize[1] = height;
    }
    void endFrame(std::span<Rectangle<int> const>) override
    {
        arrange();
        numUploaded = 0;
        uploadPoints([this](int, int n) { numUploaded += n; });
        drawn.clear();
        chunks.clear();
        for (auto const& pass : passes) {
            combinedLines += static_cast<int>(std::ranges::count(pass.batches, maximumBlendMode, &Batch::blendMode));
            layerPixels += pass.rows.next.x * pass.rows.rowHeight;
            solidBatches += static_cast<int>(std::ranges::count_if(pass.batches, [](Batch const& b) { return b.solidColour.has_value(); }));
            drawBatches(pass, framebufferBounds);
        }
        clearBatches();
    }
    void beginTimer() override { }
    void endTimer() override { }
    std::optional<double> getTimerResult() override { return {}; }

    void growPoints(int capacity) override
    {
        std::vector<VZPoint> newMemory(static_cast<size_t>(capacity));
        movePoints(newMemory.data(), capacity);
        memory = std::move(newMemory);
    }
    std::pair<Uniforms&, int> addUniforms(Batch&) override { return { uniforms, 0 }; }
    void setScissor(Rectangle<int> area) override { scissors.push_back(area); }
    void prepareToDraw(Batch const&) override { }
    void draw(Batch const& batch) override
    {
        for (auto const& chunk : std::span(memory).subspan(static_cast<size_t>(batch.firstChunk), static_cast<size_t>(batch.numChunks))) {
            auto const numPoints = VZGeometry { .kind = static_cast<VZGeometry::Kind>(static_cast<int>(chunk.z) % 4), .numParts = static_cast<int>(chunk.z) / 4 }.getNumPoints();
            auto const points = std::span(memory).subspan(static_cast<size_t>(chunk.y), static_cast<size_t>(numPoints));
            drawn.insert(drawn.end(), points.begin(), points.end());
            chunks.push_back(chunk);
        }
    }

    // How many times the last path goes around this point of the view, if it only has straight lines
    int getWinding(Point<float> const position) const
    {
        auto const& t = uniforms.transform;
        auto const p = position.transformedBy(AffineTransform(t[0], t[1], t[2], t[3], t[4], t[5]).inverted());
        for (auto const& chunk : chunks) {
            for (int i = 0; i < static_cast<int>(chunk.z) / 4; i++) {
                auto const* const cell = &memory[static_cast<size_t>(chunk.y) + static_cast<size_t>(i) * 2];
                if (p.x < cell[0].x || p.y < cell[0].y || p.x >= cell[0].z || p.y >= cell[0].w)
                    continue;

                auto const isSwapped = (static_cast<int>(cell[1].w) & static_cast<int>(VZCellFlags::Swapped)) != 0;
                auto const x = isSwapped ? p.y : p.x, y = isSwapped ? p.x : p.y;
                auto winding = static_cast<int>(cell[1].z);
                for (int j = 0; j < static_cast<int>(cell[1].y); j++) {
                    auto const& [x1, y1, x2, y2] = memory[static_cast<size_t>(chunk.w + cell[1].x) + static_cast<size_t>(j)];
                    if ((y1 <= y) != (y2 <= y) && x1 + (x2 - x1) * (y - y1) / (y2 - y1) < x)
                        winding += y1 <= y ? 1 : -1;
                }
                return winding;
            }
        }
        return 0;
    }
};

// Draws one frame with a new renderer
std::shared_ptr<VZRenderer> drawFrame(std::function<void(VZGraphics&)> const& draw, float const scale = 1.0f)
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    renderer->getBackend().createFramebuffer(400, 400);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    context.beginFrame(g, scale);
    draw(g);
    renderer->runTasks();
    renderer->beginFrame(400.0f / scale, 400.0f / scale, scale, true, { { 400, 400 } });
    renderer->draw(g);
    renderer->endFrame();
    return renderer;
}

TestBackend const& getBackend(std::shared_ptr<VZRenderer> const& renderer)
{
    return static_cast<TestBackend const&>(renderer->getBackend());
}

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

void testTransparentLines()
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto& backend = static_cast<TestBackend&>(renderer->getBackend());
    backend.createFramebuffer(100, 100);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);

    // Also draws it a second time, from the cache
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
    expect(excluded.size() > 8 && std::ranges::equal(excluded, expected, [](VZPoint const& a, VZPoint const& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }), "Excluding a rectangle from a rotated clip region goes wrong");

    auto const usesTexture = [&](Rectangle<float> const& inside, float const cornerSize) {
        return getBackend(drawClipped([&](VZGraphics& g) {
            g.reduceClipRegion(Rectangle<float>(10.0f, 10.0f, 100.0f, 80.0f), 20.0f);
            g.reduceClipRegion(inside, cornerSize);
        })).layerPixels > 0;
    };
    expect(!usesTexture({ 10.0f, 10.0f, 100.0f, 80.0f }, 20.0f) && !usesTexture({ 12.0f, 12.0f, 96.0f, 76.0f }, 18.0f), "A round clip inside of another one uses a texture");
    expect(usesTexture({ 12.0f, 12.0f, 96.0f, 76.0f }, 5.0f) && usesTexture({ 50.0f, 20.0f, 100.0f, 80.0f }, 20.0f), "A round clip that sticks out of another one isn't cut off");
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

void testPaths()
{
    VZPathEncoder encoder;
    auto const encode = [&](Path const& path) {
        encoder.encode(path, {});
        return encoder.getCells().size() / 2;
    };
    auto const isInside = [&](float x, float y) {
        int numFound = 0, winding = 0;
        for (size_t i = 0; i < encoder.getCells().size(); i += 2) {
            auto const area = encoder.getCells()[i], cell = encoder.getCells()[i + 1];
            if (x >= area.x && y >= area.y && x < area.z && y < area.w) {
                numFound++;
                winding = static_cast<int>(cell.z);
            }
        }
        expect(numFound <= 1, "Cells overlap");
        return winding != 0;
    };

    Path flat;
    flat.addRectangle(10.0f, 10.0f, 100.0f, 0.0f);
    expect(encode(flat) == 0, "A flat path is visible");

    Path circle, ring;
    circle.addEllipse(0.0f, 0.0f, 200.0f, 200.0f);
    ring = circle;
    ring.addPath(circle, AffineTransform::scale(-0.5f, 0.5f).translated(150.0f, 50.0f)); // in the other direction
    expect(encode(ring) > 0 && isInside(20.0f, 100.0f) && isInside(180.0f, 100.0f), "A part of a path is missing");
    expect(!isInside(100.0f, 100.0f) && !isInside(-20.0f, 100.0f), "There's something in a hole or next to a path");

    // The cells without curves are at the end
    auto const numInner = static_cast<size_t>(encoder.getNumInnerCells()), numCells = encoder.getCells().size() / 2;
    for (size_t i = 0; i < numCells; ++i)
        expect((encoder.getCells()[i * 2 + 1].y == 0.0f) == (i >= numCells - numInner), "The cells of a path are in the wrong order");

    // Those only hide what is behind them if nothing is transparent, and not between the pixels at the edges of a clip region
    auto const countSolid = [&](float const alpha, AffineTransform const& transform, float const clipX = 0.0f) {
        return getBackend(drawFrame([&](VZGraphics& g) {
            g.reduceClipRegion(Rectangle<float>(clipX, 0.0f, 300.0f, 300.0f));
            g.addTransform(transform);
            g.setColour(Colours::white.withAlpha(alpha));
            g.fillPath(circle);
        })).solidBatches;
    };
    expect(countSolid(0.5f, {}) == 0 && countSolid(1.0f, {}, 10.5f) == 0, "The inside of a transparent path isn't blended");
    expect(countSolid(1.0f, AffineTransform::rotation(0.3f, 100.0f, 100.0f)) == 0 && countSolid(1.0f, AffineTransform::scale(0.3f)) == 0, "The inside of a small or rotated path is drawn separately");

    auto const clipped = drawFrame([&](VZGraphics& g) {
        g.reduceClipRegion(Rectangle<int>(0, 0, 90, 300));
        g.setColour(Colours::white);
        g.fillPath(circle);
    });
    expect(getBackend(clipped).solidBatches == 1 && std::ranges::count(getBackend(clipped).scissors, Rectangle<int>(0, 0, 90, 300)) == 1, "The inside of a large path isn't clipped");

    // Only edges of different shapes can overlap
    Path star;
    star.addStar({ 100.0f, 100.0f }, 5, 40.0f, 80.0f);
    auto const hasOverlaps = [&](Path const& path) {
        encode(path);
        for (size_t i = 1; i < encoder.getCells().size(); i += 2)
            if ((static_cast<int>(encoder.getCells()[i].w) & static_cast<int>(VZCellFlags::Overlaps)) != 0)
                return true;
        return false;
    };
    auto twice = star;
    twice.addPath(star, AffineTransform::translation(0.5f, 0.0f));
    expect(!hasOverlaps(star) && !hasOverlaps(ring) && hasOverlaps(twice), "Edges that overlap aren't found");

    Path invalid;
    Path farLine;
    farLine.startNewSubPath(0.0f, 1.0e7f);
    farLine.lineTo(100.0f, 1.0e7f);
    encoder.encode(farLine, AffineTransform::scale(4.0f));
    expect(encoder.getCells().empty(), "A line without a height is visible");
    invalid.startNewSubPath(0.0f, 0.0f);
    invalid.lineTo(1.0e38f, 1.0e38f);
    invalid.lineTo(-1.0e38f, 1.0e38f);
    invalid.lineTo(std::numeric_limits<float>::infinity(), 50.0f);
    invalid.startNewSubPath(100.0f, 100.0f);
    invalid.quadraticTo(120.0f, std::numeric_limits<float>::infinity(), 140.0f, 100.0f);
    invalid.addRectangle(50.0f, 50.0f, 100.0f, 100.0f);
    expect(encode(invalid) > 0 && isInside(100.0f, 70.0f) && !isInside(20.0f, 100.0f), "An infinite coordinate hides other parts of the path");

    auto const thin = drawFrame([](VZGraphics& g) {
        g.setColour(Colours::white);
        g.drawLine(10.0f, 10.0f, 100.0f, 50.0f, 0.5f);
    });
    expect(std::abs(getBackend(thin).uniforms.colours[0].getFloatAlpha() - 0.5f) < 0.01f, "A thin line has the wrong opacity");
}

void testStrokes()
{
    // The parts on the inside of corners and round ends are only for transparent lines, so that nothing gets drawn twice
    auto const countParts = [](float const alpha, PathStrokeType const& type) {
        auto const line = drawFrame([&](VZGraphics& g) {
            Path path;
            path.startNewSubPath(50.0f, 50.0f);
            path.lineTo(100.0f, 90.0f);
            path.lineTo(150.0f, 50.0f);
            g.setColour(Colours::white.withAlpha(alpha));
            g.strokePath(path, type);
        });
        auto const& points = getBackend(line).drawn;
        return std::pair(points.size(), std::ranges::count(points, -1.0f, &VZPoint::y));
    };
    PathStrokeType const mitered(10.0f), round(10.0f, PathStrokeType::curved, PathStrokeType::rounded);
    expect(countParts(1.0f, mitered) == std::pair(size_t(6), std::ptrdiff_t(0)), "A line has the wrong number of parts");
    expect(countParts(0.5f, mitered) == std::pair(size_t(7), std::ptrdiff_t(1)), "The inside of a transparent corner is missing");
    expect(countParts(1.0f, round).second == 0 && countParts(0.5f, round).second == 3, "The inside of a transparent round end is missing");

    // Most of a small circle, with corners that are closer together than the line is wide
    Path bend;
    bend.startNewSubPath(200.0f, 190.0f);
    for (float angle = 0.2f; angle < 4.6f; angle += 0.2f)
        bend.lineTo(200.0f + 10.0f * std::sin(angle), 200.0f - 10.0f * std::cos(angle));

    for (auto const joint : { PathStrokeType::mitered, PathStrokeType::curved, PathStrokeType::beveled }) {
        for (auto const& scale : { AffineTransform(), AffineTransform::scale(1.0f, 1.25f) }) {
            auto const line = drawFrame([&](VZGraphics& g) {
                g.addTransform(scale);
                g.setColour(Colours::white.withAlpha(0.5f));
                g.strokePath(bend, PathStrokeType(60.0f, joint));
            });

            auto isFilled = true;
            for (PathFlatteningIterator i(bend); i.next();) {
                Line<float> const part(i.x1, i.y1, i.x2, i.y2);
                for (float along = 0.1f; along < 1.0f; along += 0.2f)
                    for (float across = -28.0f; across <= 28.0f; across += 4.0f)
                        isFilled = isFilled && getBackend(line).getWinding(part.getPointAlongLine(part.getLength() * along, across).transformedBy(scale)) != 0;
            }
            expect(isFilled && getBackend(line).getWinding({ 120.0f, 200.0f }) == 0, "A wide line has a hole, or is too large");
        }
    }

    // It goes back over itself
    Path dot;
    dot.startNewSubPath(200.0f, 200.0f);
    dot.lineTo(200.4f, 200.0f);
    dot.closeSubPath();
    auto const roundDot = drawFrame([&](VZGraphics& g) {
        g.addTransform(AffineTransform::scale(1.0f, 1.25f));
        g.strokePath(dot, PathStrokeType(20.0f, PathStrokeType::curved));
    });
    expect(getBackend(roundDot).getWinding({ 194.0f, 250.0f }) != 0 && getBackend(roundDot).getWinding({ 206.0f, 250.0f }) != 0, "Half of a dot is missing");

    Random random(1);
    for (int i = 0; i < 200; ++i) {
        auto const angle = random.nextFloat() * MathConstants<float>::twoPi;
        Line<float> const line(Point(200.0f, 160.0f), Point(200.0f, 160.0f).getPointOnCircumference(100.0f, angle));
        Path back;
        back.startNewSubPath(line.getStart());
        back.lineTo(line.getEnd());
        back.closeSubPath();
        auto const uneven = drawFrame([&](VZGraphics& g) {
            g.addTransform(AffineTransform::scale(1.0f, 1.25f));
            g.strokePath(back, PathStrokeType(10.0f));
        });
        auto isFilled = true;
        for (float along = 0.05f; along < 1.0f; along += 0.1f)
            for (float const across : { -3.0f, 0.1f, 3.0f })
                isFilled = isFilled && getBackend(uneven).getWinding(line.getPointAlongLine(100.0f * along, across).transformedBy(AffineTransform::scale(1.0f, 1.25f))) != 0;
        auto const transparent = drawFrame([&](VZGraphics& g) {
            g.setColour(Colours::white.withAlpha(0.5f));
            g.strokePath(back, PathStrokeType(3.0f));
        });
        expect(isFilled && getBackend(transparent).combinedLines > 0, "A line that goes straight back has a hole");
        if (!isFilled || getBackend(transparent).combinedLines == 0)
            break;
    }
}

void testWideLines()
{
    // Two lines, the first one has a corner and a curve. The second one starts in the same direction
    Path path;
    path.startNewSubPath(10.0f, 10.0f);
    path.lineTo(50.0f, 10.0f);
    path.cubicTo(50.0f, 200.0f, 300.0f, 100.0f, 300.0f, 300.0f);
    Path second;
    second.addEllipse(20.0f, 20.0f, 50.0f, 30.0f);
    auto const lengths = std::array { path.getLength(), second.getLength() };
    path.addPath(second);
    VZWideLineEncoder encoder;
    encoder.encode(path, 1.0f);
    auto const points = encoder.getPoints();
    expect(std::abs(points[3].w - lengths[0]) < 0.5f && std::abs(points.back().w - lengths[1]) < 0.5f && std::abs(encoder.getMiter() - std::sqrt(2.0f)) < 0.01f, "A line has the wrong length or corners");

    int numLines = 0;
    for (size_t i = 0; i < points.size(); i += 4) {
        auto const [length, part, numParts, total] = points[i + 3];
        auto const isStart = std::hypot(points[i + 2].x, points[i + 2].y) < 0.5f;
        numLines += part < 1.0f && isStart;
        expect(!isStart || length < 0.001f, "A corner isn't connected");
        auto const isLast = part + 16.0f >= numParts;
        if (i + 4 < points.size())
            expect(isLast ? points[i + 7].y < 1.0f : std::abs(points[i + 7].y - part - 16.0f) < 0.1f, "A part of a curve is missing");
    }
    expect(numLines == 2, "The lines of a path aren't separate");

    // Every curve needs a direction at both ends
    for (auto const& [b, c, d] : { std::array<Point<float>, 3> { { { 0, 0 }, { 0, 0 }, { 9, 9 } } }, { { { 0, 0 }, { 9, 9 }, { 9, 9 } } }, { { { 9, 9 }, { 9, 9 }, { 9, 9 } } }, { { { 5, 0 }, { 0, 5 }, { 0, 0 } } } }) {
        Path curve;
        curve.startNewSubPath(0.0f, 0.0f);
        curve.cubicTo(b, c, d);
        curve.lineTo(20.0f, 0.0f);
        encoder.encode(curve, 1.0f);
        expect(std::ranges::all_of(encoder.getPoints(), [](VZPoint const& p) { return std::isfinite(p.x + p.y + p.z + p.w); }), "A curve has no direction");
    }

    Path steps;
    steps.startNewSubPath(0.0f, 0.0f);
    for (int i = 1; i <= 1000; i++)
        steps.lineTo(static_cast<float>(i) * 0.004f, 0.0f);
    encoder.encode(steps, 1.0f);
    expect(!encoder.getPoints().empty() && std::abs(encoder.getPoints().back().w - 4.0f) < 0.02f, "A line with very small steps isn't visible");
}

void testPathCache()
{
    // Even with a limit between two powers of two, a shape must stay in one piece when the buffer grows
    TestBackend limited;
    limited.limitPointCapacity(3 * 65536);
    VZGeometry geometry;
    std::vector<VZPoint> const block(9000);
    limited.store(geometry, block);
    limited.store(geometry, block);
    expect(limited.memory.size() == 2 * 65536, "The last point buffer doesn't fit whole copies of the previous one");

    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto const& backend = getBackend(renderer);
    VZGraphicsContext context(renderer);
    auto const draw = [&](AffineTransform const& transform, std::function<void(VZGraphics&)> const& paint) {
        VZGraphics g(context);
        context.beginFrame(g, 1.0f);
        g.addTransform(transform);
        paint(g);
        renderer->runTasks();
        renderer->beginFrame(400.0f, 400.0f, 1.0f, true, { { 400, 400 } });
        renderer->draw(g);
        renderer->endFrame();
    };
    Path shape;
    shape.addStar({ 0.0f, 0.0f }, 5, 20.0f, 40.0f);
    auto const drawShape = [&](VZGraphics& g) {
        g.fillPath(shape);
        g.strokePath(shape, PathStrokeType(3.0f));
    };

    renderer->getBackend().createFramebuffer(400, 400);
    draw({}, [](VZGraphics& g) {
        for (auto const& points : { std::array { Point(-10.0f, -10.0f), Point(10.0f, 10.0f), Point(10.0f, -10.0f) }, std::array { Point(-10.0f, 10.0f), Point(-10.0f, -10.0f), Point(10.0f, -10.0f) } }) {
            Path triangle;
            triangle.addTriangle(points[0], points[1], points[2]);
            g.addTransform(AffineTransform::translation(50.0f, 50.0f));
            g.fillPath(triangle);
        }
    });
    expect(backend.chunks.size() == 2 && std::abs(backend.chunks[0].y - backend.chunks[1].y) > 0.5f, "Two paths are mixed up if only the signs of their coordinates are different");

    // Everything that is still in use stays the same, while other shapes use all of the memory many times
    draw(AffineTransform::translation(200.0f, 200.0f), drawShape);
    auto const expected = backend.drawn;
    int64 numUploaded = 0;
    for (int i = 1; i <= 400; ++i) {
        draw(AffineTransform::translation(200.0f, 200.0f), [&](VZGraphics& g) {
            drawShape(g);
            Path wave;
            wave.startNewSubPath(-200.0f, 0.0f);
            for (int x = 1; x < 2000 + i % 7 * 1000; ++x)
                wave.lineTo(-200.0f + static_cast<float>(x) * 0.05f, std::sin(static_cast<float>(x * i)) * 50.0f);
            g.fillPath(wave);
        });
        numUploaded += backend.numUploaded;
        expect(backend.drawn.size() > expected.size() && std::memcmp(expected.data(), backend.drawn.data(), expected.size() * sizeof(VZPoint)) == 0, "A path in the cache was overwritten");
    }
    expect(numUploaded > static_cast<int64>(backend.memory.size()) * 3, "This test doesn't use all of the memory");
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
        Graphics graphics(context);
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
}

int main()
{
    ScopedJuceInitialiser_GUI juce;
    testRecordingReuse();
    testTextureCache();
    testImageUploads();
    testTransparentLines();
    testImageClips();
    testParallelText();
    testTextAcrossTiles();
    testLayers();
    testClips();
    testUnevenStrokes();
    testPaths();
    testWideLines();
    testStrokes();
    testPathCache();
    testGradients();
    testFonts();
    testTextCache();
    testRenderToImage();
    return failures == 0 ? 0 : 1;
}
