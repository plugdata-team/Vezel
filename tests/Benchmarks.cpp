#include <vezel_juce/vezel_juce.mm>

#include "TestBackend.h"

#include <chrono>
#include <iomanip>
#include <thread>

#if JUCE_WINDOWS
#    define NOMINMAX
#    define NOGDI // this has another Rectangle
#    include <windows.h>
#else
#    include <ctime>
#endif
#if JUCE_MAC
#    include <pthread/qos.h>
#endif

#include "SystemInfo.h"

namespace {
// Has the functions of VZGraphics, but calls JUCE directly without recording anything. If a benchmark uses something that is missing
// here, it doesn't compile. Add it, or use addVezelOnly() if JUCE has nothing like it
struct JUCECanvas {
    explicit JUCECanvas(LowLevelGraphicsContext& context)
        : graphics(context)
    {
    }

    struct ScopedSaveState {
        explicit ScopedSaveState(JUCECanvas& canvas)
            : state(canvas.graphics)
        {
        }

        Graphics::ScopedSaveState const state;
    };

    void saveState() { graphics.saveState(); }
    void restoreState() { graphics.restoreState(); }
    void addTransform(AffineTransform const& transform) { graphics.addTransform(transform); }
    Rectangle<int> getClipBounds() const { return graphics.getClipBounds(); }
    void excludeClipRegion(Rectangle<int> const area) { graphics.excludeClipRegion(area); }
    bool reduceClipRegion(Rectangle<int> const area) { return graphics.reduceClipRegion(area); }
    bool reduceClipRegion(RectangleList<int> const& areas) { return graphics.reduceClipRegion(areas); }
    bool reduceClipRegion(Path const& path, AffineTransform const& transform = {}) { return graphics.reduceClipRegion(path, transform); }
    bool reduceClipRegion(Rectangle<float> const area, float const cornerSize) { return graphics.reduceClipRegion(getRoundedRectangle(area, cornerSize)); }
    void beginTransparencyLayer(float const opacity) { graphics.beginTransparencyLayer(opacity); }
    void endTransparencyLayer() { graphics.endTransparencyLayer(); }

    void setColour(Colour const colour) { graphics.setColour(colour); }
    void setGradientFill(ColourGradient const& gradient) { graphics.setGradientFill(gradient); }
    void setFont(Font const& font) { graphics.setFont(font); }

    void fillRect(Rectangle<int> const area) { graphics.fillRect(area); }
    void fillRect(Rectangle<float> const area) { graphics.fillRect(area); }
    void fillRoundedRectangle(Rectangle<float> const area, float const cornerSize) { graphics.fillRoundedRectangle(area, cornerSize); }
    void drawRoundedRectangle(Rectangle<float> const area, float const cornerSize, float const thickness) { graphics.drawRoundedRectangle(area, cornerSize, thickness); }
    void fillEllipse(Rectangle<float> const area) { graphics.fillEllipse(area); }
    void drawEllipse(Rectangle<float> const area, float const thickness) { graphics.drawEllipse(area, thickness); }
    void drawLine(Line<float> const line, float const thickness = 1.0f) { graphics.drawLine(line, thickness); }
    void fillPath(Path const& path, AffineTransform const& transform = {}) { graphics.fillPath(path, transform); }
    void strokePath(Path const& path, PathStrokeType const& type, AffineTransform const& transform = {}) { graphics.strokePath(path, type, transform); }
    void drawText(String const& text, Rectangle<float> const area, Justification const justification, bool const useEllipsis = true) { graphics.drawText(text, area, justification, useEllipsis); }
    void drawImage(Image const& image, Rectangle<float> const area) { graphics.drawImage(image, area); }
    void drawImageTransformed(Image const& image, AffineTransform const& transform) { graphics.drawImageTransformed(image, transform); }

    // JUCE doesn't have these, so they do what you would write without Vezel:

    void fillRoundedRectangle(Rectangle<float> const area, float const cornerSize, Colour const fill, Colour const outline)
    {
        setColour(fill);
        fillRoundedRectangle(area, cornerSize);
        setColour(outline);
        drawRoundedRectangle(area.reduced(0.5f), cornerSize, 1.0f);
    }

    void drawShadow(Rectangle<float> const area, float const cornerSize, float const radius, Colour const colour)
    {
        DropShadow(colour, roundToInt(radius), {}).drawForPath(graphics, getRoundedRectangle(area, cornerSize));
    }

    void drawDashedLine(Line<float> const line, float const thickness, float const dashLength)
    {
        float const lengths[] = { dashLength, dashLength };
        graphics.drawDashedLine(line, lengths, 2, thickness);
    }

    void drawDotGrid(Rectangle<float> const area, float const spacing, int const majorInterval, float const radius, Colour const background, Colour const dots, Colour const majorDots)
    {
        setColour(background);
        fillRect(area);
        auto const getFirst = [spacing](float const start) { return static_cast<int>(std::ceil(start / spacing)); };
        for (int row = getFirst(area.getY()); static_cast<float>(row) * spacing < area.getBottom(); row++) {
            for (int column = getFirst(area.getX()); static_cast<float>(column) * spacing < area.getRight(); column++) {
                auto const isMajorRow = row % majorInterval == 0, isMajorColumn = column % majorInterval == 0;
                if (!isMajorRow && !isMajorColumn)
                    continue;
                setColour(isMajorRow && isMajorColumn ? majorDots : dots);
                fillEllipse(Rectangle<float>(radius * 2.0f, radius * 2.0f).withCentre({ static_cast<float>(column) * spacing, static_cast<float>(row) * spacing }));
            }
        }
    }

    void drawComponent(Component& component)
    {
        ScopedSaveState const state(*this);
        reduceClipRegion(component.getLocalBounds());
        component.paintEntireComponent(graphics, true);
    }

    Graphics graphics;

private:
    static Path getRoundedRectangle(Rectangle<float> const area, float const cornerSize)
    {
        Path path;
        path.addRoundedRectangle(area, cornerSize);
        return path;
    }
};

// The same draw calls for both APIs. They always draw the same for the same frame
struct Scene {
    std::function<void(VZGraphics&, int frame)> vezel;
    std::function<void(JUCECanvas&, int frame)> juce; // empty if JUCE can't do this
};

struct Benchmark {
    String name; // with its group: "regression/partial-repaint"
    String about;
    bool isEssential; // the quick suites only run these
    std::function<Scene()> create;
    std::vector<Rectangle<int>> damage {}; // what gets drawn again in every frame, or everything if it's empty
};

class Benchmarks {
public:
    static constexpr int width = 1400, height = 900;

    enum Suite {
        Essential,
        Full
    };

    // The function returns another one that draws a frame: [](auto& g, int frame) { }
    template<typename Create>
    void add(String const& name, Suite const suite, String const& about, Create const create, std::vector<Rectangle<int>> damage = {})
    {
        all.push_back({ name, about, suite == Essential, [create] {
            auto const draw = std::make_shared<decltype(create())>(create());
            return Scene { [draw](VZGraphics& g, int const frame) { (*draw)(g, frame); }, [draw](JUCECanvas& g, int const frame) { (*draw)(g, frame); } };
        }, std::move(damage) });
    }

    // For what only the renderers of Vezel can do, such as shaders
    template<typename Create>
    void addVezelOnly(String const& name, Suite const suite, String const& about, Create const create)
    {
        all.push_back({ name, about, suite == Essential, [create] { return Scene { create(), nullptr }; } });
    }

    std::vector<Benchmark> all;
};

// For the scenes:

template<typename G, typename Draw>
void withState(G& g, Draw const& draw)
{
    typename G::ScopedSaveState const state(g);
    draw();
}

template<typename G>
void fillBackground(G& g, Colour const colour = Colour(0xff202024))
{
    g.setColour(colour);
    g.fillRect(Rectangle<int>(Benchmarks::width, Benchmarks::height));
}

// Calls the function with an index and an area, in rows from the top left. Starts over when the window is full
template<typename Draw>
void forGrid(int const count, float const cellWidth, float const cellHeight, Draw const& draw)
{
    auto const columns = static_cast<int>(Benchmarks::width / cellWidth), rows = static_cast<int>(Benchmarks::height / cellHeight);
    for (int i = 0; i < count; i++)
        draw(i, Rectangle<float>(static_cast<float>(i % columns) * cellWidth, static_cast<float>(i / columns % rows) * cellHeight, cellWidth, cellHeight));
}

Colour getHue(int const i, float const alpha = 1.0f)
{
    return Colour::fromHSV(std::fmod(static_cast<float>(i) * 0.137f, 1.0f), 0.6f, 0.9f, alpha);
}

// What apps and plugins draw most of the time

struct Knob {
    template<typename G>
    static void draw(G& g, Rectangle<float> const area, float const value)
    {
        constexpr auto start = -2.4f;
        auto const angle = start - 2.0f * start * value, radius = area.getWidth() * 0.5f - 2.0f;
        auto const centre = area.getCentre();
        Path track, arc;
        track.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, start, -start, true);
        arc.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, start, angle, true);
        PathStrokeType const stroke(4.0f, PathStrokeType::curved, PathStrokeType::rounded);
        g.setColour(Colour(0xff1c1e22));
        g.strokePath(track, stroke);
        g.setColour(Colour(0xffff9d3c));
        g.strokePath(arc, stroke);

        auto const knob = area.reduced(9.0f);
        g.setGradientFill(ColourGradient(Colour(0xff6c7280), knob.getX(), knob.getY(), Colour(0xff2b2e35), knob.getRight(), knob.getBottom(), false));
        g.fillEllipse(knob);
        g.setColour(Colours::white);
        g.drawLine({ centre.getPointOnCircumference(knob.getWidth() * 0.2f, angle), centre.getPointOnCircumference(knob.getWidth() * 0.42f, angle) }, 2.5f);
    }
};

template<typename G>
void drawWidgets(G& g, int const frame, Font const& font)
{
    fillBackground(g);
    forGrid(120, 116.0f, 90.0f, [&](int const i, Rectangle<float> const cell) {
        auto const area = cell.reduced(4.0f);
        g.fillRoundedRectangle(area, 6.0f, Colour(0xff33363e), Colour(0xff4a4e58));
        auto const value = 0.5f + 0.5f * std::sin(static_cast<float>(frame) * 0.02f + static_cast<float>(i) * 0.3f);
        Knob::draw(g, area.withTrimmedBottom(20.0f).withSizeKeepingCentre(58.0f, 58.0f), value);
        g.setColour(Colours::white.withAlpha(0.8f));
        g.setFont(font);
        g.drawText("Value " + String(value, 2), area.withTop(area.getBottom() - 18.0f), Justification::centred, false);
    });
}

// Looks like a patch in plugdata
struct Patch {
    struct Object {
        Rectangle<float> area;
        String text;
    };

    Patch()
    {
        Random random(1);
        StringArray const names { "osc~ 440", "*~ 0.5", "metro 250", "route float symbol", "pack f f f", "tabread4~ array1", "lop~ 1200", "select 0 1 2" };
        for (int i = 0; i < 440; i++)
            objects.push_back({ { 20.0f + static_cast<float>(i % 20 * 138 + random.nextInt(20)), 20.0f + static_cast<float>(i / 20 * 80 + random.nextInt(20)), 80.0f + static_cast<float>(random.nextInt(40)), 28.0f }, names[random.nextInt(names.size())] });
        for (int i = 0; i < 420; i++) {
            auto const start = objects[static_cast<size_t>(i)].area.getBottomLeft().translated(9.0f, 0.0f);
            auto const end = objects[static_cast<size_t>(jlimit(0, 439, i + 18 + random.nextInt(5)))].area.getTopLeft().translated(9.0f, 0.0f);
            auto const bend = std::max(20.0f, std::abs(end.y - start.y) * 0.5f);
            auto& cable = cables.emplace_back();
            cable.startNewSubPath(start);
            cable.cubicTo(start.translated(0.0f, bend), end.translated(0.0f, -bend), end);
        }
    }

    template<typename G>
    void draw(G& g) const
    {
        auto const visible = g.getClipBounds().toFloat();
        g.drawDotGrid(visible, 20.0f, 5, 1.0f, Colour(0xff202020), Colour(0xff505050), Colour(0xff707070));
        for (auto const& object : objects) {
            if (!object.area.intersects(visible))
                continue;
            g.fillRoundedRectangle(object.area, 3.0f, Colour(0xff2c2c2c), Colour(0xff585858));
            g.setColour(Colour(0xffe8e8e8));
            g.setFont(font);
            g.drawText(object.text, object.area.reduced(6.0f, 0.0f), Justification::centredLeft, false);
            g.setColour(Colour(0xff42a2c8));
            for (float const y : { object.area.getY(), object.area.getBottom() })
                for (float const x : { 9.0f, 23.0f })
                    g.fillEllipse(Rectangle<float>(6.0f, 6.0f).withCentre({ object.area.getX() + x, y }));
        }
        for (auto const& cable : cables) {
            if (!cable.getBounds().expanded(4.0f).intersects(visible))
                continue;
            g.setColour(Colour(0xff555555));
            g.strokePath(cable, PathStrokeType(4.5f, PathStrokeType::curved));
            g.setColour(Colour(0xffb0b0b0));
            g.strokePath(cable, PathStrokeType(2.5f, PathStrokeType::curved));
        }
    }

    std::vector<Object> objects;
    std::vector<Path> cables;
    Font const font { FontOptions(14.0f) };
};

// Normal JUCE components with a paint() function
struct ComponentTree final : Component {
    struct Item final : Component {
        explicit Item(int const i)
            : index(i)
        {
        }

        void paint(Graphics& g) override
        {
            g.setColour(Colour(0xff35383f));
            g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1.0f), 4.0f);
            g.setColour(getHue(index));
            g.fillRect(4, 4, 3, getHeight() - 8);
            g.setColour(Colours::white);
            g.setFont(font);
            g.drawText("Item " + String(index), getLocalBounds().reduced(12, 0), Justification::centredLeft);
        }

        int const index;
        Font const font { FontOptions(13.0f) };
    };

    ComponentTree()
    {
        setSize(Benchmarks::width, Benchmarks::height);
        for (int panel = 0; panel < 20; panel++) {
            auto* parent = panels.add(new Component());
            parent->setBounds(panel % 5 * 280, panel / 5 * 225, 280, 225);
            addAndMakeVisible(parent);
            for (int i = 0; i < 24; i++) {
                auto* item = items.add(new Item(panel * 24 + i));
                item->setBounds(5 + i % 3 * 90, 5 + i / 3 * 27, 86, 24);
                parent->addAndMakeVisible(item);
            }
        }
    }

    ~ComponentTree() override
    {
        items.clear();
        panels.clear();
    }

    OwnedArray<Component> panels;
    OwnedArray<Item> items;
};

