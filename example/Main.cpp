#include "PlugdataShaders.h"

using namespace juce;

// A ring that shows a value: colour 0 is the filled part, colour 1 the rest, value 0 goes from 0 to 1
static constexpr auto progressSource = R"(
vec4 progressRing()
{
    vec2 pos = getPosition();
    float radius = getExtent().x, thickness = radius * 0.25f;
    float ring = abs(length(pos) - radius + thickness) - thickness * 0.75f;
    float angle = atan(pos.x, -pos.y) / 6.2831853f;
    vec4 colour = (angle < 0.0f ? angle + 1.0f : angle) < getValue(0) ? getColour(0) : getColour(1);
    return colour * getCoverage(ring);
}
)";

static VZShader const progressRing("progressRing", String(progressSource).replace("atan(", "atan2("), progressSource, [](VZGraphics& g, VZShader::Shape const& shape, VZShader::Parameters const& parameters) {
    auto const radius = shape.area.getWidth() * 0.5f, thickness = radius * 0.375f, end = parameters.values[0] * MathConstants<float>::twoPi;
    auto const area = shape.area.reduced(radius * 0.25f);
    auto const drawArc = [&](float const from, float const to, Colour const colour) {
        Path arc;
        arc.addArc(area.getX(), area.getY(), area.getWidth(), area.getHeight(), from, to, true);
        g.setColour(colour);
        g.strokePath(arc, PathStrokeType(thickness));
    };
    drawArc(end, MathConstants<float>::twoPi, parameters.colours[1]);
    drawArc(0.0f, end, parameters.colours[0]);
});

