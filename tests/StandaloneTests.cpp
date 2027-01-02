// The tests without JUCE. RenderingTests.cpp has the rest of them
#include <vezel/vezel.cpp>

#include "OffscreenBackend.h"
#include "TestBackend.h"
#include "SharedTests.h"

#include <iterator>

namespace {
void testImageUploads()
{
    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto const& backend = getBackend(renderer);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    auto const draw = [&](VZImage const& image) {
        context.beginFrame(g, 1.0f);
        g.drawImageTransformed(image, {});
    };
    auto const fill = [](VZImage const& image, uint8_t const value) {
        VZImage::BitmapData const pixels(image, VZImage::BitmapData::writeOnly);
        std::memset(pixels.data, value, static_cast<size_t>(pixels.lineStride * pixels.height));
    };
    auto const getColour = [&] {
        renderer->runTasks();
        return backend.firstPixel.getRed();
    };

    VZImage const image(VZPixelFormat::ARGB, 30, 30, true);
    fill(image, 100);
    draw(image);
    fill(image, 200);
    expect(getColour() == 100, "An image changed after it was drawn");
    draw(image);
    expect(getColour() == 200, "A changed image has its old pixels");
    auto const numImages = backend.created;
    draw(image);
    renderer->runTasks();
    expect(backend.created == numImages, "An image that stays the same gets uploaded again");

    auto const otherRenderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    VZGraphicsContext otherContext(otherRenderer);
    VZGraphics other(otherContext);
    auto const drawInBoth = [&] {
        draw(image);
        renderer->runTasks();
        otherContext.beginFrame(other, 1.0f);
        other.drawImageTransformed(image, {});
        otherRenderer->runTasks();
        return backend.created + getBackend(otherRenderer).created;
    };
    auto const numTextures = drawInBoth();
    expect(drawInBoth() == numTextures, "Two windows with the same image upload it in every frame");
}

// Every character is a square of one em, apart from the ones that it doesn't have. The fallback has those, and they are half as wide
struct TestTypeface final : VZTypeface {
    explicit TestTypeface(Ptr fallbackToUse = nullptr)
        : VZTypeface(0.75f, 0.25f)
        , fallback(std::move(fallbackToUse))
    {
    }

    VZPath getOutline(int) const override
    {
        VZPath square;
        square.addRectangle(VZRectangle<float>(0.0f, -1.0f, 1.0f, 1.0f));
        return square;
    }

    std::vector<Glyph> layOut(std::u32string const& text) const override
    {
        std::vector<Glyph> result;
        for (size_t i = 0; i < text.size(); i++) {
            if (text[i] == 0x301) // belongs to the character before it
                continue;
            auto const isMissing = text[i] >= 0x80;
            result.push_back({ i, isMissing && !fallback ? 0 : static_cast<int>(text[i]), 0.0f, 0.0f, isMissing ? 0.5f : 1.0f, isMissing ? fallback : nullptr });
        }
        return result;
    }