void addCommonBenchmarks(Benchmarks& b)
{
    b.add("common/widgets", Benchmarks::Essential, "120 moving knobs with a panel, arcs, a gradient and a label", [] {
        return [font = Font(FontOptions(13.0f))](auto& g, int const frame) { drawWidgets(g, frame, font); };
    });

    b.add("common/widgets-partial", Benchmarks::Full, "The same, but only two of them get repainted", [] {
        return [font = Font(FontOptions(13.0f))](auto& g, int const frame) { drawWidgets(g, frame, font); };
    }, { { 116, 90, 116, 90 }, { 1160, 720, 116, 90 } });

    b.add("common/patch-scroll", Benchmarks::Essential, "Scrolls through 440 text boxes, 420 cables and a dot grid", [] {
        return [patch = Patch()](auto& g, int const frame) {
            auto const t = static_cast<float>(frame) * 0.01f;
            g.addTransform(AffineTransform::translation(std::round(-600.0f + 550.0f * std::sin(t)), std::round(-400.0f + 350.0f * std::cos(t * 0.7f))));
            patch.draw(g);
        };
    });

    b.add("common/patch-zoom", Benchmarks::Full, "Zooms in and out of the same patch", [] {
        return [patch = Patch()](auto& g, int const frame) {
            g.addTransform(AffineTransform::translation(-1400.0f, -900.0f).scaled(1.0f + 0.5f * std::sin(static_cast<float>(frame) * 0.01f)).translated(700.0f, 450.0f));
            patch.draw(g);
        };
    });

    b.add("common/text-editor", Benchmarks::Essential, "Scrolls through about 1100 coloured words", [] {
        return [words = StringArray { "function", "return", "local", "self", "value", "+=", "graphics", "for", "index", "(x, y)", "end", "42.0" }, font = Font(FontOptions(14.0f))](auto& g, int const frame) {
            fillBackground(g);
            g.setFont(font);
            auto const scroll = frame * 2;
            for (int row = 0; row < 58; row++) {
                auto const line = row + scroll / 16;
                for (int column = 0; column < 19; column++) {
                    auto const word = (line * 7 + column * 5 + line * column) % words.size();
                    g.setColour(getHue(word));
                    g.drawText(words[word], Rectangle<float>(10.0f + static_cast<float>(column) * 73.0f, static_cast<float>(row * 16 - scroll % 16), 70.0f, 16.0f), Justification::centredLeft, false);
                }
            }
        };
    });

    b.add("common/components", Benchmarks::Essential, "480 JUCE components with a paint() function", [] {
        return [tree = std::make_shared<ComponentTree>()](auto& g, int) {
            fillBackground(g);
            g.drawComponent(*tree);
        };
    });

    b.add("common/meters", Benchmarks::Full, "64 level meters with a gradient, and their scales", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(64, 43.0f, 440.0f, [&](int const i, Rectangle<float> const cell) {
                auto const area = cell.reduced(6.0f);
                g.setColour(Colours::black);
                g.fillRect(area);
                ColourGradient gradient = ColourGradient::vertical(Colours::red, area.getY(), Colours::green, area.getBottom());
                gradient.addColour(0.3, Colours::yellow);
                g.setGradientFill(gradient);
                g.fillRect(area.withTop(area.getY() + area.getHeight() * (0.5f + 0.4f * std::sin(static_cast<float>(frame * (i % 7 + 1)) * 0.05f))));
                g.setColour(Colours::white.withAlpha(0.4f));
                for (int line = 0; line < 20; line++)
                    g.fillRect(Rectangle<float>(area.getX(), area.getY() + static_cast<float>(line) * 21.0f, 8.0f, 1.0f));
            });
        };
    });

    b.add("common/dialog", Benchmarks::Full, "A dialog with a shadow that fades in over the widgets", [] {
        return [font = Font(FontOptions(13.0f))](auto& g, int const frame) {
            drawWidgets(g, 0, font);
            g.beginTransparencyLayer(0.1f + static_cast<float>(frame % 80) * 0.01f);
            Rectangle<float> const area(400.0f, 200.0f, 600.0f, 500.0f);
            g.drawShadow(area, 10.0f, 20.0f, Colours::black);
            g.fillRoundedRectangle(area, 10.0f, Colour(0xff3a3d45), Colour(0xff5a5e68));
            g.setColour(Colours::white);
            for (int i = 0; i < 16; i++)
                g.drawText("Setting " + String(i), area.reduced(20.0f).withHeight(24.0f).translated(0.0f, static_cast<float>(i) * 28.0f), Justification::centredLeft);
            g.endTransparencyLayer();
        };
    });

    // One kind of shape each, to find out which one is slow
    b.add("common/rectangles", Benchmarks::Full, "4000 rectangles", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(4000, 17.5f, 18.0f, [&](int const i, Rectangle<float> const cell) {
                g.setColour(getHue(i + frame));
                g.fillRect(cell.reduced(2.0f));
            });
        };
    });

    b.add("common/rounded-rectangles", Benchmarks::Full, "1500 round rectangles with an outline", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(1500, 28.0f, 30.0f, [&](int const i, Rectangle<float> const cell) { g.fillRoundedRectangle(cell.reduced(2.0f), 5.0f, getHue(i + frame), Colours::white); });
        };
    });

    b.add("common/ellipses", Benchmarks::Full, "1500 ellipses, half of them only have an outline", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(1500, 28.0f, 30.0f, [&](int const i, Rectangle<float> const cell) {
                g.setColour(getHue(i + frame));
                if (i % 2 == 0)
                    g.fillEllipse(cell.reduced(2.0f));
                else
                    g.drawEllipse(cell.reduced(3.0f), 1.5f);
            });
        };
    });

    b.add("common/lines", Benchmarks::Full, "2000 lines, and 100 with dashes", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(2000, 28.0f, 22.0f, [&](int const i, Rectangle<float> const cell) {
                g.setColour(getHue(i));
                g.drawLine(Line<float>(cell.getCentre(), cell.getCentre().getPointOnCircumference(13.0f, static_cast<float>(i + frame) * 0.05f)), 1.5f);
            });
            for (int i = 0; i < 100; i++)
                g.drawDashedLine(Line<float>(0.0f, static_cast<float>(i) * 9.0f, 300.0f, static_cast<float>(i) * 9.0f + 5.0f), 1.0f, 6.0f);
        };
    });

    b.add("common/waveforms", Benchmarks::Essential, "8 moving waveforms with 700 points, two of them are filled", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            auto const time = static_cast<float>(frame) * 0.03f;
            for (int i = 0; i < 8; i++) {
                Path wave;
                auto const centre = 60.0f + static_cast<float>(i) * 110.0f;
                for (int x = 0; x <= 700; x++) {
                    Point<float> const point(static_cast<float>(x) * 2.0f, centre + 45.0f * std::sin(static_cast<float>(x * (i + 1)) * 0.02f + time) * std::cos(static_cast<float>(x) * 0.007f - time));
                    if (x == 0)
                        wave.startNewSubPath(point);
                    else
                        wave.lineTo(point);
                }
                g.setColour(getHue(i));
                g.strokePath(wave, PathStrokeType(1.5f));
                if (i % 4 == 0) {
                    wave.lineTo(1400.0f, centre);
                    wave.lineTo(0.0f, centre);
                    wave.closeSubPath();
                    g.setColour(getHue(i, 0.3f));
                    g.fillPath(wave);
                }
            }
        };
    });
}

// Each of these does a lot of one thing that at least one renderer is likely to be slow at. All renderers run them, so that you can
// see where another one is the better choice

Path createLoop(float const change)
{
    Path path;
    path.startNewSubPath(4.0f, 8.0f);
    path.cubicTo(80.0f + change, 60.0f, -20.0f, 60.0f, 56.0f, 8.0f);
    return path;
}

Path createWave(int const numPoints, int const seed)
{
    Path path;
    for (int i = 0; i < numPoints; i++) {
        auto const x = static_cast<float>(i) / static_cast<float>(numPoints);
        Point<float> const point(x * 1400.0f, 450.0f + 400.0f * std::sin(x * 200.0f + static_cast<float>(seed)) * std::sin(x * 7.0f + static_cast<float>(seed) * 0.1f));
        if (i == 0)
            path.startNewSubPath(point);
        else
            path.lineTo(point);
    }
    return path;
}

Image createImage(int const width, int const height, int const seed)
{
    Image image(Image::ARGB, width, height, true, SoftwareImageType());
    Graphics g(image);
    g.setGradientFill(ColourGradient(getHue(seed), 0.0f, 0.0f, getHue(seed + 3), static_cast<float>(width), static_cast<float>(height), false));
    g.fillEllipse(image.getBounds().toFloat());
    return image;
}

void addBottleneckBenchmarks(Benchmarks& b)
{
    // Everything that depends on the number of pixels: the fragment shader, memory bandwidth, and all of the software renderers

    b.add("bottleneck/overdraw", Benchmarks::Essential, "GPU and software: 30 transparent shapes on top of each other, as large as the window", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            for (int i = 0; i < 30; i++) {
                g.setColour(getHue(i + frame, 0.1f));
                g.fillRoundedRectangle(Rectangle<float>(1400.0f, 900.0f).reduced(static_cast<float>(i)), 30.0f);
            }
        };
    });

    b.add("bottleneck/large-gradients", Benchmarks::Full, "Software: 6 gradients as large as the window, linear and radial", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            for (int i = 0; i < 6; i++) {
                g.setGradientFill(ColourGradient(getHue(i, 0.6f), static_cast<float>(frame % 300), 100.0f, getHue(i + 5, 0.3f), 1200.0f, 800.0f, i % 2 == 1));
                g.fillRect(Rectangle<float>(1400.0f, 900.0f));
            }
        };
    });

    b.add("bottleneck/scaled-images", Benchmarks::Full, "Software: 12 large images that are scaled and rotated", [] {
        return [image = createImage(640, 480, 1)](auto& g, int const frame) {
            fillBackground(g);
            forGrid(12, 350.0f, 300.0f, [&](int const i, Rectangle<float> const cell) {
                g.drawImageTransformed(image, AffineTransform::scale(0.7f).rotated(static_cast<float>(frame + i * 10) * 0.02f, 224.0f, 168.0f).translated(cell.getPosition() - Point(50.0f, 20.0f)));
            });
        };
    });

    // Paths

    b.add("bottleneck/new-paths", Benchmarks::Essential, "Path encoder: 1500 small paths that are different in every frame, so no cache helps", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(1500, 28.0f, 30.0f, [&](int const i, Rectangle<float> const cell) {
                Path star;
                star.addStar(cell.getCentre(), 5 + i % 4, 6.0f, 12.0f + 0.00002f * static_cast<float>((frame * 1500 + i) % 90000));
                g.setColour(getHue(i));
                g.fillPath(star);
            });
        };
    });

    b.add("bottleneck/huge-path", Benchmarks::Full, "Path encoder: a line and a fill with 20000 points that change in every frame", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            auto const wave = createWave(20000, frame);
            auto filled = wave;
            filled.lineTo(1400.0f, 450.0f);
            filled.closeSubPath();
            g.setColour(getHue(1));
            g.fillPath(filled);
            g.setColour(Colours::white);
            g.strokePath(wave, PathStrokeType(1.0f));
        };
    });

    b.add("bottleneck/crossing-strokes", Benchmarks::Essential, "GPU: 400 transparent lines that cross themselves, which need a texture", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(400, 60.0f, 50.0f, [&](int const i, Rectangle<float> const cell) {
                g.setColour(getHue(i, 0.5f));
                g.strokePath(createLoop(static_cast<float>((frame + i) % 16)), PathStrokeType(3.0f), AffineTransform::translation(cell.getPosition()));
            });
        };
    });

    b.add("bottleneck/wide-strokes", Benchmarks::Full, "Software: 60 wide and long curves with round joints", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            for (int i = 0; i < 60; i++) {
                auto const y = static_cast<float>(i) * 15.0f, bend = 200.0f * std::sin(static_cast<float>(frame + i) * 0.05f);
                Path curve;
                curve.startNewSubPath(0.0f, y);
                curve.cubicTo(400.0f, y + bend, 1000.0f, y - bend, 1400.0f, y);
                g.setColour(getHue(i));
                g.strokePath(curve, PathStrokeType(12.0f, PathStrokeType::curved, PathStrokeType::rounded));
            }
        };
    });

    // Layers and clip regions

    b.add("bottleneck/layers", Benchmarks::Essential, "GPU and JUCE: 200 transparency layers with shapes that overlap", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(200, 70.0f, 90.0f, [&](int const i, Rectangle<float> const cell) {
                withState(g, [&] {
                    g.reduceClipRegion(cell.toNearestInt()); // components do this as well, JUCE's layers are as large as the clip region
                    g.beginTransparencyLayer(0.3f + 0.005f * static_cast<float>((frame + i) % 100));
                    g.setColour(getHue(i));
                    g.fillRect(cell.reduced(6.0f));
                    g.setColour(getHue(i + 4));
                    g.fillEllipse(cell.reduced(12.0f));
                    g.endTransparencyLayer();
                });
            });
        };
    });

    b.add("bottleneck/nested-layers", Benchmarks::Full, "GPU and JUCE: 8 large layers inside of each other", [] {
        return [](auto& g, int) {
            fillBackground(g);
            for (int i = 0; i < 8; i++) {
                g.beginTransparencyLayer(0.9f);
                g.setColour(getHue(i));
                g.fillRect(Rectangle<float>(1400.0f, 900.0f).reduced(static_cast<float>(i) * 40.0f));
                g.fillEllipse(Rectangle<float>(1400.0f, 900.0f).reduced(static_cast<float>(i) * 40.0f + 20.0f));
            }
            for (int i = 0; i < 8; i++)
                g.endTransparencyLayer();
        };
    });

    b.add("bottleneck/path-clips", Benchmarks::Essential, "GPU: 200 clip regions in the shape of a star, which need a texture", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(200, 70.0f, 90.0f, [&](int const i, Rectangle<float> const cell) {
                Path star;
                star.addStar(cell.getCentre(), 7, 15.0f, 34.0f);
                withState(g, [&] {
                    g.reduceClipRegion(star);
                    for (int stripe = 0; stripe < 6; stripe++) {
                        g.setColour(getHue(i + stripe + frame));
                        g.fillRect(cell.withHeight(15.0f).translated(0.0f, static_cast<float>(stripe) * 15.0f));
                    }
                });
            });
        };
    });

    b.add("bottleneck/rectangle-list-clip", Benchmarks::Full, "GPU: clips to 500 rectangles, too many to draw one by one", [] {
        RectangleList<int> list;
        forGrid(500, 56.0f, 45.0f, [&](int, Rectangle<float> const cell) { list.add(cell.toNearestInt().reduced(6)); });
        return [list](auto& g, int const frame) {
            fillBackground(g);
            withState(g, [&] {
                g.reduceClipRegion(list);
                for (int i = 0; i < 40; i++) {
                    g.setColour(getHue(i + frame));
                    g.fillEllipse(Rectangle<float>(300.0f, 300.0f).withCentre({ static_cast<float>(i % 8) * 200.0f, static_cast<float>(i / 8) * 220.0f }));
                }
            });
        };
    });

    // Textures

    b.add("bottleneck/live-image", Benchmarks::Essential, "Upload: an image of 1000x700 that changes in every frame", [] {
        return [image = createImage(1000, 700, 2)](auto& g, int const frame) mutable {
            fillBackground(g);
            image.clear({ frame % 900, 100, 100, 100 }, getHue(frame));
            g.drawImage(image, Rectangle<float>(200.0f, 100.0f, 1000.0f, 700.0f));
        };
    });

    b.add("bottleneck/many-images", Benchmarks::Full, "Draw calls: 400 different images, the GPU has to switch textures for each", [] {
        std::vector<Image> images;
        for (int i = 0; i < 400; i++)
            images.push_back(createImage(48, 40, i));
        return [images](auto& g, int const frame) {
            fillBackground(g);
            forGrid(400, 56.0f, 50.0f, [&](int const i, Rectangle<float> const cell) { g.drawImage(images[static_cast<size_t>(i + frame) % images.size()], cell.reduced(3.0f)); });
        };
    });

    b.add("bottleneck/many-gradients", Benchmarks::Full, "Colour ramps: 200 different gradients with 4 colours", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(200, 70.0f, 90.0f, [&](int const i, Rectangle<float> const cell) {
                ColourGradient gradient(getHue(i), cell.getTopLeft(), getHue(i + 1), cell.getBottomRight(), false);
                gradient.addColour(0.2 + 0.001 * static_cast<double>(frame % 100), getHue(i + 2));
                gradient.addColour(0.6, getHue(i + 3));
                g.setGradientFill(gradient);
                g.fillRoundedRectangle(cell.reduced(4.0f), 8.0f);
            });
        };
    });

    b.add("bottleneck/draw-calls", Benchmarks::Full, "Draw calls: 1500 shapes of different kinds that overlap, so they can't be combined", [] {
        return [image = createImage(40, 40, 1), font = Font(FontOptions(16.0f))](auto& g, int const frame) {
            fillBackground(g);
            g.setFont(font);
            for (int i = 0; i < 1500; i++) {
                auto const area = Rectangle<float>(40.0f, 40.0f).withPosition(static_cast<float>(i % 100) * 13.6f, static_cast<float>(i / 100) * 57.0f + static_cast<float>(frame % 10));
                g.setColour(getHue(i));
                if (i % 3 == 0)
                    g.fillEllipse(area);
                else if (i % 3 == 1)
                    g.drawText("Ab", area, Justification::centred, false);
                else
                    g.drawImage(image, area);
            }
        };
    });

    // Text

    b.add("bottleneck/new-text", Benchmarks::Essential, "Text layout: 1000 labels with another number in every frame", [] {
        return [font = Font(FontOptions(13.0f))](auto& g, int const frame) {
            fillBackground(g);
            g.setColour(Colours::white);
            g.setFont(font);
            forGrid(1000, 70.0f, 18.0f, [&](int const i, Rectangle<float> const cell) { g.drawText(String(frame * 1000 + i), cell, Justification::centredLeft, false); });
        };
    });

    b.add("bottleneck/large-text", Benchmarks::Full, "GPU: large letters, which can be drawn as paths", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            for (int i = 0; i < 6; i++) {
                g.setColour(getHue(i));
                g.setFont(Font(FontOptions(150.0f)));
                g.drawText("Vezel & JUCE", Rectangle<float>(static_cast<float>(frame % 100), static_cast<float>(i) * 145.0f, 1300.0f, 150.0f), Justification::centredLeft, false);
            }
        };
    });

    b.add("bottleneck/many-fonts", Benchmarks::Full, "Glyph cache: 30 font sizes at once", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            g.setColour(Colours::white);
            forGrid(300, 93.0f, 45.0f, [&](int const i, Rectangle<float> const cell) {
                g.setFont(Font(FontOptions(10.0f + static_cast<float>(i % 30))));
                g.drawText("Size " + String(10 + i % 30), cell.translated(static_cast<float>(frame % 20), 0.0f), Justification::centredLeft, false);
            });
        };
    });

    // Shadows

    b.add("bottleneck/shadows", Benchmarks::Essential, "JUCE: 24 cards with a shadow", [] {
        return [](auto& g, int const frame) {
            fillBackground(g, Colours::lightgrey);
            forGrid(24, 230.0f, 220.0f, [&](int const i, Rectangle<float> const cell) {
                auto const area = cell.reduced(18.0f).translated(0.0f, static_cast<float>((frame + i) % 6));
                g.drawShadow(area, 8.0f, 12.0f, Colours::black.withAlpha(0.6f));
                g.fillRoundedRectangle(area, 8.0f, Colours::white, Colours::grey);
            });
        };
    });

    b.add("bottleneck/new-shadows", Benchmarks::Full, "Shadow images: 12 shadows with a radius that changes in every frame", [] {
        return [](auto& g, int const frame) {
            fillBackground(g, Colours::lightgrey);
            forGrid(12, 350.0f, 300.0f, [&](int const i, Rectangle<float> const cell) {
                auto const area = cell.reduced(60.0f);
                g.drawShadow(area, 10.0f, 10.0f + static_cast<float>((frame * 12 + i) % 480) * 0.05f, Colours::black);
                g.fillRoundedRectangle(area, 10.0f, Colours::white, Colours::grey);
            });
        };
    });

    // Threads

    b.add("bottleneck/one-corner", Benchmarks::Full, "Threads: everything is in one corner, so the work can't be divided over tiles", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            for (int i = 0; i < 1500; i++) {
                g.setColour(getHue(i, 0.7f));
                g.fillEllipse(Rectangle<float>(40.0f, 40.0f).withPosition(static_cast<float>(i * 7 % 400) + static_cast<float>(frame % 5), static_cast<float>(i * 13 % 400)));
            }
        };
    });

    b.add("bottleneck/across-tiles", Benchmarks::Full, "Threads: large shapes that every tile has to draw a part of", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            for (int i = 0; i < 60; i++) {
                Path path;
                path.addStar({ 700.0f, 450.0f }, 9 + i % 5, 200.0f, 700.0f - static_cast<float>(i) * 8.0f, static_cast<float>(frame + i) * 0.02f);
                g.setColour(getHue(i));
                g.strokePath(path, PathStrokeType(1.0f));
            }
        };
    });

    // The message thread

    b.add("bottleneck/state-changes", Benchmarks::Full, "Recording: 20000 state changes for 1000 small shapes", [] {
        return [](auto& g, int) {
            fillBackground(g);
            forGrid(1000, 35.0f, 36.0f, [&](int const i, Rectangle<float> const cell) {
                for (int depth = 0; depth < 5; depth++) {
                    g.saveState();
                    g.addTransform(AffineTransform::translation(cell.getX() * 0.2f, cell.getY() * 0.2f));
                    g.reduceClipRegion(Rectangle<int>(0, 0, 1400, 900));
                }
                g.setColour(getHue(i));
                g.fillRect(Rectangle<float>(4.0f, 4.0f, 28.0f, 28.0f));
                for (int depth = 0; depth < 5; depth++)
                    g.restoreState();
            });
        };
    });
}

