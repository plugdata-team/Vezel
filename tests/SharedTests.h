#pragma once

// The tests that work both with and without JUCE, so these only use the types of VZTypes.h. Include TestBackend.h before this

#include <numbers>
#include <random>
#include <sstream>

namespace {
VZColour const red { 0xffff0000 }, blue { 0xff0000ff };

// Clockwise from the top
VZPoint<float> getPointOnCircle(VZPoint<float> const centre, float const radius, float const angle)
{
    return { centre.x + radius * std::sin(angle), centre.y - radius * std::cos(angle) };
}

void addStar(VZPath& path, VZPoint<float> const centre, float const innerRadius, float const outerRadius)
{
    path.startNewSubPath(getPointOnCircle(centre, outerRadius, 0.0f));
    for (int i = 1; i < 10; i++)
        path.lineTo(getPointOnCircle(centre, i % 2 == 0 ? outerRadius : innerRadius, static_cast<float>(i) * std::numbers::pi_v<float> / 5.0f));
    path.closeSubPath();
}

// Curves become short lines. This doesn't use the code of the renderer, because that's what we're testing
void forEachLine(VZPath const& path, auto const& function)
{
    VZPoint<float> first, last;
    auto const addLine = [&](VZPoint<float> const end) {
        if (end != last)
            function(last, end);
        last = end;
    };
    for (VZPath::Iterator i(path); i.next();) {
        VZPoint<float> const start = last, p1(i.x1, i.y1), p2(i.x2, i.y2), p3(i.x3, i.y3);
        if (i.elementType == VZPath::Iterator::startNewSubPath) {
            first = last = p1;
        } else if (i.elementType == VZPath::Iterator::cubicTo) {
            for (int j = 1; j <= 100; j++) {
                auto const t = static_cast<float>(j) * 0.01f, s = 1.0f - t;
                addLine(start * (s * s * s) + p1 * (3.0f * s * s * t) + p2 * (3.0f * s * t * t) + p3 * (t * t * t));
            }
        } else {
            addLine(i.elementType == VZPath::Iterator::closePath ? first : p1);
        }
    }
}

float getLength(VZPath const& path)
{
    float length = 0.0f;
    forEachLine(path, [&](VZPoint<float> const start, VZPoint<float> const end) { length += start.getDistanceFrom(end); });
    return length;
}

void testTransparentLines()
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto& backend = static_cast<TestBackend&>(renderer->getBackend());
    backend.createFramebuffer(100, 100);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);

    // Also draws it a second time, from the cache
    auto const countCombinedLines = [&](VZColour colour, float thickness) {
        VZPath path;
        path.startNewSubPath(10.0f, 10.0f);
        path.cubicTo(30.0f, 20.0f, 60.0f, 30.0f, 90.0f, 40.0f);
        path.cubicTo(60.0f, 30.0f, 30.0f, 20.0f, 10.0f, 10.0f);

        backend.combinedLines = 0;
        for (int frame = 0; frame < 2; ++frame) {
            context.beginFrame(g, 1.0f);
            g.setColour(colour);
            g.strokePath(path, VZStroke(thickness));
            renderer->runTasks();
            renderer->beginFrame(100.0f, 100.0f, 1.0f, true, { { 100, 100 } });
            renderer->draw(g);
            renderer->endFrame();
        }
        return backend.combinedLines;
    };
    auto const transparent = VZColours::white.withAlpha(0.5f);
    expect(countCombinedLines(transparent, 4.0f) == 2, "A transparent line gets brighter where it crosses itself");
    expect(countCombinedLines(transparent, 1.0f) == 2, "A thin transparent line gets brighter where it crosses itself");
}

