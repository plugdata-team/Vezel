# Vezel

A GPU renderer for JUCE. It draws your components with Metal or OpenGL, and your `paint()` functions stay the same.

## Features

- Multiple backends:
  - Metal (macOS, iOS)
  - OpenGL (macOS, Windows, Linux)
  - JUCE software renderer, multithreaded (macOS, Windows, Linux, iOS)
  - JUCE Core Graphics (macOS, iOS)
  - JUCE Direct2D (Windows)
  - JUCE software renderer (macOS, Windows, Linux)
- Partial redraws: only the areas that were marked with JUCE's `repaint()` are drawn again, the rest of the window keeps its pixels
- Optional command caching: a component can reuse its recorded draw commands until its next `repaint()`, so its `paint()` doesn't run for every redraw
- Caches paths
- Draws text with signed distance fields
- `VZGraphics`, which is like `juce::Graphics`, but faster because it has a more direct rendering path. It also has extras such as shadows, dashed lines and dot grids
- `VZComponentPainter`, which can draw a component with `VZGraphics` instead of `paint()`, and can cache its commands. You can use either one without the other
- [Your own shaders](SHADERS.md)
- SVG export

## Setup

You need JUCE 9 or JUCE 8 (8.0.9 or newer), and C++20. Add Vezel to your CMake project, after JUCE:

```cmake
add_subdirectory(JUCE)
add_subdirectory(Vezel)
target_link_libraries(MyApp PRIVATE vezel)
```

Then attach a `VZSurface` to your main component or plugin editor. Everything inside it now goes through Vezel. You only need the `VZSurface` itself, with `attachTo()` and `detach()`. The parts marked as optional or extra can be left out.

```cpp
#include <vezel/vezel.h>

class MainComponent : public juce::Component {
public:
    MainComponent()
    {
        // Optional: choose a backend. Without this, you get the best one that works on your system
        // Options: Default, VezelMetal, VezelGL, JUCESoftwareThreaded, JUCECoreGraphics, JUCEDirect2D, JUCESoftware
        surface.setPreferredRenderer(VZSurface::RendererType::VezelGL);

        surface.attachTo(*this);
        setSize(400, 300);
    }

    ~MainComponent() override { surface.detach(); }

    void paint(juce::Graphics& g) override
    {
        // Normal JUCE code works
        g.fillAll(juce::Colours::darkgrey);
        g.setColour(juce::Colours::white);
        g.drawText("Hello from JUCE", getLocalBounds().removeFromTop(60), juce::Justification::centred);

        // Optional: draw with VZGraphics, which bypasses the redirection through JUCE's LowLevelGraphicsContext and has extra functions.
        // You don't get one in a component snapshot
        if (auto* vz = VZGraphics::from(g)) {
            auto const area = getLocalBounds().toFloat().reduced(60.0f);
            vz->drawShadow(area, 8.0f, 12.0f, juce::Colours::black);
            vz->fillRoundedRectangle(area, 8.0f, juce::Colours::black, juce::Colours::orange);
        }
    }

    // Extra: the same paint() can also make an SVG image, you don't need this to use Vezel
    juce::String createSVG()
    {
        return VZGraphics::createSVG(getLocalBounds(), [this](VZGraphics& g) { g.drawComponent(*this); });
    }

private:
    VZSurface surface;
};
```

To build the example app:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DVEZEL_JUCE_PATH=/path/to/JUCE
cmake --build build
```

## Compile-time options

You don't need to set any of these. To change one, define it as 0 or 1 for the target that you link Vezel to:

```cmake
target_compile_definitions(MyApp PRIVATE
    VEZEL_GL=0
    VEZEL_ACCURATE_LAYERS=0)
```

Don't use a `#define` in your own code for this, because Vezel's source files won't see it. If more than one target links to Vezel, set it for each of them.

### Renderers

| Option | Default | What it does |
|---|---|---|
| `VEZEL_METAL` | 1 on macOS and iOS, 0 elsewhere | Adds the Metal renderer. It only works on macOS and iOS |
| `VEZEL_GL` | 0 on iOS, 1 elsewhere | Adds the OpenGL renderer |

The JUCE renderers are always there. If you choose a renderer that you left out, `VZSurface` uses the best one that works. `VZSurface::getAvailableRenderers()` returns the ones that you can choose from.

On Linux, the OpenGL renderer can also use OpenGL ES 3 instead of OpenGL 3.2, for systems that only have OpenGL ES, such as many Arm boards. That is an option of JUCE (9.0.4 or newer), which you set when you create your target:

```cmake
juce_add_gui_app(MyApp NEEDS_OPENGL_ES TRUE)
```

### Accuracy