// Each of these is only fast because of one optimisation. If a change breaks it, everything still looks the same, but this gets a lot
// slower. The work checks test most of them without measuring time

std::vector<Path> createIcons()
{
    std::vector<Path> icons;
    for (int i = 0; i < 12; i++) {
        auto& icon = icons.emplace_back();
        icon.addStar({}, 5 + i, 6.0f, 13.0f);
        icon.addEllipse(-4.0f, -4.0f, 8.0f, 8.0f);
        icon.setUsingNonZeroWinding(i % 2 == 0);
    }
    return icons;
}

// Something in the background that takes a while to draw
template<typename G>
void drawCircles(G& g, int const frame)
{
    forGrid(1500, 28.0f, 30.0f, [&](int const i, Rectangle<float> const cell) {
        g.setColour(getHue(i + frame));
        g.fillEllipse(cell.reduced(1.0f));
    });
}

constexpr auto cableSource = R"(
vec4 benchmarkCable()
{
    return getColour(0) * getCoverage((abs(getLinePosition().x) - 0.5) * getLineThickness() + 0.5);
}
)";
VZShader const cableShader("benchmarkCable", cableSource, cableSource, [](VZGraphics& g, VZShader::Shape const& shape, VZShader::Parameters const& parameters) {
    g.setColour(parameters.colours[0]);
    g.strokePath(*shape.path, PathStrokeType(shape.thickness));
});

struct CachedPanel final : Component {
    explicit CachedPanel(int const i)
        : index(i)
    {
        setCachedComponentImage(new VZComponentPainter(*this, VZComponentPainter::CacheUntilRepaint));
    }

    void paint(Graphics& g) override
    {
        g.fillAll(Colour(0xff30333a));
        g.setFont(font);
        for (int row = 0; row < 12; row++) {
            g.setColour(getHue(index + row));
            g.fillEllipse(6.0f, static_cast<float>(row) * 18.0f + 5.0f, 10.0f, 10.0f);
            g.drawText("Row " + String(row) + " of panel " + String(index), 24, row * 18, getWidth() - 24, 18, Justification::centredLeft);
        }
    }

    int const index;
    Font const font { FontOptions(13.0f) };
};

struct CachedPanels final : Component {
    CachedPanels()
    {
        setSize(Benchmarks::width, Benchmarks::height);
        for (int i = 0; i < 28; i++) {
            auto* panel = panels.add(new CachedPanel(i));
            panel->setBounds(i % 7 * 200 + 2, i / 7 * 225 + 2, 196, 221);
            addAndMakeVisible(panel);
        }
    }

    ~CachedPanels() override
    {
        panels.clear();
    }

    OwnedArray<CachedPanel> panels;
};

void addRegressionBenchmarks(Benchmarks& b)
{
    b.add("regression/empty", Benchmarks::Essential, "What a frame costs when there's almost nothing to draw", [] {
        return [](auto& g, int const frame) { fillBackground(g, getHue(frame)); };
    });

    b.add("regression/depth-clear", Benchmarks::Full, "An opaque rectangle moves between frames that need a depth buffer", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            if (frame % 2 != 0) {
                g.setColour(Colours::red.withAlpha(0.6f));
                g.fillRect(Rectangle<int>(20, 20, 400, 200));
            }
            g.setColour(Colours::blue);
            g.fillRect(Rectangle<int>(frame % 4 < 2 ? 40 : 240, 40, 100, 100));
        };
    });

    // Redrawing a part of the window

    b.add("regression/partial-repaint", Benchmarks::Essential, "One small area changes in front of a lot of shapes", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            drawCircles(g, frame);
        };
    }, { { 400, 300, 60, 40 } });

    b.add("regression/partial-repaint-corners", Benchmarks::Full, "Two small areas in opposite corners, the space in between has to stay as it is", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            drawCircles(g, frame);
        };
    }, { { 10, 10, 60, 40 }, { 1330, 850, 60, 40 } });

    // Caches

    b.add("regression/moving-paths", Benchmarks::Essential, "Path cache: 1500 icons that only move and rotate", [] {
        return [icons = createIcons()](auto& g, int const frame) {
            fillBackground(g);
            forGrid(1500, 28.0f, 30.0f, [&](int const i, Rectangle<float> const cell) {
                g.setColour(getHue(i));
                g.fillPath(icons[static_cast<size_t>(i) % icons.size()], AffineTransform::rotation(static_cast<float>(frame + i) * 0.02f).translated(cell.getCentre()));
            });
        };
    });

    b.add("regression/still-icons", Benchmarks::Essential, "Tile cache: 1500 small icons that stay in place, only their colours change", [] {
        return [icons = createIcons()](auto& g, int const frame) {
            fillBackground(g);
            forGrid(1500, 28.0f, 30.0f, [&](int const i, Rectangle<float> const cell) {
                g.setColour(getHue(i + frame));
                g.fillPath(icons[static_cast<size_t>(i) % icons.size()], AffineTransform::translation(cell.getCentre()));
            });
        };
    });

    b.add("regression/moving-strokes", Benchmarks::Full, "Path cache: 1500 curves that only move", [] {
        std::vector<Path> curves(16);
        for (size_t i = 0; i < curves.size(); i++) {
            curves[i].startNewSubPath(0.0f, 0.0f);
            curves[i].cubicTo(20.0f + static_cast<float>(i), 0.0f, 5.0f, 26.0f, 25.0f, 26.0f);
        }
        return [curves](auto& g, int const frame) {
            fillBackground(g);
            forGrid(1500, 28.0f, 30.0f, [&](int const i, Rectangle<float> const cell) {
                g.setColour(getHue(i));
                g.strokePath(curves[static_cast<size_t>(i) % curves.size()], PathStrokeType(2.0f), AffineTransform::translation(cell.getPosition().translated(static_cast<float>(frame % 10), 0.0f)));
            });
        };
    });

    b.add("regression/zooming-paths", Benchmarks::Full, "Path cache: icons that zoom from 1x to 4x and back", [] {
        return [icons = createIcons()](auto& g, int const frame) {
            fillBackground(g);
            auto const scale = std::exp2(1.0f + std::sin(static_cast<float>(frame) * 0.1f));
            forGrid(300, 70.0f, 60.0f, [&](int const i, Rectangle<float> const cell) {
                g.setColour(getHue(i));
                g.fillPath(icons[static_cast<size_t>(i) % icons.size()], AffineTransform::scale(scale * 0.5f).translated(cell.getCentre()));
            });
        };
    });

    b.add("regression/moving-text", Benchmarks::Essential, "Text cache: 1000 labels that only move", [] {
        return [font = Font(FontOptions(13.0f))](auto& g, int const frame) {
            fillBackground(g);
            g.setColour(Colours::white);
            g.setFont(font);
            forGrid(1000, 70.0f, 18.0f, [&](int const i, Rectangle<float> const cell) { g.drawText("Label " + String(i), cell.translated(0.0f, static_cast<float>(frame % 18)), Justification::centredLeft); });
        };
    });

    b.add("regression/same-images", Benchmarks::Full, "Texture cache: 300 images that never change", [] {
        std::vector<Image> images;
        for (int i = 0; i < 300; i++) {
            images.emplace_back(Image::ARGB, 128, 128, true, SoftwareImageType());
            images.back().clear(images.back().getBounds(), getHue(i));
        }
        return [images](auto& g, int) {
            fillBackground(g);
            forGrid(300, 70.0f, 60.0f, [&](int const i, Rectangle<float> const cell) { g.drawImage(images[static_cast<size_t>(i)], cell.reduced(4.0f)); });
        };
    });

    b.add("regression/cached-components", Benchmarks::Essential, "VZComponentPainter: 28 panels that don't repaint", [] {
        return [panels = std::make_shared<CachedPanels>()](auto& g, int) {
            fillBackground(g);
            g.drawComponent(*panels);
        };
    });

    // Things that shouldn't need a texture

    b.add("regression/simple-layers", Benchmarks::Essential, "400 layers with shapes that don't overlap, or without transparency", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(400, 56.0f, 50.0f, [&](int const i, Rectangle<float> const cell) {
                withState(g, [&] {
                    g.reduceClipRegion(cell.toNearestInt());
                    g.beginTransparencyLayer(i % 2 == 0 ? 0.5f : 1.0f);
                    g.setColour(getHue(i + frame));
                    g.fillRect(cell.withWidth(24.0f));
                    g.fillEllipse(cell.withTrimmedLeft(28.0f));
                    g.endTransparencyLayer();
                });
            });
        };
    });

    b.add("regression/simple-strokes", Benchmarks::Full, "800 transparent lines that don't cross themselves, and opaque ones that do", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(800, 46.0f, 33.0f, [&](int const i, Rectangle<float> const cell) {
                Path path;
                path.startNewSubPath(0.0f, 5.0f);
                if (i % 2 == 0)
                    path.cubicTo(20.0f, 5.0f, 20.0f, 28.0f, 40.0f, 28.0f);
                else
                    path.cubicTo(60.0f, 40.0f, -20.0f, 40.0f, 40.0f, 5.0f);
                g.setColour(getHue(i + frame, i % 2 == 0 ? 0.5f : 1.0f));
                g.strokePath(path, PathStrokeType(3.0f), AffineTransform::translation(cell.getPosition()));
            });
        };
    });

    b.add("regression/large-crossing-strokes", Benchmarks::Full, "10 large transparent lines that cross themselves, their outline is filled", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            for (int i = 0; i < 10; i++) {
                Path path;
                for (int step = 0; step <= 400; step++) {
                    auto const angle = static_cast<float>(step) * MathConstants<float>::twoPi / 400.0f;
                    Point<float> const point(700.0f + 650.0f * std::sin(2.0f * angle + 1.0f + static_cast<float>(i + frame) * 0.1f), 450.0f + 400.0f * std::sin(4.0f * angle));
                    if (step == 0)
                        path.startNewSubPath(point);
                    else
                        path.lineTo(point);
                }
                g.setColour(getHue(i, 0.4f));
                g.strokePath(path, PathStrokeType(2.0f));
            }
        };
    });

    b.add("regression/round-clips", Benchmarks::Essential, "400 round clip regions inside of each other", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(400, 56.0f, 50.0f, [&](int const i, Rectangle<float> const cell) {
                withState(g, [&] {
                    g.reduceClipRegion(cell.reduced(2.0f), 10.0f);
                    g.setColour(getHue(i + frame));
                    g.fillRect(cell);
                    g.reduceClipRegion(cell.reduced(6.0f), 6.0f);
                    g.setColour(getHue(i + frame + 5));
                    g.fillEllipse(cell.expanded(4.0f).translated(12.0f, 12.0f));
                });
            });
        };
    });

    b.add("regression/rectangle-clips", Benchmarks::Full, "150 clip regions that leave out a few rectangles", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(150, 93.0f, 90.0f, [&](int const i, Rectangle<float> const cell) {
                withState(g, [&] {
                    auto const area = cell.toNearestInt();
                    g.reduceClipRegion(area.reduced(3));
                    g.excludeClipRegion(area.withSizeKeepingCentre(20, 20));
                    g.excludeClipRegion(area.withSizeKeepingCentre(200, 6));
                    g.setColour(getHue(i + frame));
                    g.fillEllipse(cell);
                });
            });
        };
    });

    // Leaving out work

    b.add("regression/hidden-shapes", Benchmarks::Essential, "1500 circles behind opaque panels that hide all of them", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            drawCircles(g, frame);
            forGrid(4, 700.0f, 450.0f, [&](int const i, Rectangle<float> const cell) {
                g.setColour(getHue(i));
                g.fillRect(cell);
            });
        };
    });

    b.add("regression/outside-window", Benchmarks::Full, "A canvas with 10 times more shapes than you can see", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            for (int page = 0; page < 10; page++)
                withState(g, [&] {
                    g.addTransform(AffineTransform::translation(static_cast<float>(page) * 1400.0f, 0.0f));
                    drawCircles(g, frame);
                });
        };
    });

    b.add("regression/large-opaque-paths", Benchmarks::Full, "20 large opaque paths, their inside doesn't need blending", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            for (int i = 0; i < 20; i++) {
                Path path;
                path.addEllipse(Rectangle<float>(1500.0f, 1000.0f).reduced(static_cast<float>(i) * 15.0f).translated(-50.0f + static_cast<float>(frame % 10), -50.0f));
                g.setColour(getHue(i));
                g.fillPath(path);
            }
        };
    });

    // Slower ways to draw something that should only be used if there's no other option

    b.add("regression/uneven-scale", Benchmarks::Full, "600 lines with a different scale per axis, those get turned into a fill", [] {
        return [](auto& g, int const frame) {
            fillBackground(g);
            forGrid(600, 46.0f, 45.0f, [&](int const i, Rectangle<float> const cell) {
                withState(g, [&] {
                    g.addTransform(AffineTransform::scale(1.0f, 1.0f + 0.01f * static_cast<float>(frame % 50)).translated(cell.getPosition()));
                    g.setColour(getHue(i));
                    g.drawEllipse(Rectangle<float>(4.0f, 4.0f, 36.0f, 24.0f), 3.0f);
                });
            });
        };
    });

    b.addVezelOnly("regression/shaders", Benchmarks::Full, "600 cables with a custom shader", [] {
        std::vector<std::shared_ptr<Path const>> cables;
        forGrid(600, 46.0f, 45.0f, [&](int, Rectangle<float> const cell) {
            Path cable;
            cable.startNewSubPath(cell.getTopLeft());
            cable.cubicTo(cell.getTopRight(), cell.getBottomLeft(), cell.getBottomRight());
            cables.push_back(std::make_shared<Path const>(cable));
        });
        return [cables](VZGraphics& g, int const frame) {
            fillBackground(g);
            for (size_t i = 0; i < cables.size(); i++)
                g.strokeWithShader(cableShader, cables[i], 5.0f, { .colours = { getHue(static_cast<int>(i) + frame) } });
        };
    });
}

