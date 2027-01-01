// Draws the demo in a JUCE app, and can switch between all renderers
#include <vezel_juce/vezel_juce.h>

#include "demo.h"

using namespace juce;

struct DemoComponent final : public Component {
    void paint(Graphics& g) override
    {
        auto const draw = [this](VZGraphics& graphics) { demo.draw(graphics, getLocalBounds().toFloat(), mouse, static_cast<float>(time)); };
        if (auto* graphics = VZGraphics::from(g))
            draw(*graphics);
        else
            VZGraphics::draw(g, draw); // without the GPU
    }

    void mouseMove(MouseEvent const& e) override { mouse = e.position; }
    void mouseDrag(MouseEvent const& e) override { mouse = e.position; }

    Demo demo { FontOptions(14.0f), FontOptions(14.0f, Font::bold) };
    Point<float> mouse;
    double time = 0.0, lastFrame = 0.0;
    bool isAnimated = true;
    VBlankAttachment vblank { this, [this](double const now) {
                                 if (isAnimated) {
                                     time += std::clamp(now - lastFrame, 0.0, 0.1);
                                     repaint();
                                 }
                                 lastFrame = now;
                             } };
};

struct MainComponent final : public Component {
    using RendererType = VZSurface::RendererType;

    MainComponent()
    {
        lookAndFeel.setColourScheme(LookAndFeel_V4::getMidnightColourScheme());
        setLookAndFeel(&lookAndFeel);
        for (auto const type : VZSurface::getAvailableRenderers())
            rendererMenu.addItem(getName(type), static_cast<int>(type) + 1);
        rendererMenu.onChange = [this] { surface.setPreferredRenderer(static_cast<RendererType>(rendererMenu.getSelectedId() - 1)); };
        animate.onClick = [this] { demo.isAnimated = animate.getToggleState(); };
        overlay.onClick = [this] { surface.setFrameTimeOverlayVisible(overlay.getToggleState()); };
        exportButton.onClick = [this] {
            chooser = std::make_unique<FileChooser>("Save as SVG", File(), "*.svg");
            chooser->launchAsync(FileBrowserComponent::saveMode | FileBrowserComponent::warnAboutOverwriting, [this](FileChooser const& fileChooser) {
                if (auto const file = fileChooser.getResult(); file != File())
                    saveSVG(file);
            });
        };

        for (auto* child : std::initializer_list<Component*> { &demo, &rendererMenu, &animate, &overlay, &exportButton })
            addAndMakeVisible(child);
        animate.setToggleState(true, dontSendNotification);
        setSize(1040, 720);
        surface.attachTo(*this);
        rendererMenu.setSelectedId(static_cast<int>(surface.getCurrentRenderer()) + 1, dontSendNotification);
    }

    ~MainComponent() override
    {
        surface.detach();
        setLookAndFeel(nullptr);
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
        demo.setBounds(area);
    }

    void saveSVG(File const& file)
    {
        file.replaceWithText(VZGraphics::createSVG(demo.getLocalBounds(), [this](VZGraphics& g) { g.drawComponent(demo); }));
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

    LookAndFeel_V4 lookAndFeel;
    DemoComponent demo;
    ComboBox rendererMenu;
    ToggleButton animate { "Animate" }, overlay { "Frame time" };
    TextButton exportButton { "Export SVG..." };
    std::unique_ptr<FileChooser> chooser;
    VZSurface surface;
};

struct Window final : public DocumentWindow {
    Window()
        : DocumentWindow("Vezel", Colours::black, allButtons)
    {
        setUsingNativeTitleBar(true);
        setContentOwned(new MainComponent, true);
        setResizable(true, false);
        setResizeLimits(940, 700, 10000, 10000);
        centreWithSize(getWidth(), getHeight());
        setVisible(true);
    }

    void closeButtonPressed() override
    {
        JUCEApplication::getInstance()->systemRequestedQuit();
    }
};

struct ExampleApp final : public JUCEApplication {
    String const getApplicationName() override { return "Vezel"; }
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
        content.demo.isAnimated = true;
        Timer::callAfterDelay(2000, [&content] {
            content.demo.isAnimated = false;
            content.demo.time = 3.0; // the same picture with every renderer
            content.demo.repaint();
        });
        Timer::callAfterDelay(2300, [this, folder, renderers, type, &content] {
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
