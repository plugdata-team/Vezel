# Vezel

A 2D renderer for the GPU, for JUCE and for your own windows. In JUCE, it draws your components with Metal or OpenGL, and your `paint()` functions stay the same. [Without JUCE](#without-juce), you can draw with the same functions in any window that uses Metal or OpenGL, or to an image on the CPU.

![The example, with widgets, knobs, cables, a graph, a colour wheel, a planet, lines, photos and a spectrum](example/screenshot.png)

- **Metal** on macOS and iOS, **OpenGL** on macOS, Windows and Linux, and **OpenGL ES 3**, for example on a Raspberry Pi. If none of those work, a JUCE app uses JUCE's own renderers: Direct2D, Core Graphics or the software renderer, which Vezel can run on more than one thread
- Draws the exact curves of paths on the GPU, and keeps them there. So they stay sharp, and can move, rotate or zoom a bit without preparing them again
- Leaves out what is hidden behind something opaque, and with JUCE it only redraws what changed
- Text, gradients, images, transparency layers, clip regions of any shape, and shadows with any number of layers
- [Your own shaders](docs/SHADERS.md)
- Draws SVG images with `drawSVG()`, including animations and embedded fonts. `createSVG()` turns your own drawing into one
- [Effects](#effects) for any drawing, with the same filters, masks and blend modes as SVG images. They run on the GPU

## Use it with JUCE

You need JUCE 9 or JUCE 8 (8.0.9 or newer), and C++20. Add Vezel to your CMake project, after JUCE:

```cmake
add_subdirectory(JUCE)
add_subdirectory(Vezel)
target_link_libraries(MyApp PRIVATE vezel_juce)
```

Then attach a `VZSurface` to your main component or plugin editor. Everything inside it now goes through Vezel:

```cpp
#include <vezel_juce/vezel_juce.h>

class MainComponent : public juce::Component {
public:
    MainComponent() { surface.attachTo(*this); }
    ~MainComponent() override { surface.detach(); }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colours::darkgrey); // normal JUCE code works

        // Optional: VZGraphics is faster and has extra functions. You don't get one in a component snapshot
        if (auto* vz = VZGraphics::from(g))
            vz->drawShadow(getLocalBounds().toFloat().reduced(60.0f), 8.0f, 6.0f, juce::Colours::black);
    }

private:
    VZSurface surface;
};
```

- It uses the best renderer that works on the system. Choose another one with `surface.setPreferredRenderer()`
- `surface.setFrameTimeOverlayVisible(true)` shows how long each frame takes on the CPU and the GPU
- If `paint()` takes a lot of time, a `VZComponentPainter` can keep the commands of a component until its next `repaint()`

## Effects

`drawWithEffects()` draws something, and then changes its pixels. You make the steps once, and can use them for any drawing:

```cpp
VZEffects glow;
auto const light = glow.blur(glow.source(), 6.0f);
glow.composite(glow.source(), light, {}); // the drawing itself, on top of the blurred one

g.drawWithEffects(glow, [](VZGraphics& g) {
    g.setColour(juce::Colours::orange);
    g.fillEllipse({ 20.0f, 20.0f, 60.0f, 60.0f });
});
```

You see the result of the last step. [VZEffects.h](vezel/source/VZEffects.h) has all of them, such as shadows, colour changes, lighting and noise. There are also shorter ways for common things: `VZEffects::blur(4.0f)` is only a blur, `drawMasked()` and `drawBlended()` don't need steps, and `drawShadow()` is the fastest way to draw a normal shadow.

## Without JUCE

Then Vezel is a normal library that uses zlib, and FreeType, HarfBuzz and libraqm for text. You get `VZGraphics`, your own shaders, effects, and SVG images in both directions, but you make the window yourself:

```cmake
add_subdirectory(Vezel)
target_link_libraries(MyApp PRIVATE vezel)
```

```cpp
#include <vezel/vezel.h>

// With an OpenGL context that is current. Or use createMetal() with a CAMetalLayer, or createSoftware() with your own pixels
auto context = VZContext::createGL();
VZFont const font(VZTypeface::createFromFile("Font.ttf"), 14.0f);

// For every frame
auto& g = context->beginFrame(width, height, pixelRatio);
g.setColour(VZColours::white);
g.setFont(font);
g.drawText("Hello", { 10.0f, 10.0f, 200.0f, 20.0f }, VZJustification::centredLeft);
context->endFrame();
```

The types in [VZTypes.h](vezel/source/VZTypes.h), such as `VZPath` and `VZColour`, have the functions of the JUCE classes that Vezel needs, so not all of them. With JUCE, they are the JUCE classes. Vezel doesn't look for fonts on the system, so load them yourself. SVG images use the fonts inside them, and the current font for other text. You can also draw text with your own library, if you derive from `VZTypeface`.

## Speed and quality

The average time per frame over 25 scenes, divided by the time of Vezel. That's the CPU time of all steps plus the GPU time, and less is better:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/graphs/speed-dark.svg">
  <img src="docs/graphs/speed-light.svg" alt="Average time per frame of each renderer, divided by the time of Vezel, on every computer">
</picture>

The average error of pixels at edges, compared with the exact area of 15 kinds of shapes, in levels of 255:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/graphs/quality-dark.svg">
  <img src="docs/graphs/quality-light.svg" alt="Average error at edges of each renderer, less is better">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/graphs/code-dark.svg">
  <img src="docs/graphs/code-light.svg" alt="Lines of code and compiled size of each renderer">
</picture>

[The pipeline page](docs/vezel-pipeline.html) has the results of every scene, a table with features, and how Vezel works. GitHub only shows its source, so download it and open it in a browser.

## Examples and tests

There's one [demo](example/demo.h), in a window from [JUCE](example/example_juce.cpp), [GLFW](example/example_glfw.cpp) or [macOS itself](example/example_metal.cpp). This downloads JUCE, unless you add `-DVEZEL_JUCE_PATH=/path/to/JUCE`. Use `-DVEZEL_JUCE=OFF` for the other two:

```bash
cmake -B build
cmake --build build
```

[The tests and benchmarks](tests/README.md) have their own page.

## Good to know

Almost everything looks the same as with JUCE's own renderers. These are the main differences:

- A tiled image can't be larger than the largest texture of the GPU, which is 8192x8192 pixels with Metal
- Emoji can have a slightly different size and position than with Core Graphics
- `VZGraphics` doesn't have every function of `juce::Graphics`, for example `drawFittedText()`. Use `juce::Graphics` for those
- Custom shaders can't read images, and exported SVG images ignore the blend modes of JUCE's images
- JUCE 9 (up to at least 9.0.7) has a bug on Linux: when one OpenGL window closes, all others in the same app stop drawing. Vezel's own windows recover from that, but a `juce::OpenGLContext` that you use yourself doesn't

## More

- [Options](docs/OPTIONS.md) to leave out renderers, or to trade accuracy for speed
- [Writing shaders](docs/SHADERS.md)
- [Why Vezel works like it does](docs/RATIONALE.md): the choices behind it, and what we measured. Read this before you change something
- [The pipeline](docs/vezel-pipeline.html), with pictures of how a frame gets to the screen, and all results. Download it to open it in a browser

## Credits

Vezel was originally developed for [plugdata](https://github.com/plugdata-team/plugdata). It wouldn't exist without these projects.

It started with code from:

- [NanoVG](https://github.com/memononen/nanovg) by Mikko Mononen: the renderer that Vezel grew out of
- [MetalNanoVG](https://github.com/ollix/MetalNanoVG) by Olli Wang: the Metal backend
- [nanovgXC](https://github.com/styluslabs/nanovgXC) by Stylus Labs: text from signed distance fields
- [juce_bgfx](https://github.com/Archie3d/juce_bgfx) by Arthur Benilov: drawing JUCE components with NanoVG. That became [juce_nanovg](https://github.com/timothyschoen/juce_nanovg), and then plugdata's renderer
- Alex Mitchell, who contributed a lot to plugdata's renderer and its fork of NanoVG

It also uses ideas from:

- [vger](https://github.com/audulus/vger) by Taylor Holliday, the renderer of Audulus: dividing a path into parts with only a few curves, and letting the pixel shader work with those curves instead of triangles
- nanovgXC again: calculating exactly how much of a pixel is inside of a path, and keeping the pixels of text in a software renderer
- [melatonin_blur](https://github.com/sudara/melatonin_blur) by Sudara: fast blurred shadows for JUCE. plugdata's shadows are based on it, and Vezel's shadows are made to look the same as those

## License

Vezel has the [MIT license](LICENSE.txt). The licenses of NanoVG, MetalNanoVG and nanovgXC are in [THIRD_PARTY_LICENSES.txt](vezel/THIRD_PARTY_LICENSES.txt). Include both when you distribute Vezel, also as part of a compiled app. JUCE has its own license, and so does [Roboto](example/Roboto-LICENSE.txt), the font of the examples.