// Renderers

// All of these are in milliseconds. The first three are how long each step takes, one after the other
// What was a lot slower on one GPU or driver than on the others that we tried
void addPlatformBenchmarks(Benchmarks& b)
{
    for (int const count : { 4000, 16000 }) {
        b.add("platform/objects-" + String(count), Benchmarks::Full, "Vertices: " + String(count) + " objects with an outline and four round ports. Slower on Intel", [count] {
            return [count](auto& g, int const frame) {
                fillBackground(g);
                auto const height = std::sqrt(1400.0f * 900.0f / static_cast<float>(count) / 2.5f);
                forGrid(count, height * 2.5f, height, [&](int const i, Rectangle<float> const cell) {
                    auto const area = cell.reduced(height * 0.15f);
                    g.fillRoundedRectangle(area, height * 0.1f, Colour(0xff2c2c2c), getHue(i + frame));
                    g.setColour(Colour(0xff42a2c8));
                    for (float const y : { area.getY(), area.getBottom() })
                        for (float const x : { 0.2f, 0.4f })
                            g.fillEllipse(Rectangle<float>(height * 0.2f, height * 0.2f).withCentre({ area.getX() + area.getWidth() * x, y }));
                });
            };
        });
    }

    b.add("platform/object-paths", Benchmarks::Full, "Path cache: 2000 objects made of two paths, with another colour for their top. Slower on NVIDIA", [] {
        Path body, top;
        body.addRoundedRectangle(0.0f, 0.0f, 32.0f, 18.0f, 4.0f);
        top.addRoundedRectangle(0.0f, 0.0f, 32.0f, 5.0f, 4.0f, 4.0f, true, true, false, false);
        return [body, top](auto& g, int const frame) {
            fillBackground(g);
            forGrid(2000, 35.0f, 21.0f, [&](int const i, Rectangle<float> const cell) {
                auto const transform = AffineTransform::translation(cell.getPosition());
                g.setColour(Colour(0xff3c3c3c));
                g.fillPath(body, transform);
                g.setColour(getHue(i + frame));
                g.fillPath(top, transform);
            });
        };
    });

    b.add("platform/cables", Benchmarks::Full, "GPU: 2500 long cables that cross each other. Slower on the Raspberry Pi and Intel", [] {
        Random random(1);
        std::vector<Path> cables(2500);
        for (auto& cable : cables) {
            Point const start { random.nextFloat() * 1400.0f, random.nextFloat() * 600.0f }, end { random.nextFloat() * 1400.0f, start.y + 300.0f * random.nextFloat() };
            cable.startNewSubPath(start);
            cable.cubicTo(start.translated(0.0f, 100.0f), end.translated(0.0f, -100.0f), end);
        }
        return [cables](auto& g, int const frame) {
            fillBackground(g);
            for (size_t i = 0; i < cables.size(); i++) {
                g.setColour(getHue(static_cast<int>(i) + frame));
                g.strokePath(cables[i], PathStrokeType(2.0f));
            }
        };
    });

    // Vezel can only keep the pixels of a shape if it moves by whole pixels
    for (bool const isWhole : { true, false }) {
        auto const name = isWhole ? String("whole") : String("fraction");
        auto const about = isWhole ? String(" that move by whole pixels") : String(" that move by a part of a pixel. Slower on the Raspberry Pi");
        auto const getOffset = [isWhole](int const frame) {
            auto const offset = static_cast<float>(frame % 100) * 1.2347f; // its decimals hardly ever repeat
            return isWhole ? std::round(offset) : offset;
        };

        b.add("platform/pan-graphs-" + name, Benchmarks::Full, "Tile cache: 16 graphs with the outline of 2048 points" + about, [getOffset] {
            std::vector<Path> graphs(16);
            for (size_t i = 0; i < graphs.size(); i++) {
                Path line;
                for (int x = 0; x < 2048; x++) {
                    Point const point(static_cast<float>(x) * 0.065f, 50.0f + 40.0f * std::sin(static_cast<float>(x) * 0.01f * static_cast<float>(i + 1)));
                    x == 0 ? line.startNewSubPath(point) : line.lineTo(point);
                }
                PathStrokeType(1.0f).createStrokedPath(graphs[i], line);
            }
            return [graphs, getOffset](auto& g, int const frame) {
                fillBackground(g);
                forGrid(16, 350.0f, 225.0f, [&](int const i, Rectangle<float> const cell) {
                    g.setColour(getHue(i));
                    g.fillPath(graphs[static_cast<size_t>(i)], AffineTransform::translation(cell.getPosition().translated(getOffset(frame), 0.0f)));
                });
            };
        });

        b.add("platform/pan-labels-" + name, Benchmarks::Full, "Tile cache: 40 large labels" + about, [getOffset] {
            return [getOffset, font = Font(FontOptions(64.0f))](auto& g, int const frame) {
                fillBackground(g);
                g.setFont(font);
                withState(g, [&] {
                    g.addTransform(AffineTransform::translation(getOffset(frame), 0.0f));
                    forGrid(40, 280.0f, 112.0f, [&](int const i, Rectangle<float> const cell) {
                        g.setColour(getHue(i));
                        g.drawText("Label " + String(i), cell, Justification::centredLeft, false);
                    });
                });
            };
        });
    }
}

struct FrameTimes {
    double message = 0.0; // recording, or all of the drawing if JUCE does it
    double render = 0.0; // on the render threads
    double gpu = 0.0;
    double cpu = 0.0; // of all threads together, without waiting for the GPU

    double getTotal() const
    {
        return message + render + gpu;
    }
};

// Draws to memory, so there is no window and no vsync. Every frame is finished before the next one starts
class Renderer {
public:
    virtual ~Renderer() = default;
    virtual bool canDraw(Scene const& scene) const = 0;

    // The areas are in logical pixels. The first frame of a scene has to draw everything
    virtual FrameTimes draw(Scene const& scene, int frame, std::vector<Rectangle<int>> const& damage) = 0;
    virtual Image capture() = 0;
    virtual String getErrors() { return {}; }
};

// Draws with anything that has a LowLevelGraphicsContext. To compare with your own, see README.md
class JUCERenderer : public Renderer {
public:
    explicit JUCERenderer(float const pixelScale)
        : scale(pixelScale)
    {
    }

    bool canDraw(Scene const& scene) const override
    {
        return scene.juce != nullptr;
    }

    FrameTimes draw(Scene const& scene, int frame, std::vector<Rectangle<int>> const& damage) override;

protected:
    // Makes a context for one frame, in physical pixels. It gets deleted before finish()
    virtual std::unique_ptr<LowLevelGraphicsContext> createContext() = 0;

    // Waits until the frame is done, if something else than this thread draws it. That counts as GPU time
    virtual void finish() { }

    virtual void drawScene(Scene const& scene, JUCECanvas& g, int const frame)
    {
        scene.juce(g, frame);
    }

    float const scale;
};

struct RendererType {
    String name, about;
    bool isDefault;
    std::function<std::unique_ptr<Renderer>(float scale)> create; // returns nothing if it doesn't work here
};

double getMilliseconds()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Vezel's GPU backends, without their windows
struct OffscreenBackend {
    std::shared_ptr<void> context; // has to outlive the backend
    std::unique_ptr<VZBackend> backend;
    std::function<void()> activate; // has to happen before using it
    std::function<void()> finish; // waits for the GPU
    std::function<Image(int width, int height)> capture;
    std::function<String()> getErrors {}; // since the last time
};

bool isPaced = false; // a normal app leaves the GPU alone between frames, and so does --fps

#if VEZEL_GL
// JUCE only makes a context for a window. It's as small as possible, because everything goes to a framebuffer
class GLWindow final : public Component
    , private OpenGLRenderer {
public:
    GLWindow()
    {
        context.setRenderer(this);
        context.setComponentPaintingEnabled(false);
#    if !JUCE_OPENGL_ES && JUCE_MAJOR_VERSION >= 9
        context.setPreferredProfile(OpenGLProfile::core);
        context.setPreferredVersion(OpenGLVersion(3, 2));
#    elif !JUCE_OPENGL_ES
        context.setOpenGLVersionRequired(OpenGLContext::openGL3_2);
#    endif
        setBounds(0, 0, 16, 16);
        addToDesktop(ComponentPeer::windowIsTemporary | ComponentPeer::windowIgnoresMouseClicks | ComponentPeer::windowIgnoresKeyPresses);
        setVisible(true);
        context.attachTo(*this);
        isReady = created.wait(5000);
        activate();
    }

    ~GLWindow() override
    {
        OpenGLContext::deactivateCurrentContext();
        context.detach();
    }

    // JUCE made it on its own thread, but we draw on this one
    bool activate()
    {
        for (int i = 0; isReady && i < 100; i++) {
            if (context.makeActive())
                return true;
            Thread::sleep(10);
        }
        return false;
    }

private:
    void newOpenGLContextCreated() override
    {
        created.signal();
    }

    void renderOpenGL() override { }
    void openGLContextClosing() override { }

    WaitableEvent created;
    bool isReady = false;
    OpenGLContext context;
};

OffscreenBackend createGLBackend(bool const canUseBufferTexture = true)
{
    auto const window = std::make_shared<GLWindow>();
    if (!window->activate())
        return {};

    auto backend = std::make_unique<GLBackend>(canUseBufferTexture);
    if (!backend->isValid())
        return {};

    return {
        window,
        std::move(backend),
        [window = window.get()] { window->activate(); },
        [] { glFinish(); },
        [](int const width, int const height) {
            // The framebuffer is still bound after a frame
            std::vector<uint32_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height));
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            Image image(Image::ARGB, width, height, false, SoftwareImageType());
            Image::BitmapData data(image, Image::BitmapData::writeOnly);
            for (int y = 0; y < height; y++)
                for (int x = 0; x < width; x++) {
                    auto const* p = reinterpret_cast<uint8_t const*>(&pixels[static_cast<size_t>(height - 1 - y) * static_cast<size_t>(width) + static_cast<size_t>(x)]);
                    data.setPixelColour(x, y, Colour(p[0], p[1], p[2], p[3]));
                }
            return image;
        },
        [] {
            StringArray errors;
            for (auto error = glGetError(); error != GL_NO_ERROR && errors.size() < 10; error = glGetError())
                errors.addIfNotAlreadyThere("0x" + String::toHexString(static_cast<int>(error)));
            return errors.joinIntoString(" ");
        }
    };
}
#endif

#if JUCE_MAC
String gpuName; // a part of it, or the default one if it's empty

id<MTLDevice> getMetalDevice()
{
    static id<MTLDevice> const device = [] {
        id<MTLDevice> result = MTLCreateSystemDefaultDevice();
        auto* const all = MTLCopyAllDevices();
        for (id<MTLDevice> other in all)
            if (gpuName.isNotEmpty() && String::fromUTF8(other.name.UTF8String).containsIgnoreCase(gpuName))
                result = [other retain];
        [all release];
        return result;
    }();
    return device;
}

void withAutoreleasePool(std::function<void()> const& function)
{
    @autoreleasepool {
        function();
    }
}