void testPaths()
{
    VZPathEncoder encoder;
    auto const encode = [&](VZPath const& path) {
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

    VZPath flat;
    flat.addRectangle(VZRectangle<float>(10.0f, 10.0f, 100.0f, 0.0f));
    expect(encode(flat) == 0, "A flat path is visible");

    VZPath circle, ring;
    circle.addEllipse({ 0.0f, 0.0f, 200.0f, 200.0f });
    ring = circle;
    ring.addPath(circle, VZTransform::scale(-0.5f, 0.5f).translated(150.0f, 50.0f)); // in the other direction
    expect(encode(ring) > 0 && isInside(20.0f, 100.0f) && isInside(180.0f, 100.0f), "A part of a path is missing");
    expect(!isInside(100.0f, 100.0f) && !isInside(-20.0f, 100.0f), "There's something in a hole or next to a path");

    // The cells without curves are at the end
    auto const numInner = static_cast<size_t>(encoder.getNumInnerCells()), numCells = encoder.getCells().size() / 2;
    for (size_t i = 0; i < numCells; ++i)
        expect((encoder.getCells()[i * 2 + 1].y == 0.0f) == (i >= numCells - numInner), "The cells of a path are in the wrong order");

    // Those only hide what is behind them if nothing is transparent, and not between the pixels at the edges of a clip region
    auto const countSolid = [&](float const alpha, VZTransform const& transform, float const clipX = 0.0f) {
        return getBackend(drawFrame([&](VZGraphics& g) {
            g.reduceClipRegion(VZRectangle<float>(clipX, 0.0f, 300.0f, 300.0f));
            g.addTransform(transform);
            g.setColour(VZColours::white.withAlpha(alpha));
            g.fillPath(circle);
        })).solidBatches;
    };
    expect(countSolid(0.5f, {}) == 0 && countSolid(1.0f, {}, 10.5f) == 0, "The inside of a transparent path isn't blended");
    expect(countSolid(1.0f, VZTransform::rotation(0.3f, 100.0f, 100.0f)) == 0 && countSolid(1.0f, VZTransform::scale(0.3f)) == 0, "The inside of a small or rotated path is drawn separately");

    auto const clipped = drawFrame([&](VZGraphics& g) {
        g.reduceClipRegion(VZRectangle<int>(0, 0, 90, 300));
        g.setColour(VZColours::white);
        g.fillPath(circle);
    });
    expect(getBackend(clipped).solidBatches == 1 && std::ranges::count(getBackend(clipped).scissors, VZRectangle<int>(0, 0, 90, 300)) == 1, "The inside of a large path isn't clipped");

    // Only edges of different shapes can overlap
    VZPath star;
    addStar(star, { 100.0f, 100.0f }, 40.0f, 80.0f);
    auto const hasOverlaps = [&](VZPath const& path) {
        encode(path);
        for (size_t i = 1; i < encoder.getCells().size(); i += 2)
            if ((static_cast<int>(encoder.getCells()[i].w) & static_cast<int>(VZCellFlags::Overlaps)) != 0)
                return true;
        return false;
    };
    auto twice = star;
    twice.addPath(star, VZTransform::translation(0.5f, 0.0f));
    expect(!hasOverlaps(star) && !hasOverlaps(ring) && hasOverlaps(twice), "Edges that overlap aren't found");

    VZPath invalid;
    VZPath farLine;
    farLine.startNewSubPath(0.0f, 1.0e7f);
    farLine.lineTo(100.0f, 1.0e7f);
    encoder.encode(farLine, VZTransform::scale(4.0f));
    expect(encoder.getCells().empty(), "A line without a height is visible");
    invalid.startNewSubPath(0.0f, 0.0f);
    invalid.lineTo(1.0e38f, 1.0e38f);
    invalid.lineTo(-1.0e38f, 1.0e38f);
    invalid.lineTo(std::numeric_limits<float>::infinity(), 50.0f);
    invalid.startNewSubPath(100.0f, 100.0f);
    invalid.quadraticTo(120.0f, std::numeric_limits<float>::infinity(), 140.0f, 100.0f);
    invalid.addRectangle(VZRectangle<float>(50.0f, 50.0f, 100.0f, 100.0f));
    expect(encode(invalid) > 0 && isInside(100.0f, 70.0f) && !isInside(20.0f, 100.0f), "An infinite coordinate hides other parts of the path");

    auto const thin = drawFrame([](VZGraphics& g) {
        g.setColour(VZColours::white);
        g.drawLine(10.0f, 10.0f, 100.0f, 50.0f, 0.5f);
    });
    expect(std::abs(getBackend(thin).uniforms.colours[0].getFloatAlpha() - 0.5f) < 0.01f, "A thin line has the wrong opacity");
}

void testWideLines()
{
    // Two lines, the first one has a corner and a curve. The second one starts in the same direction
    VZPath path;
    path.startNewSubPath(10.0f, 10.0f);
    path.lineTo(50.0f, 10.0f);
    path.cubicTo(50.0f, 200.0f, 300.0f, 100.0f, 300.0f, 300.0f);
    VZPath second;
    second.addEllipse({ 20.0f, 20.0f, 50.0f, 30.0f });
    auto const lengths = std::array { getLength(path), getLength(second) };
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
    for (auto const& [b, c, d] : { std::array<VZPoint<float>, 3> { { { 0, 0 }, { 0, 0 }, { 9, 9 } } }, { { { 0, 0 }, { 9, 9 }, { 9, 9 } } }, { { { 9, 9 }, { 9, 9 }, { 9, 9 } } }, { { { 5, 0 }, { 0, 5 }, { 0, 0 } } } }) {
        VZPath curve;
        curve.startNewSubPath(0.0f, 0.0f);
        curve.cubicTo(b, c, d);
        curve.lineTo(20.0f, 0.0f);
        encoder.encode(curve, 1.0f);
        expect(std::ranges::all_of(encoder.getPoints(), [](VZPathPoint const& p) { return std::isfinite(p.x + p.y + p.z + p.w); }), "A curve has no direction");
    }

    VZPath steps;
    steps.startNewSubPath(0.0f, 0.0f);
    for (int i = 1; i <= 1000; i++)
        steps.lineTo(static_cast<float>(i) * 0.004f, 0.0f);
    encoder.encode(steps, 1.0f);
    expect(!encoder.getPoints().empty() && std::abs(encoder.getPoints().back().w - 4.0f) < 0.02f, "A line with very small steps isn't visible");
}

void testStrokes()
{
    // The parts on the inside of corners and round ends are only for transparent lines, so that nothing gets drawn twice
    auto const countParts = [](float const alpha, VZStroke const& type) {
        auto const line = drawFrame([&](VZGraphics& g) {
            VZPath path;
            path.startNewSubPath(50.0f, 50.0f);
            path.lineTo(100.0f, 90.0f);
            path.lineTo(150.0f, 50.0f);
            g.setColour(VZColours::white.withAlpha(alpha));
            g.strokePath(path, type);
        });
        auto const& points = getBackend(line).drawn;
        return std::pair(points.size(), std::ranges::count(points, -1.0f, &VZPathPoint::y));
    };
    VZStroke const mitered(10.0f), round(10.0f, VZStroke::curved, VZStroke::rounded);
    expect(countParts(1.0f, mitered) == std::pair(size_t(6), std::ptrdiff_t(0)), "A line has the wrong number of parts");
    expect(countParts(0.5f, mitered) == std::pair(size_t(7), std::ptrdiff_t(1)), "The inside of a transparent corner is missing");
    expect(countParts(1.0f, round).second == 0 && countParts(0.5f, round).second == 3, "The inside of a transparent round end is missing");

    // Most of a small circle, with corners that are closer together than the line is wide
    VZPath bend;
    bend.startNewSubPath(200.0f, 190.0f);
    for (float angle = 0.2f; angle < 4.6f; angle += 0.2f)
        bend.lineTo(200.0f + 10.0f * std::sin(angle), 200.0f - 10.0f * std::cos(angle));

    for (auto const joint : { VZStroke::mitered, VZStroke::curved, VZStroke::beveled }) {
        for (auto const& scale : { VZTransform(), VZTransform::scale(1.0f, 1.25f) }) {
            auto const line = drawFrame([&](VZGraphics& g) {
                g.addTransform(scale);
                g.setColour(VZColours::white.withAlpha(0.5f));
                g.strokePath(bend, VZStroke(60.0f, joint));
            });

            auto isFilled = true;
            forEachLine(bend, [&](VZPoint<float> const start, VZPoint<float> const end) {
                auto const direction = (end - start) / start.getDistanceFrom(end);
                for (float along = 0.1f; along < 1.0f; along += 0.2f)
                    for (float across = -28.0f; across <= 28.0f; across += 4.0f)
                        isFilled = isFilled && getBackend(line).getWinding((start + (end - start) * along + VZPoint<float>(-direction.y, direction.x) * across).transformedBy(scale)) != 0;
            });
            expect(isFilled && getBackend(line).getWinding({ 120.0f, 200.0f }) == 0, "A wide line has a hole, or is too large");
        }
    }

    // A transparent line that goes straight back needs a texture
    std::mt19937 random(1);
    for (int i = 0; i < 200; ++i) {
        VZPath back;
        back.startNewSubPath(200.0f, 160.0f);
        back.lineTo(getPointOnCircle({ 200.0f, 160.0f }, 100.0f, static_cast<float>(random() % 10000) * 0.0001f * 2.0f * std::numbers::pi_v<float>));
        back.closeSubPath();
        auto const transparent = drawFrame([&](VZGraphics& g) {
            g.setColour(VZColours::white.withAlpha(0.5f));
            g.strokePath(back, VZStroke(3.0f));
        });
        expect(getBackend(transparent).combinedLines > 0, "A transparent line that goes straight back gets drawn twice");
    }
}

void testPathCache()
{
    // Even with a limit between two powers of two, a shape must stay in one piece when the buffer grows
    TestBackend limited;
    limited.limitPointCapacity(3 * 65536);
    VZGeometry geometry;
    std::vector<VZPathPoint> const block(9000);
    limited.store(geometry, block);
    limited.store(geometry, block);
    expect(limited.memory.size() == 2 * 65536, "The last point buffer doesn't fit whole copies of the previous one");

    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto const& backend = getBackend(renderer);
    VZGraphicsContext context(renderer);
    auto const draw = [&](VZTransform const& transform, std::function<void(VZGraphics&)> const& paint) {
        VZGraphics g(context);
        context.beginFrame(g, 1.0f);
        g.addTransform(transform);
        paint(g);
        renderer->runTasks();
        renderer->beginFrame(400.0f, 400.0f, 1.0f, true, { { 400, 400 } });
        renderer->draw(g);
        renderer->endFrame();
    };
    VZPath shape;
    addStar(shape, {}, 20.0f, 40.0f);
    auto const drawShape = [&](VZGraphics& g) {
        g.fillPath(shape);
        g.strokePath(shape, VZStroke(3.0f));
    };

    renderer->getBackend().createFramebuffer(400, 400);
    draw({}, [](VZGraphics& g) {
        for (auto const& points : { std::array { VZPoint<float>(-10.0f, -10.0f), VZPoint<float>(10.0f, 10.0f), VZPoint<float>(10.0f, -10.0f) }, std::array { VZPoint<float>(-10.0f, 10.0f), VZPoint<float>(-10.0f, -10.0f), VZPoint<float>(10.0f, -10.0f) } }) {
            VZPath triangle;
            triangle.startNewSubPath(points[0]);
            triangle.lineTo(points[1]);
            triangle.lineTo(points[2]);
            triangle.closeSubPath();
            g.addTransform(VZTransform::translation(50.0f, 50.0f));
            g.fillPath(triangle);
        }
    });
    expect(backend.chunks.size() == 2 && std::abs(backend.chunks[0].y - backend.chunks[1].y) > 0.5f, "Two paths are mixed up if only the signs of their coordinates are different");

    // Everything that is still in use stays the same, while other shapes use all of the memory many times
    draw(VZTransform::translation(200.0f, 200.0f), drawShape);
    auto const expected = backend.drawn;
    int64_t numUploaded = 0;
    for (int i = 1; i <= 400; ++i) {
        draw(VZTransform::translation(200.0f, 200.0f), [&](VZGraphics& g) {
            drawShape(g);
            VZPath wave;
            wave.startNewSubPath(-200.0f, 0.0f);
            for (int x = 1; x < 2000 + i % 7 * 1000; ++x)
                wave.lineTo(-200.0f + static_cast<float>(x) * 0.05f, std::sin(static_cast<float>(x * i)) * 50.0f);
            g.fillPath(wave);
        });
        numUploaded += backend.numUploaded;
        expect(backend.drawn.size() > expected.size() && std::memcmp(expected.data(), backend.drawn.data(), expected.size() * sizeof(VZPathPoint)) == 0, "A path in the cache was overwritten");
    }
    expect(numUploaded > static_cast<int64_t>(backend.memory.size()) * 3, "This test doesn't use all of the memory");

    draw({}, [](VZGraphics& g) {
        VZPath wave;
        wave.startNewSubPath(0.0f, 0.0f);
        for (int x = 1; x < 100000; ++x)
            wave.lineTo(static_cast<float>(x) * 0.004f, static_cast<float>(x % 7) * 50.0f);
        g.strokePath(wave, VZStroke(1.0f));
    });
    auto const largest = backend.memory.size();
    for (int i = 0; i < 1200; ++i) // not at the same place, because then it only draws the pixels that it kept
        draw(VZTransform::translation(200.0f + static_cast<float>(i) * 0.013f, 200.0f), drawShape);
    expect(backend.memory.size() < largest && backend.drawn.size() == expected.size() && std::memcmp(expected.data(), backend.drawn.data(), expected.size() * sizeof(VZPathPoint)) == 0, "The memory for points doesn't get smaller, or a shape changes when it does");
}

void testGradients()
{
    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto const& backend = getBackend(renderer);
    renderer->getBackend().createFramebuffer(600, 32);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    auto const draw = [&](int const count) {
        context.beginFrame(g, 1.0f);
        for (int i = 0; i < count; ++i) {
            VZGradient gradient(VZColours::black, { 0.0f, 0.0f }, VZColours::white, { 0.0f, 32.0f }, false);
            gradient.addColour(0.5, VZColour(0xff000000u + static_cast<uint32_t>(i)));
            g.setGradientFill(gradient);
            g.fillRect(VZRectangle<int>(i, 0, 1, 32));
        }
        renderer->beginFrame(600, 32, 1.0f, true, { { 600, 32 } });
        renderer->draw(g);
        renderer->endFrame();
    };

    draw(256);
    expect(backend.created == 1 && backend.updated == 256, "The first 256 gradients don't fit in one texture");
    draw(513);
    expect(backend.created == 3 && backend.firstPixels.size() == 3, "Gradients overwrite earlier draws in the same frame");
    draw(513);
    expect(backend.updated == 513, "Unchanged gradients were uploaded again");
    draw(1);
    draw(1);
    expect(backend.created - backend.deleted == 1, "Unused gradient textures weren't released");

#if JUCE_MAJOR_VERSION != 8
    // How JUCE loads a radial gradient from an SVG image
    auto const radial = drawFrame([](VZGraphics& g) {
        VZGradient gradient(red, { 50.0f, 60.0f }, blue, { 50.0f, 60.0f }, true);
        gradient.endRadius = 40.0f;
        g.setGradientFill(gradient);
        g.fillRect(VZRectangle<int>(0, 0, 100, 100));
    });
    expect(std::abs(getBackend(radial).uniforms.extent[0] - 20.0f) < 0.01f, "A radial gradient has the wrong size");

    // A start circle with a different centre
    auto const conical = drawFrame([](VZGraphics& g) {
        VZGradient gradient(red, { 30.0f, 60.0f }, blue, { 50.0f, 60.0f }, true);
        gradient.startRadius = 5.0f;
        gradient.endRadius = 40.0f;
        g.setGradientFill(gradient);
        g.fillRect(VZRectangle<int>(0, 0, 100, 100));
    });
    auto const& uniforms = getBackend(conical).uniforms;
    expect(uniforms.extent[0] == 20.0f && uniforms.extent[1] == 0.0f && uniforms.values0[0] == 5.0f && uniforms.values0[1] == 35.0f, "A gradient ignores its start circle");
#endif
}

void testOverlapsInGlyphs()
{
    using Segment = VZGlyphAtlas::Segment;
    auto const addSquare = [](std::vector<Segment>& segments, float const start, float const end) {
        segments.insert(segments.end(), { { start, start, end, start }, { end, start, end, end }, { end, end, start, end }, { start, end, start, start } });
    };
    std::vector<Segment> segments;
    addSquare(segments, 0.0f, 10.0f);
    addSquare(segments, 5.0f, 15.0f);
    float length = 0.0f;
    bool isOutside = true;
    for (auto const& [x1, y1, x2, y2] : VZGlyphAtlas::getOuterSegments(segments)) {
        length += std::hypot(x2 - x1, y2 - y1);
        VZPoint<float> const middle((x1 + x2) * 0.5f, (y1 + y2) * 0.5f);
        isOutside = isOutside && !VZRectangle<float>(0.1f, 0.1f, 9.8f, 9.8f).contains(middle) && !VZRectangle<float>(5.1f, 5.1f, 9.8f, 9.8f).contains(middle);
    }
    expect(isOutside && std::abs(length - 60.0f) < 0.01f, "Shapes that overlap in a glyph have edges inside of it");
}

void testHiddenShapes()
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto& backend = static_cast<TestBackend&>(renderer->getBackend());
    backend.createFramebuffer(200, 200);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    auto const getNumDrawn = [&](std::function<void()> const& draw) {
        context.beginFrame(g, 1.0f);
        draw();
        renderer->beginFrame(200, 200, 1.0f, true, { { 0, 0, 200, 200 } });
        renderer->draw(g);
        renderer->endFrame();
        return backend.drawn.size();
    };
    auto const drawShapes = [&](VZColour const colour, VZRectangle<int> const area) {
        g.setColour(red);
        g.fillEllipse({ 20.0f, 20.0f, 40.0f, 40.0f });
        g.setColour(colour);
        g.fillRect(area);
    };

    auto const rectangle = getNumDrawn([&] { drawShapes(blue, { 0, 0, 160, 160 }); });
    expect(getNumDrawn([&] { drawShapes(blue.withAlpha(0.5f), { 0, 0, 160, 160 }); }) > rectangle, "A shape behind something transparent wasn't drawn");
    expect(getNumDrawn([&] { drawShapes(blue, { 30, 0, 160, 160 }); }) > rectangle, "A shape that is only partly hidden wasn't drawn");

    getNumDrawn([&] {
        VZPath path;
        path.addEllipse({ 20.0f, 20.0f, 160.0f, 160.0f });
        VZGraphics::ShadowLayer const layers[] = { { .radius = 5.0f } };
        g.drawShadow(path, layers);
        g.setColour(blue);
        g.fillRect(VZRectangle<int>(0, 60, 200, 80));
    });
    expect(backend.drawn[1].x == 0.0f && backend.drawn[1].z == 1.0f, "A shadow that is partly hidden has the wrong part of its image");

    // Two panels, the second one hides the middle of the left side of the first one. Their edges aren't exact numbers
    backend.createFramebuffer(1250, 750);
    context.beginFrame(g, 1.25f);
    g.fillEllipse({ 300.0f, 100.0f, 20.0f, 20.0f }); // completely hidden, but now the panels aren't the first thing that gets drawn
    for (auto const& area : { VZRectangle<int>(219, 17, 351, 340), VZRectangle<int>(160, 116, 322, 179) }) {
        VZGraphics::ScopedSaveState const state(g);
        g.reduceClipRegion(area);
        g.setColour(blue);
        g.fillAll();
    }
    renderer->beginFrame(1000, 600, 1.25f, true, { { 0, 0, 1250, 750 } });
    renderer->draw(g);
    renderer->endFrame();
    float covered = 0.0f;
    for (size_t i = 0; i < backend.drawn.size(); i += 2)
        covered += (backend.drawn[i].z - backend.drawn[i].x) * (backend.drawn[i].w - backend.drawn[i].y);
    expect(backend.drawn.size() == 8 && std::abs(covered / (351 * 340 + 322 * 179 - 263 * 179) - 1.0f) < 0.01f, "Not exactly the hidden part of a rectangle was left out");
    backend.createFramebuffer(200, 200);

    auto const drawLayer = [&](bool const withEllipse) {
        g.setColour(red);
        if (withEllipse)
            g.fillEllipse({ 20.0f, 20.0f, 40.0f, 40.0f });
        g.beginTransparencyLayer(0.5f);
        g.setColour(blue);
        g.fillRect(VZRectangle<int>(0, 0, 160, 160));
        g.fillEllipse({ 10.0f, 10.0f, 100.0f, 100.0f });
        g.endTransparencyLayer();
    };
    expect(getNumDrawn([&] { drawLayer(true); }) > getNumDrawn([&] { drawLayer(false); }), "A shape behind a transparent layer wasn't drawn");
}