    Ptr const fallback;
};

std::vector<VZGraphics::Glyph> layOut(VZFont const& font, VZString const& text, VZRectangle<float> const area, VZJustification const justification = VZJustification::centredLeft, bool const useEllipsis = true)
{
    return VZGraphics::Text { font, text, area, justification, useEllipsis, {} }.layout([](VZFont const&, uint32_t, int const glyph) { return glyph; });
}

std::u32string getCharacters(std::vector<VZGraphics::Glyph> const& glyphs)
{
    std::u32string result;
    for (auto const& glyph : glyphs)
        result += static_cast<char32_t>(glyph.index);
    return result;
}

void testTextLayout()
{
    VZFont const font(std::make_shared<TestTypeface>(), 10.0f), withFallback(std::make_shared<TestTypeface>(std::make_shared<TestTypeface>()), 10.0f);
    expect(font.getStringWidthFloat("abc") == 30.0f && withFallback.getStringWidthFloat("a\u00e9") == 15.0f, "Text has the wrong width");
    expect(VZFont().getStringWidthFloat("abc") == 0.0f && layOut(VZFont(), "abc", { 100.0f, 20.0f }).empty(), "Text without a font is visible");

    auto const centred = layOut(font, "a b", { 0.0f, 0.0f, 100.0f, 30.0f }, VZJustification::centred);
    expect(centred.size() == 2 && centred[0].x == 35.0f && centred[1].x == 55.0f && centred[0].y == 17.5f && centred[0].scaleX == 10.0f, "Text is in the wrong place");

    VZRectangle<float> const narrow(50.0f, 20.0f);
    expect(getCharacters(layOut(font, "abcde", narrow)) == U"abcde" && getCharacters(layOut(font, "abcdef", narrow)) == U"ab...", "Text that doesn't fit has the wrong end");
    expect(getCharacters(layOut(withFallback, "abcdef", narrow)) == U"abcd\u2026", "Text doesn't use the ellipsis of a fallback");
    expect(getCharacters(layOut(font, "abcdef", narrow, VZJustification::centredLeft, false)) == U"abcde", "Text without an ellipsis has the wrong end");
    expect(getCharacters(layOut(font, "a\u0301b\u0301c\u0301", { 20.0f, 20.0f }, VZJustification::centredLeft, false)) == U"ab", "Text ends in the middle of a character");

    auto const draw = [&](bool const isUnderlined) {
        return getBackend(drawFrame([&](VZGraphics& g) {
            auto underlined = font;
            underlined.setUnderline(isUnderlined);
            g.setFont(underlined);
            g.drawText("abc", { 10.0f, 10.0f, 100.0f, 20.0f }, VZJustification::centredLeft);
        })).numVertices;
    };
    expect(draw(false) > 0 && draw(true) > draw(false), "Text isn't drawn or underlined");

    for (auto const left : { 0.0f, -1.0e10f }) {
        auto const numVertices = getBackend(drawFrame([&](VZGraphics& g) {
            g.setFont(font);
            g.drawText("abc", { left, 10.0f, 1.0e10f - left, 20.0f }, left < 0.0f ? VZJustification::centred : VZJustification::centredLeft);
        })).numVertices;
        expect(numVertices > 0, "Text in an area without a limit isn't visible");
    }
}

void testGradientWithOneColour()
{
    VZGradient gradient;
    gradient.addColour(0.0, red);
    std::array<VZColour::Premultiplied, 256> table;
    gradient.createLookupTable(table.data(), 256);
    expect(std::ranges::all_of(table, [](auto const& c) { return c.red == 255 && c.green == 0 && c.blue == 0 && c.alpha == 255; }), "A gradient with one colour has others too");
}

#if VEZEL_METAL
void testLayerLifetime()
{
    withAutoreleasePool([] {
        auto* const layer = [CAMetalLayer new];
        if (auto context = VZContext::createMetal(layer)) {
            auto const count = [layer retainCount];
            context = nullptr;
            expect([layer retainCount] < count, "A Metal context doesn't keep its layer");
        }
        [layer release];
    });
}
#endif

void testSoftwareContext()
{
    constexpr int width = 40, height = 20, margin = 3; // the rows of an image can have space between them
    constexpr uint32_t background = 0xff0000ff, red = 0xffff0000;
    std::vector<uint32_t> pixels;
    auto const context = VZContext::createSoftware();
    auto const get = [&](int const x, int const y) { return pixels[static_cast<size_t>(y * (width + margin) + x)]; };
    auto const draw = [&](float const frameWidth, float const frameHeight, auto const& drawing) {
        pixels.assign((width + margin) * height, background);
        context->setFramebuffer(pixels.data(), width, height, (width + margin) * 4);
        drawing(context->beginFrame(frameWidth, frameHeight, 2.0f));
        context->endFrame();
    };

    draw(20.0f, 10.0f, [](VZGraphics& g) {
        g.setColour(VZColour(red));
        g.fillRect(VZRectangle<float>(1.0f, 1.0f, 5.0f, 5.0f));
        g.setColour(VZColour(0x80ffffff));
        g.fillEllipse({ 10.0f, 0.0f, 10.0f, 10.0f });
    });
    expect(get(0, 0) == background && get(2, 2) == red && get(11, 11) == red && get(12, 12) == background, "The software renderer draws a rectangle in the wrong place");
    expect(get(30, 10) == 0xff8080ff && get(20, 0) == background, "The software renderer draws a transparent circle wrong");
    expect(get(width, 10) == background, "The software renderer draws outside of its image");

    for (auto const size : { 0.5f, 2.0f }) {
        draw(20.0f * size, 10.0f * size, [](VZGraphics& g) {
            g.setColour(VZColour(red));
            g.fillRect(VZRectangle<float>(1.0f, 1.0f, 5.0f, 5.0f));
        });
        expect(get(1, 1) == background && get(2, 2) == red && get(11, 9) == red && get(12, 9) == background, "The software renderer stretches a frame that has another size than the image");
    }

    // In pixels, for something white
    auto const getArea = [&] {
        auto sum = 0.0f;
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++)
                sum += static_cast<float>(get(x, y) >> 8 & 0xff) / 255.0f;
        return sum;
    };
    for (bool const isClip : { false, true }) {
        draw(20.0f, 10.0f, [&](VZGraphics& g) {
            g.setColour(VZColour(0xffffffff));
            if (isClip) {
                g.reduceClipRegion(VZRectangle<float>(10.3f, 1.1f, 8.0f, 8.0f), 4.0f);
                g.fillAll();
            } else {
                g.fillEllipse({ 10.3f, 1.1f, 8.0f, 8.0f });
            }
        });
        expect(std::abs(getArea() - 64.0f * 3.14159f) < 0.5f, isClip ? "The software renderer clips to a circle with the wrong size" : "The software renderer draws a circle with the wrong size");
    }