// The GPU lowers its clock if there's little to do, and then the same frame takes up to 3 times longer. This is enough work to keep it
// at full speed. It's done before the frame starts, so it isn't measured
void keepGPUBusy()
{
    static auto const device = getMetalDevice();
    static id<MTLCommandQueue> const queue = [device newCommandQueue];
    static id<MTLBuffer> const buffer = [device newBufferWithLength:4 * 65536 options:MTLResourceStorageModePrivate];
    static id<MTLComputePipelineState> const pipeline = [] {
        auto* const source = @"kernel void work(device float* values [[buffer(0)]], uint i [[thread_position_in_grid]])"
                              "{ float x = i; for (int n = 0; n < 4000; n++) x = metal::sin(x) + 1.0; values[i] = x; }";
        id<MTLLibrary> const library = [[device newLibraryWithSource:source options:nil error:nil] autorelease];
        return [device newComputePipelineStateWithFunction:[[library newFunctionWithName:@"work"] autorelease] error:nil];
    }();
    if (!pipeline)
        return;

    @autoreleasepool {
        auto* const commands = [queue commandBuffer];
        auto* const encoder = [commands computeCommandEncoder];
        [encoder setComputePipelineState:pipeline];
        [encoder setBuffer:buffer offset:0 atIndex:0];
        [encoder dispatchThreads:MTLSizeMake(65536, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [encoder endEncoding];
        [commands commit];
        while (commands.status < MTLCommandBufferStatusCompleted) { }
    }
}
#else
void withAutoreleasePool(std::function<void()> const& function)
{
    function();
}

void keepGPUBusy() { }
#endif
}

#if VEZEL_METAL
// present() copies the frame to a texture that isn't on any screen, so that we can read it
@interface CaptureLayer : CAMetalLayer
@property(nonatomic, retain) id<CAMetalDrawable> lastDrawable;
@end

@implementation CaptureLayer
- (void)dealloc
{
    [_lastDrawable release];
    [super dealloc];
}

- (id<CAMetalDrawable>)nextDrawable
{
    self.lastDrawable = [super nextDrawable];
    return self.lastDrawable;
}
@end

namespace {
Image readTexture(id<MTLTexture> const texture)
{
    auto const width = texture.width, height = texture.height, bytesPerRow = width * 4;
    auto* const buffer = [[texture.device newBufferWithLength:bytesPerRow * height options:MTLResourceStorageModeShared] autorelease];
    auto* const queue = [[texture.device newCommandQueue] autorelease];
    auto* const commands = [queue commandBuffer];
    auto* const encoder = [commands blitCommandEncoder];
    [encoder copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(width, height, 1)
                    toBuffer:buffer destinationOffset:0 destinationBytesPerRow:bytesPerRow destinationBytesPerImage:bytesPerRow * height];
    [encoder endEncoding];
    [commands commit];
    [commands waitUntilCompleted];

    Image image(Image::ARGB, static_cast<int>(width), static_cast<int>(height), false, SoftwareImageType());
    Image::BitmapData const pixels(image, Image::BitmapData::writeOnly);
    for (size_t y = 0; y < height; y++)
        std::memcpy(pixels.getLinePointer(static_cast<int>(y)), static_cast<std::byte const*>(buffer.contents) + y * bytesPerRow, bytesPerRow);
    return image;
}

OffscreenBackend createMetalBackend()
{
    @autoreleasepool {
        auto const device = getMetalDevice();
        if (!device)
            return {};

        auto* const layer = [CaptureLayer new];
        layer.device = device;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = NO;
        std::shared_ptr<void> const owner(layer, [](void* object) { [static_cast<CaptureLayer*>(object) release]; });

        auto backend = std::make_unique<MetalBackend>(layer);
        if (!backend->isValid())
            return {};

        auto* const target = backend.get();
        return {
            owner,
            std::move(backend),
            [] { },
            [] { }, // the timer has a result when the frame is done
            [target, layer](int const width, int const height) {
                @autoreleasepool {
                    target->present(width, height, 0.0f, {});
                    return layer.lastDrawable ? readTexture(layer.lastDrawable.texture) : Image();
                }
            }
        };
    }
}
}
#endif

namespace {
Rectangle<int> const bounds(Benchmarks::width, Benchmarks::height);

double getCpuTime()
{
#if JUCE_WINDOWS
    // Only changes every few milliseconds, so this needs a lot of frames
    FILETIME created, exited, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    auto const get = [](FILETIME const& time) { return static_cast<double>((static_cast<uint64>(time.dwHighDateTime) << 32) | time.dwLowDateTime) / 1.0e4; };
    return get(kernel) + get(user);
#else
    timespec time {};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &time);
    return static_cast<double>(time.tv_sec) * 1.0e3 + static_cast<double>(time.tv_nsec) / 1.0e6;
#endif
}

template<typename Function>
double measure(FrameTimes& times, Function const& function)
{
    auto const cpu = getCpuTime(), start = getMilliseconds();
    function();
    auto const time = getMilliseconds() - start;
    times.cpu += getCpuTime() - cpu;
    return time;
}

// Records a scene the way VZSurface does
class Recorder {
public:
    Recorder(std::shared_ptr<VZRenderer> const& renderer, bool const shouldCopyImages, bool const shouldUseJUCE, float const pixelScale)
        : context(renderer, shouldCopyImages)
        , usesJUCE(shouldUseJUCE)
        , scale(pixelScale)
    {
    }

    void record(Scene const& scene, int const frame, std::vector<Rectangle<int>> const& damage)
    {
        context.beginFrame(graphics, scale, damage);
        graphics.reduceClipRegion(bounds);
        if (usesJUCE) {
            VZLowLevelGraphicsContext juceContext(graphics);
            JUCECanvas g(juceContext);
            scene.juce(g, frame);
        } else {
            scene.vezel(graphics, frame);
        }
    }

    bool canDraw(Scene const& scene) const
    {
        return !usesJUCE || scene.juce;
    }

    std::vector<Rectangle<int>> getDeviceAreas(std::vector<Rectangle<int>> const& damage) const
    {
        std::vector<Rectangle<int>> areas;
        for (auto const& area : damage)
            areas.push_back((area.toFloat() * scale).getSmallestIntegerContainer());
        return areas;
    }

    VZGraphicsContext context;
    VZGraphics graphics { context };
    bool const usesJUCE;
    float const scale;
};

class GPURenderer final : public Renderer {
public:
    GPURenderer(OffscreenBackend target, bool const usesJUCE, float const scale)
        : offscreen(std::move(target))
        , renderer(std::make_shared<VZRenderer>(std::move(offscreen.backend)))
        , recorder(renderer, false, usesJUCE, scale)
    {
        renderer->getBackend().createFramebuffer(deviceBounds.getWidth(), deviceBounds.getHeight());
    }

    ~GPURenderer() override
    {
        offscreen.activate();
    }

    bool canDraw(Scene const& scene) const override
    {
        return recorder.canDraw(scene);
    }

    FrameTimes draw(Scene const& scene, int const frame, std::vector<Rectangle<int>> const& damage) override
    {
        FrameTimes times;
        withAutoreleasePool([&] {
            if (!isPaced)
                keepGPUBusy();
            offscreen.activate();
            auto& backend = renderer->getBackend();
            auto const areas = damage.empty() ? std::vector { bounds } : damage;
            times.message = measure(times, [&] { recorder.record(scene, frame, areas); });
            times.render = measure(times, [&] {
                renderer->runTasks();
                backend.beginTimer();
                renderer->beginFrame(static_cast<float>(bounds.getWidth()), static_cast<float>(bounds.getHeight()), recorder.scale, damage.empty(), recorder.getDeviceAreas(areas));
                renderer->draw(recorder.graphics);
                renderer->endFrame();
                backend.endTimer();
            });

            // Doesn't sleep, because then the CPU lowers its clock for the next frame
            auto const start = getMilliseconds();
            offscreen.finish();
            auto const waited = getMilliseconds() - start;
            auto gpu = backend.getTimerResult();
            while (!gpu && getMilliseconds() - start < waited + 100.0)
                gpu = backend.getTimerResult();
            times.gpu = gpu.value_or(waited);
        });
        return times;
    }

    Image capture() override
    {
        offscreen.activate();
        return offscreen.capture(deviceBounds.getWidth(), deviceBounds.getHeight());
    }

    String getErrors() override
    {
        return offscreen.getErrors ? offscreen.getErrors() : String();
    }

private:
    OffscreenBackend offscreen;
    std::shared_ptr<VZRenderer> renderer;
    Recorder recorder;
    Rectangle<int> const deviceBounds = (bounds.toFloat() * recorder.scale).toNearestInt();
};

class ThreadedRenderer final : public Renderer {
public:
    ThreadedRenderer(bool const usesJUCE, float const scale)
        : recorder(nullptr, true, usesJUCE, scale)
    {
    }

    bool canDraw(Scene const& scene) const override
    {
        return recorder.canDraw(scene);
    }

    FrameTimes draw(Scene const& scene, int const frame, std::vector<Rectangle<int>> const& damage) override
    {
        FrameTimes times;
        withAutoreleasePool([&] {
            auto const areas = damage.empty() ? std::vector { bounds } : damage;
            times.message = measure(times, [&] { recorder.record(scene, frame, areas); });
            measure(times, [&] {
                renderer.draw(recorder.graphics, recorder.scale, screen.getBounds(), recorder.getDeviceAreas(areas));
                while (renderer.isBusy()) {
                    std::this_thread::sleep_for(std::chrono::microseconds(100));
                    ((AsyncUpdater&)renderer).handleUpdateNowIfNeeded(); // there's no message loop, and only this cast can reach a private base class
                }
            });
            times.render = renderTime;

            // Copies the tiles to the window
            times.message += measure(times, [&] {
                Graphics g(screen);
                RectangleList<int> clip;
                for (auto const& area : recorder.getDeviceAreas(areas))
                    clip.add(area);
                g.reduceClipRegion(clip);
                renderer.paint(g);
            });
        });
        return times;
    }

    Image capture() override
    {
        return screen;
    }

private:
    Recorder recorder;
    Image screen { Image::ARGB, roundToInt(static_cast<float>(bounds.getWidth()) * recorder.scale), roundToInt(static_cast<float>(bounds.getHeight()) * recorder.scale), true };
    double renderTime = 0.0;
    VZThreadedRenderer renderer { [this](double const time) { renderTime = time; } };
};

class ImageRenderer final : public JUCERenderer {
public:
    ImageRenderer(ImageType const& type, bool const shouldUseVezel, float const pixelScale)
        : JUCERenderer(pixelScale)
        , image(Image::ARGB, roundToInt(static_cast<float>(bounds.getWidth()) * scale), roundToInt(static_cast<float>(bounds.getHeight()) * scale), true, type)
        , usesVezel(shouldUseVezel)
    {
    }

    bool canDraw(Scene const& scene) const override
    {
        return usesVezel || scene.juce;
    }

    std::unique_ptr<LowLevelGraphicsContext> createContext() override
    {
        return image.createLowLevelContext();
    }

    Image capture() override
    {
        return image;
    }

    void finish() override
    {
#if JUCE_WINDOWS
        // Direct2D has to finish everything before it can read a pixel
        if (image.getPixelData()->createType()->getTypeID() != SoftwareImageType().getTypeID())
            image.getPixelAt(0, 0);
#endif
    }

    // The same as what VZSurface does for these renderers
    void drawScene(Scene const& scene, JUCECanvas& g, int const frame) override
    {
        if (usesVezel)
            VZGraphics::draw(g.graphics, [&](VZGraphics& vz) { scene.vezel(vz, frame); });
        else
            JUCERenderer::drawScene(scene, g, frame);
    }

private:
    Image image;
    bool const usesVezel;
};

std::unique_ptr<Renderer> createGPURenderer(OffscreenBackend backend, bool const usesJUCE, float const scale)
{
    return backend.backend ? std::make_unique<GPURenderer>(std::move(backend), usesJUCE, scale) : nullptr;
}

std::vector<RendererType> createRendererTypes()
{
    std::vector<RendererType> types;
#if VEZEL_METAL
    types.push_back({ "metal", "Vezel with Metal", true, [](float s) { return createGPURenderer(createMetalBackend(), false, s); } });
    types.push_back({ "metal-juce", "Vezel with Metal, through juce::Graphics like a normal paint()", false, [](float s) { return createGPURenderer(createMetalBackend(), true, s); } });
#endif
#if VEZEL_GL
    types.push_back({ "gl", "Vezel with OpenGL", true, [](float s) { return createGPURenderer(createGLBackend(), false, s); } });
    types.push_back({ "gl-texture", "Vezel with OpenGL, for drivers without large buffer textures", false, [](float s) { return createGPURenderer(createGLBackend(false), false, s); } });
    types.push_back({ "gl-juce", "Vezel with OpenGL, through juce::Graphics like a normal paint()", false, [](float s) { return createGPURenderer(createGLBackend(), true, s); } });
#endif
    types.push_back({ "threaded", "Vezel with JUCE's software renderer on multiple threads", true, [](float s) { return std::make_unique<ThreadedRenderer>(false, s); } });
    types.push_back({ "threaded-juce", "The same, through juce::Graphics like a normal paint()", false, [](float s) { return std::make_unique<ThreadedRenderer>(true, s); } });

#if JUCE_MAC || JUCE_WINDOWS
#    if JUCE_MAC
    String const native = "coregraphics", nativeName = "Core Graphics";
#    else
    String const native = "direct2d", nativeName = "Direct2D";
#    endif
    types.push_back({ "juce-" + native, "JUCE with " + nativeName + ", without Vezel", true, [](float s) { return std::make_unique<ImageRenderer>(NativeImageType(), false, s); } });
    types.push_back({ "vezel-" + native, "Vezel with JUCE's " + nativeName + " renderer", false, [](float s) { return std::make_unique<ImageRenderer>(NativeImageType(), true, s); } });
#endif
    types.push_back({ "juce-software", "JUCE's software renderer, without Vezel", true, [](float s) { return std::make_unique<ImageRenderer>(SoftwareImageType(), false, s); } });
    types.push_back({ "vezel-software", "Vezel with JUCE's software renderer", false, [](float s) { return std::make_unique<ImageRenderer>(SoftwareImageType(), true, s); } });
    return types;
}

FrameTimes JUCERenderer::draw(Scene const& scene, int const frame, std::vector<Rectangle<int>> const& damage)
{
    FrameTimes times;
    withAutoreleasePool([&] {
        times.message = measure(times, [&] {
            auto const context = createContext();
            JUCECanvas g(*context);
            g.addTransform(AffineTransform::scale(scale));
            if (!damage.empty()) {
                RectangleList<int> clip;
                for (auto const& area : damage)
                    clip.add(area);
                g.reduceClipRegion(clip);
            }
            drawScene(scene, g, frame);
        });
        auto const start = getMilliseconds();
        finish();
        times.gpu = getMilliseconds() - start;
    });
    return times;
}

std::vector<RendererType>& getRendererTypes()
{
    static auto types = createRendererTypes();
    return types;
}

// Make a global one of these to add your own
struct RegisterRenderer {
    explicit RegisterRenderer(RendererType type)
    {
        getRendererTypes().push_back(std::move(type));
    }
};
}

#ifdef VEZEL_BENCHMARK_RENDERER
#    include VEZEL_BENCHMARK_RENDERER
#endif