These make Vezel draw the same as JUCE in cases that take the GPU more work. Turn one off if your app doesn't need it, or if you prefer the speed. They only change the Metal and OpenGL renderers, and hardly cost anything if you don't draw these things.

| Option | Default | What it does | If you turn it off |
|---|---|---|---|
| `VEZEL_ACCURATE_LAYERS` | 1 | Draws a transparency layer with more than one shape to a texture first. This also goes for components with `setAlpha()` | Every shape gets the opacity of the layer, so you can see through the ones that overlap. Blend modes in a layer also change what is behind it |
| `VEZEL_ACCURATE_CLIPS` | 1 | Clips to paths, images and multiple rectangles with a texture. Rectangles and round corners don't need this, unless they're rotated or inside of each other | Clips to the bounds of the shape |
| `VEZEL_ACCURATE_STROKES` | 1 | Draws transparent lines that cross themselves in a few steps | These lines are less transparent where they cross |

### Debugging

| Option | Default | What it does |
|---|---|---|
| `VEZEL_REPAINT_DEBUG` | 0 | Draws a random colour on top of everything that gets repainted, so you can see if you repaint too much |

### CMake

You set these when you configure, for example with `cmake -B build -DVEZEL_BUILD_EXAMPLE=OFF`.

| Option | Default | What it does |
|---|---|---|
| `VEZEL_BUILD_EXAMPLE` | `ON` if you build Vezel on its own, `OFF` if it's part of another project | Builds the example app |
| `VEZEL_JUCE_PATH` | `../plugdata/Libraries/JUCE` | The folder with JUCE. Only for when you build Vezel on its own, otherwise it uses the JUCE of your project |

## Architecture

When a component paints, nothing is drawn yet. On the message thread, every call to `juce::Graphics` or `VZGraphics` only adds a command to a buffer. Vezel can then replay that buffer into:

- a GPU context, on a separate render thread
- JUCE calls, for the JUCE backends
- SVG code

## Performance

This is the CPU time per frame in milliseconds, as **message thread + other threads**. `4 ×` means that four threads work at the same time.

| | Metal | OpenGL | JUCE software, multithreaded | JUCE Core Graphics | JUCE software |
| --- | --- | --- | --- | --- | --- |
| JUCE's graphics demo | 0.3 + 0.5 | 0.3 + 0.6 | 0.7 + 4 × 0.9 | 0.6 + 0.5 | 3.3 + 0.3 |
| 1200 widgets, 2 small areas change | 0.3 + 0.5 | 0.3 + 0.9 | 1.4 + 4 × 0.4 | 7.0 + 1.2 | 10.0 + 0.6 |
| 1200 widgets, 8 small areas change | 0.3 + 0.6 | 0.4 + 0.9 | 0.9 + 4 × 0.8 | 7.5 + 1.7 | 10.1 + 0.6 |
| 1200 widgets, whole window redraws | 1.0 + 1.3 | 1.0 + 1.6 | 1.3 + 4 × 5.2 | 7.2 + 2.8 | 10.0 + 0.5 |

- The first three columns use Vezel, the last two are JUCE 9.0.7 without it.
- Measured on an M4 Pro with macOS 27.2 and a 120 Hz display at 2x. The graphics demo is the average of its 14 tests. Every widget has a rounded rectangle, an outline and text, in a 1400x900 window.
- Everything ran at 120 fps, except JUCE software (90 to 116 fps) and Core Graphics when the whole window redraws (108 fps, on a Mac that was also busy with other things).
- `4 ×` is the average of the four threads, but they don't always get the same amount of work. The busiest one took 1.8 ms in the graphics demo, and 0.6 ms with 2 small areas.
- The times are converted to a 4 GHz clock. Real times can be about 3 times higher, because a Mac slows down when there's little to do.
- GPU time isn't included. It was at most about 3 ms per frame.

## Credits

- Vezel was originally developed for [plugdata](https://github.com/plugdata-team/plugdata).
- It grew out of the following projects:
  - [NanoVG](https://github.com/memononen/nanovg) by Mikko Mononen (general rendering)
  - [MetalNanoVG](https://github.com/ollix/MetalNanoVG) by Olli Wang (Metal backend)
  - [nanovgXC](https://github.com/styluslabs/nanovgXC) by Stylus Labs (SDF text rendering)
  - Contributions to our nanovg fork by Alex Mitchell

## License

Vezel has the [MIT license](LICENSE.txt). The licenses of NanoVG, MetalNanoVG and nanovgXC are in [THIRD_PARTY_LICENSES.txt](vezel/THIRD_PARTY_LICENSES.txt). Include both when you distribute Vezel, also as part of a compiled app. JUCE has its own license.