    draw(20.0f, 10.0f, [](VZGraphics& g) {
        VZPath path;
        path.startNewSubPath(0.0f, 1.0f);
        path.lineTo(0.0f, 9.0f);
        path.lineTo(8.0f, 5.0f);
        g.addTransform(VZTransform::translation(1.06f, 0.0f));
        g.setColour(VZColour(0xffffffff));
        g.fillPath(path);
    });
    expect(std::abs(static_cast<int>(get(2, 10) >> 8 & 0xff) - 224) < 12, "The software renderer draws a small shape in the wrong place");

    draw(20.0f, 10.0f, [](VZGraphics& g) {
        g.setGradientFill(VZGradient(VZColour(red), {}, VZColour(0xfffe0000), { 20.0f, 0.0f }, false));
        g.fillRect(VZRectangle<float>(1.25f, 1.25f, 5.0f, 5.0f));
    });
    auto const isHalf = [&](int const x, int const y) { return std::abs(static_cast<int>(get(x, y) & 0xff) - 128) < 4; };
    expect(isHalf(2, 6) && isHalf(12, 6) && isHalf(6, 2) && isHalf(6, 12) && (get(3, 3) & 0xff) == 0 && get(13, 6) == background, "The software renderer draws a gradient without antialiasing");

    draw(20.0f, 10.0f, [](VZGraphics& g) {
        VZGradient gradient(VZColour(red), { -20.03f, -20.03f }, lime, { -20.03f, -20.03f }, false);
        gradient.spreadMethod = VZGradient::SpreadMethod::reflect;
        g.setGradientFill(gradient);
        g.fillRect(VZRectangle<float>(20.0f, 10.0f));
    });
    auto isInside = true;
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
            isInside &= (get(x, y) & 0xff0000ff) == 0xff000000;
    expect(isInside, "The software renderer reads outside of a gradient without a length");
}

void testSoftwareThreads()
{
    constexpr int width = 500, height = 300;
    std::vector<std::vector<uint32_t>> results;
    std::vector<std::unique_ptr<VZContext>> contexts;
    for (int const numThreads : { 1, 2, 5 }) {
        auto& context = *contexts.emplace_back(VZContext::createSoftware(numThreads));
        auto& pixels = results.emplace_back(width * height, 0xff202020);
        context.setFramebuffer(pixels.data(), width, height, width * 4);
        for (int frame = 0; frame < 3; frame++) {
            auto& g = context.beginFrame(width, height, 1.0f);
            for (int i = 0; i < 60; i++) {
                auto const x = static_cast<float>(i % 10) * 47.3f + static_cast<float>(frame), y = static_cast<float>(i / 10) * 41.7f;
                VZPath path; // crosses itself
                path.startNewSubPath(x + 70.0f, y + 30.0f);
                for (int j = 1; j < 6 + i % 7; j++)
                    path.lineTo(x + 30.0f + std::cos(static_cast<float>(j) * 2.4f) * 40.0f, y + 30.0f + std::sin(static_cast<float>(j) * 2.4f) * 40.0f);
                g.setGradientFill(VZGradient(VZColour(0xc0ff8000), { x, y }, VZColour(0x8000ff80), { x + 50.0f, y + 60.0f }, i % 2 == 0));
                if (i % 9 == 0)
                    g.beginTransparencyLayer(0.5f);
                g.fillPath(path);
                g.setColour(VZColour(0xa04080ff));
                g.strokePath(path, VZStroke(1.5f));
                g.fillEllipse({ x, y, 30.0f, 45.0f });
                if (i % 9 == 0)
                    g.endTransparencyLayer();
            }
            context.endFrame();
        }
    }
    expect(results[0] == results[1] && results[0] == results[2], "The software renderer draws something else with more threads");
}