namespace {
// Counts what the GPU has to do, without a GPU. The results are always the same, so these find regressions that are too small or too
// rare to measure

int getLayerPixels(std::function<void(VZGraphics&)> const& draw)
{
    return getBackend(drawFrame(draw)).layerPixels;
}

void checkTextureCache()
{
    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto const& backend = getBackend(renderer);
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
    expect(backend.updated == 1 && backend.created == count, "A changed image wasn't updated, or got a new texture");

    context.beginFrame(g, 1.0f);
    renderer->runTasks();
    expect(backend.deleted == count - 1, "Unused textures weren't released");
}

// If the window isn't visible, there can be a lot of new images before the next frame
void checkWaitingUploads()
{
    for (int const size : { 4, 300 }) { // large images get uploaded later
        auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
        auto const& backend = getBackend(renderer);
        VZGraphicsContext context(renderer);
        VZGraphics g(context);

        Image image(Image::ARGB, size, size, true, SoftwareImageType());
        Image const unusedImage(Image::ARGB, 4, 4, true, SoftwareImageType());
        for (int i = 0; i < 100; i++) {
            image.clear(image.getBounds(), Colour(0xff000000 + static_cast<uint32>(i)));
            context.beginFrame(g, 1.0f);
            g.drawImageTransformed(image, {});
            VZTexture const unused(renderer, unusedImage, 0, false);
        }
        expect(unusedImage.getReferenceCount() == 1, "Deleted textures still hold on to their pixels");
        renderer->runTasks();
        expect(backend.created == 1 && backend.updated == 0, "Images that were replaced or deleted before a frame still get uploaded");
        expect(backend.firstPixel.getBlue() == 99, "The newest version of an image wasn't uploaded");

        image.clear(image.getBounds(), Colours::white);
        context.beginFrame(g, 1.0f);
        g.drawImageTransformed(image, {});
        renderer->runTasks();
        expect(backend.updated == 1 && backend.firstPixel.getBlue() == 255, "An image that changed after waiting wasn't updated");
    }
}

void checkGlyphLimit()
{
    TestBackend backend;
    VZGlyphAtlas atlas(backend);
    Font const font = FontOptions(14.0f);
    auto const glyph = font.getTypefacePtr()->getNominalGlyphForCodepoint('W').value_or(1);
    for (uint32_t fontId = 0; !atlas.clearIfFull(); fontId++)
        atlas.getIndex(font, fontId, glyph);
    expect(backend.created == 32 && backend.deleted == 32 && atlas.getGeneration() == 1, "The glyph atlas has another limit, or didn't delete all of its images");
    expect(atlas[atlas.getIndex(font, 0, glyph)].image != 0 && backend.created == 33, "A glyph wasn't added again");
}

void checkPathCache()
{
    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    renderer->getBackend().createFramebuffer(400, 400);
    auto const& backend = getBackend(renderer);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    Path shape;
    shape.addStar({ 0.0f, 0.0f }, 5, 20.0f, 40.0f);
    auto const getNumUploaded = [&](AffineTransform const& transform, bool const hasStroke) {
        context.beginFrame(g, 1.0f);
        g.addTransform(transform);
        g.fillPath(shape);
        if (hasStroke)
            g.strokePath(shape, PathStrokeType(3.0f));
        renderer->runTasks();
        renderer->beginFrame(400.0f, 400.0f, 1.0f, true, { { 400, 400 } });
        renderer->draw(g);
        renderer->endFrame();
        return backend.numUploaded;
    };

    // Moving, rotating and zooming a bit only changes the transform. What's left is which shapes to draw
    int numTimes = 0;
    for (int i = 0; i < 100; ++i) {
        auto const amount = static_cast<float>(i) * 0.01f;
        auto const numUploaded = getNumUploaded(AffineTransform::scale(1.1f + amount * 0.85f).rotated(amount * 10.0f).translated(200.0f + amount * 100.0f, 200.0f), true);
        expect(i == 0 || i > 33 || numUploaded < 20, "A path that only moves gets uploaded again");
        numTimes += numUploaded < 20 ? 0 : 1;
    }
    expect(numTimes == 2, "A path isn't uploaded twice while it gets almost two times as large");
    for (int i = 0; i < 10; ++i) {
        auto const numUploaded = getNumUploaded(AffineTransform::rotation(0.5f).scaled(2.0f, 1.0f).translated(200.0f + static_cast<float>(i), 200.0f), false);
        expect(i == 0 || numUploaded < 20, "A skewed path that only moves gets uploaded again");
    }
}

void checkTextCache()
{
    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    renderer->getBackend().createFramebuffer(200, 100);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    auto const getNumUploaded = [&](Rectangle<float> const area) {
        context.beginFrame(g, 1.0f);
        g.setFont(FontOptions(14.0f));
        g.drawText("Some text", area, Justification::centred);
        renderer->runTasks();
        renderer->beginFrame(200, 100, 1.0f, true, { { 0, 0, 200, 100 } });
        renderer->draw(g);
        renderer->endFrame();
        return getBackend(renderer).numUploaded;
    };
    auto const first = getNumUploaded({ 0, 0, 100, 20 });
    expect(getNumUploaded({ 30, 40, 100, 20 }) < first, "Text was laid out again after it moved");
}

void checkLines()
{
    auto const usesTexture = [](Colour const colour, bool const crossesItself) {
        return getBackend(drawFrame([&](VZGraphics& g) {
            Path path;
            path.startNewSubPath(10.0f, 10.0f);
            path.cubicTo(30.0f, 20.0f, 60.0f, 30.0f, 90.0f, 40.0f);
            if (crossesItself)
                path.cubicTo(60.0f, 30.0f, 30.0f, 20.0f, 10.0f, 10.0f);
            g.setColour(colour);
            g.strokePath(path, PathStrokeType(4.0f));
        })).combinedLines > 0;
    };
    expect(!usesTexture(Colours::white.withAlpha(0.5f), false), "A line that doesn't cross itself uses a texture");
    expect(!usesTexture(Colours::white, true), "An opaque line uses a texture");

    auto const large = drawFrame([](VZGraphics& g) {
        Path path;
        path.startNewSubPath(10.0f, 10.0f);
        for (auto const& p : { Point(390.0f, 390.0f), Point(200.0f, 390.0f), Point(200.0f, 150.0f) })
            path.lineTo(p);
        g.setColour(Colours::white.withAlpha(0.5f));
        g.strokePath(path, PathStrokeType(4.0f));
    });
    expect(getBackend(large).layerPixels == 0 && getBackend(large).combinedLines == 0, "A large line that crosses itself uses a texture");

    // Most of a small circle, with corners that are closer together than the line is wide
    Path bend;
    bend.startNewSubPath(200.0f, 190.0f);
    for (float angle = 0.2f; angle < 4.6f; angle += 0.2f)
        bend.lineTo(200.0f + 10.0f * std::sin(angle), 200.0f - 10.0f * std::cos(angle));
    auto const tiny = drawFrame([&](VZGraphics& g) {
        g.addTransform(AffineTransform::scale(1.0e-12f));
        g.strokePath(bend, PathStrokeType(4.0f, PathStrokeType::curved));
    });
    expect(getBackend(tiny).drawn.size() < 100'000, "A line that is too small to see has a lot of parts");

    // This shouldn't take forever
    drawFrame([&](VZGraphics& g) {
        g.addTransform(AffineTransform::scale(1.0f, 1.25f));
        g.strokePath(bend, PathStrokeType(1.0e10f, PathStrokeType::curved, PathStrokeType::rounded));
    });
}

void checkFills()
{
    // Two points and one chunk per rectangle fit in an eighth of the first buffer
    auto const rectangles = drawFrame([](VZGraphics& g) {
        g.setColour(Colours::blue.withAlpha(0.5f));
        for (int i = 0; i < 2500; ++i)
            g.fillRect(Rectangle<int>(i % 50 * 8, i / 50 * 8, 7, 7));
    });
    expect(getBackend(rectangles).chunks.size() == 2500 && getBackend(rectangles).memory.size() == 65536, "Small rectangles grow the point buffer before they need to");

    VZPathEncoder encoder;
    Path circle;
    circle.addEllipse(0.0f, 0.0f, 200.0f, 200.0f);
    encoder.encode(circle, {});
    int numFound = 0;
    for (size_t i = 0; i < encoder.getCells().size(); i += 2) {
        auto const area = encoder.getCells()[i], cell = encoder.getCells()[i + 1];
        if (area.x <= 100.0f && area.y <= 100.0f && area.z > 100.0f && area.w > 100.0f) {
            ++numFound;
            expect(cell.y < 1.0f, "A pixel that is far away from the edges looks at curves");
        }
    }
    expect(numFound == 1, "The middle of a circle isn't in one cell");

    Path star;
    star.addStar({ 100.0f, 100.0f }, 5, 40.0f, 80.0f);
    encoder.encode(star, {});
    expect((static_cast<int>(encoder.getCells()[1].w) & static_cast<int>(VZCellFlags::OnlyLines)) != 0, "Straight lines have control points");

    // This shouldn't take forever
    Path huge;
    huge.addRectangle(-1.0e10f, 20.0f, 2.0e10f, 30.0f);
    huge.addRectangle(50.0f, -1.0e10f, 10.0f, 2.0e10f);
    encoder.encode(huge, {});
    expect(encoder.getCells().size() / 2 < 100, "A huge path has too many cells");

    for (auto const& transform : { AffineTransform(), AffineTransform(0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f) }) {
        auto const opaque = drawFrame([&](VZGraphics& g) {
            g.reduceClipRegion(Rectangle<float>(300.0f, 300.0f));
            g.addTransform(transform);
            g.setColour(Colours::white);
            g.fillPath(circle);
        });
        expect(getBackend(opaque).solidBatches == 1, "The inside of a large path is blended");
    }

    auto const mixed = drawFrame([](VZGraphics& g) {
        g.setColour(Colours::white);
        for (int i = 0; i < 1000; ++i)
            g.fillRect(Rectangle<float>(static_cast<float>(i % 40) * 5.0f, static_cast<float>(i / 40) * 5.0f, 4.0f, 4.0f));
        g.drawText("A lot of letters that are all in one shape", { 0, 200, 300, 20 }, Justification::centredLeft);
    });
    expect(getBackend(mixed).numVertices < 10'000, "Small shapes have as many vertices as the largest one");
}

void checkLayers()
{
    auto const drawLayer = [](float const opacity, float const distance) {
        return getLayerPixels([&](VZGraphics& g) {
            g.beginTransparencyLayer(opacity);
            g.fillRect(Rectangle<float>(10.0f, 10.0f, 20.0f, 20.0f));
            g.fillEllipse({ 10.0f + distance, 10.0f, 20.0f, 20.0f });
            g.endTransparencyLayer();
        });
    };
    expect(drawLayer(0.5f, 30.0f) == 0, "Shapes next to each other use a texture");
    expect(drawLayer(1.0f, 10.0f) == 0, "An opaque layer uses a texture");
}

void checkClips()
{
    auto const drawClipped = [](std::function<void(VZGraphics&)> const& clip) {
        return getLayerPixels([&](VZGraphics& g) {
            clip(g);
            g.fillAll();
        });
    };
    RectangleList<int> areas;
    areas.add({ 10, 10, 20, 50 });
    areas.add({ 40, 10, 20, 50 });
    expect(drawClipped([&](VZGraphics& g) { g.reduceClipRegion(areas); }) == 0, "Clipping to two rectangles uses a texture");
    expect(drawClipped([&](VZGraphics& g) {
        g.reduceClipRegion(areas);
        g.excludeClipRegion({ 0, 0, 100, 30 });
        g.excludeClipRegion({ 0, 40, 100, 5 });
    }) == 0, "Excluding rectangles uses a texture");

    auto const drawRound = [&](Rectangle<float> const& inside, float const cornerSize) {
        return drawClipped([&](VZGraphics& g) {
            g.reduceClipRegion(Rectangle<float>(10.0f, 10.0f, 100.0f, 80.0f), 20.0f);
            g.reduceClipRegion(inside, cornerSize);
        });
    };
    expect(drawRound({ 10.0f, 10.0f, 100.0f, 80.0f }, 20.0f) == 0 && drawRound({ 12.0f, 12.0f, 96.0f, 76.0f }, 18.0f) == 0, "A round clip inside of another one uses a texture");

    auto const inside = drawFrame([](VZGraphics& g) {
        Path path;
        path.addTriangle(20.0f, 20.0f, 100.0f, 20.0f, 20.0f, 80.0f);
        g.reduceClipRegion(Rectangle<float>(10.0f, 10.0f, 100.0f, 80.0f), 20.0f);
        g.fillPath(path);
    });
    expect(getBackend(inside).uniforms.scissorRadius < 0.0f, "A path that is inside of the clip region still looks at it");

    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    context.beginFrame(g, 1.0f, { { 32, 32 } });
    VZLowLevelGraphicsContext juceContext(g);
    Graphics(juceContext).reduceClipRegion(Image(Image::ARGB, 4, 4, true, SoftwareImageType()), AffineTransform::translation(50.0f, 50.0f));
    renderer->runTasks();
    expect(getBackend(renderer).created == 0, "An invisible mask was uploaded");
}

void checkShadows()
{
    VZGraphics::ShadowLayer const layers[] = { { .radius = 4.0f, .opacity = 0.5f, .offset = { 0.0f, 1.0f } }, { .radius = 9.0f, .opacity = 0.5f, .offset = { 2.0f, 3.0f }, .spread = 1.0f } };
    auto const shared = drawFrame([&](VZGraphics& g) {
        g.drawShadow({ 50.0f, 50.0f, 40.0f, 60.0f }, 10.0f, layers);
        g.drawShadow({ 150.0f, 50.0f, 200.0f, 100.0f }, 10.0f, layers);
    });
    expect(getBackend(shared).created == 1, "Shadows with the same corners don't share an image");

    VZShadowImages images;
    std::weak_ptr<void const> firstShadow;
    for (int i = 0; i < 400; ++i) {
        VZGraphics::ShadowLayer const changing[] = { { .radius = 1.5f, .opacity = 0.5f + static_cast<float>(i) * 0.001f } };
        auto const shadow = images.get(changing, 4.0f, {}, 2.0f, Colours::black, SoftwareImageType());
        if (i == 0)
            firstShadow = shadow;
    }
    expect(firstShadow.expired(), "Small shadows use too much memory");
}

void checkTiles()
{
    auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    auto& backend = static_cast<TestBackend&>(renderer->getBackend());
    backend.createFramebuffer(4000, 4000);
    VZGraphicsContext context(renderer);

    // Returns how many tiles it made in this many frames
    auto const draw = [&](int const numFrames, int const numShapes, float const size, std::function<AffineTransform(int)> const& getTransform, Colour const colour = Colours::white, int const numPoints = 8) {
        backend.newTiles = 0;
        for (int frame = 0; frame < numFrames; ++frame) {
            VZGraphics g(context);
            context.beginFrame(g, 1.0f);
            g.setColour(colour);
            for (int i = 0; i < numShapes; ++i) {
                Path star;
                star.addStar({ 50.0f, 50.0f }, numPoints, size * 0.5f, size, static_cast<float>(i));
                g.fillPath(star, getTransform(frame));
            }
            renderer->runTasks();
            renderer->beginFrame(4000.0f, 4000.0f, 1.0f, true, { { 4000, 4000 } });
            renderer->draw(g);
            renderer->endFrame();
        }
        return backend.newTiles;
    };

    expect(draw(20, 200, 10.0f, [](int const frame) { return AffineTransform::translation(static_cast<float>(frame) * 0.013f, 0.0f); }) == 0, "Shapes that never look the same get tiles");
    expect(draw(20, 200, 60.0f, [](int) { return AffineTransform(); }) == 0, "Large shapes get tiles");
    expect(draw(3, 200, 10.0f, [](int) { return AffineTransform::translation(0.5f, 0.0f); }) == 0, "Tiles don't wait until they are worth it");
    expect(draw(20, 200, 10.0f, [](int) { return AffineTransform::translation(0.5f, 0.0f); }) == 200, "Shapes that stay the same don't get one tile");
    expect(draw(20, 200, 10.0f, [](int const frame) { return AffineTransform::translation(static_cast<float>(frame) + 0.5f, 7.0f); }, Colours::red) == 0, "Tiles can't move by whole pixels or change their colour");
    expect(draw(20, 5, 60.0f, [](int) { return AffineTransform(); }, Colours::white, 300) == 5, "Large shapes don't get tiles if they are complicated");

    // The window can be a pixel narrower than its scale suggests. Moving by 2000 then moves by 1999.5 pixels
    backend.createFramebuffer(3999, 4000);
    expect(draw(20, 200, 10.0f, [](int) { return AffineTransform::translation(0.5f, 0.0f); }) == 200, "Tiles still use the old framebuffer scale");
    expect(draw(20, 200, 10.0f, [](int const frame) { return AffineTransform::translation(static_cast<float>(frame) + 0.5f, 0.0f); }) == 0, "Rounding the window size stops tiles from scrolling by whole pixels");
    expect(draw(20, 200, 10.0f, [](int) { return AffineTransform::translation(2000.5f, 0.0f); }) == 200, "Tiles moved by half a pixel still have their old pixels");
    backend.createFramebuffer(4000, 4000);

    // More than what fits in the texture, that shouldn't start all over again in every frame
    expect(draw(40, 1500, 49.0f, [](int) { return AffineTransform(); }) < 1500 * 4, "Tiles that don't fit are made again too often");
}

int checkWork()
{
    checkTextureCache();
    checkWaitingUploads();
    checkGlyphLimit();
    checkPathCache();
    checkTiles();
    checkTextCache();
    checkLines();
    checkFills();
    checkLayers();
    checkClips();
    checkShadows();
    std::cout << (failures == 0 ? "All checks passed" : "Some checks failed") << std::endl;
    return failures;
}

// Shows the fourth frame, because the first ones fill the caches
void printWork(std::vector<Benchmark> const& benchmarks)
{
    constexpr int scale = 2, width = Benchmarks::width, height = Benchmarks::height;
    std::cout << std::left << std::setw(40) << "per frame" << std::right;
    for (auto const* title : { "draws", "parts", "vertices", "uploaded kB", "layer Mpx", "images" })
        std::cout << std::setw(13) << title;
    std::cout << '\n';

    for (auto const& benchmark : benchmarks) {
        auto const renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
        auto& backend = static_cast<TestBackend&>(renderer->getBackend());
        backend.createFramebuffer(width * scale, height * scale);
        VZGraphicsContext context(renderer);
        VZGraphics g(context);
        auto const scene = benchmark.create();
        for (int frame = 0; frame < 4; ++frame) {
            auto const isPartial = frame > 0 && !benchmark.damage.empty();
            auto const areas = isPartial ? benchmark.damage : std::vector { Rectangle<int>(width, height) };
            backend.numDraws = backend.numVertices = backend.layerPixels = backend.created = backend.updated = 0;
            context.beginFrame(g, scale, areas);
            g.reduceClipRegion(Rectangle<int>(width, height));
            scene.vezel(g, frame);
            renderer->runTasks();
            std::vector<Rectangle<int>> deviceAreas;
            for (auto const& area : areas)
                deviceAreas.push_back(area * scale);
            renderer->beginFrame(width, height, scale, !isPartial, deviceAreas);
            renderer->draw(g);
            renderer->endFrame();
        }
        auto numParts = static_cast<int>(backend.opaqueAreas.size());
        for (auto const& chunk : backend.chunks)
            numParts += static_cast<int>(chunk.z) / 4;
        std::cout << std::left << std::setw(40) << benchmark.name << std::right << std::fixed << std::setw(13) << backend.numDraws << std::setw(13) << numParts << std::setw(13) << backend.numVertices
                  << std::setprecision(1) << std::setw(13) << static_cast<double>(backend.numUploaded) * sizeof(VZPathPoint) / 1024.0 << std::setprecision(2) << std::setw(13) << backend.layerPixels / 1.0e6
                  << std::setw(13) << backend.created + backend.updated << std::endl;
    }
}

constexpr auto help = R"(Measures how long Vezel's renderers and JUCE take to draw the same things. See tests/README.md

For a computer that we haven't tried yet
  --report               does everything below, and saves it in a new folder. Takes 5 to 15 minutes
  --report=FOLDER        the same, in this folder

How much to measure
  --suite=NAME           smoke      a few frames of the essential benchmarks, only to see if it works
                         quick      the essential benchmarks (default)
                         standard   all benchmarks
                         thorough   all benchmarks, with many samples that are spread over a longer time
  --rounds=N             how many samples to take. A round goes through all of the benchmarks
  --frames=N             how many frames there are in a sample
  --warmup=N             how many frames to draw before each sample, to fill the caches
  --minutes=N            keeps adding rounds until this much time has passed

What to measure
  --renderers=A,B        or "all". See --list
  --filter=A,B           only benchmarks with one of these in their name, for example "bottleneck/,text"
  --scale=N              physical pixels per logical pixel, 2 by default
  --fps=N                waits between frames, like a window does. Otherwise the next one starts right away
  --gpu=NAME             macOS: which GPU Metal uses, for example "Intel". See --system
  --details              shows everything that was measured

Comparing
  --versus=A,B           head-to-head: takes turns between two renderers, and tells which one is faster
  --metric=NAME          what to compare: total (default), message, render, gpu or cpu
  --save=FILE            saves the results
  --baseline=FILE        compares with saved results, for example from before a change

Without measuring time
  --list                 shows the benchmarks and renderers
  --system               shows the hardware, the system and the drivers
  --work                 shows how much work each benchmark is for the GPU, that is the same every time
  --check                tests if Vezel doesn't do more work than necessary
  --verify=FOLDER        tests if every renderer draws the same as JUCE, and saves the images that are wrong
  --capture=FOLDER       saves an image of each benchmark for each renderer, to see if they draw the same
)";

struct Suite {
    char const* name;
    int rounds, frames, warmup;
    double maxSampleTime; // slow renderers get fewer frames, in milliseconds
    bool isFull;
};
constexpr Suite suites[] = {
    { "smoke", 1, 2, 2, 20.0, false },
    { "quick", 5, 10, 4, 60.0, false },
    { "standard", 9, 15, 5, 100.0, true },
    { "thorough", 25, 30, 8, 250.0, true },
};

struct Metric {
    char const* name;
    double (*get)(FrameTimes const&);
};
constexpr Metric metrics[] = {
    { "total", [](FrameTimes const& t) { return t.getTotal(); } },
    { "message", [](FrameTimes const& t) { return t.message; } },
    { "render", [](FrameTimes const& t) { return t.render; } },
    { "gpu", [](FrameTimes const& t) { return t.gpu; } },
    { "cpu", [](FrameTimes const& t) { return t.cpu; } },
};

using Samples = std::map<String, std::vector<double>>; // the median of each round, for every metric
using Results = std::map<String, std::map<String, Samples>>; // for every benchmark and renderer

double getMedian(std::vector<double> values)
{
    if (values.empty())
        return 0.0;
    std::ranges::sort(values);
    auto const middle = values.size() / 2;
    return values.size() % 2 == 1 ? values[middle] : (values[middle - 1] + values[middle]) * 0.5;
}

// How many times larger the second one is, with the range that this has a 95% chance to be in
struct Ratio {
    double value = 1.0, low = 1.0, high = 1.0;

    // Small differences can also come from things like the layout of the code in memory
    bool isDifferent() const
    {
        return (low > 1.0 || high < 1.0) && std::abs(std::log(value)) > std::log(1.02);
    }
};

// Draws random samples from the ones that we have, to see how much the result depends on luck. If they were taken in pairs, noise that
// affects both of them doesn't matter
Ratio compare(std::vector<double> const& a, std::vector<double> const& b, bool const isPaired)
{
    std::vector<double> pairs;
    if (isPaired)
        for (size_t i = 0; i < std::min(a.size(), b.size()); i++)
            if (a[i] > 0.0 && b[i] > 0.0)
                pairs.push_back(b[i] / a[i]);

    Random random(1);
    auto const pick = [&](std::vector<double> const& values) {
        std::vector<double> result;
        for (size_t i = 0; i < values.size(); i++)
            result.push_back(values[static_cast<size_t>(random.nextInt(static_cast<int>(values.size())))]);
        return getMedian(result);
    };
    auto const getRatio = [](double const x, double const y) { return x > 0.0 && y > 0.0 ? y / x : 1.0; };
    if (isPaired ? pairs.empty() : a.empty() || b.empty())
        return {};

    std::vector<double> ratios;
    for (int i = 0; i < 2000; i++) {
        if (isPaired) {
            ratios.push_back(pick(pairs));
        } else {
            auto const x = pick(a), y = pick(b);
            ratios.push_back(getRatio(x, y));
        }
    }
    std::ranges::sort(ratios);
    return { isPaired ? getMedian(pairs) : getRatio(getMedian(a), getMedian(b)), ratios[50], ratios[1949] };
}

std::string format(double const value, int const decimals = 3)
{
    return String(value, decimals).toStdString();
}

SystemInfo const& getInfo()
{
    static auto const info = [] {
        auto result = getSystemInfo();
#if VEZEL_GL
        GLWindow window;
        if (window.activate())
            addOpenGLInfo(result);
        else
            result.add("OpenGL", { "doesn't work here" });
#endif
        return result;
    }();
    return info;
}

// Compares the average colours of small blocks. Text and edges are a bit different in every renderer, but that hardly changes an average
struct ImageDifference {
    ImageDifference(Image const& a, Image const& b, int const blockSize)
    {
        Image::BitmapData const pixels[] { { a, Image::BitmapData::readOnly }, { b, Image::BitmapData::readOnly } };
        int numBlocks = 0, numDifferent = 0;
        for (int top = 0; top + blockSize <= a.getHeight(); top += blockSize) {
            for (int left = 0; left + blockSize <= a.getWidth(); left += blockSize) {
                int sums[3] {};
                for (int y = top; y < top + blockSize; y++)
                    for (int x = left; x < left + blockSize; x++) {
                        auto const &p = *reinterpret_cast<PixelARGB const*>(pixels[0].getPixelPointer(x, y)), &q = *reinterpret_cast<PixelARGB const*>(pixels[1].getPixelPointer(x, y));
                        sums[0] += p.getRed() - q.getRed();
                        sums[1] += p.getGreen() - q.getGreen();
                        sums[2] += p.getBlue() - q.getBlue();
                    }
                auto const difference = std::max({ std::abs(sums[0]), std::abs(sums[1]), std::abs(sums[2]) }) / (blockSize * blockSize);
                largest = std::max(largest, difference);
                numDifferent += difference > 24 ? 1 : 0;
                numBlocks++;
            }
        }
        percentage = 100.0 * numDifferent / std::max(1, numBlocks);
    }

    // The largest difference was 16 where everything was right, and at least 48 in nearly all scenes with missing shapes
    bool isWrong() const { return largest > 40 || percentage > 0.2; }

    int largest = 0; // of 255
    double percentage = 0.0;
};

class Runner {
public:
    explicit Runner(ArgumentList const& arguments)
        : metric(findMetric(getOption(arguments, "--metric", "total")))
        , scale(getOption(arguments, "--scale", "2").getFloatValue())
        , fps(getOption(arguments, "--fps", "0").getDoubleValue())
        , versus(StringArray::fromTokens(getOption(arguments, "--versus", {}), ",", {}))
    {
        auto const suiteName = getOption(arguments, "--suite", "quick");
        auto const found = std::ranges::find_if(suites, [&](Suite const& s) { return suiteName == s.name; });
        if (found == std::end(suites))
            ConsoleApplication::fail("There is no suite called " + suiteName);
        suite = *found;
        suite.rounds = getOption(arguments, "--rounds", String(suite.rounds)).getIntValue();
        suite.frames = getOption(arguments, "--frames", String(suite.frames)).getIntValue();
        suite.warmup = getOption(arguments, "--warmup", String(suite.warmup)).getIntValue();
        minutes = getOption(arguments, "--minutes", "0").getDoubleValue();
        if (suite.rounds < 1 || suite.frames < 1 || suite.warmup < 1 || minutes < 0.0 || scale <= 0.0f)
            ConsoleApplication::fail("The number of rounds, frames and warmup frames has to be at least 1, and the scale more than 0");
        if (arguments.containsOption("--frames"))
            suite.maxSampleTime = std::numeric_limits<double>::max();
        isPaced = fps > 0.0;

        Benchmarks all;
        addCommonBenchmarks(all);
        addBottleneckBenchmarks(all);
        addRegressionBenchmarks(all);
        addPlatformBenchmarks(all);
        // If you ask for one by name, it doesn't matter in which suite it is
        auto const filters = StringArray::fromTokens(getOption(arguments, "--filter", {}), ",", {});
        for (auto const& benchmark : all.all)
            if (filters.isEmpty() ? suite.isFull || benchmark.isEssential : std::ranges::any_of(filters, [&](String const& f) { return benchmark.name.contains(f); }))
                benchmarks.push_back(benchmark);
        if (benchmarks.empty())
            ConsoleApplication::fail("There are no benchmarks with that name, see --list");
        if (arguments.containsOption("--list") && filters.isEmpty())
            benchmarks = all.all;

        if (!versus.isEmpty() && (versus.size() != 2 || versus[0] == versus[1]))
            ConsoleApplication::fail("--versus needs two different renderers");
        rendererNames = versus.isEmpty() ? StringArray::fromTokens(getOption(arguments, "--renderers", {}), ",", {}) : versus;
        for (auto const& name : rendererNames)
            if (name != "all" && std::ranges::none_of(getRendererTypes(), [&](RendererType const& type) { return type.name == name; }))
                ConsoleApplication::fail("There is no renderer called " + name + ", see --list");
    }

    void list() const
    {
        std::cout << "Renderers, the ones with a * are used by default\n";
        for (auto const& type : getRendererTypes())
            std::cout << (type.isDefault ? "* " : "  ") << std::left << std::setw(38) << type.name << type.about << '\n';
        std::cout << "\nBenchmarks, the ones with a * are essential\n";
        for (auto const& benchmark : benchmarks)
            std::cout << (benchmark.isEssential ? "* " : "  ") << std::left << std::setw(38) << benchmark.name << benchmark.about << '\n';
    }

    void showWork() const
    {
        printWork(benchmarks);
    }

    void run()
    {
        createRenderers();
#if JUCE_DEBUG
        std::cout << "WARNING: this is a debug build, so these times don't mean anything\n";
#endif
        std::cout << '\n' << benchmarks.size() << " benchmarks, " << roundToInt(Benchmarks::width * scale) << "x" << roundToInt(Benchmarks::height * scale) << " pixels, "
                  << (isPaced ? "at " + format(fps, 0) + " frames per second" : "one frame right after the other") << std::endl;

        auto const start = getMilliseconds();
        auto const isDone = [&](int const round) { return minutes > 0.0 ? round > 0 && getMilliseconds() - start > minutes * 60000.0 : round >= suite.rounds; };
        int round = 0;
        for (; !isDone(round); round++) {
            std::cerr << "\rRound " << round + 1 << (minutes > 0.0 ? "" : " of " + std::to_string(suite.rounds)) << std::flush;
            for (auto const& benchmark : benchmarks) {
                // Another one goes first every time, because it can matter what ran before it
                auto const n = static_cast<int>(renderers.size());
                for (int i = 0; i < n; i++)
                    measure(benchmark, *renderers[static_cast<size_t>(versus.isEmpty() ? (i + round) % n : round % 2 == 0 ? i : n - 1 - i)], round);
            }
        }
        std::cerr << "\r                        \r" << std::flush;
        std::cout << round << " rounds, " << format((getMilliseconds() - start) / 1000.0, 1) << " seconds\n";
    }

    void capture(File const& folder)
    {
        createRenderers();
        if (!folder.createDirectory())
            ConsoleApplication::fail("Could not create " + folder.getFullPathName());
        for (auto const& benchmark : benchmarks) {
            for (auto const& target : renderers) {
                auto& renderer = target->renderer;
                auto const scene = benchmark.create();
                if (!renderer->canDraw(scene))
                    continue;
                saveImage(drawImage(benchmark, scene, *renderer), folder, benchmark, target->name);
            }
        }
    }

    // Returns how many scenes have missing or misplaced shapes. A driver can get this wrong without any error
    int verify(File const& folder)
    {
        createRenderers();
        std::map<String, int> numRight, numWrong;
        for (auto const& benchmark : benchmarks) {
            auto const scene = benchmark.create();
            if (!scene.juce)
                continue;
            ImageRenderer juce(SoftwareImageType(), false, scale);
            auto const expected = drawImage(benchmark, scene, juce);
            for (auto const& target : renderers) {
                auto const image = drawImage(benchmark, scene, *target->renderer);
                ImageDifference const difference(image, expected, roundToInt(10.0f * scale));
                auto const errors = target->renderer->getErrors();
                if (!difference.isWrong() && errors.isEmpty()) {
                    numRight[target->name]++;
                    continue;
                }
                numWrong[target->name]++;
                std::cout << "WRONG: " << target->name << " in " << benchmark.name << ", " << format(difference.percentage, 1) << "% of the image is different, by at most " << difference.largest << " of 255"
                          << (errors.isEmpty() ? "" : ", errors " + errors) << std::endl;
                saveImage(image, folder, benchmark, target->name);
                saveImage(expected, folder, benchmark, "expected");
            }
        }
        int total = 0;
        for (auto const& target : renderers) {
            std::cout << target->name << " draws " << numRight[target->name] << " of " << numRight[target->name] + numWrong[target->name] << " scenes the same as JUCE" << std::endl;
            total += numWrong[target->name];
        }
        return total;
    }

    void showResults() const
    {
        std::cout << "\nMilliseconds per frame, as total (message thread + render threads + GPU). JUCE only uses the message thread. The +- is half of the range that the middle 50% of the rounds is in\n\n";
        std::cout << std::left << std::setw(36) << "";
        for (auto const& renderer : renderers)
            std::cout << std::setw(36) << renderer->name;
        std::cout << '\n';
        for (auto const& benchmark : benchmarks) {
            std::cout << std::setw(36) << benchmark.name;
            for (auto const& renderer : renderers) {
                auto const* samples = find(results, benchmark.name, renderer->name);
                std::cout << std::setw(36) << (samples ? describe(*samples) : "-");
            }
            std::cout << '\n';
        }

        if (renderers.size() > 1 && versus.isEmpty()) {
            std::cout << "\nHow many times longer than " << renderers.front()->name << " (" << metric.name << ", geometric mean)\n";
            for (size_t i = 1; i < renderers.size(); i++) {
                std::vector<double> ratios;
                for (auto const& benchmark : benchmarks) {
                    auto const *a = find(results, benchmark.name, renderers.front()->name), *b = find(results, benchmark.name, renderers[i]->name);
                    if (a && b)
                        ratios.push_back(compare(a->at(metric.name), b->at(metric.name), true).value);
                }
                std::cout << "  " << std::setw(34) << renderers[i]->name << format(getGeometricMean(ratios), 2) << "x\n";
            }
        }
        std::cout << std::flush;
    }

    // Everything that was measured, with a table for each renderer
    void showDetails() const
    {
        for (auto const& renderer : renderers) {
            std::cout << '\n' << renderer->name << ", milliseconds per frame\n\n" << std::left << std::setw(36) << "";
            for (auto const* title : { "total", "message", "render", "gpu", "cpu", "worst" })
                std::cout << std::setw(10) << title;
            std::cout << '\n';
            for (auto const& benchmark : benchmarks) {
                auto const* samples = find(results, benchmark.name, renderer->name);
                if (!samples)
                    continue;
                std::cout << std::setw(36) << benchmark.name;
                for (auto const* name : { "total", "message", "render", "gpu", "cpu", "worst" })
                    std::cout << std::setw(10) << format(getMedian(samples->at(name)));
                std::cout << (getMedian(samples->at("total")) > 1000.0 / 60.0 ? "less than 60 fps\n" : "\n");
            }
        }
        std::cout << std::flush;
    }

    void showVersus() const
    {
        showComparison(versus[0], versus[1], [&](String const& benchmark) {
            return std::pair(find(results, benchmark, versus[0]), find(results, benchmark, versus[1]));
        }, true);
    }

    void save(File const& file) const
    {
        auto* const root = new DynamicObject();
        var const json(root);
        root->setProperty("cpu", SystemStats::getCpuModel());
        root->setProperty("scale", scale);
        root->setProperty("fps", fps);
        root->setProperty("system", getInfo().toJSON());
        auto* const saved = new DynamicObject();
        root->setProperty("results", saved);
        for (auto const& [benchmark, byRenderer] : results) {
            auto* const benchmarkObject = new DynamicObject();
            saved->setProperty(benchmark, benchmarkObject);
            for (auto const& [renderer, samples] : byRenderer) {
                auto* const object = new DynamicObject();
                benchmarkObject->setProperty(renderer, object);
                for (auto const& [name, values] : samples) {
                    Array<var> array;
                    for (auto const value : values)
                        array.add(value);
                    object->setProperty(name, array);
                }
            }
        }
        if (!file.replaceWithText(JSON::toString(json)))
            ConsoleApplication::fail("Could not write " + file.getFullPathName());
    }

    void loadBaseline(File const& file)
    {
        auto const json = JSON::parse(file);
        auto const* saved = json["results"].getDynamicObject();
        if (!saved)
            ConsoleApplication::fail("Could not read " + file.getFullPathName());
        if (std::abs(static_cast<float>(json["scale"]) - scale) > 0.001f || json["cpu"].toString() != SystemStats::getCpuModel())
            ConsoleApplication::fail("The baseline has another scale, or comes from another computer");
        for (auto const& [benchmark, byRenderer] : saved->getProperties())
            for (auto const& [renderer, samples] : byRenderer.getDynamicObject()->getProperties())
                for (auto const& [name, values] : samples.getDynamicObject()->getProperties())
                    for (auto const& value : *values.getArray())
                        baseline[benchmark.toString()][renderer.toString()][name.toString()].push_back(value);
    }

    void showBaseline() const
    {
        for (auto const& renderer : renderers)
            showComparison(renderer->name + " before", renderer->name + " now", [&](String const& benchmark) {
                return std::pair(find(baseline, benchmark, renderer->name), find(results, benchmark, renderer->name));
            }, false);
    }

private:
    struct NamedRenderer {
        String name;
        std::unique_ptr<Renderer> renderer;
    };

    static String getOption(ArgumentList const& arguments, String const& name, String const& defaultValue)
    {
        return arguments.containsOption(name) ? arguments.getValueForOption(name) : defaultValue;
    }

    static Metric findMetric(String const& name)
    {
        for (auto const& m : metrics)
            if (name == m.name)
                return m;
        ConsoleApplication::fail("There is no metric called " + name);
        return metrics[0];
    }

    void createRenderers()
    {
        for (auto const& type : getRendererTypes()) {
            if (rendererNames.isEmpty() ? !type.isDefault : !rendererNames.contains("all") && !rendererNames.contains(type.name))
                continue;
            auto const start = getMilliseconds();
            if (auto renderer = type.create(scale)) {
                std::cout << type.name << " starts in " << format(getMilliseconds() - start, 1) << " ms" << std::endl;
                renderers.push_back(std::make_unique<NamedRenderer>(type.name, std::move(renderer)));
            } else if (rendererNames.contains(type.name))
                ConsoleApplication::fail(type.name + " doesn't work here");
            else
                std::cerr << type.name << " doesn't work here, so it's left out\n";
        }
        if (renderers.empty())
            ConsoleApplication::fail("None of the renderers work here");
    }

    static Image drawImage(Benchmark const& benchmark, Scene const& scene, Renderer& renderer)
    {
        for (int frame = 0; frame < 4; frame++)
            renderer.draw(scene, frame, frame == 0 ? std::vector<Rectangle<int>>() : benchmark.damage);
        return renderer.capture();
    }

    static void saveImage(Image const& image, File const& folder, Benchmark const& benchmark, String const& name)
    {
        auto const file = folder.getChildFile(benchmark.name.replaceCharacter('/', '-') + "-" + name + ".png");
        file.deleteFile();
        FileOutputStream stream(file);
        if (!stream.openedOk() || !PNGImageFormat().writeImageToStream(image, stream))
            ConsoleApplication::fail("Could not write " + file.getFullPathName());
    }

    // Like a window that waits for the display. The CPU and GPU can lower their clocks in between, so a frame can take longer
    void waitForNextFrame()
    {
        if (!isPaced)
            return;
        nextFrame = std::max(nextFrame + 1000.0 / fps, getMilliseconds());
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(nextFrame - getMilliseconds()));
    }

    // Every renderer gets the same frames, and new ones in every round
    void measure(Benchmark const& benchmark, NamedRenderer& target, int const round)
    {
        auto const scene = benchmark.create();
        if (!target.renderer->canDraw(scene))
            return;

        constexpr int minWarmup = 4; // the caches need this many frames, also on a slow GPU
        auto frame = round * (suite.warmup + suite.frames);
        auto start = getMilliseconds();
        auto const hasTime = [&](int const numFrames) { return numFrames == 0 || getMilliseconds() - start < suite.maxSampleTime + (isPaced ? numFrames * 1000.0 / fps : 0.0); };
        for (int i = 0; i < suite.warmup && (i < minWarmup || hasTime(i)); i++) {
            waitForNextFrame();
            target.renderer->draw(scene, frame++, i == 0 ? std::vector<Rectangle<int>>() : benchmark.damage);
        }

        std::map<String, std::vector<double>> times;
        frame = round * (suite.warmup + suite.frames) + suite.warmup;
        start = getMilliseconds();
        for (int i = 0; i < suite.frames && hasTime(i); i++) {
            waitForNextFrame();
            auto const result = target.renderer->draw(scene, frame++, benchmark.damage);
            for (auto const& m : metrics)
                times[m.name].push_back(m.get(result));
        }
        auto& samples = results[benchmark.name][target.name];
        for (auto const& [name, values] : times)
            samples[name].push_back(getMedian(values));
        samples["worst"].push_back(*std::ranges::max_element(times["total"]));
    }

    static Samples const* find(Results const& from, String const& benchmark, String const& renderer)
    {
        auto const byRenderer = from.find(benchmark);
        if (byRenderer == from.end())
            return nullptr;
        auto const samples = byRenderer->second.find(renderer);
        return samples != byRenderer->second.end() ? &samples->second : nullptr;
    }

    static std::string describe(Samples const& samples)
    {
        auto totals = samples.at("total");
        std::ranges::sort(totals);
        auto const get = [&](char const* name) { return format(getMedian(samples.at(name)), 2); };
        auto text = get("total");
        if (totals.size() > 1)
            text += " +-" + format((totals[totals.size() * 3 / 4] - totals[totals.size() / 4]) * 0.5, 2);
        if (getMedian(samples.at("render")) + getMedian(samples.at("gpu")) >= 0.005)
            text += " (" + get("message") + " + " + get("render") + " + " + get("gpu") + ")";
        return text;
    }

    static double getGeometricMean(std::vector<double> const& ratios)
    {
        double sum = 0.0;
        for (auto const ratio : ratios)
            sum += std::log(ratio);
        return ratios.empty() ? 1.0 : std::exp(sum / static_cast<double>(ratios.size()));
    }

    template<typename Find>
    void showComparison(String const& nameA, String const& nameB, Find const& findSamples, bool const isPaired) const
    {
        std::cout << '\n' << nameA << " against " << nameB << ", " << metric.name << " in milliseconds per frame\n\n";
        auto const width = std::max(12, std::max(nameA.length(), nameB.length()) + 2);
        std::cout << std::left << std::setw(36) << "" << std::setw(width) << nameA << std::setw(width) << nameB << std::setw(10) << "ratio" << std::setw(18) << "95% range" << "faster\n";

        std::vector<double> ratios;
        int wins[2] {}, numSame = 0;
        for (auto const& benchmark : benchmarks) {
            auto const [a, b] = findSamples(benchmark.name);
            if (!a || !b)
                continue;
            auto const &samplesA = a->at(metric.name), &samplesB = b->at(metric.name);
            auto const medianA = getMedian(samplesA), medianB = getMedian(samplesB);
            std::cout << std::setw(36) << benchmark.name << std::setw(width) << format(medianA) << std::setw(width) << format(medianB);
            if (medianA <= 0.0 || medianB <= 0.0) {
                std::cout << "-\n"; // for example the GPU time of a renderer that doesn't use it
                continue;
            }

            auto const ratio = compare(samplesA, samplesB, isPaired);
            ratios.push_back(ratio.value);
            auto const hasEnough = std::min(samplesA.size(), samplesB.size()) >= 5;
            auto const isDifferent = hasEnough && ratio.isDifferent();
            if (isDifferent)
                wins[ratio.value > 1.0 ? 0 : 1]++;
            else
                numSame++;
            std::cout << std::setw(10) << format(ratio.value) << std::setw(18) << format(ratio.low) + " - " + format(ratio.high)
                      << (!hasEnough ? String("? (needs 5 rounds)") : !isDifferent ? String("=") : ratio.value > 1.0 ? nameA : nameB) << '\n';
        }
        std::cout << '\n' << nameB << " takes " << format(getGeometricMean(ratios), 2) << "x as long as " << nameA << " (geometric mean). " << nameA << " is faster in " << wins[0] << ", " << nameB << " in " << wins[1] << ", and "
                  << numSame << " have no clear difference" << std::endl;
    }

    Suite suite {};
    double minutes = 0.0;
    Metric const metric;
    float const scale;
    double const fps;
    double nextFrame = 0.0;
    StringArray const versus;
    StringArray rendererNames;
    std::vector<Benchmark> benchmarks;
    std::vector<std::unique_ptr<NamedRenderer>> renderers;
    Results results, baseline;
};

// Writes everything that gets printed to a file too
class OutputFile final : public std::streambuf {
public:
    explicit OutputFile(File const& file)
        : stream(file)
        , console(std::cout.rdbuf(this))
    {
    }

