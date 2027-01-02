# Tests

- `RenderingTests.cpp` checks if everything is drawn correctly. Build it with `-DVEZEL_BUILD_TESTS=ON`, and run it with `ctest`
- `StandaloneTests.cpp` is the same for Vezel without JUCE, so you get that one if you add `-DVEZEL_JUCE=OFF`
- `SharedTests.h` has the tests that are in both of them. Vezel has its own types without JUCE, so put a new test in here if it doesn't need JUCE
- `Benchmarks.cpp` is about speed, the rest of this page explains how to use it
- `TestBackend.h` lets all of them look at what goes to the GPU, without a GPU
- `OffscreenBackend.h` lets the tests and benchmarks draw to memory with a real GPU, and read the pixels. OpenGL still needs a tiny window for that. Without JUCE, only Metal works. The software renderer doesn't need a GPU. The tests skip the others if there is none

## Building

From the main folder, on every platform. This also downloads JUCE, unless you add `-DVEZEL_JUCE_PATH=/path/to/JUCE`:

```bash
cmake -B build -DVEZEL_BUILD_TESTS=ON -DVEZEL_BUILD_BENCHMARKS=ON -DVEZEL_BUILD_EXAMPLE=OFF
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
```

The programs end up in `build/VezelTests_artefacts/Release` and `build/VezelBenchmarks_artefacts/Release`. They're called `Vezel Tests` and `Vezel Benchmarks`, the commands on this page say `VezelBenchmarks` for the second one. You need CMake 3.22 and a compiler with C++20. On Ubuntu 22.04 or newer, this installs everything:

```bash
sudo apt install build-essential cmake git pkg-config libfreetype-dev libfontconfig1-dev libx11-dev libxext-dev libxrandr-dev libxinerama-dev libxcursor-dev libxcomposite-dev libxi-dev libgl1-mesa-dev
```

## On an iPhone or iPad

This needs a Mac with Xcode, and a device in developer mode that is paired with it. The device has to be unlocked when the tests start:

```bash
cmake -B build-ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGN_STYLE=Automatic -DCMAKE_XCODE_ATTRIBUTE_DEVELOPMENT_TEAM=<your team ID> -DVEZEL_BUILD_TESTS=ON -DVEZEL_BUILD_BENCHMARKS=ON -DVEZEL_BUILD_EXAMPLE=OFF
cmake --build build-ios --config Release
ctest --test-dir build-ios -C Release --output-on-failure
```

`ctest` installs the apps with `run-ios.sh`, which also works for the benchmarks. Files that they save end up in the folder `results` next to the app:

```bash
tests/run-ios.sh "build-ios/VezelBenchmarks_artefacts/Release/Vezel Benchmarks.app" --report
```

Set `VEZEL_IOS_DEVICE` to the name or UDID of a device if there's more than one. If Xcode has no provisioning profile yet, build once with `-- -allowProvisioningUpdates` at the end.

# Benchmarks

These measure how long Vezel's renderers and JUCE take to draw the same things. `--help` shows all of the options, and `--list` shows the benchmarks and renderers.

## On a new computer

```bash
VezelBenchmarks --report
```

This takes 5 to 15 minutes, and saves everything in a new folder: `report.txt` with all that it printed, and the results as JSON. Plug in the charger, close other apps, and leave the computer alone. It goes through:

- the hardware, system, drivers and limits of OpenGL (`--system`)
- if Vezel doesn't do more work than necessary (`--check`)
- if every scene looks the same as when JUCE draws it (`--verify=FOLDER`). It saves an image of the scenes that are wrong. OpenGL once drew nearly everything wrong on an Intel GPU, while all other tests passed
- the speed of all benchmarks, one frame right after the other
- the speed at 60 frames per second (`--fps=60`). The GPU can lower its clock then, and some drivers are only slow without a pause between frames
- the speed with a scale of 1, for a display with a low resolution

On a Mac with two GPUs, Metal uses the fastest one. Measure the other one with `--report --gpu=Intel`.

## How much to measure

| Suite | Benchmarks | Rounds x frames | Takes about |
| --- | --- | --- | --- |
| `--suite=smoke` | Essential | 1 x 2 | 4 seconds, only to see if everything works |
| `--suite=quick` (default) | Essential | 5 x 10 | 40 seconds |
| `--suite=standard` | All | 9 x 15 | 4 minutes |
| `--suite=thorough` | All | 25 x 30 | Much longer. Slow renderers get fewer frames |