#if VEZEL_FREETYPE
void testFonts()
{
    std::string const path = FONT_FOLDER "Roboto-Regular.ttf";
    std::ifstream file(path, std::ios::binary);
    std::string data { std::istreambuf_iterator(file), {} };
    auto const fromFile = VZTypeface::createFromFile(path), fromData = VZTypeface::createFromData(data.data(), data.size()), bold = VZTypeface::createFromFile(FONT_FOLDER "Roboto-Bold.ttf");
    std::ranges::fill(data, '\0'); // it has its own copy
    if (!fromFile || !fromData || !bold) {
        expect(false, "A font doesn't load");
        return;
    }
    auto const getWidth = [](VZTypeface::Ptr const& typeface) { return VZFont(typeface, 14.0f).getStringWidthFloat("Hello World"); };
    expect(getWidth(fromFile) > 0.0f && getWidth(fromFile) == getWidth(fromData) && getWidth(bold) != getWidth(fromFile), "Text has the wrong width with a font from memory");
    auto const glyph = fromFile->getGlyphs(U"g")[0].index;
    expect(!fromFile->getOutline(glyph).isEmpty() && fromFile->getOutline(glyph) == fromData->getOutline(glyph) && fromFile->getOutline(glyph).getBounds().getBottom() > 0.0f, "A glyph has the wrong outline");

    expect(!VZTypeface::createFromFile("missing.ttf") && !VZTypeface::createFromData("text", 4) && !VZTypeface::createFromData(nullptr, 0), "Something that isn't a font loads");

    auto const missing = fromFile->getGlyphs(U"\u65e5");
    fromFile->addFallback(bold);
    expect(missing.size() == 1 && missing[0].index == 0 && !fromFile->getGlyphs(U"a")[0].fallback, "A font uses its fallback for characters that it has");
}
#endif

void testSVGImages(OffscreenBackend offscreen)
{
    if (!offscreen.backend) {
        std::cerr << "Metal doesn't work here, so SVG images aren't tested with it\n";
        return;
    }

    auto const renderer = std::make_shared<VZRenderer>(std::move(offscreen.backend));
    VZGraphicsContext context(renderer);
    VZGraphics graphics(context);
    auto const drawImage = [&](int const width, int const height, std::function<void(VZGraphics&)> const& draw) {
        VZImage image;
        withAutoreleasePool([&] {
            VZRectangle<int> const area(width, height);
            renderer->getBackend().createFramebuffer(width, height);
            context.beginFrame(graphics, 1.0f, { area });
            draw(graphics);
            renderer->runTasks();
            renderer->beginFrame(static_cast<float>(width), static_cast<float>(height), 1.0f, true, { area });
            renderer->draw(graphics);
            renderer->endFrame();
            image = offscreen.capture(width, height);
        });
        return [image](int const x, int const y) {
            auto const* const pixel = VZImage::BitmapData(image, VZImage::BitmapData::readOnly).getPixelPointer(x, y);
            auto const alpha = pixel[3];
            auto const get = [&](int const channel) { return static_cast<uint8_t>(alpha == 0 ? 0 : std::min(255, (pixel[channel] * 255 + alpha / 2) / alpha)); };
            return VZColour(get(2), get(1), get(0), alpha);
        };
    };
    runSVGTests(drawImage, 2.5f); // the GPU rounds after every effect
#if VEZEL_FREETYPE
    testSVGText(drawImage, VZFont(VZTypeface::createFromFile(FONT_FOLDER "Roboto-Regular.ttf"), 14.0f));
#endif
}

void testSVGFiles()
{
    std::string loaded;
    VZGraphics::SVGOptions options;
    options.loadImage = [&](std::string const& data) {
        loaded = data;
        return VZImage(VZPixelFormat::ARGB, 10, 10, true);
    };
    auto const drawnImages = getBackend(drawFrame([&](VZGraphics& g) {
        g.drawSVG("<svg><image width='10' height='10' href='data:image/png;base64,SGVs bG8h'/></svg>", options);
    })).created;
    expect(loaded == "Hello!" && drawnImages > getBackend(drawFrame([](VZGraphics&) {})).created, "An image in an SVG isn't loaded or drawn");

#if VEZEL_FREETYPE
    auto const getSize = [](char const* const family) {
        return getBackend(drawFrame([&](VZGraphics& g) {
            g.drawSVG("<svg><style>@font-face { font-family: Test; src: url(Roboto-Bold.ttf) }</style><text y='100' font-size='50' font-family='" + std::string(family) + "'>Hello</text></svg>", { .folder = FONT_FOLDER });
        })).numVertices;
    };
    expect(getSize("Missing, test") > 0 && getSize("Missing") == 0, "An SVG doesn't use its embedded font");
#endif
}
}

int main()
{
    runSharedTests();
    testImageUploads();
    testTextLayout();
    testGradientWithOneColour();
    testSoftwareContext();
    testSoftwareThreads();
#if VEZEL_FREETYPE
    testFonts();
#endif
    testSVGImages(createSoftwareBackend());
#if VEZEL_METAL
    testSVGImages(createMetalBackend());
    testLayerLifetime();
#endif
    testSVGFiles();
    return failures == 0 ? 0 : 1;
}