    ~OutputFile() override
    {
        std::cout.rdbuf(console);
    }

private:
    int_type overflow(int_type const character) override
    {
        if (character != traits_type::eof()) {
            stream.writeByte(static_cast<char>(character));
            console->sputc(static_cast<char>(character));
        }
        return 0;
    }

    int sync() override
    {
        stream.flush(); // a driver could crash after this
        return console->pubsync();
    }

    FileOutputStream stream;
    std::streambuf* const console;
};

// Everything we want to know about a computer that we haven't tried yet
int makeReport(File const& folder, StringArray const& options)
{
    if (!folder.createDirectory())
        ConsoleApplication::fail("Could not create " + folder.getFullPathName());
    folder.getChildFile("report.txt").deleteFile();
    OutputFile const output(folder.getChildFile("report.txt"));
    getInfo().print();

    auto const getWorking = [](StringArray const& names) {
        StringArray working;
        for (auto const& type : getRendererTypes())
            if (names.contains(type.name) && type.create(1.0f))
                working.add(type.name);
        return working.joinIntoString(",");
    };
    auto const gpu = getWorking({ "metal", "gl" });
    auto const run = [&](String const& title, String const& name, StringArray const& defaults) {
        std::cout << "\n=== " << title << " ===\n";
        auto arguments = options; // the first one counts if an option is there twice
        arguments.addArray(defaults);
        Runner runner(ArgumentList("VezelBenchmarks", arguments));
        runner.run();
        runner.save(folder.getChildFile(name + ".json"));
        runner.showResults();
        runner.showDetails();
    };

    std::cout << "\n=== Does Vezel do too much work? ===\n";
    auto numProblems = checkWork();
    std::cout << "\n=== Does it draw the right thing? ===\n";
    numProblems += Runner(ArgumentList("VezelBenchmarks", StringArray { "--suite=standard", "--renderers=" + getWorking({ "metal", "gl", "gl-texture", "threaded" }) })).verify(folder);

    run("Speed", "speed", { "--suite=standard", "--rounds=5" });
    if (gpu.isNotEmpty()) {
        run("Speed at 60 frames per second, like in a window", "paced", { "--suite=standard", "--rounds=5", "--fps=60", "--filter=common/,platform/,moving-paths,empty", "--renderers=" + gpu });
        run("Speed without a high resolution display", "scale-1", { "--suite=quick", "--scale=1", "--renderers=" + gpu });
    }

    std::cout << '\n' << (numProblems == 0 ? "No problems found" : std::to_string(numProblems) + " PROBLEMS FOUND, look for WRONG and for checks that failed") << ". Everything is in " << folder.getFullPathName() << std::endl;
    return numProblems == 0 ? 0 : 1;
}

int runBenchmarks(ArgumentList const& arguments)
{
    if (arguments.containsOption("--help|-h")) {
        std::cout << help;
        return 0;
    }
    // A typo would otherwise measure something else than you asked for
    StringArray const known { "--suite", "--rounds", "--frames", "--warmup", "--minutes", "--renderers", "--filter", "--scale", "--versus", "--metric", "--save", "--baseline", "--list", "--work", "--check", "--capture", "--verify", "--report", "--system", "--details", "--fps", "--gpu" };
    for (auto const& argument : arguments.arguments)
        if (!known.contains(argument.text.upToFirstOccurrenceOf("=", false, false)))
            ConsoleApplication::fail("Unknown option " + argument.text + ", see --help");

#if JUCE_MAC
    gpuName = arguments.getValueForOption("--gpu");
#endif
    if (arguments.containsOption("--check"))
        return checkWork() == 0 ? 0 : 1;
    if (arguments.containsOption("--system")) {
        getInfo().print();
        return 0;
    }
    if (arguments.containsOption("--report")) {
        auto const name = arguments.getValueForOption("--report");
        StringArray options; // for example to measure less
        for (auto const& argument : arguments.arguments)
            if (!argument.text.startsWith("--report") && !argument.text.startsWith("--gpu"))
                options.add(argument.text);
        return makeReport(File::getCurrentWorkingDirectory().getChildFile(name.isNotEmpty() ? name : "vezel-report-" + Time::getCurrentTime().formatted("%Y-%m-%d-%H%M")), options);
    }

    Runner runner(arguments);
    if (arguments.containsOption("--list")) {
        runner.list();
    } else if (arguments.containsOption("--work")) {
        runner.showWork();
    } else if (arguments.containsOption("--capture")) {
        runner.capture(arguments.getFileForOption("--capture"));
    } else if (arguments.containsOption("--verify")) {
        auto const folder = arguments.getFileForOption("--verify");
        if (!folder.createDirectory())
            ConsoleApplication::fail("Could not create " + folder.getFullPathName());
        return runner.verify(folder) == 0 ? 0 : 1;
    } else {
        getInfo().print();
        if (arguments.containsOption("--baseline"))
            runner.loadBaseline(arguments.getFileForOption("--baseline"));
        runner.run();
        // Before anything else, so that nothing can get lost
        if (arguments.containsOption("--save"))
            runner.save(arguments.getFileForOption("--save"));
        runner.showResults();
        if (arguments.containsOption("--details"))
            runner.showDetails();
        if (arguments.containsOption("--versus"))
            runner.showVersus();
        if (arguments.containsOption("--baseline"))
            runner.showBaseline();
    }
    return 0;
}
}

int main(int const argc, char** argv)
{
    ScopedJuceInitialiser_GUI const juce;
#if JUCE_MAC
    Process::setDockIconVisible(false);
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0); // otherwise it can end up on a slow core
#endif
    ArgumentList const arguments(argc, argv);
    return ConsoleApplication::invokeCatchingFailures([&] { return runBenchmarks(arguments); });
}