void testOpaqueAreas()
{
    // What is behind a lot of small shapes gets skipped, but it's not worth it for a few of them
    auto const drawPanels = [](int const numPanels, VZColour const colour, VZTransform const& transform = {}) {
        return drawFrame([&](VZGraphics& g) {
            g.addTransform(transform);
            g.setColour(red.withAlpha(0.5f));
            g.fillEllipse({ 20.0f, 20.0f, 300.0f, 300.0f });
            g.setColour(colour);
            for (int i = 0; i < numPanels; i++)
                g.fillRoundedRectangle({ static_cast<float>(i % 5) * 60.0f, static_cast<float>(i / 5) * 60.0f, 50.0f, 50.0f }, 5.0f);
        });
    };
    auto const panels = drawPanels(25, blue);
    auto const& areas = getBackend(panels).opaqueAreas;
    expect(getBackend(panels).usesDepth && areas.size() == 25 && areas.front().getX() > 240 && areas.back().getRight() < 50, "The GPU doesn't skip what is behind small shapes, or doesn't start with the ones in front");
    expect(getBackend(panels).uniforms.type >> 8 == 24, "A shape has the wrong depth");
    for (auto const& other : { drawPanels(3, blue), drawPanels(25, blue.withAlpha(0.5f)), drawPanels(25, blue, VZTransform::rotation(0.1f)) })
        expect(!getBackend(other).usesDepth && getBackend(other).opaqueAreas.empty(), "A depth buffer gets used if it isn't worth it, or not possible");

    // Only on the inside of a clip region
    auto const clipped = drawFrame([](VZGraphics& g) {
        g.setColour(blue);
        g.reduceClipRegion(VZRectangle<float>(10.0f, 10.0f, 300.0f, 280.0f), 40.0f);
        g.fillRoundedRectangle({ 0.0f, 0.0f, 145.0f, 145.0f }, 1.0f);
        g.fillRoundedRectangle({ 150.0f, 150.0f, 145.0f, 145.0f }, 1.0f);
    });
    auto const& inside = getBackend(clipped).opaqueAreas;
    auto const isInside = [](VZPoint<int> const p) { return !VZRectangle<int>(10, 10, 40, 40).contains(p) || p.getDistanceFrom({ 50, 50 }) < 40; };
    expect(inside.size() == 2 && isInside(inside.back().getTopLeft()) && isInside(inside.front().getTopLeft()), "The middle of a shape sticks out of a round clip region");

    // The GPU doesn't have to draw a background if everything gets repainted
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto& backend = static_cast<TestBackend&>(renderer->getBackend());
    backend.createFramebuffer(200, 200);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    auto const drawBackground = [&](VZRectangle<int> const area) {
        context.beginFrame(g, 1.0f);
        for (auto const colour : { red, blue }) {
            g.setColour(colour);
            g.fillAll();
        }
        renderer->beginFrame(200, 200, 1.0f, true, { area });
        renderer->draw(g);
        renderer->endFrame();
    };
    drawBackground({ 0, 0, 200, 200 });
    expect(backend.background == blue && backend.opaqueAreas.empty(), "The background gets drawn, or it has the wrong colour");
    drawBackground({ 0, 0, 50, 50 });
    expect(!backend.background && backend.opaqueAreas.size() == 1, "The background is wrong if only a part of it is repainted");

    // Wrap the point buffer, then grow it while adding the chunks, after the opaque rectangle is already in it
    VZRectangle<int> const marker(10, 20, 30, 40);
    for (int frame = 0; frame < 13; ++frame) {
        context.beginFrame(g, 1.0f);
        g.setColour(red);
        g.fillRect(marker);
        g.setColour(blue.withAlpha(0.5f));
        for (int i = 0; i < (frame < 12 ? 2000 : 3000); ++i)
            g.fillRect(VZRectangle<int>(i % 50 * 3, i / 50 * 3, 2, 2));
        renderer->beginFrame(200, 200, 1.0f, true, { { 200, 200 } });
        renderer->draw(g);
        renderer->endFrame();
    }
    expect(backend.opaqueAreas == std::vector { marker }, "An opaque rectangle moved when the point buffer grew");
}