The times are for the default renderers on an M4 Pro. Change parts of a suite with `--rounds`, `--frames` and `--warmup`, or measure for a fixed time with `--minutes=10`. It's much faster if you only pick what you need:

```bash
VezelBenchmarks --renderers=metal,gl --filter=bottleneck/,text
```

- `common/` is what you find in a normal plugin or app
- `bottleneck/` is what is hard for some of the renderers. The description says which ones
- `regression/` is what has a fast path or cache that is easy to break
- `platform/` is what was a lot slower on one GPU or driver than on others

## Comparing

Two renderers, head-to-head. They take turns, so changes in the speed of the machine affect both:

```bash
VezelBenchmarks --versus=metal,juce-coregraphics
```

Before and after a change:

```bash
VezelBenchmarks --renderers=metal,juce-software --save=before.json
VezelBenchmarks --renderers=metal,juce-software --baseline=before.json
```

These are separate runs, so if the machine gets slower in between, all of the renderers do. Times can be more than 10% different without any change. Include a renderer that you didn't change, like `juce-software` here, and repeat both runs if that one has a difference too.

A difference only counts if the 95% range doesn't include 1, and if it's more than 2%. It takes at least 5 rounds to tell.

## What the times mean

- **message**: recording the draw calls on the message thread. For JUCE this is all of the drawing, but waiting for Direct2D counts as **gpu**. The compiler can inline Vezel's functions here, in an app that takes link-time optimisation. Without it, 4000 rectangles take 0.028 instead of 0.020 ms to record
- **render**: drawing on the render threads
- **gpu**: how long the GPU was busy
- **total**: these three together. In a real app they can overlap
- **cpu**: the CPU time of all threads together
- **worst**: the total of the slowest frame in each round

`--details` shows all of these for each renderer.

Everything is drawn to memory, one frame at a time. Windows, vsync and showing the frame aren't measured. The message time of `threaded` includes copying its tiles to an image, which is about 2 ms for a full repaint. For a real window that can be different.

A GPU lowers its clock if there's little to do, which makes the same frame take up to 3 times as long. On macOS the benchmarks keep it busy between frames, so the GPU times are for full speed. In an app that draws little they can be higher.

## Work

`--work` counts draw calls, vertices, uploads and layer pixels. These are the same every time, so they show a regression without any noise. `--check` tests if Vezel doesn't do more work than necessary, and also runs with `ctest`. `--capture=FOLDER` saves an image of each benchmark, to see if the renderers draw the same.

## Adding a benchmark

Add it to one of the `add...Benchmarks()` functions in `Benchmarks.cpp`. The outer function makes what it needs once, the inner one draws a frame:

```cpp
b.add("common/circles", Benchmarks::Full, "100 moving circles", [] {
    return [](auto& g, int const frame) {
        fillBackground(g);
        forGrid(100, 60.0f, 60.0f, [&](int const i, Rectangle<float> const area) {
            g.setColour(getHue(i + frame));
            g.fillEllipse(area.reduced(4.0f));
        });
    };
});
```

`g` is a `VZGraphics` for Vezel, and a `JUCECanvas` for JUCE. That one calls `juce::Graphics` directly, so nothing of Vezel is in the results, except for SVG images. Use `addVezelOnly()` for things that JUCE can't do.

## Adding a JUCE renderer

Any `LowLevelGraphicsContext` can run the same benchmarks:

```cpp
class MyRenderer : public JUCERenderer {
public:
    using JUCERenderer::JUCERenderer;

    std::unique_ptr<juce::LowLevelGraphicsContext> createContext() override { return std::make_unique<juce::LowLevelGraphicsSoftwareRenderer>(image); }
    juce::Image capture() override { return image; }

private:
    juce::Image image { juce::Image::ARGB, juce::roundToInt(Benchmarks::width * scale), juce::roundToInt(Benchmarks::height * scale), true, juce::SoftwareImageType() };
};

static RegisterRenderer const myRenderer({ "mine", "My own renderer", true, [](float const scale) { return std::make_unique<MyRenderer>(scale); } });
```

Override `finish()` too if a GPU or another thread does the drawing, and wait for it there. Then pass the file to CMake, without changing anything here. It gets included in `Benchmarks.cpp`, so that already has everything it needs:

```bash
cmake -B build -DVEZEL_BENCHMARK_RENDERER=/path/to/MyRenderer.cpp -DVEZEL_BENCHMARK_LIBRARIES=my_library
VezelBenchmarks --versus=metal,mine
```
