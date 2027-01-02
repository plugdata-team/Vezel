# Options

You don't need to set any of these.

## When you compile

Define them as 0 or 1 for the target that you link Vezel to. Without JUCE, Vezel is a library of its own, so define them for that one: `target_compile_definitions(vezel PUBLIC VEZEL_GL=0)`. Don't use a `#define` in your own code, because Vezel's source files won't see it. If more than one target links to Vezel, set it for each of them:

```cmake
target_compile_definitions(MyApp PRIVATE
    VEZEL_GL=0
    VEZEL_ACCURATE_LAYERS=0)
```

### Renderers

| Option | Default | What it does |
|---|---|---|
| `VEZEL_METAL` | 1 on macOS and iOS, 0 elsewhere | Adds the Metal renderer. It only works on macOS and iOS |
| `VEZEL_GL` | 0 on iOS, 1 elsewhere | Adds the OpenGL renderer |
| `VEZEL_GLES` | The same as JUCE. If you don't use JUCE: 1 on Android, 0 elsewhere | Uses OpenGL ES 3 instead of OpenGL 3.2 |
| `VEZEL_GL_HEADER` | Not set | Only without JUCE: the header of your OpenGL loader, which you need on Windows |

The JUCE renderers are always there if you use JUCE, and Vezel's own software renderer if you don't. If you choose a renderer that you left out, `VZSurface` uses the best one that works. `VZSurface::getAvailableRenderers()` returns the ones that you can choose from.

Many Arm boards with Linux only have OpenGL ES. With JUCE 9.0.4 or newer, you choose that when you create your target:

```cmake
juce_add_gui_app(MyApp NEEDS_OPENGL_ES TRUE)
```

### Accuracy

These make Vezel draw the same as JUCE in cases that take the GPU more work. Turn one off if your app doesn't need it, or if you prefer the speed. They don't change JUCE's renderers, and only the first two change Vezel's own software renderer. They hardly cost anything if you don't draw these things.

| Option | Default | What it does | If you turn it off |
|---|---|---|---|
| `VEZEL_ACCURATE_LAYERS` | 1 | Draws a transparency layer to a texture first if its shapes can overlap. This also goes for components with `setAlpha()` | Every shape gets the opacity of the layer, so you can see through the ones that overlap. Blend modes in a layer also change what is behind it |
| `VEZEL_ACCURATE_CLIPS` | 1 | Clips to paths, images and lists of rectangles with a texture. Rectangles and round corners don't need this, unless they're rotated or stick out of each other. Lists of up to 8 rectangles on whole pixels don't either | Clips to the bounds of the shape |
| `VEZEL_ACCURATE_STROKES` | 1 | Draws transparent lines that cross themselves to a texture first, or fills their outline if they are large | Transparent lines are less transparent where they cross, and at their corners |
| `VEZEL_ACCURATE_EDGES` | 0 | Calculates how much of each pixel is inside of lines, circles, rounded rectangles and round clip regions, instead of estimating it. This takes the GPU up to 1.7 times as long if there are many of them | Slanted edges are up to 4% too light or too dark, and lines of one pixel up to 9%. That is hard to see |

This is what it saves if you draw a lot of them, as GPU time in ms per frame on an M4 Pro at 2800x1800 pixels:

| | Metal, on | Metal, off | OpenGL, on | OpenGL, off |
|---|---|---|---|---|
| 200 transparency layers with shapes that overlap | 0.31 | 0.22 | 0.39 | 0.20 |
| 200 clips to a path | 0.22 | 0.17 | 0.20 | 0.17 |
| 400 small transparent lines that cross themselves | 0.32 | 0.11 | 0.54 | 0.04 |
| 10 large ones | 0.45 | 0.08 | 0.44 | 0.02 |

### Debugging

| Option | Default | What it does |
|---|---|---|
| `VEZEL_REPAINT_DEBUG` | 0 | Only with JUCE: draws a random colour on top of everything that gets repainted, so you can see if you repaint too much |

## When you configure CMake

For example `cmake -B build -DVEZEL_BUILD_EXAMPLE=OFF`.

| Option | Default | What it does |
|---|---|---|
| `VEZEL_JUCE` | `ON` if you build Vezel on its own, or if your project already has JUCE | Adds the JUCE module `vezel_juce`. Otherwise you get the library `vezel`, which doesn't need JUCE |
| `VEZEL_FREETYPE` | `ON` | Draws text with FreeType, libraqm and HarfBuzz. Only for when you don't use JUCE, because that has its own fonts |
| `VEZEL_BUILD_EXAMPLE` | `ON` if you build Vezel on its own, `OFF` if it's part of another project | Builds the examples |
| `VEZEL_BUILD_TESTS` | `OFF` | Builds the tests, which check if everything is drawn correctly. Some of them only work with JUCE |
| `VEZEL_BUILD_BENCHMARKS` | `OFF` | Builds the [benchmarks](../tests/README.md#benchmarks), which need JUCE too |
| `VEZEL_JUCE_PATH` | `../plugdata/Libraries/JUCE` if that's there | The folder with JUCE, which gets downloaded if this is empty. Only for when you build Vezel on its own, otherwise it uses the JUCE of your project |