struct Canvas final : public Component
    , private Timer {
    Canvas()
    {
        for (int y = 0; y < photo.getHeight(); y++)
            for (int x = 0; x < photo.getWidth(); x++)
                photo.setPixelAt(x, y, Colour::fromHSV(static_cast<float>(x) / 50.0f, 0.7f, 1.0f - 0.7f * static_cast<float>(y) / 30.0f, 1.0f));
    }

    void setAnimated(bool const shouldBeAnimated)
    {
        if (shouldBeAnimated)
            startTimerHz(60);
        else
            stopTimer();
    }

    void paint(Graphics& g) override
    {
        // Normal JUCE code works
        g.fillAll(Colour(0xff202020));
        drawWithJUCE(g);

        // There is only a VZGraphics behind it when drawing on the GPU
        if (auto* vz = VZGraphics::from(g))
            drawWithVezel(*vz);
        else
            VZGraphics::draw(g, drawWithVezel);
    }

    void drawWithJUCE(Graphics& g) const
    {
        g.setColour(Colours::white);
        g.setFont(FontOptions(18.0f));
        g.drawText("juce::Graphics", 20, 10, 300, 25, Justification::centredLeft);
        g.setFont(FontOptions(13.0f));
        g.drawFittedText("Text that is spread out over a few lines, because there is no space for all of it on a single one", 20, 45, 180, 60, Justification::topLeft, 4);

        g.setGradientFill(ColourGradient(Colours::orange, 230.0f, 45.0f, Colours::purple, 330.0f, 105.0f, false));
        g.fillRoundedRectangle(230.0f, 45.0f, 100.0f, 60.0f, 10.0f);
        g.setGradientFill(ColourGradient(Colours::yellow, 390.0f, 75.0f, Colours::darkgreen, 420.0f, 75.0f, true));
        g.fillEllipse(360.0f, 45.0f, 60.0f, 60.0f);

        Path star;
        star.addStar({ 480.0f, 75.0f }, 5, 14.0f, 30.0f, angle);
        g.setColour(Colours::lightblue);
        g.fillPath(star);
        g.setColour(Colours::white);
        g.strokePath(star, PathStrokeType(2.0f, PathStrokeType::curved));
        g.drawImage(photo, Rectangle<float>(540.0f, 45.0f, 100.0f, 60.0f));
    }

private:
    void timerCallback() override
    {
        angle += 0.02f;
        progress = std::fmod(progress + 0.004f, 1.0f);
        repaint();
    }

    Image photo { Image::RGB, 50, 30, true };
    float angle = 0.0f, progress = 0.7f;

    VZGraphics::DrawFunction const drawWithVezel = [this](VZGraphics& g) {
        g.setColour(Colours::white);
        g.setFont(FontOptions(18.0f));
        g.drawText("VZGraphics", { 20.0f, 130.0f, 300.0f, 25.0f }, Justification::centredLeft);
        g.drawText("Custom shaders", { 20.0f, 260.0f, 300.0f, 25.0f }, Justification::centredLeft);

        g.drawDotGrid({ 20.0f, 165.0f, 180.0f, 75.0f }, 12.0f, 4, 1.0f, Colour(0xff2a2a2a), Colours::grey, Colours::white);

        // Shadows on top of each other, around a rectangle and around a path
        VZGraphics::ShadowLayer const layers[] = { { .radius = 5.0f, .opacity = 0.35f, .offset = { 0.0f, 1.0f } }, { .radius = 16.0f, .opacity = 0.35f, .offset = { 0.0f, 6.0f }, .spread = -1.0f } };
        g.drawShadow({ 230.0f, 170.0f, 80.0f, 60.0f }, 8.0f, layers);
        g.fillRoundedRectangle({ 230.0f, 170.0f, 80.0f, 60.0f }, 8.0f, Colour(0xff505050), Colour(0xff707070));
        Path hexagon;
        hexagon.addPolygon({ 380.0f, 200.0f }, 6, 34.0f);
        g.drawShadow(hexagon, layers);
        g.setColour(Colour(0xff505050));
        g.fillPath(hexagon);

        // A glow is a shadow with another colour
        g.drawShadow({ 450.0f, 170.0f, 80.0f, 60.0f }, 8.0f, 8.0f, Colours::orange);
        g.fillRoundedRectangle({ 450.0f, 170.0f, 80.0f, 60.0f }, 8.0f, Colour(0xff404040), Colours::orange);
        g.setColour(Colours::lightgreen);
        g.drawDashedLine({ 570.0f, 170.0f, 670.0f, 225.0f }, 2.0f, 8.0f);

        // The first one is made in this file, the other ones are from PlugdataShaders.h
        g.fillWithShader(progressRing, { 20.0f, 300.0f, 80.0f, 80.0f }, { { Colours::orange, Colour(0xff404040) }, { progress } });

        auto const cable = std::make_shared<Path>();
        cable->startNewSubPath(130.0f, 300.0f);
        cable->cubicTo(130.0f, 360.0f, 210.0f, 320.0f, 210.0f, 380.0f);
        PlugdataShaders::drawConnectionCord(g, cable, { 7.0f, Colour(0xff42a2c8), Colour(0xff555555), Colours::orange, 2.5f });

        auto const fill = Colour(0xff303030), outline = Colour(0xff606060);
        PlugdataShaders::drawObjectWithFlag(g, { 240.0f, 300.0f, 70.0f, 24.0f }, 3.0f, fill, outline, Colours::orange, PlugdataShaders::FlagTopBottom, false);
        PlugdataShaders::drawObjectWithFlag(g, { 240.0f, 328.0f, 70.0f, 24.0f }, 3.0f, fill, outline, Colours::orange, PlugdataShaders::FlagTop, true);
        PlugdataShaders::drawObjectWithFlag(g, { 240.0f, 356.0f, 70.0f, 24.0f }, 3.0f, fill, outline, Colours::orange, PlugdataShaders::FlagMessage, false);
        PlugdataShaders::drawCornerHandles(g, { 340.0f, 300.0f, 100.0f, 80.0f }, 3.0f, Colours::orange);

        // Transforms, clipping and opacity also work for shaders
        VZGraphics::ScopedSaveState const state(g);
        g.addTransform(AffineTransform::rotation(angle, 510.0f, 340.0f));
        g.reduceClipRegion(Rectangle<float>(480.0f, 300.0f, 60.0f, 80.0f), 12.0f);
        g.beginTransparencyLayer(0.6f);
        g.fillWithShader(progressRing, { 470.0f, 300.0f, 80.0f, 80.0f }, { { Colours::lightblue, Colours::darkblue }, { progress } });
        g.endTransparencyLayer();
    };
};

struct MainComponent final : public Component {
    using RendererType = VZSurface::RendererType;

    MainComponent()
    {
        for (auto const type : VZSurface::getAvailableRenderers())
            rendererMenu.addItem(getName(type), static_cast<int>(type) + 1);
        rendererMenu.onChange = [this] { surface.setPreferredRenderer(static_cast<RendererType>(rendererMenu.getSelectedId() - 1)); };
        animate.onClick = [this] { canvas.setAnimated(animate.getToggleState()); };
        overlay.onClick = [this] { surface.setFrameTimeOverlayVisible(overlay.getToggleState()); };
        exportButton.onClick = [this] {
            chooser = std::make_unique<FileChooser>("Save as SVG", File(), "*.svg");
            chooser->launchAsync(FileBrowserComponent::saveMode | FileBrowserComponent::warnAboutOverwriting, [this](FileChooser const& fileChooser) {
                if (auto const file = fileChooser.getResult(); file != File())
                    saveSVG(file);
            });
        };

        for (auto* child : std::initializer_list<Component*> { &canvas, &rendererMenu, &animate, &overlay, &exportButton })
            addAndMakeVisible(child);
        setSize(700, 440);
        surface.attachTo(*this);
        rendererMenu.setSelectedId(static_cast<int>(surface.getCurrentRenderer()) + 1, dontSendNotification);
    }

