#pragma once

// The tests that work both with and without JUCE, so these only use the types of VZTypes.h. Include TestBackend.h before this

#include <filesystem>
#include <fstream>
#include <limits>
#include <numbers>
#include <random>
#include <sstream>

namespace {
VZColour const red { 0xffff0000 }, lime { 0xff00ff00 }, blue { 0xff0000ff };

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

    VZGradient gradient(blue, {}, blue, { 0.0f, 32.0f }, false);
    gradient.addColour(0.0, red);
    expect(gradient.getNumColours() == 2 && gradient.getColour(0) == red, "A gradient has two first colours");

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

    // The texture of an empty layer doesn't get cleared, so nothing should draw it
    auto const hidden = drawFrame([](VZGraphics& g) {
        g.beginTransparencyLayer(0.5f);
        g.excludeClipRegion({ 40, 40, 100, 100 });
        g.setColour(red);
        g.fillRect(VZRectangle<int>(50, 50, 30, 30));
        g.fillRect(VZRectangle<int>(60, 60, 30, 30));
        g.endTransparencyLayer();
    });
    expect(getBackend(hidden).numDraws == 0, "A layer is drawn if everything in it is in the hole of its clip region");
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

// How to draw an image, and look at its pixels
using Pixels = std::function<VZColour(int x, int y)>;
using DrawImage = std::function<Pixels(int width, int height, std::function<void(VZGraphics&)> const&)>;

// In levels of a premultiplied channel
float getLargestDifference(Pixels const& first, Pixels const& second, int const size)
{
    auto const getPremultiplied = [](VZColour const c) {
        auto const alpha = c.getFloatAlpha();
        return std::array { c.getRed() * alpha, c.getGreen() * alpha, c.getBlue() * alpha, alpha * 255.0f };
    };
    auto result = 0.0f;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            for (size_t i = 0; i < 4; ++i)
                result = std::max(result, std::abs(getPremultiplied(first(x, y))[i] - getPremultiplied(second(x, y))[i]));
    return result;
}

void testSVG(DrawImage const& drawImage)
{
    auto const draw = [&](std::string const& contents) {
        return drawImage(100, 100, [&](VZGraphics& g) { g.drawSVG("<svg width=\"100\" height=\"100\" viewBox=\"0 0 50 50\">" + contents + "</svg>"); });
    };
    auto const isSimilar = [](VZColour const a, VZColour const b) {
        return std::abs(a.getRed() - b.getRed()) < 12 && std::abs(a.getGreen() - b.getGreen()) < 12 && std::abs(a.getBlue() - b.getBlue()) < 12 && std::abs(a.getAlpha() - b.getAlpha()) < 12;
    };

    auto const hole = draw(R"svg(<path fill="#ff8000" fill-rule="evenodd" d="M5 5h40v40h-40z M15 15h20v20h-20z"/>)svg");
    expect(hole(20, 20) == VZColour(0xffff8000) && hole(5, 5).isTransparent(), "An SVG shape has the wrong colour or size");
    expect(hole(50, 50).isTransparent(), "An SVG shape ignores its fill rule");

    // From top to bottom, in fractions of the size of the shape
    auto const linear = draw(R"svg(<linearGradient id="a" x2="1" gradientTransform="rotate(90)"><stop offset="0" stop-color="red"/><stop offset="0.5" stop-color="lime"/><stop offset="1" stop-color="blue"/></linearGradient><rect width="50" height="50" fill="url(#a)"/>)svg");
    expect(isSimilar(linear(50, 0), red) && isSimilar(linear(50, 50), lime) && isSimilar(linear(50, 99), blue), "An SVG gradient has the wrong colours");

    auto const radial = draw(R"svg(<radialGradient id="a" gradientUnits="userSpaceOnUse" cx="25" cy="25" r="10"><stop offset="0" stop-color="red"/><stop offset="1" stop-color="blue"/></radialGradient><rect width="50" height="50" fill="url(#a)"/>)svg");
    expect(isSimilar(radial(50, 50), red) && isSimilar(radial(60, 50), VZColour(127, 0, 127)) && isSimilar(radial(72, 50), blue), "An SVG radial gradient has the wrong size");

    // The inner half of the line is on top of the fill
    auto const transparent = draw(R"svg(<rect x="10" y="10" width="30" height="30" fill="red" stroke="blue" stroke-width="8" opacity="0.5"/>)svg");
    expect(isSimilar(transparent(23, 50), blue.withAlpha(0.5f)), "The fill of a transparent SVG shape is visible through its outline");

    // The same colours as in Chrome
    for (auto const& [colour, expected] : { std::pair("oklch(0.8664 0.2948 142.5)", VZColour(0, 255, 0)), std::pair("oklch(60% 50% 0.5turn / 1)", VZColour(0, 163, 133)), std::pair("oklch(0.5 none none)", VZColour(99, 99, 99)),
             std::pair("oklab(0.6 0.1 -0.15)", VZColour(152, 94, 214)), std::pair("color-mix(in srgb, red 25%, blue)", VZColour(64, 0, 191)), std::pair("color-mix(in oklab, red, blue)", VZColour(140, 83, 162)),
             std::pair("color-mix(in oklch, red, blue)", VZColour(186, 0, 194)), std::pair("color-mix(in oklch, white, red)", VZColour(255, 161, 145)), std::pair("color-mix(in srgb-linear, red, lime)", VZColour(188, 188, 0)),
             std::pair("color-mix(in srgb, currentColor, rgb(255 255 255))", VZColour(144, 160, 176)), std::pair("color-mix(in srgb, 30% red, transparent)", red.withAlpha(0.3f)),
             std::pair("color-mix(in srgb, color-mix(in oklab, red, lime 30%), blue 10%)", VZColour(209, 114, 26)) }) {
        auto const pixel = draw("<rect width=\"50\" height=\"50\" color=\"#204060\" fill=\"" + std::string(colour) + "\"/>")(50, 50);
        expect(isSimilar(pixel, expected), (std::string("An SVG has the wrong colour for ") + colour).c_str());
    }

    auto const colours = draw(R"svg(<rect width="50" height="50" fill="#4080c0"
        filter="brightness(50%) contrast(50%) invert(25%) opacity(50%)"/>)svg");
    expect(isSimilar(colours(50, 50), VZColour(104, 112, 120).withAlpha(0.5f)), "CSS filters changed the colour or alpha");

    auto const shadow = draw(R"svg(<rect x="5" y="5" width="10" height="10" color="blue" fill="red"
        filter="drop-shadow(25px 0 currentColor)"/>)svg");
    expect(shadow(20, 20) == red && shadow(70, 20) == blue, "An offset shadow lost its colour or got clipped");

    auto const dashed = draw(R"svg(<path stroke="red" stroke-width="4" stroke-dasharray="10 5" d="M0 25h50"/>)svg");
    expect(dashed(10, 50) == red && dashed(25, 50).isTransparent() && dashed(40, 50) == red, "An SVG line has no dashes");

    auto const getDashes = [](std::string const& pattern) {
        return VZGraphics::createSVG({ 180, 130 }, [&](VZGraphics& g) {
            g.drawSVG("<svg><path d='M4 20 L120 21 v61 h-100 Z M50 6 A30 20 24 01 140 70' stroke-linecap='round' fill='none' stroke='green' stroke-width='3' stroke-dashoffset='28' stroke-dasharray='" + pattern + "'/></svg>");
        });
    };
    std::string const pattern = "6.333333333333333 0 0.6666666666666666";
    expect(getDashes(pattern) == getDashes(pattern + " " + pattern), "Repeating an odd SVG dash array changes the stroke");

    auto const open = draw(R"svg(<path d="M5 5L45 45M45 5L5 45"/>)svg");
    expect(open(50, 20).isTransparent(), "Two open lines in an SVG get filled as one shape");

    draw("<path");
    std::string start, end;
    for (int i = 0; i < 120; i++) {
        start += "<g>";
        end += "</g>";
    }
    auto const deep = draw(start + "<rect width='50' height='50'/>" + end + "<rect width='10' height='10' fill='lime'/>");
    expect(deep(10, 10) == lime && deep(50, 50).isTransparent(), "An SVG loses its place after skipping deeply nested elements");

    // Small files that would take all memory, or never finish
    std::string const shape = "<rect width='50' height='50' fill='lime'";
    std::string blends, filters, shapes;
    for (int i = 0; i < 10000; i++) {
        blends += shape + " style='mix-blend-mode: multiply'/>";
        filters += "url(#a) ";
    }
    expect(draw(blends)(50, 50) == lime, "An SVG with a lot of blend modes looks different");
    expect(draw("<filter id='a'><feOffset/></filter>" + shape + " filter='" + filters + "'/>")(50, 50) == lime, "An SVG with a lot of filters looks different");

    auto const groups = start.substr(0, 3 * 60) + shape + "/>" + end.substr(0, 4 * 60);
    for (auto const* selector : { "x g g g g g g g g g g g g g g g", ":is(:is(:is(:is(:is(:is(:is(:is(x g) g) g) g) g) g) g) g) g" })
        expect(draw(std::string("<style>") + selector + " { fill: red }</style>" + groups)(50, 50) == lime, "An SVG with a long selector has the wrong colour");

    for (int i = 0; i < 6000; i++)
        shapes += "<rect width='10' height='10' fill='var(--a)'/>";
    auto const variables = draw("<g style='--a: url(#" + std::string(10000, 'x') + ") lime'>" + shapes + "<rect x='40' width='10' height='10' fill='var(--a)'/></g>");
    expect(variables(10, 10) == lime && variables(90, 10).isTransparent(), "CSS variables in an SVG have no limit");

    auto const distant = draw("<pattern id='a' patternUnits='userSpaceOnUse' x='-10000000' width='0.5' height='0.5'><rect width='1' height='1'/></pattern><rect width='10' height='10' fill='url(#a)'/><rect x='40' width='10' height='10' fill='lime'/>");
    expect(distant(90, 10) == lime, "An SVG shape after a pattern that is far away is missing");
    auto const tiles = drawImage(400, 400, [](VZGraphics& g) {
        g.drawSVG("<svg width='400' height='400'><pattern id='a' patternUnits='userSpaceOnUse' width='2' height='2'><rect width='2' height='2' fill='lime'/></pattern><rect width='400' height='400' fill='url(#a)'/></svg>");
    });
    expect(tiles(200, 200) == lime, "An SVG pattern with a lot of tiles is missing");
}

// Without JUCE, SVG images use this font
void testSVGText(DrawImage const& drawImage, VZFont const& font)
{
    // Measure the actual ink so these tests don't need a particular system font.
    auto const draw = [&](std::string const& contents, bool roundTrip = false) {
        auto const drawText = [&](VZString const& svg) {
            return [&font, svg](VZGraphics& g) {
                g.setFont(font);
                g.drawSVG(svg);
            };
        };
        VZString svg = "<svg width='240' height='100' font-family='sans-serif' font-size='32' fill='red'>" + contents + "</svg>";
        if (roundTrip)
            svg = VZGraphics::createSVG({ 240, 100 }, drawText(svg));
        return drawImage(240, 100, drawText(svg));
    };
    auto const ink = [](Pixels const& pixels, VZColour const colour = red) {
        VZRectangle<int> result;
        for (int y = 0; y < 100; ++y)
            for (int x = 0; x < 240; ++x) {
                auto const pixel = pixels(x, y);
                if (pixel.getAlpha() > 96 && pixel.withAlpha(1.0f) == colour)
                    result = result.getUnion({ x, y, 1, 1 });
            }
        return result;
    };

    expect(ink(draw("<text x='20' y='60'>AVATAR</text>")) == ink(draw("<text transform='translate(20 60)'>AVATAR</text>")),
        "A single SVG position split the first pair of glyphs");
    auto const normal = ink(draw("<text x='20' y='60'>HH</text>"));
    expect(normal.getWidth() > 20 && normal.getBottom() >= 58, "SVG text is missing or off its baseline");
    auto const spaced = ink(draw("<text x='20' y='60' letter-spacing='10'>HH</text>"));
    expect(std::abs(spaced.getWidth() - normal.getWidth() - 10) <= 1, "Letter spacing moved the wrong glyph");
    auto const collapsed = ink(draw("<text x='20' y='60'>H  <tspan>  H</tspan></text>"));
    expect(collapsed == ink(draw("<text x='20' y='60'>H H</text>")), "SVG whitespace didn't collapse across spans");
    expect(ink(draw("<text x='20' y='60' xml:space='preserve'>H   H</text>")).getWidth() > collapsed.getWidth(), "SVG text lost preserved spaces");

    for (bool const roundTrip : { false, true }) {
        auto const spans = draw("<text x='120' y='60' text-anchor='middle'>H<tspan fill='blue' dy='-15'>H</tspan></text>", roundTrip);
        auto const left = ink(spans), right = ink(spans, blue);
        expect(!left.isEmpty() && !right.isEmpty() && std::abs(left.getUnion(right).getCentreX() - 120) <= 3, "The anchor didn't include the whole tspan");
        expect(std::abs(left.getY() - right.getY() - 15) <= 2, "A tspan lost its relative position");

        auto const nested = draw("<text x='20' y='60'>H<tspan fill='blue'>H<tspan fill='lime'>H</tspan>H</tspan>H</text>", roundTrip);
        auto const green = ink(nested, lime);
        expect(!green.isEmpty() && ink(nested, blue).contains(green.getCentre()) && ink(nested).contains(green.getCentre()),
            "Nested text lost an enclosing span's style");

        auto const rotated = ink(draw("<text x='20 150' y='60 20' rotate='0 90'>HH</text>", roundTrip));
        expect(rotated.getRight() > 155 && rotated.getY() < 30 && rotated.getX() < 30, "SVG glyph positions or rotations are missing");
        auto const onPath = ink(draw("<path id='p' d='M20 70H220' fill='none'/>"
                                     "<text text-anchor='middle'><textPath href='#p' startOffset='50%'>HH</textPath></text>", roundTrip));
        expect(std::abs(onPath.getCentreX() - 120) <= 3 && std::abs(onPath.getBottom() - 70) <= 2, "Text is misplaced along a path");
        auto const clipped = ink(draw("<clipPath id='c'><text x='20' y='60'>HH</text></clipPath>"
                                      "<rect width='240' height='100' clip-path='url(#c)'/>", roundTrip));
        expect(std::abs(clipped.getWidth() - normal.getWidth()) <= 3, "An SVG text clip lost its outline");
        auto const filtered = ink(draw("<text x='20' y='60' stroke='red' stroke-width='3' filter='blur(1px)'>HH</text>", roundTrip));
        expect(filtered.getWidth() > normal.getWidth() && filtered.getHeight() > normal.getHeight(), "A filter cut off stroked text");
    }
}

void testSVGDocuments(DrawImage const& drawImage)
{
    // Every one of these draws a green square in the middle, and nothing around it
    std::pair<char const*, char const*> const documents[] {
        { "a path with lines", R"svg(<path d="m15 15h20V35l-20-.0e9z m5 5" fill="lime"/>)svg" },
        { "a path with arcs", R"svg(<path d="M15 25a10 10 0 1120 0A10 10 0 0115 25L15 15H35V35H15" fill="lime"/>)svg" },
        { "a path with smooth curves", R"svg(<path d="M15 15h20q2 5 0 10t0 10h-20c1-3 1-7 0-10s-1-7 0-10" fill="lime"/>)svg" },
        { "a mistake in a path", R"svg(<path d="M15 15h20v20h-20z M0 0h50v50h-50v" fill="none"/><path d="M15 15h20v20h-20 5 L0 0 0 x 50 50" fill="lime"/>)svg" },
        { "a polygon", R"svg(<polygon points="15,15 35-0 35 35,15,35" transform="scale(1)" display="none"/><polygon points="15,15,35 15 35 35+15,35" fill="lime"/>)svg" },
        { "a line without a length", R"svg(<path d="M25 25h0" stroke="lime" stroke-width="20" stroke-linecap="square"/>)svg" },
        { "units", R"svg(<rect width="15pt" height="1.25em" fill="lime" style="transform: translateX(15px) translateY(.15625in) rotate(1turn)"/>)svg" },
        { "markers on every part of a path", R"svg(<marker id="a" markerUnits="userSpaceOnUse" markerWidth="20" markerHeight="20" refX="10" refY="10"><rect width="20" height="20" fill="lime"/></marker><path d="M25 25h.1M0 0A1 1 0 0 1 0 1" marker-start="url(#a)"/>)svg" },
        { "a marker from a variable", R"svg(<marker id="a" markerUnits="userSpaceOnUse" markerWidth="20" markerHeight="20" refX="10" refY="10"><rect width="20" height="20" fill="lime"/></marker><path d="M25 25h.1" style="--b: url(#a); marker: var(--b)"/>)svg" },
        { "a group", R"svg(<g transform="translate(5 5)" fill="lime"><g transform="scale(2)"><path d="M5 5h10v10h-10z"/></g></g>)svg" },
        { "use", R"svg(<defs><rect id="a" width="20" height="20"/></defs><use href="#a" x="15" y="15" fill="lime"/>)svg" },
        { "a symbol", R"svg(<symbol id="a" viewBox="0 0 2 2"><rect x="-1" width="9" height="9"/></symbol><use xlink:href="#a" x="15" y="15" width="20" height="20" fill="lime"/>)svg" },
        { "a style sheet", R"svg(<style>/* { */ @font-face { src: x } rect { fill: red } g > .a, #b { fill: lime }</style><g><rect class="b a" x="15" y="15" width="20" height="20"/></g>)svg" },
        { "selectors", R"svg(<style>rect { fill: red } g rect:nth-child(2n):not([x="0"]):last-of-type, path + rect { fill: lime } rect:hover, rect:first-child, [x="16"] { fill: blue !important }</style><g><path/><rect x="15" y="15" width="20" height="20"/></g>)svg" },
        { "sibling selectors", R"svg(<style>path ~ rect:nth-last-child(1) { fill: lime } path + rect { fill: red }</style><path/> <g/> <rect x="15" y="15" width="20" height="20"/> )svg" },
        { "media queries", R"svg(<style>rect { fill: red } @media print { rect { fill: blue !important } } @media screen and (min-width: 100px) { rect { fill: lime } }</style><rect x="15" y="15" width="20" height="20"/>)svg" },
        { "CSS variables", R"svg(<style>:root { --a: rgb(0, 255, 0); --b: red } g { --b: var(--c, var(--a)); fill: red } rect { fill: light-dark(var(--b), blue) }</style><g><rect x="15" y="15" width="20" height="20"/></g>)svg" },
        { "sizes from CSS", R"svg(<style>rect { x: 15px; width: 20px } path { d: path("m15 15h10v20h-10z") }</style><rect x="9" y="9" width="50" height="50" style="y: 15; height: 10px" fill="lime"/><path d="M0 0h50v50z" fill="lime"/><path style="d: path('M20 20h15v15h-15z')" fill="lime"/>)svg" },
        { "a circle from CSS", R"svg(<svg x="15" y="15" width="20" height="20" style="width: 50px"><circle style="cx: 50%; cy: 10px; r: 20px" fill="lime"/></svg>)svg" },
        { "mixed translation units", R"svg(<rect width="20" height="20" fill="lime" style="transform: translate(30%, 15px)"/>)svg" },
        { "a transform origin", R"svg(<rect x="20" y="20" width="10" height="10" fill="lime" style="transform: scale(2); transform-box: fill-box; transform-origin: center"/>)svg" },
        { "a repeating gradient", R"svg(<linearGradient id="a" gradientUnits="userSpaceOnUse" x2="40" spreadMethod="reflect"><stop offset=".51" stop-color="lime"/><stop offset=".51" stop-color="red"/></linearGradient><rect x="60" y="15" width="20" height="20" fill="url(#a)" transform="translate(-45)"/>)svg" },
        { "HTML", R"svg(<foreignObject x="15" y="15" width="20" height="20"><div style="width: 20px; padding-top: 5px; font-size: 5px">A<br/>B</div></foreignObject><rect x="15" y="15" width="20" height="20" fill="lime"/>)svg" },
        { "currentColor", R"svg(<g color="lime" style="fill: red"><rect fill="currentColor" x="15" y="15" width="20" height="20"/></g>)svg" },
        { "a clip path", R"svg(<clipPath id="a"><rect x="15" y="15" width="20" height="20"/></clipPath><rect width="50" height="50" fill="lime" clip-path="url(#a)"/>)svg" },
        { "a clip path of two shapes", R"svg(<clipPath id="a" clipPathUnits="objectBoundingBox"><path d="M.3 .3h.2v.4h-.2z"/><path d="M.5 .3h.2v.4h-.2z"/></clipPath><rect width="50" height="50" fill="lime" clip-path="url(#a)"/>)svg" },
        { "a mask", R"svg(<mask id="a"><rect width="50" height="50"/><rect x="15" y="15" width="20" height="20" fill="white"/></mask><rect width="50" height="50" fill="lime" mask="url(#a)"/>)svg" },
        { "a pattern", R"svg(<pattern id="a" width="1" height="1"><path d="M0 0h20v20h-20z" fill="lime"/></pattern><rect x="15" y="15" width="20" height="20" fill="url(#a)"/>)svg" },
        { "a marker", R"svg(<marker id="a" markerUnits="userSpaceOnUse" markerWidth="20" markerHeight="20" refX="10" refY="10"><rect width="20" height="20" fill="lime"/></marker><path d="M25 25h1" marker-start="url(#a)"/>)svg" },
        { "a marker with colours that refer to each other", R"svg(<marker id="a" markerUnits="userSpaceOnUse" markerWidth="20" markerHeight="20" refX="10" refY="10"><rect width="20" height="20" fill="lime"/><rect width="20" height="20" fill="context-stroke"/></marker><g marker-start="url(#a)"><path d="M25 25h1" fill="context-stroke" stroke="context-fill"/><path d="M25 25h1" stroke="url(#b) context-stroke"/></g>)svg" },
        { "a nested image", R"svg(<svg x="30%" y="30%" width="40%" height="40%" viewBox="0 0 1 1"><rect x="-1" y="-1" width="9" height="9" fill="lime"/></svg>)svg" },
        { "an embedded image", R"svg(<image x="15" y="15" width="20" height="20" href="data:image/svg+xml,%3Csvg viewBox='0 0 1 1'%3E%3Crect width='1' height='1' fill='lime'/%3E%3C/svg%3E"/>)svg" },
        { "a dash offset", R"svg(<path d="M0 25h50" stroke="lime" stroke-width="20" stroke-dasharray="20 30" stroke-dashoffset="-15"/>)svg" },
        { "a blend mode", R"svg(<rect x="15" y="15" width="20" height="20" fill="yellow"/><rect x="15" y="15" width="20" height="20" fill="cyan" style="mix-blend-mode: multiply"/>)svg" },
        { "feFlood", R"svg(<filter id="a"><feFlood x="15" y="15" width="20" height="20" flood-color="lime"/></filter><rect width="50" height="50" filter="url(#a)"/>)svg" },
        { "feOffset", R"svg(<filter id="a" x="-1" y="-1" width="3" height="3"><feOffset dx="15" dy="15"/></filter><rect width="20" height="20" fill="lime" filter="url(#a)"/>)svg" },
        { "feColorMatrix", R"svg(<filter id="a"><feColorMatrix values="0 0 0 0 0 1 0 0 0 0 0 0 0 0 0 0 0 0 1 0"/></filter><rect x="15" y="15" width="20" height="20" fill="red" filter="url(#a)"/>)svg" },
        { "feMorphology", R"svg(<filter id="a" x="-1" y="-1" width="3" height="3"><feMorphology operator="dilate" radius="5"/></filter><rect x="20" y="20" width="10" height="10" fill="lime" filter="url(#a)"/>)svg" },
        { "feMerge", R"svg(<filter id="a" filterUnits="userSpaceOnUse" x="15" y="15" width="20" height="20"><feMerge><feMergeNode in="SourceGraphic"/></feMerge></filter><rect width="50" height="50" fill="lime" filter="url(#a)"/>)svg" },
        { "feTile", R"svg(<filter id="a"><feTile x="15" y="15" width="20" height="20"/></filter><rect width="50" height="50" fill="lime" filter="url(#a)"/>)svg" },
        { "feComposite", R"svg(<filter id="a"><feFlood flood-color="lime"/><feComposite in2="SourceAlpha" operator="in"/></filter><rect x="15" y="15" width="20" height="20" filter="url(#a)"/>)svg" },
        { "feImage", R"svg(<filter id="a" x="0" y="0" width="1" height="1"><feImage href="#b"/></filter><defs><rect id="b" width="20" height="20" fill="lime"/></defs><rect x="15" y="15" width="20" height="20" filter="url(#a)"/>)svg" },
        { "an earlier filter result", R"svg(<filter id="a" color-interpolation-filters="sRGB">
            <feFlood flood-color="red"/><feImage href="#b" x="15" y="15" width="20" height="20" result="image"/>
            <feFlood flood-color="blue"/><feMerge><feMergeNode in="image"/></feMerge></filter>
            <defs><rect id="b" width="20" height="20" fill="lime"/></defs><rect width="50" height="50" filter="url(#a)"/>)svg" },
        { "CSS functions around a filter", R"svg(<filter id="a" filterUnits="userSpaceOnUse" x="0" y="0" width="50" height="50">
            <feOffset dx="15" dy="15"/></filter>
            <rect width="20" height="20" fill="lime" filter="invert(1) url(#a) invert(1)"/>)svg" },
        { "a filter function", R"svg(<rect x="15" y="15" width="20" height="20" fill="magenta" style="filter: invert(1)"/>)svg" },
        { "a shadow using inherited CSS units and colour", R"svg(<g font-size="10" color="lime">
            <rect x="-15" y="15" width="20" height="20" filter="drop-shadow(3em 0 currentColor)"/></g>)svg" },
        { "chained filter functions", R"svg(<rect x="15" y="15" width="20" height="20" fill="magenta" style="filter: brightness(1) invert(100%) opacity(1)"/>)svg" },
        { "a mistake in a filter function", R"svg(<rect x="15" y="15" width="20" height="20" fill="lime" style="filter: drop-shadow(0 0 0 '&quot;&lt;)"/>)svg" },
        { "comments, CDATA and entities", R"svg(<!DOCTYPE svg [<!ENTITY size "2&#48;">]><!-- <rect width="50" height="50"/> --><style><![CDATA[svg>rect { fill: lime }]]></style><rect x="&#49;5" y='&#x31;5' width="&size;" height='20'/>)svg" },
        { "a namespaced forward reference", R"svg(<?editor test?><s:use xlink:href="#missing" href="#a&amp;b" x="15" y="15"/><defs><s:rect id="a&#38;b" width="20" height="20" fill="lime"/></defs>)svg" },
        { "nested entities", R"svg(<!DOCTYPE svg [<!ENTITY digit '2'><!ENTITY size "&digit;&#x30;">]><rect x = "15" y = '15' width = '&size;' height="&size;" fill="lime"/>)svg" },
        { "brackets inside quotes", R"svg(<style>rect<![CDATA[[data-label="a]};b"]]]><!-- gap --> { fill: lime }</style><rect data-label="a]};b" x="15" y="15" width="20" height="20"/>)svg" },
        { "an unfinished attribute", R"svg(<rect x="15" y="15" width="20" height="20" fill="lime"/><rect width="50" height="50" fill='red)svg" },
        { "a mistake in the XML", R"svg(<rect x="15" y="15" width="20" height="20" fill="lime"/><rect width="50" height="50" fill=red/>)svg" },
        { "circular references", R"svg(<g id="a" fill="lime"><rect x="15" y="15" width="20" height="20" clip-path="url(#b)" mask="url(#c)"/><use href="#a"/></g><clipPath id="b" clip-path="url(#b)"><rect width="50" height="50"/></clipPath><mask id="c"><rect width="50" height="50" fill="white" mask="url(#c)"/></mask>)svg" },
    };

    for (auto const& [name, contents] : documents) {
        auto const code = "<svg width=\"100\" height=\"100\" viewBox=\"0 0 50 50\">" + std::string(contents) + "</svg>";
        auto const isCorrect = [&](VZString const& svg) {
            auto const pixels = drawImage(100, 100, [&](VZGraphics& g) { g.drawSVG(svg); });
            return pixels(33, 33) == lime && pixels(66, 66) == lime && pixels(26, 50).isTransparent() && pixels(50, 73).isTransparent();
        };
        expect(isCorrect(code), (std::string("An SVG with ") + name + " looks different").c_str());
        expect(isCorrect(VZGraphics::createSVG({ 100, 100 }, [&](VZGraphics& g) { g.drawSVG(code); })), (std::string("An exported SVG with ") + name + " looks different").c_str());
    }
}

void testSVGEffectReplay(DrawImage const& drawImage, float const maxError)
{
    // An ordinary recording can be exported later, after the document and its styles have gone away.
    VZGraphicsContext context(nullptr);
    VZGraphics recording(context);
    context.beginFrame(recording, 1.0f, { { 100, 100 } });
    recording.drawSVG(R"svg(<svg width="100" height="100">
        <style>.green { flood-color: lime }</style>
        <filter id="a" primitiveUnits="objectBoundingBox">
            <feFlood class="green" result="paint"/>
            <feComposite in="paint" in2="SourceAlpha" operator="in"/>
            <feOffset dx=".5"/>
        </filter>
        <rect x="10" y="10" width="40" height="40" filter="url(#a) invert(100%)"/>
    </svg>)svg");

    VZSVGRenderer renderer({ 100, 100 });
    renderer.draw(recording);
    auto const svg = renderer.toString();
    expect(svg.find("<feComposite") != svg.npos && svg.find("<feOffset") != svg.npos, "Replaying an ordinary recording lost its filter");
    auto const render = [&](VZString const& code) {
        return drawImage(100, 100, [&](VZGraphics& g) { g.drawSVG(code); });
    };
    auto const pixels = render(svg);
    expect(pixels(20, 20).isTransparent() && pixels(40, 20) == VZColour(0xffff00ff),
        "An exported recording lost its filter inputs, units or colour");

    // Check the typed operations against their exported SVG, including earlier results.
    char const* const filters[] {
        "<feFlood flood-color='red'/><feMerge><feMergeNode in='SourceAlpha'/></feMerge>",
        "<feFlood flood-color='red'/><feMerge><feMergeNode in='SourceGraphic'/></feMerge>",
        "<feImage x='10' y='15' width='40' height='60' href='data:image/svg+xml,%3Csvg viewBox=%220 0 1 1%22%3E"
        "%3Ccircle cx=%22.5%22 cy=%22.5%22 r=%22.5%22 fill=%22red%22/%3E%3C/svg%3E'/>",
        "<feComponentTransfer><feFuncR type='table' tableValues='.1 .3 .7 .8 .9'/>"
        "<feFuncG type='gamma' amplitude='.8' exponent='2' offset='.1'/><feFuncB type='linear' slope='.5'/>"
        "<feFuncA type='discrete' tableValues='0 .8'/></feComponentTransfer>",
        "<feConvolveMatrix order='3 1' kernelMatrix='1 2 4' divisor='8' targetX='0' edgeMode='wrap' bias='.05'/>",
        "<feDiffuseLighting lighting-color='orange'><feDistantLight azimuth='32' elevation='65'/></feDiffuseLighting>",
        "<feSpecularLighting specularExponent='5'><feSpotLight x='45' y='30' z='18' pointsAtX='32' pointsAtY='45' "
        "limitingConeAngle='50' specularExponent='2'/></feSpecularLighting>",
        "<feDiffuseLighting><fePointLight x='40' y='15' z='25'/></feDiffuseLighting>",
        "<feTurbulence baseFrequency='.04 .06' seed='7' numOctaves='3' stitchTiles='stitch' result='noise'/>"
        "<feDisplacementMap in='SourceGraphic' in2='noise' scale='25' xChannelSelector='G' yChannelSelector='R'/>",
        "<feFlood x='2' y='3' width='12' height='8' flood-color='teal' flood-opacity='.6'/><feTile result='tiles'/>"
        "<feBlend in='SourceGraphic' in2='tiles' mode='screen'/>",
        "<feComposite in='SourceGraphic' in2='BackgroundImage' operator='arithmetic' k1='.3' k2='.5' k3='.1' k4='.2'/>",
        "<feDropShadow dx='8' dy='3' stdDeviation='1 2' flood-color='#48b' flood-opacity='.7'/>"
    };
    for (auto const* filter : filters) {
        VZString const code = std::string("<svg width='100' height='100'><filter id='a' filterUnits='userSpaceOnUse' x='0' y='0' width='100' height='100'>")
            + filter + "</filter><rect x='20' y='20' width='60' height='60' fill='#6030bc' filter='url(#a)'/></svg>";
        auto const exported = VZGraphics::createSVG({ 100, 100 }, [&](VZGraphics& g) { g.drawSVG(code); });
        auto const exportedCode = (std::ostringstream() << exported).str();
        if (std::string_view(filter).starts_with("<feDropShadow"))
            expect(exportedCode.find("<feDropShadow") != std::string::npos, "Imported drop shadow was expanded on export");
        if (std::string_view(filter).starts_with("<feConvolveMatrix"))
            expect(exportedCode.find("kernelMatrix=\"1 2 4\"") != std::string::npos && exportedCode.find("divisor=\"8\"") != std::string::npos, "Convolution lost the original kernel");
        auto const error = getLargestDifference(render(code), render(exported), 100);
        expect(error <= maxError, ("Export changed a filter by " + std::to_string(error) + " levels: " + filter).c_str());
    }
}

void testSVGOptions(DrawImage const& drawImage)
{
    // The square is only in the middle halfway through every animation
    char const* const animations[] {
        R"svg(<rect y="15" width="20" height="20" fill="lime"><animate attributeName="x" values="0;30" dur="4s"/></rect>)svg",
        R"svg(<rect x="15" y="15" width="20" height="20"><set attributeName="fill" to="lime" begin="a.begin + 1s" dur="2s"/><set id="a" attributeName="y" to="15" begin=".5s"/></rect>)svg",
        R"svg(<defs><rect id="target" width="20" height="20" fill="lime"/></defs><use x="15" y="15"><set attributeName="xlink:href" to="#target" begin="1s"/></use>)svg",
        R"svg(<rect width="20" height="20" fill="lime"><animateMotion path="M0 15H30" dur="1s" begin="1.5s" repeatCount="3"/></rect>)svg",
        R"svg(<rect x="-5" y="-5" width="10" height="10" fill="lime" transform="translate(25 25)"><animateTransform attributeName="transform" type="scale" from="0" to="4" dur="4s" additive="sum"/></rect>)svg",
        R"svg(<mask id="a" maskUnits="userSpaceOnUse" y="15" width="20" height="20"><rect width="50" height="50" fill="white"/><animate attributeName="x" values="0;30" dur="4s"/></mask><rect width="50" height="50" fill="lime" mask="url(#a)"/>)svg",
        R"svg(<style>@keyframes a { to { d: path("M30 15h20v20h-20z") } } path { animation: a 4s linear }</style><path d="M0 15h20v20h-20z" fill="lime"/>)svg",
        R"svg(<style>@keyframes a { to { transform: translate(30px, 15px) } } rect { animation: a 4s linear }</style><rect y="7.5" width="20" height="20" fill="lime"/>)svg",
    };
    auto const isCorrect = [&](std::string const& contents, VZGraphics::SVGOptions const& options) {
        auto const pixels = drawImage(50, 50, [&](VZGraphics& g) { g.drawSVG("<svg width=\"50\" height=\"50\">" + contents + "</svg>", options); });
        return pixels(16, 16) == lime && pixels(33, 33) == lime && pixels(13, 25).isTransparent() && pixels(25, 36).isTransparent();
    };
    for (auto const* animation : animations) {
        expect(isCorrect(animation, { .time = 2.0 }), (std::string("The wrong part of an animation: ") + animation).c_str());
        expect(!isCorrect(animation, {}) && !isCorrect(animation, { .time = 0.1 }), (std::string("An animation that is always the same: ") + animation).c_str());
    }

    auto const folder = std::filesystem::temp_directory_path() / ("vezel-" + std::to_string(std::random_device()()));
    std::filesystem::create_directories(folder / "images");
    std::ofstream(folder / "images" / "a b.svg") << "<svg viewBox=\"0 0 1 1\"><rect width=\"1\" height=\"1\" fill=\"lime\"/></svg>";
    auto const getFolder = [&](char const* const name) { return VZFile(VZString((folder / name).string())); };
    auto const getImage = [](std::string const& path) { return "<image x=\"15\" y=\"15\" width=\"20\" height=\"20\" href=\"" + path + "\"/>"; };
    expect(isCorrect(getImage("a%20b.svg"), { .folder = getFolder("images") }), "An SVG doesn't find an image in its folder");
    expect(!isCorrect(getImage("images/a%20b.svg"), {}) && !isCorrect(getImage("../images/a b.svg"), { .folder = getFolder("other") }), "An SVG can read files outside of its folder");
    std::filesystem::remove_all(folder);
}

void testNativeEffects(DrawImage const& drawImage, float const maxError)
{
    auto const icon = [](VZGraphics& g) {
        g.setColour(red);
        g.fillRect(VZRectangle<float>(10.0f, 10.0f, 20.0f, 20.0f));
    };
    auto const getSVG = [](std::function<void(VZGraphics&)> const& draw) { return (std::ostringstream() << VZGraphics::createSVG({ 64, 64 }, draw)).str(); };
    auto const contains = [](std::string const& svg, char const* const part) { return svg.find(part) != std::string::npos; };

    VZEffects effects;
    auto const shifted = effects.offset(effects.source(), { 12.0f, 0.0f });
    auto const result = effects.blend(effects.source(), shifted, VZEffects::BlendMode::screen);
    auto const drawResult = [&](VZGraphics& g) { g.drawWithEffects(effects, result, icon); };
    auto const svg = getSVG(drawResult);
    expect(contains(svg, "<feBlend") && contains(svg, "mode=\"screen\""), "A native blend lost its mode");
    for (bool const replay : { false, true }) {
        auto const pixels = drawImage(64, 64, [&](VZGraphics& g) {
            if (replay)
                g.drawSVG(VZString(svg));
            else
                drawResult(g);
            g.addTransform(VZTransform::translation(0.0f, 30.0f));
            g.drawWithEffects(effects, shifted, icon);
        });
        expect(pixels(12, 20) == red && pixels(38, 20) == red, "A native filter lost a branch or clipped its output");
        expect(pixels(12, 50).isTransparent() && pixels(38, 50) == red, "Reusing an earlier result changed its bounds");
    }

    auto const afterLayer = drawImage(64, 64, [&](VZGraphics& g) {
        g.beginTransparencyLayer(0.5f);
        g.addTransform(VZTransform::translation(64.0f, 0.0f));
        g.endTransparencyLayer();
        g.drawWithEffects(effects, shifted, icon);
    });
    expect(afterLayer(30, 20) == red, "An effect still uses the transform of an earlier layer");

    auto const panorama = drawImage(6000, 4, [](VZGraphics& g) {
        g.drawWithEffects(VZEffects::blur(1.0f), [](VZGraphics& target) {
            target.setColour(red);
            target.fillRect(VZRectangle<float>(-10.0f, -10.0f, 6020.0f, 24.0f));
        });
    });
    expect(panorama(10, 2).getAlpha() > 250 && panorama(5990, 2).getAlpha() > 250, "An effect on something wide is cut off at the sides");

    for (auto const output : { effects.source(), shifted }) {
        auto const drawInherited = [&](VZGraphics& g) {
            g.setColour(lime);
            g.drawWithEffects(effects, output, [](VZGraphics& target) { target.fillRect(VZRectangle<float>(10.0f, 10.0f, 30.0f, 20.0f)); });
        };
        auto const code = getSVG(drawInherited);
        expect(drawImage(64, 64, drawInherited)(30, 20) == lime && drawImage(64, 64, [&](VZGraphics& g) { g.drawSVG(VZString(code)); })(30, 20) == lime, "An effect doesn't use the current colour");
    }

    auto const original = drawImage(64, 64, [&](VZGraphics& g) { g.drawWithEffects(effects, effects.source(), icon); });
    expect(getLargestDifference(original, drawImage(64, 64, icon), 64) == 0.0f, "A drawing without an effect changed");
    VZEffects opaque;
    opaque.colourMatrix(opaque.blur(opaque.source(), 2.0f), { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 });
    auto const empty = drawImage(64, 64, [&](VZGraphics& g) {
        g.addTransform(VZTransform::translation(30.0f, 30.0f));
        g.drawWithEffects(opaque, [](VZGraphics&) { });
    });
    expect(getLargestDifference(empty, drawImage(64, 64, [](VZGraphics&) { }), 64) == 0.0f, "An empty drawing isn't empty with an effect");

    auto const blurred = drawFrame([&](VZGraphics& g) { g.drawWithEffects(VZEffects::blur(2.0f), icon); });
    expect(getBackend(blurred).numEffects == 2, "Native blur didn't use two GPU passes");

    auto const drawCircle = [](VZGraphics& g) {
        g.setColour(lime);
        g.fillEllipse({ 20.0f, 20.0f, 30.0f, 30.0f });
    };
    for (bool const useLuminance : { false, true }) {
        auto const masked = drawImage(64, 64, [&](VZGraphics& g) { g.drawMasked(icon, drawCircle, { 0.0f, 0.0f, 28.0f, 64.0f }, useLuminance); });
        expect(masked(12, 12).isTransparent() && masked(29, 29).isTransparent(), "A mask doesn't hide what is outside of it");
        expect(std::abs(masked(27, 29).getAlpha() - (useLuminance ? 182 : 255)) < 2, "A mask uses the wrong channel");
    }
    auto const blended = drawImage(64, 64, [&](VZGraphics& g) { g.drawBlended(icon, drawCircle, VZEffects::BlendMode::difference); });
    expect(blended(12, 12) == red && blended(28, 28) == VZColour(0xffffff00) && blended(45, 35) == lime, "A blended drawing has the wrong colours");

    auto const scale = VZTransform::scale(0.7f, 1.3f);
    for (int i = 0; i < 4; i++) {
        VZRectangle<int> const pixels(10 + i, 10 + i, 20, 20);
        VZEffects flood;
        flood.flood(lime, pixels.toFloat().transformedBy(scale.inverted()));
        auto const filled = drawImage(64, 64, [&](VZGraphics& g) {
            g.addTransform(scale);
            g.drawWithEffects(flood, icon);
        });
        auto const expected = drawImage(64, 64, [&](VZGraphics& g) {
            g.setColour(lime);
            g.fillRect(pixels);
        });
        expect(getLargestDifference(filled, expected, 64) == 0.0f, "An effect draws more pixels than its area has");
    }

    VZEffects impossible;
    auto const infinity = std::numeric_limits<float>::infinity();
    auto const noise = impossible.turbulence({ { infinity, 0.1f } }, { 0.0f, 0.0f, 64.0f, 64.0f });
    auto const moved = impossible.offset(impossible.displace(noise, noise, infinity), { 1.0e30f, 0.0f });
    expect(drawImage(64, 64, [&](VZGraphics& g) { g.drawWithEffects(impossible, moved, icon); })(20, 20).isTransparent(), "An effect that's far away is visible");
    for (auto const output : { noise, impossible.displace(noise, noise, infinity) }) // these can draw anything
        drawImage(64, 64, [&](VZGraphics& g) { g.drawWithEffects(impossible, output, icon); });

    auto const roundTrip = [&](VZEffects const& graph) {
        auto const draw = [&](VZGraphics& g) { g.drawWithEffects(graph, icon); };
        auto const code = getSVG(draw);
        auto const error = getLargestDifference(drawImage(64, 64, draw), drawImage(64, 64, [&](VZGraphics& g) { g.drawSVG(VZString(code)); }), 64);
        expect(error <= maxError, ("Export changed a native effect by " + std::to_string(error) + " levels: " + code).c_str());
        return code;
    };
    VZEffects shadow;
    shadow.dropShadow(shadow.source(), { { 8.0f, 3.0f }, { 1.0f, 2.0f }, blue });
    auto const shadowCode = roundTrip(shadow);
    expect(contains(shadowCode, "<feDropShadow") && !contains(shadowCode, "<feColorMatrix"), "A shadow was expanded before SVG export");

    VZEffects tiles;
    tiles.tile(tiles.source(), { 0.0f, 0.0f, 64.0f, 64.0f });
    roundTrip(tiles);

    VZEffects colour;
    colour.setColourSpace(VZEffects::ColourSpace::linearRGB);
    auto const paint = colour.flood(VZColour(0xffffa500), { 0.0f, 0.0f, 64.0f, 64.0f });
    auto const tinted = colour.composite(paint, colour.sourceAlpha(), { VZEffects::Operator::in });
    auto const dilated = colour.morphology(tinted, { 2.0f, 1.0f }, true);
    colour.convolve(dilated, { 3, 1, { 1.0f, 2.0f, 4.0f }, 8.0f });
    roundTrip(colour);
    expect(!VZEffects::Convolution { 3, 1, { 1.0f, 2.0f } }.isValid(), "A kernel with the wrong size is valid");

    VZEffects::Convolution kernel;
    kernel.width = kernel.height = 3;
    kernel.kernel = { 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    VZEffects unchanged;
    unchanged.convolve(unchanged.source(), kernel);
    expect(getLargestDifference(drawImage(64, 64, [&](VZGraphics& g) { g.drawWithEffects(unchanged, icon); }), original, 64) == 0.0f, "The target of a kernel isn't in the middle");

    VZEffects spread;
    spread.convolve(spread.source(), { 9, 1, std::vector<float>(9, 1.0f), 9.0f, 0.0f, 6 });
    roundTrip(spread);
    auto const wide = drawImage(64, 64, [&](VZGraphics& g) { g.drawWithEffects(spread, icon); });
    expect(wide(7, 20).isTransparent() && !wide(8, 20).isTransparent() && !wide(35, 20).isTransparent() && wide(36, 20).isTransparent(), "A kernel gets cut off next to the drawing");

    VZEffects lighting;
    auto const map = lighting.turbulence({ { 0.1f, 0.1f }, 2, 3 }, { 0.0f, 0.0f, 64.0f, 64.0f });
    auto const displaced = lighting.displace(lighting.source(), map, 8.0f, VZEffects::Channel::green);
    lighting.lighting(displaced, { .azimuth = 43.0f, .elevation = 60.0f });
    roundTrip(lighting);

    VZEffects adjustments;
    VZEffects::ComponentTransfer channels;
    channels[1] = { .type = VZEffects::Transfer::Type::linear, .slope = 0.5f };
    for (auto const type : { VZEffects::Transfer::Type::table, VZEffects::Transfer::Type::discrete }) {
        channels[0] = { .type = type };
        for (int i = 0; i < 256; i++)
            channels[0].table.push_back(1.0f - static_cast<float>(i) / 255.0f);
        VZEffects inverted;
        inverted.transfer(inverted.source(), channels);
        auto const pixel = drawImage(64, 64, [&](VZGraphics& g) {
            g.drawWithEffects(inverted, [](VZGraphics& target) { target.setColour(VZColour(0xff400000)); target.fillRect(VZRectangle<float>(40.0f, 40.0f)); });
        })(20, 20);
        expect(std::abs(pixel.getRed() - 191) < 4, "A long transfer table gets cut off");
    }
    auto const green = adjustments.colourMatrix(adjustments.source(), { 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0 });
    adjustments.transfer(green, channels);
    roundTrip(adjustments);
}

void testEffects(DrawImage const& drawImage)
{
    // A blur on the GPU is one pass for each direction, on a smaller image if it's large
    auto const getPasses = [](float const sigma, VZRectangle<int> const visible) {
        VZRectangle<float> const area(1000.0f, 1000.0f);
        VZEffectDrawing effects(VZEffects::blur(sigma));
        effects.area = area;
        effects.output = 1;
        for (auto& node : effects.nodes)
            node.area = area;
        return effects.getPlan({}, visible, 8192, 16000000).passes;
    };
    auto const large = getPasses(40.0f, { 100, 100, 50, 50 });
    expect(std::ranges::count(large, VZEffectDrawing::BLUR, &VZEffectDrawing::Pass::type) == 2 && std::ranges::count(large, VZEffectDrawing::SHRINK, &VZEffectDrawing::Pass::type) > 0, "A large blur isn't drawn at a smaller size");
    expect(large.back().area == VZRectangle<int>(100, 100, 50, 50) && large.front().area.getWidth() < 400, "A blur draws a lot that isn't visible");
    expect(std::ranges::count(getPasses(2.0f, { 0, 0, 100, 100 }), VZEffectDrawing::SHRINK, &VZEffectDrawing::Pass::type) == 0, "A small blur loses its details");

    for (auto const sigma : { 1.5f, 3.0f, 5.0f, 8.0f, 8.5f, 20.0f, 33.0f }) {
        auto const pixels = drawImage(500, 20, [&](VZGraphics& g) { g.drawSVG("<svg width=\"500\" height=\"20\"><rect x=\"200\" y=\"-300\" width=\"900\" height=\"600\" style=\"filter: blur(" + std::to_string(sigma) + "px)\"/></svg>"); });
        auto largestError = 0.0f;
        for (int x = 0; x < 500; x++) {
            auto const exact = 0.5f + 0.5f * std::erf((static_cast<float>(x) + 0.5f - 200.0f) / (sigma * std::numbers::sqrt2_v<float>));
            largestError = std::max(largestError, std::abs(pixels(x, 10).getFloatAlpha() - exact));
        }
        expect(largestError < 0.012f, ("A blur of " + std::to_string(sigma) + " pixels isn't smooth, it's " + std::to_string(largestError * 255.0f) + " steps off").c_str());
    }

    auto const blurred = drawFrame([](VZGraphics& g) { g.drawSVG(R"svg(<svg width="100" height="100"><rect x="20" y="20" width="50" height="50" style="filter: blur(4px)"/></svg>)svg"); });
    expect(getBackend(blurred).numEffects == 2, "A blur isn't drawn on the GPU");

    TestBackend backend;
    backend.createFramebuffer(400, 400);
    backend.beginFrame(400.0f, 400.0f, true);
    backend.beginLayer({ 100, 100 });
    backend.beginLayer({ 100, 100 });
    backend.drawEffect({ .type = VZEffectDrawing::FLOOD, .values = { {} }, .area = { 100, 100 } }, {});
    expect(backend.endLayer().has_value(), "A layer with an effect is empty");
    expect(!backend.endLayer(), "A layer isn't empty if only a layer inside of it has contents");
}

void testManyNoises(DrawImage const& drawImage)
{
    auto const draw = [&](int const numFilters) {
        std::string svg = "<svg width=\"50\" height=\"50\">";
        for (int i = 0; i < numFilters; i++) {
            auto const id = std::to_string(i);
            svg += "<filter id=\"n" + id + "\" x=\"0\" y=\"0\" width=\"1\" height=\"1\"><feTurbulence baseFrequency=\".1\" seed=\"" + id + "\"/></filter><rect x=\"" + std::to_string(std::min(i, 1) * 25) + "\" width=\"25\" height=\"50\" filter=\"url(#n" + id + ")\"/>";
        }
        return drawImage(50, 50, [svg = svg + "</svg>"](VZGraphics& g) { g.drawSVG(svg); });
    };
    auto const one = draw(1), many = draw(40);
    auto isSame = true, isEmpty = true;
    for (int y = 0; y < 50; y++) {
        for (int x = 0; x < 25; x++) {
            isSame &= one(x, y) == many(x, y);
            isEmpty &= one(x, y).isTransparent();
        }
    }
    expect(isSame && !isEmpty, "Turbulence changes when there's a lot of it");
}

// The error is how much a filter can change when it gets exported
void runSVGTests(DrawImage const& drawImage, float const maxError)
{
    testSVG(drawImage);
    testSVGDocuments(drawImage);
    testSVGEffectReplay(drawImage, maxError);
    testSVGOptions(drawImage);
    testNativeEffects(drawImage, maxError);
    testEffects(drawImage);
    testManyNoises(drawImage);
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