void testThinOutlines()
{
    auto const svg = VZGraphics::createSVG({ 100, 100 }, [](VZGraphics& g) { g.drawRect({ 10.0f, 10.0f, 50.0f, 1.0f }, 1.0f); });
    expect((std::ostringstream() << svg).str().find("height=\"1\"") != std::string::npos, "A thin outline is missing from the SVG image");
}

void testClipsToPaths()
{
    // It shouldn't matter if a rectangle moves before or after it becomes a path
    VZPath rectangle, rounded, circle;
    rectangle.addRectangle(VZRectangle<float>(10.0f, 10.0f, 80.0f, 60.0f));
    rounded.addRoundedRectangle(VZRectangle<float>(10.0f, 10.0f, 80.0f, 60.0f), 8.0f);
    circle.addEllipse({ 10.0f, 10.0f, 80.0f, 60.0f });
    auto const usesTexture = [](VZPath const& path, VZTransform const& transform) {
        return getBackend(drawFrame([&](VZGraphics& g) {
            g.reduceClipRegion(path, transform);
            g.fillAll();
        })).layerPixels > 0;
    };
    for (auto const& transform : { VZTransform(), VZTransform::translation(20.0f, 30.0f) })
        expect(!usesTexture(rectangle, transform) && !usesTexture(rounded, transform) && usesTexture(circle, transform), "Clipping to a path that is a rectangle needs a texture");
}

void runSharedTests()
{
    testTransparentLines();
    testPaths();
    testWideLines();
    testStrokes();
    testPathCache();
    testGradients();
    testOverlapsInGlyphs();
    testHiddenShapes();
    testOpaqueAreas();
    testThinOutlines();
    testClipsToPaths();
}
}