    ~MainComponent() override
    {
        surface.detach();
    }

    void paint(Graphics& g) override
    {
        g.fillAll(findColour(ResizableWindow::backgroundColourId));
    }

    void resized() override
    {
        auto area = getLocalBounds();
        auto bar = area.removeFromTop(40).reduced(8);
        rendererMenu.setBounds(bar.removeFromLeft(180));
        animate.setBounds(bar.removeFromLeft(100).withTrimmedLeft(10));
        overlay.setBounds(bar.removeFromLeft(120));
        exportButton.setBounds(bar.removeFromRight(120));
        canvas.setBounds(area);
    }

    void saveSVG(File const& file)
    {
        file.replaceWithText(VZGraphics::createSVG(canvas.getLocalBounds(), [this](VZGraphics& g) { g.drawComponent(canvas); }));
    }

    static String getName(RendererType const type)
    {
        switch (type) {
        case RendererType::VezelMetal: return "Metal";
        case RendererType::VezelGL: return "OpenGL";
        case RendererType::JUCESoftwareThreaded: return "JUCE threaded";
        case RendererType::JUCECoreGraphics: return "JUCE Core Graphics";
        case RendererType::JUCEDirect2D: return "JUCE Direct2D";
        case RendererType::JUCESoftware: return "JUCE software";
        case RendererType::Default: break;
        }
        return "Default";
    }

    Canvas canvas;
    ComboBox rendererMenu;
    ToggleButton animate { "Animate" }, overlay { "Frame time" };
    TextButton exportButton { "Export SVG..." };
    std::unique_ptr<FileChooser> chooser;
    VZSurface surface;
};

struct Window final : public DocumentWindow {
    Window()
        : DocumentWindow("Vezel Example", Colours::black, allButtons)
    {
        setUsingNativeTitleBar(true);
        setContentOwned(new MainComponent, true);
        setResizable(true, false);
        centreWithSize(getWidth(), getHeight());
        setVisible(true);
    }

    void closeButtonPressed() override
    {
        JUCEApplication::getInstance()->systemRequestedQuit();
    }
};

struct ExampleApp final : public JUCEApplication {
    String const getApplicationName() override { return "Vezel Example"; }
    String const getApplicationVersion() override { return "0.1.0"; }

    void initialise(String const&) override
    {
        // With "--capture=folder" it saves an image of the window with every renderer and an SVG, and quits
        ArgumentList const arguments("", getCommandLineParameterArray());
        auto const isCapturing = arguments.containsOption("--capture");
#if JUCE_MAC
        if (isCapturing)
            Process::setDockIconVisible(false);
#endif

        window = std::make_unique<Window>();
        if (isCapturing)
            capture(arguments.getFileForOption("--capture"), VZSurface::getAvailableRenderers());
    }

    void shutdown() override
    {
        window = nullptr;
    }

private:
    void capture(File const folder, std::vector<VZSurface::RendererType> renderers)
    {
        auto& content = *static_cast<MainComponent*>(window->getContentComponent());
        if (renderers.empty()) {
            content.saveSVG(folder.getChildFile("SVG.svg"));
            quit();
            return;
        }

        auto const type = renderers.back();
        renderers.pop_back();
        content.rendererMenu.setSelectedId(static_cast<int>(type) + 1);
        Timer::callAfterDelay(700, [this, folder, renderers, type, &content] {
            auto const name = MainComponent::getName(type);
            if (content.surface.getCurrentRenderer() != type)
                Logger::writeToLog(name + " doesn't work here");

            auto const file = folder.getChildFile(name + ".png");
            file.deleteFile();
            FileOutputStream stream(file);
#if !JUCE_IOS
            PNGImageFormat().writeImageToStream(createSnapshotOfNativeWindow(window->getWindowHandle()), stream);
#endif
            capture(folder, renderers);
        });
    }

    std::unique_ptr<Window> window;
};

START_JUCE_APPLICATION(ExampleApp)
