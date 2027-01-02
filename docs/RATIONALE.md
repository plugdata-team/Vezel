# Why Vezel works like it does

This page is about the choices in Vezel that you could disagree with. For each one it says what we chose, what else was possible, why, and what we measured. It's for everybody who reviews or changes the code, and for AI agents that do the same.

- **Look here before you change something.** Many changes that look like an easy improvement were already built and measured. Some of them are in the section about the subject, the others in [Ideas that didn't work](#ideas-that-didnt-work)
- **Measure on the devices that the choice was about.** What is faster on a fast GPU can be slower on a weak one, and the other way around
- **The numbers explain the choice, they aren't the speed of today.** They're from when the choice was made, and many of them have changed since. `a → b` means before and after
- If we don't know why something is the way it is, this page says so

How to compile without some of the accurate drawing is in [OPTIONS.md](OPTIONS.md), and how to measure is in [the README of the tests](../tests/README.md).

## Words

- **Message thread** and **render thread**: the first one handles the events of the app and calls `paint()`. The second one prepares the frame and sends it to the GPU
- **Vertex shader** and **fragment shader**: small programs on the GPU. The first one places the corners of triangles, the second one calculates the colour of each pixel
- **Coverage**: how much of a pixel is inside a shape. Edges look smooth because of it (antialiasing)
- **Batch**: shapes that go to the GPU in one draw call
- **Scissor**: a rectangle on whole pixels, the GPU doesn't draw outside of it
- **Layer**: shapes that are drawn together before they get an opacity, usually in a texture of their own
- **Kept pixels**: the finished pixels of a small shape, which Vezel copies in later frames instead of drawing the shape again
- **Uniforms**: the values of one shape that are the same for all of its pixels, such as its colour
- **Error**: the difference in colour steps, from 0 to 255

| Device | GPU | System |
|---|---|---|
| M4 Pro | Apple | macOS, 120 Hz |
| UHD 630 | Intel, in a Mac Mini | macOS |
| Iris 6100 | Intel, in a MacBook Pro from 2015 | macOS |
| HD 4400 | Intel, in a ThinkPad | Linux |
| Raspberry Pi 4 | VideoCore VI | Linux, OpenGL ES |
| RTX 4070 SUPER | NVIDIA | Windows |
| Radeon 740M | AMD, in a laptop | Windows |
| iPhone SE | Apple A15 | iOS |

Names such as `platform/objects-4000` are scenes in `tests/Benchmarks.cpp`.

# Principles

### What an app doesn't use, costs it nothing

A requirement of this project. Functions that are only there to be complete, such as clipping to a path, may not make other drawing slower, and have to be small. So the CPU first finds out if a shape needs the slower way. When most of the missing JUCE functions were added, a large scene took the GPU 1.32 → 1.30 ms with Metal and 1.27 → 1.27 ms with OpenGL (M4 Pro).

### Small, direct code comes before abstraction

A requirement of this project. Solve a problem where it is, and be suspicious of systems. For example, `VZLineEncoder` and `VZPathEncoder` each have their own loop over a path. Sharing it would save only a few lines, and would tie two classes together that differ in the details. `VZWideLineEncoder` and the code for SVG images do share one (`forEachCurve()`), because they need exactly the same.

### The exact result is the reference, not JUCE

JUCE is too bold where the edges of a path overlap, so looking the same would mean copying that. We compare with a drawing of JUCE at a larger size that is scaled down afterwards, like `testCrossingEdges()` does at 4 times the size. In scenes with overlapping edges, JUCE itself had 481 clearly wrong pixels at a scale of 1 and 1846 at a scale of 2. Vezel had 261 and 697. Clip regions are an exception, those should be the same as in JUCE.

### There is one way of drawing, without a switch between quality and speed

We looked at this twice: a lower resolution, coarser curves, fewer samples, or switching by itself. Most of the accuracy costs too little to be worth a switch, and switching on the time of a frame would flicker. Without the check for overlapping edges, 600 icons still took about twice as much GPU time as triangles did, and shapes that overlap got faint edges (M4 Pro). Straight lines instead of curves looked worse and weren't faster.

What does save time changes what the picture means, for example if you can see through overlapping shapes. So that is up to the developer of the app, when they compile (see [Accuracy is chosen when you compile](#accuracy-is-chosen-when-you-compile)).

### Slow GPUs count as much as fast ones

Old computers and the Raspberry Pi are usually limited by the GPU, so there the number of pixels and the work for each pixel matter most. Changes to how Vezel draws are also measured on an Intel GPU and a Raspberry Pi. One large problem looked much smaller on the M4 Pro than on Intel, and another one didn't show there at all. Skipping hidden pixels was accepted for this reason, also in scenes where the M4 Pro gained no time.

# Structure

### Drawing is recorded first, and rendered later

`VZGraphics` only makes a list of commands. Nothing changes a recording after it's finished, so another thread can draw it, almost without locks. JUCE's own renderers draw right away on the message thread. A requirement of this project: the message thread should do as little as possible, so that an app reacts quickly to the mouse, keys and changes in the layout. The commands are also where other renderers attach, such as the one that exports SVG.

It isn't free. On the UHD 630, the message thread was typically busy for 1.3 to 1.4 times as long in plugdata as with NanoVG, which also had a render thread. The GPU took 3.0 times less time with Metal, and 7.4 times less with OpenGL.

### The renderers have no base class

`VZGraphics::replay()` calls functions with the same names on three separate classes: `VZRenderer` for the GPU and for [the software renderer](#the-software-renderer), `VZFallbackRenderer` for `juce::Graphics`, and `VZSVGRenderer`. This is a matter of taste: no virtual functions, and no class that only exists to connect others. The price is that every new command needs three versions, and that those functions can't have overloads, because `replay()` takes their address.

### `VZGraphics` is the recorder itself, and is inline in its header

There was a version with a separate class for the recording, to make apps compile faster. It didn't help, and it was 55 lines longer. Now the compiler can put the recording of most shapes directly into your drawing code. That is worth a bit of extra compile time (a matter of taste).

### The internals are .cpp files without headers

Only what an app can use has a header. `vezel.cpp` and `vezel_juce.cpp` include all other files in a fixed order, as one translation unit. Tests reach the internals by including the source of the library. The usual way is a header for each class. Apps compile faster like this: the example at that time took 1.95 → 1.03 s, before `VZGraphics` was inline again.

### One repository with two parts, `vezel` and `vezel_juce`

Everything that needs JUCE is in `vezel_juce/`, and the renderer in `vezel/` works without it. We didn't choose two repositories, because most changes to the renderer would need two commits that belong together. A separate branch has to be merged forever. With only a macro, every file has to work with two sets of types. The split cost no speed: 0.99 times the time with Metal and 0.98 times with the threaded renderer (M4 Pro).

### With JUCE, Vezel's types are the JUCE classes

`VZPath` is `juce::Path` if you use JUCE, and a class of our own if you don't. `VZTypes.h` decides that with one large `#if`. Converting a path while recording would make that part 5 to 17 times as slow on the message thread, up to 1.2 microseconds for each path (M4 Pro). The price is two sets of types that both need tests.

Strokes (`VZStroke`) and image quality (`VZImageQuality`) are small types of Vezel itself, and a line is just two points, because converting those is free. The rule is to convert on the JUCE side if that costs no speed and saves copying what a JUCE class does.

Because the types differ, a build has either `vezel` or `vezel_juce`, never both (`VEZEL_JUCE` in `CMakeLists.txt`). `vezel_juce.cpp` compiles the renderer before its `using namespace juce`, so the renderer can't use names of JUCE by accident.

### The part without JUCE has no code and no names from JUCE

An earlier version copied the names into `namespace juce`. That can clash in an app that has the real JUCE too. JUCE 8 and 9 are AGPLv3 or commercial and Vezel is MIT, so all types are written for Vezel. Locks, threads, time and random numbers come from the standard library, also in `vezel_juce`, because that wasn't slower. Only the threaded renderer still has JUCE's `ThreadPool`. There are still some `#if` blocks for JUCE in `vezel/`. Most are only compiled for `vezel_juce`, and those with `JUCE_MAJOR_VERSION != 8` leave out what JUCE 8 can't do. Three macros in `VZTypes.h` have the same name as in JUCE: `jassert`, `jassertfalse` and `forcedinline`.

### Metal and OpenGL are enough

- **Direct3D and Vulkan**: the shaders already read paths directly from a buffer, so a newer API gives no more control. Calls to the graphics API were only about 3% of the CPU time of a frame (M4 Pro, 400 objects and 400 cables). We guessed 900 to 1,200 lines for Direct3D 11, and 2,000 to 3,000 for Vulkan, which also can't compile custom shaders from their source. Nothing was measured on Windows
- **Direct2D**: a prototype of 1,886 lines bypassed `VZRenderer`, so it needed its own version of every cache and every command. Its speed was never measured. Direct2D normally makes triangles from paths in every frame, so we expect that it can't compete when paths change or zoom
- **Reconsider** if a profile shows that the driver takes a large part of the frame, or if Android becomes a serious target. For Windows, the advice is then Direct3D 11 behind `VZBackend`, and not Direct3D 12

### A few rare shapes stay built in

`drawDotGrid()`, `drawShadow()` and `drawDashedLine()` came from plugdata, but they're useful in any app. Everything that was only for plugdata went away, because custom shaders can do that. Exporting SVG also stays. It has little to do with fast drawing and makes every new command more work, but nearly all of it is in `VZSVGRenderer.cpp`.

# Recording and threads

### Paths and text are prepared on the render thread

The message thread keeps the path or the text as it is. It does keep track of the clip region and the transform, because `getClipBounds()` needs an answer right away. What `VZGraphics` does was only 1 to 2% of the work on the message thread.

Text from `juce::Graphics` is the exception. JUCE lays it out before Vezel gets it: 1,200 labels took about 19 ms on the message thread, and 1 ms with `VZGraphics::drawText()` (M4 Pro). Vezel can't change that. JUCE only keeps 128 layouts, and with 1,024 of them `common/components` went from 4.57 to 0.85 ms (M4 Pro), so the real fix is in JUCE.

### Shapes outside of the repainted area aren't recorded

Every shape passes through `addDraw()` with its bounds, so one check there is enough. Images are also checked before that, because a new texture is uploaded even if nothing draws it. Text is different: `drawText()` has its own check, and glyphs that come from `juce::Graphics` are always recorded. Checking later, in the renderer, meant that invisible shapes were looked up in the caches first. Shapes outside of the window took 3.31 → 0.50 ms of CPU time (M4 Pro, Metal). It stays on the message thread, because JUCE uses the same clip region to skip the whole `paint()` of a component.

`isVisible()` is `forcedinline` on purpose. Without it, clang is 6% slower, and 37% slower for shapes outside of the window. MSVC was faster without it.

### Cached recordings remember the bounds of their shapes

A `VZComponentPainter` records a component once, without knowing which part will be visible. So the render thread skips the hidden shapes of such a recording, and if all of it is in view it skips that check too (`isFullyVisible()`). The normal recording of a frame doesn't store this. A small repaint over 1,500 cached icons and labels took 0.69 → 0.05 ms on the render thread (M4 Pro, Metal), and 325 → 5.2 ms on a Raspberry Pi 4.

### Recordings are freed on the render thread, after the frame is shown

Sometimes the render thread gets more extra work than the message thread saves, but at a moment when nobody waits for it. In plugdata, repainting 1,000 objects took the message thread 1.22 → 1.10 ms and the render thread 1.42 → 1.78 ms (M4 Pro). This is why `VZSurface` is a friend of `VZGraphics`, and why `VZComponentPainter` doesn't release its recording right away. It compares renderers with `owner_before()` instead of calling `lock()`, because that needs no atomic operations.

### There are three frames, and the newest one wins

One is being recorded, one waits, and one is on the render thread. A new frame replaces the one that waits, and also draws its area. A queue that shows every frame in order would first show outdated ones. How often frames get replaced was never measured.

A frame only passes on the area that no earlier frame has drawn (`undrawnDamage`). Otherwise one repaint of the whole window kept repeating with OpenGL: 35 to 60 whole frames, and 2 after the fix (M4 Pro).

### The display decides when a frame is drawn

With Metal, a repaint only sets a flag, and the next refresh wakes the render thread. Waking it for every mouse event fills the queue of frames, so dragging lags behind. With OpenGL there is at most one frame for each refresh, where JUCE draws for every request. With up to 1,000 repaints per second, that went from 739 to 120 frames per second, and the render thread from about 32% to 5% of a CPU core (M4 Pro, 120 Hz). The price is that a single repaint can appear one refresh later.

`setVsyncEnabled()` only decides if showing a frame waits for the display. It never allows more frames than the display can show. It's on for Metal and off for OpenGL, because that's how it already was.

### Components that aren't opaque get a background first

Vezel keeps the pixels of the last frame and only draws the area that changed. If a component doesn't cover its area, old pixels stay visible there. So `recordFrame()` fills the area with the background colour of the window, as JUCE's other renderers do. In a transparent window, it makes the area transparent instead. That took about 0.02 ms for a whole window.

# Paths

### Paths are drawn from their curves, not from triangles

The CPU splits a path into simple curves and sorts them into cells. The fragment shader then calculates the exact area of each pixel that is inside, from the few curves in its cell (`VZPathEncoder`, `getPathCoverage()`). NanoVG makes triangles with a soft border on the CPU. A requirement of this project: no triangles on the CPU, and accurate fills.

- **Accuracy**: 111,462 → 4,379 pixels that clearly differ from JUCE, in 32 scenes at three scales. The soft border of triangles made thin shapes and shapes that cross themselves up to a pixel too bold
- **CPU**: a waveform of 500 points took 9.3 → 5.9 microseconds to prepare (M4 Pro). A path can move, rotate and zoom without preparing it again
- **GPU**: this is the price. Moving paths took 0.23 → 0.71 ms (M4 Pro, Metal). Shapes that are nearly all edge, such as icons and large text, cost more than triangles unless their [pixels are kept](#small-shapes-that-stay-the-same-keep-their-pixels)

On the GPU, all fills of a path work like this, also convex ones. Otherwise an animated shape would switch between two methods, and we'd need the shader code for both. Only [the software renderer](#the-software-renderer) uses straight edges instead (`wantsEdges()`). Rectangles don't need curves, and rounded rectangles and circles with one colour have their own formula in the shader.

### A path has bands and cells, and a pixel only looks at the curves in its own cell

The idea comes from vger, where the fragment shader also works with curves. vger uses slabs over the whole width, so a pixel checks every curve at its height. It uses the distance to a curve, which is less accurate, and only has the even-odd rule. We also built its method for Metal to compare it (M4 Pro, total per frame):

| | Vezel | vger's method |
|---|---|---|
| 1,500 icons that stay the same | 0.50 ms | 2.54 ms |
| 20 large opaque shapes | 0.27 ms | 2.99 ms |
| 1,500 new paths in every frame | 1.50 ms | 1.27 ms |

The last row shows that its simpler preparation on the CPU is faster. We tried that idea in `VZPathEncoder`, but it [gained too little](#optimisations-that-werent-worth-their-code).

### The exact area is used everywhere, and 16 samples only where edges overlap

If two parts of a path overlap inside a pixel, adding up their areas is wrong, and the edge gets too bold. There, `getOverlapCoverage()` takes 16 samples. Taking them everywhere is too expensive: on a Raspberry Pi 4, nearly all GPU time goes to the edges of paths, and more than half of that went to sampling. Only taking them where edges really overlap in the pixel brought `moving-paths` from 386 to 280 ms there.

Pixels where a rising and a falling edge cross also need samples (`isCrossing`). That was missing for a while. None of the 67 benchmark scenes showed it, only a separate program that measures the accuracy did. With the check, 178 → 36 pixels were more than 48 colour steps off. We chose accuracy, although `pan-graphs-fraction` took 4.64 → 4.90 ms on the UHD 630 with Metal. Solving more of the pixels that are left would cost another 5 to 9% in that scene.

### The bands of a path are at least 3 to 6 pixels high

`makeCells()` chooses the height from the size of the path and its number of curves. The lowest height that it can choose (`minBandHeight`) is lower for paths with many curves. That was always 6, which makes a slow GPU check many curves for each pixel. A path of 20,000 points took the GPU 48% less time (M4 Pro, Metal), for 3 to 5% more CPU time. Even lower bands made `moving-paths` 11% faster on a Raspberry Pi 4, but the render thread took 18.5 to 24.6 instead of 14.4 ms, so we didn't do that.

### Paths are prepared for fixed sizes, and the GPU does the rest

Fills have two sizes for every doubling of the zoom (`getFillScale()`), and lines have one. In between, only the transform changes. An older version prepared paths for the exact size, and made them sharp again 200 ms after zooming stopped. With only one size for fills, every pixel checked too many curves: two sizes took the GPU 40% less time while zooming, with the same CPU time (M4 Pro).

Combining transforms, choosing the size, and decisions about whole pixels stay on the CPU on purpose. A recording can be inside another one, and scissors and batches need the positions there anyway.

### In a rotated path, pixels are still upright boxes

That is exact for moving, scaling and quarter turns. With other rotations, the coverage can be about 4% off, but a path that rotates doesn't have to be prepared again. The average difference with JUCE was 0.32 instead of 0.29 (M4 Pro). Paths that are both rotated and stretched are transformed on the CPU first, because an upright box can't describe that.

The cells of rotated paths are drawn 0.02 pixels larger, and the centre of a pixel decides which cell it belongs to. So a pixel is never drawn twice or skipped. The parts of opaque lines also overlap by 0.02 pixels, because rounding left gaps at some corners.

### The inside of a large shape is drawn separately

If the middle of a shape is larger than 22,500 logical pixels (`singleFillArea`), it's drawn as plain rectangles with a tiny shader, and only the edges use the large one. That goes against using as few draw calls as possible, but the GPU time depends more on the number of pixels and the shader than on the number of draws. 30 transparent shapes as large as the window took the GPU 250 → 51 ms on a Raspberry Pi 4, 17.84 → 8.20 ms on the iPhone SE, and 2.26 → 0.97 ms on the M4 Pro with Metal. It doesn't help the Radeon 740M, because blending is the limit there. Rotated paths can't use it, they have to find the cell of each pixel.

### Lines that are almost straight are combined

`addLine()` and `finishLine()` in `VZPathEncoder` combine short lines if the result is at most 0.05 pixels off, the same error that curves already had. JUCE turns the line of a graph into an outline of about 5,000 tiny lines, and this made 271 of 5,139. `pan-graphs-fraction` took 1085 → 343 ms on a Raspberry Pi 4, and 16 moving graphs 51.9 → 26.4 ms on the HD 4400. The price is about 7% more CPU time for new shapes, and the average error of outlines that are drawn as a fill went from 0.30 to 1.10 (M4 Pro).

### An infinite coordinate only removes its own subpath

If a fill has an infinite coordinate, for example from `log10(0)` in a spectrum, the subpath with that point isn't drawn, and the others are. JUCE does the same. With minus infinity nothing of the fill is drawn, because its bounds aren't numbers anymore. Very large numbers that aren't infinite are limited to 1e7. Only `VZPathEncoder` does this, so lines don't have this check, and the software renderer leaves out the whole shape.

### All points are in one ring buffer in the memory of the GPU

A ring buffer starts at the beginning again when it's full. Shapes that are still in use are copied forward before that happens (`keep()`), so a shape that doesn't change is almost never prepared again. This is a requirement of this project. The first version kept paths on the CPU and copied them in every frame, which was slow for shapes that didn't change. Compared to the older version with triangles, 600 icons that stay the same took 0.198 → 0.076 ms of CPU time (M4 Pro, Metal). Filled waveforms that change in every frame took about 20% more CPU time with OpenGL.

- The size is a power of two, because every part has to fit without a split when the buffer grows (`limitPointCapacity()`). Unusual limits of OpenGL textures broke that
- Every 600 frames, it checks if 16 times the points of the busiest frame would fit in a quarter of it. If so, it gets smaller (`shrinkPoints()`), and all shapes are prepared again. One line of a million points used 255 MB, and OpenGL has a copy on the CPU as well. Why it's 600 frames isn't recorded

### There are no vertex buffers and no instances

The vertex shader only gets a number, and reads the points itself. So lines, paths, rectangles and text can share one shader. OpenGL 3.2 and ES 3.0 have no storage buffers or compute shaders, so this is what works everywhere.

A shape consists of chunks of 1, 2, 4, 8 or 16 parts from one index buffer (`getIndices()`). An earlier version drew one instance for each chunk. On a Raspberry Pi 4, one instance costs as much as about 42 vertices. On Intel Macs, OpenGL drew 52 of 56 scenes wrong with instances, most likely because of the driver. Without them, 4,000 objects took the GPU 6.2 → 3.3 ms on the UHD 630 with Metal. Some scenes took 5 to 7% more CPU time on the RTX 4070 SUPER. Keeping instances only for desktop OpenGL was ready, but could bring the wrong drawing back.

- A draw call has at most 1,023 chunks and not 1,024. With 1,024, the last index is 0xFFFF, and Metal always reads that as "start a new shape"
- Desktop OpenGL uses `glDrawElementsBaseVertex()`. A uniform for the offset would be 10 lines shorter, but scenes with many draw calls took up to 27% longer. OpenGL ES only has the function from version 3.2, so that gets the uniform (`firstChunk`)
- Triangles that face away aren't skipped, because a mirrored transform turns them around

# Lines

### Lines get their width in the vertex shader

The CPU only makes points along the middle of a line. Joints and caps are also placed by the vertex shader, the CPU just reserves parts for them. We also built lines as outlines that the fragment shader fills. 500 changing cables took 0.45 ms of CPU time like that and 0.09 ms with the vertex shader, which needs 8 to 27% more GPU time (M4 Pro, Metal prototype). A known paper does all of this with compute shaders, which OpenGL 3.2 and ES 3.0 don't have.

Making the points is cheap: 0.12 microseconds for a cable of 800x400 pixels (M4 Pro). Only reconsider this if a profile shows that it takes real time.

### Curves in lines have equal steps, and are moved outwards a little

Equal steps (`addBezier()` in `VZLineEncoder`) replaced a method that adapts to the curve: 10 lines of code instead of 40, and about 10% fewer points with the same largest error of 0.12 pixels. Straight parts between points on a curve are all on its inside. So the points move outwards, until the line is as much outside as inside. That brought the pixels that are more than 16 colour steps off from 2069 to 1101 (M4 Pro). Smaller steps are more exact, but took the GPU up to 1.29 times as long.

### Transparent lines have their own way to make corners

Opaque lines can overlap at a corner, but in a transparent line you'd see that. So the `Separate` style uses extra parts, and never puts the corner of one triangle on the edge of another. When the GPU rounds such a corner, pixels are drawn twice. Keep this in mind if you simplify `makeLine()`.

### Transparent lines that cross themselves take an extra step

Normally they'd get brighter at the crossing, as in NanoVG. JUCE doesn't do that, so neither does Vezel.

- If the area is small, the line goes to a texture first, with maximum blending. If it's large, Vezel fills its outline. The time for a texture depends on the area, and the time for an outline on the length, so `strokePath()` compares those with a factor of 128
- 10 large curves took the GPU 1.72 → 0.75 ms as an outline, but 200 small ones 0.25 → 1.11 ms (M4 Pro, Metal prototype). With only textures, 30 large lines in a 4K window used 705 MB
- `canCrossItself()` is careful: it also says yes for some lines that don't cross. An exact test took up to 160 microseconds for each path, and a small texture about 1 microsecond. So a better test only makes sense if the answer is kept with the path
- `strokeWithShader()` doesn't do this, because Vezel can't know if a custom shader is transparent

### Vezel makes its own outlines of lines

`VZLineEncoder::getOutline()` replaces JUCE's `createStrokedPath()`, which leaves holes in wide lines with points close together. In random transparent lines of 40 pixels wide, 11.11% was missing with JUCE's outline, and 0% with ours. Comparing with JUCE doesn't show it, because JUCE has the same holes. We didn't fix it in plugdata's copy of JUCE, because then it wouldn't work with a normal JUCE. Going back to textures would use a lot of memory again.

### Lines with an uneven scale are filled as an outline

If a transform makes a line wider in one direction than in the other, Vezel makes its outline on the CPU, and fills that like any other path. So these lines are almost exact, and need no shader of their own. A line thinner than a pixel gets the right strength by itself, because it covers less of each pixel. If the scale changes in every frame, the outline is made again every time. [Their own shader](#optimisations-that-werent-worth-their-code) was faster then.

### Lines with custom shaders are also drawn from their curves

The vertex shader calculates the curve and the position along the line, so the CPU only sends the control points (`VZWideLineEncoder`). plugdata's cables use this, and dragging thousands of them was its slowest case. 4,000 moving cables took the CPU 3.0 → 0.46 ms and the GPU 5.4 → 3.3 ms (M4 Pro, Metal). The price is that these lines don't share draw calls with other shapes, and that very short cables in plugdata have round ends instead of flat ones. Their parts share corners, so they always use chunks of 16. That saved about 30% of the vertices.

### Dashed lines start with half a gap

Each dash is in the middle of its own section, and has round ends. JUCE starts with a dash, and its ends are flat. It's intended and has always been like this, but the reason isn't recorded.

# Text

### Small text comes from distance fields, and large text from its curves

A distance field is a small image that stores how far each pixel is from the edge, so one image works for many sizes. `VZGlyphAtlas` has glyphs at 32 pixels per em, for text up to 48 pixels. Larger text is a path.

- Twice that resolution was faster for a screen full of text at a zoom of 2 (GPU 0.37 → 0.16 ms, M4 Pro, Metal). It needs 2.8 times the memory for each glyph, adding one takes about 30 instead of 6 microseconds, and some corners get slightly rounder. We left it out. The memory was named as the reason, but only later
- Drawing small text as paths too, to have one way for everything, took the CPU 0.10 → 0.55 ms for a page of text, without a gain on the GPU (M4 Pro). It also didn't make the code simpler

### Glyphs with overlapping parts only get their outer outline

Letters in variable fonts are made of parts that overlap, and the edges inside of a letter showed up as faint lines. `getOuterSegments()` works on the outline from the font, so it doesn't depend on the font library of the system. Only glyphs that overlap take this slower route.

### Vezel keeps text layouts

They're made on the render thread, and found by their contents. This was left out at first, because it did nothing in most scenes. A page of text went from 3.81 to 0.05 ms on the render thread (M4 Pro, Metal).

### Some fonts of macOS and iOS come from CoreText

`getSystemOutline()` asks CoreText for the outline if JUCE returns an empty one. Chinese characters were invisible on macOS 27 without this, also in JUCE's own software renderer.

# Work that isn't done twice

### Paths are recognised by their contents

Vezel calculates a hash of every path in every frame, also in a recording that didn't change. That way a JUCE app gets the cache without changing anything. It takes about 0.25 to 1.2 microseconds to copy and hash a path of 98 to 500 elements (M4 Pro). Keeping the hash in the path is probably a real gain. `juce::Path` can't do that, but the `VZPath` without JUCE could. Nobody tried it yet.

### Small shapes that stay the same keep their pixels

If a small fill looks the same in more than one frame, the GPU draws it into a texture once and copies it from there (`drawTile()`, `VZTileCache`). It may change colour, and move by whole pixels. 600 icons took the GPU 0.37 ms from their curves, 0.12 ms as triangles in an older version, and 0.07 ms like this (M4 Pro, Metal).

- These are the exact pixels. Distance fields round off corners and have grey seams where parts overlap, and they weren't faster
- It's for shapes up to 100 pixels with at least 10 points and one colour, and up to 300 pixels if there are 500 points or more. 16 graphs that don't move took 168 → 17 ms on a Raspberry Pi 4 because of that. Large tiles aren't worth it for simple shapes, because they can push small icons out
- Nothing is ever read back from the GPU

### Pixels are only kept if it's worth it for the whole frame

Adding shapes to the texture needs an extra pass, which has a fixed cost in every frame. So `VZTileCache` waits until 10,000 points were drawn again, counted over all shapes together. Vezel doesn't keep track of which shapes are worth it. Shapes that rotate in every frame then pay a bit for nothing, about 0.03 ms of CPU time for 1,500 shapes (M4 Pro). That isn't worth extra code.

A path that is new in this frame skips the search (`isNew`). No test fails if that gets lost, but new paths took about 5% more CPU time without it.

### A full texture with kept pixels is emptied at once, but not too often

It's emptied right away if the last time was at least 60 frames or one second ago (`clearBatches()`). With only the 60 frames, a Raspberry Pi 4 that draws 5 frames per second had to wait 12 seconds: `pan-graphs-whole` went from 241 to 14 ms. The limit is there for windows that have too many shapes to keep.

### Kept pixels can be up to 1/32 pixel off

Only if the size of the window isn't a whole number of pixels. Without a correction, icons shifted when their pixels were kept. An exact correction made panning slow, because shapes then rarely land on the same place in a pixel (`tileSteps` in `beginFrame()`).

### Full caches are cleared completely

If the glyphs use more than 128 MB, or the text layouts have more than 1.5 million glyphs, all of them go, and visible text adds itself again. The usual way is to remove what wasn't used for the longest time. We had that, with about 290 lines instead of 78, and a requirement of this project was to keep it simpler. Counting frames also went wrong: moving the mouse over an emoji picker for two seconds removed emoji that were still visible. After a clear, a window with 400 labels and 50 emoji took 5.6 ms once (M4 Pro). A window that shows more than about 1,000 different emoji at once gets slow.

### Images are also recognised by their pixels

Many knobs in plugins cut a frame out of a film strip in every `paint()`. JUCE makes a new image for that, so the same pixels were uploaded in every frame. Vezel hashes images up to 65,536 pixels, and looks for the same pixels in the textures of images that were just deleted. 24 of these images took the CPU 0.33 → 0.10 ms, while recording them took the message thread 0.04 → 0.08 ms (M4 Pro, Metal).

If there are 256 textures of images or more, the ones that the last frame didn't use are removed. Their size doesn't count, so 100 images of 1000x1000 pixels keep 403 MB. We left that, because it needs unusual drawing, and the textures go away when the app deletes its images.

### Large images are uploaded without a copy

The render thread reads the pixels when it uploads them. If the image changes before that, it gets copied after all. That only works if nothing can change the pixels unnoticed, so `canUploadLater()` excludes parts of other images. Images up to 65,536 pixels are still copied, because they have to be found back. When 300 images changed without drawing a frame, the memory grew to 577 MB, and now it stays at 4 MB (M4 Pro).

### Moving by whole pixels is up to the app

Kept pixels only fit if a shape moves by whole pixels. Vezel doesn't round positions itself. If you have a canvas that can pan, round its position to physical pixels after the zoom, otherwise it jumps 3 pixels at a zoom of 300%. 40 large labels took the GPU 59 → 23 ms while panning in plugdata on a Raspberry Pi 4.

# Hidden pixels

### Shapes behind something opaque are left out, or cut

`hideCovered()` removes shapes that are completely behind an opaque rectangle, and cuts large rectangles into the parts that are still visible. Apple GPUs skip hidden pixels themselves, but a Raspberry Pi doesn't. At most 16 rectangles can hide others, each of at least 22,500 logical pixels. Dragging 60 objects in plugdata took the render thread 0.55 → 0.28 ms and the GPU 0.76 → 0.61 ms, but scrolling a patch took the render thread 0.17 → 0.21 ms (M4 Pro, Metal). Without the cutting, common scenes took 8 to 10% more GPU time.

### Opaque parts are drawn first, with a depth test

A 2D renderer normally draws from back to front. Vezel first draws the opaque middle of rectangles and rounded shapes, from front to back, and then everything else with a depth test (`fillOpaque()`, `arrangeOpaque()`). So the GPU doesn't calculate pixels that end up hidden, which were 15 to 45% of them in realistic scenes. GPU time went down 13% on average over 72 scenes, and `common/widgets` took 0.34 → 0.21 ms (M4 Pro, Metal).

The price is time on the render thread, for example 0.09 → 0.13 ms with many small rounded rectangles (M4 Pro). That was noticed in plugdata with 16,000 objects, and won back with other savings. Don't remove it to save CPU time, it's a trade.

### The depth test is only used if it hides enough

The optional areas (see below) have to hide at least 1/8 of the pixels that are repainted, and 3% of the whole texture. A plain opaque rectangle that is only drawn as an opaque area always needs the depth test, if something was drawn before it. Most GPUs have to clear all of the depth buffer, also for a small repaint. On a Raspberry Pi 4, `common/widgets-partial` took about twice as long with it, 2.66 instead of 1.26 ms. Why exactly 3% isn't recorded.

Most opaque areas are optional (`isOptional`). That sounds strange for something to draw, but those shapes are also drawn in the normal way, for their soft edges. The opaque area only hides what is behind it, so leaving it out gives the same picture. Areas of less than 256 pixels are skipped before any other work, because objects with tiny ports otherwise did all of it for nothing.

### A dot grid only uses its shader around the dots

The background is a plain colour, and each dot gets a small square with the more expensive shader. That shader now draws about 1% of the pixels, and they look exactly the same. `drawDots()` only does this for upright grids on an opaque background, with at most 16,384 dots.

# Clips, layers and blending

### Clips and layers use the same mechanism, and only if they have to

Everything that isn't a simple clip goes through `beginTexture()` and `endTexture()`: draw into a texture, and then fill the shape of the clip with it. One mechanism keeps the code small, instead of stencils, masks and layers next to each other. 24 layers or excluded areas took about 0.5 ms more GPU time (M4 Pro, 2800x1600).

There are shortcuts for when the result is the same. One that looks odd is `getCornerSize()`. It finds out if a path is a rounded rectangle by making one, and comparing every point. That depends on where a path starts, and takes about 4,000 instructions for each clip.

### A transparency layer only gets a texture if its shapes can overlap

If nothing overlaps, every shape gets the opacity itself. A layer with more than 32 shapes, a cached recording, a filter or a blend mode always gets a texture, without comparing its shapes. The texture is as large as the contents, and not as large as the clip region, because JUCE starts the layer of a component with `setAlpha()` before it clips to it. 18 widgets with `setAlpha(0.5f)` took the GPU 0.92 → 0.08 ms (M4 Pro, Metal).

`hasOverlap()` only compares bounds. In one of JUCE's demos, 21 of 35 layers have bounds that overlap but pixels that don't. It also doesn't check the letters in a line of text, so letters that touch in a script font are less transparent there.

### Textures of layers start on an even pixel

GPUs calculate in blocks of 2x2 pixels. If a texture starts on an odd one, soft edges shift by up to 10 colour steps when a layer switches between a texture and no texture. So the `& ~1` in `beginTexture()` has to stay.

### Clips to a few rectangles are drawn once for each rectangle

Up to 8 rectangles on whole pixels use the scissor, instead of a texture (`maxParts` in `clipToRectangles()` and `excludeClip()`). It looks the same. 12 clips around a rectangle took the GPU 0.25 → 0.11 ms (M4 Pro, Metal prototype). With OpenGL, a clip with a lot of drawing in it can take a bit longer than with a texture. More than 8 was considered, the result of that isn't recorded.

### Clip rectangles are rounded to whole pixels

Outwards for a clip region, and inwards for an excluded area, like JUCE does. nanovgXC rounds to the nearest pixel. It looks more like JUCE (3041 → 18 clearly wrong pixels at a scale of 1.25), and allows the scissor: 60 components with opaque children took 0.74 → 0.05 ms at a scale of 1.5 (M4 Pro, Metal). Rotated and mirrored rectangles, rectangles with fractional coordinates, and lists of rectangles that aren't on whole pixels, keep soft edges.

### A rounded clip inside another one is only antialiased once

It doesn't need a texture, and where both edges touch the result is closer to exact: the average error there went from 7.1 to 2.7. 56 objects with such clips took 0.34 → 0.16 ms (M4 Pro, Metal).

### `drawTexture()` and `endTexture()` change the states themselves

They don't use `save()` and `restore()`, although that looks simpler. In Vezel, `restore()` also closes open layers, so it would break clipping to an image, and it can call itself.

### Accuracy is chosen when you compile

`VEZEL_ACCURATE_LAYERS`, `VEZEL_ACCURATE_CLIPS` and `VEZEL_ACCURATE_STROKES` are on, and an app can turn them off if it never needs them. They only count after Vezel already found out that a shape needs the slower way. So there's no reason to switch them while an app runs: what is left mostly changes the picture. [OPTIONS.md](OPTIONS.md) has the current numbers.

Without accurate layers, a blend mode inside a layer also changes what is behind that layer. We documented that, and didn't work around it.

### The exact edges of lines and round shapes are off

`VEZEL_ACCURATE_EDGES` calculates the area of these edges, instead of estimating it from the distance. The average error of circles goes from 3.6 to 0.9, and that of straight lines from 3.4 to 0.8. But it's hard to see, and old Intel GPUs pay the most: 7 to 9% more GPU time on average on the M4 Pro, and up to 73% more in one scene on the UHD 630. When it was added, the more exact of two versions was chosen, because it was only 19 lines longer.

### A batch has limits on purpose

Fewer draw calls mostly save CPU time, so the lowest number isn't the goal. In `findBatch()`, a shape can only join one of the last 4 batches, and only if it overlaps nothing that it would move past. The search for the earliest match is the shorter of two versions, because both gave the same result.

With OpenGL, a batch has at most 400 shapes, or 96 if the driver only allows small uniform blocks.

# Gradients, images and shadows

### Gradients of two colours always get a little noise

With 8 bits for each colour, a slow gradient has visible steps. `dither()` hides those on the GPU. Text, the software renderer and [two colours with a different transparency](#two-colours-with-a-different-transparency-also-use-the-texture) don't have it. There's no option to turn it off. In a scene with only large gradients, the GPU takes 8% longer on the M4 Pro, 9% on the UHD 630 with Metal, 12% on the HD 4400 and 4.8% on a Raspberry Pi 4.

- It's the cheapest noise that looked good on the M4 Pro and Intel (called R2). The first version cost about twice as much there, and a repeating pattern of 4x4 pixels left faint bands
- Near black, a colour can't get darker, so the alpha changes instead. Only green decides that. Transparent fades without green, such as pure red, are about 0.1 colour step too dark on average. Using the brightest colour cost more and wasn't better
- `getGradientPosition()` is a shorter formula than the one for other shapes. It wins back a part of that time on Intel, but is slower on a Raspberry Pi 4 (the noise costs 4.8 instead of 3.7% there). Nobody knows why. We use it everywhere anyway

### Gradients with more than two colours don't get noise

Their steps are already in the texture with 256 colours (`VZColourRamps`), and noise on top of that doesn't help: in a calculation, the error stays 0.26 instead of 0.27. A texture with more precision would work, for twice the memory or an extra texture read per pixel. That wasn't built or measured. Conical gradients use the same texture, and so does text with more than two colours.

A texture has room for 256 gradients, and a frame with more of them used to overwrite colours that it still needed. Now it gets another texture, which goes away when a frame doesn't use it. Changing gradients also took 28% less time on the render thread (M4 Pro, Metal).

### Two colours with a different transparency also use the texture

JUCE mixes the two colours first, and makes the result transparent after that. The GPU would mix colours that already are transparent, which gives another colour in between. So if both the colour and the transparency are different, the gradient gets a row in the texture (`usesRamp` in `setGradient()`). Six of these as large as the window take the GPU 23.7 → 25.3 ms on the HD 4400, and 0.57 → 0.84 ms on an M4 Pro with Metal. It was accepted, because such gradients are rare at that size, and the colours were wrong before.

### Radial gradients can start with a circle

JUCE 9 supports this, so Vezel does too (`getConicalPosition()`). Leaving it out would keep the shader smaller. Text, images, round shapes and other gradients share that shader, and large fills got about 7.8% slower on the iPhone SE. It was accepted, because drawing the [inside of large shapes](#the-inside-of-a-large-shape-is-drawn-separately) separately saves a lot more.

### Images between pixels are drawn as two quads

Images and gradients that don't start on a whole pixel need soft edges. They were paths, which ran the shader for edges on every pixel. Now they have the same coordinates as a line, so the line shader makes the edges (`fillRect()`). That took the GPU 0.66 → 0.43 ms (M4 Pro, Metal).

### Enlarged images get extra interpolation, but not on OpenGL ES

`textureMitchellNetravali()` reads more pixels than the normal filter of the GPU. The current version is shorter than the first one, and took 17% less GPU time (M4 Pro). OpenGL ES uses the normal filter, because the other one is too slow on embedded devices. So enlarged images look different there.

### Shadows look like the ones in plugdata, and not like a Gaussian blur

A requirement of this project. `VZShadowMask` calculates an average of the pixels around each pixel, two times after each other. The result is within 2 colour steps of plugdata's shadows, or 4 for very small shapes.

- If the corners are smaller than the blur, the edges are lighter than with a real blur: 54 instead of 100 for square corners with a radius of 12. This is on purpose
- Real mistakes weren't copied: squashed corners, a notch at round corners, and light seams at a scale of 1.5
- The radius says how far the shadow fades to each side, as in plugdata. The shadow of a rectangle also continues a little inside the shape, so that you see it behind transparent objects. Why isn't recorded. The shadow of a path has no hole

### A shadow is drawn at once, in the fastest way for each renderer

`drawShadow()` accepts a list of layers, where an app could also draw them one by one. It's in Vezel because it's 1.4 to 1.9 times as fast. The presets with fixed layers stay in plugdata.

The GPU stretches one small image, JUCE's renderers copy ready-made pieces, and SVG has its own blur filter. We built several ways and kept the fastest for each. Compared to the code in plugdata, Metal took 1.6 to 1.9 times less GPU time, and JUCE's software renderer was 13 to 33 times as fast (M4 Pro).

A shader that calculates the shadow of a rectangle without an image also works, but it isn't used. On a Raspberry Pi 4, 24 cards with a shadow took the GPU 68 ms instead of 52 ms, and on an HD 4400 5.5 ms instead of 5.0 ms. It also differs up to 15 colour steps from the images (branch `rect-shadow-shader`).

### Large shadows have fewer pixels, and share images

If the blur is larger than `enoughPixels`, the image is made smaller and the GPU enlarges it. A blur is smooth, so the error is less than 0.4. Shadows also share an image if their radius is the same after rounding to whole pixels. With the exact radius, 12 changing shadows took the CPU 0.30 ms, and 0.05 ms after this, with the same pixels (M4 Pro).

# Shaders

### Rare paints are behind one branch

Gradients with many colours, layers and sharp images are in `getRareColour()`. As normal cases next to the others, they made all drawing about 1% slower, also if nothing used them (M4 Pro).

### The vertex shader passes on as little as possible

It's 44 bytes for each corner, with the cell of a path packed into two integers. Every byte costs GPU time: 64 bytes took about 9% longer on average, and 100 bytes 28% (M4 Pro, Metal). The limit is 65,535 curves in one cell. More than that are left out, and that part of the path looks wrong.

The size and position of a pixel in the path are calculated for each corner, and not for each pixel. That took the GPU 13 to 19% less time for large shapes, text and waveforms (M4 Pro, Metal). Rotated paths still need it for each pixel.

### The uniforms are 160 bytes for each shape

`Uniforms` packs values into fields that look unrelated. For example, the order of drawing is in the upper bits of the type, and some values for custom shaders are in the unused space of transforms. With 192 bytes, every shape would send 20% more, and small uniform blocks of OpenGL would hold 80 instead of 96 shapes. That is reasoning, it wasn't measured. A `static_assert` guards the size. In `VZPaint`, the shared fields have a name for each use.

### The quads around shapes are tight, and outlines have a hole

Pixels that are empty anyway still cost time. `drawShape()` only adds 0.75 pixels around a shape, and leaves out the middle of an outline. Widgets and labels took at least 20% less GPU time (M4 Pro). Be careful with changes here: another version made large rotated outlines almost 5 times as slow.

### Small details in the shader source that have to stay

Coordinates are `noperspective`, because nothing in 2D has perspective. That saves about 4% of the GPU time in most scenes (M4 Pro). Metal unpacks colours with its own function next to the version for OpenGL, which saves 5 to 7% in widgets, labels and patches (M4 Pro). The source is in several strings, because MSVC doesn't accept one of more than about 16,380 characters.

### Shapes have their exact size, and edges are one pixel wide

There was a `- 0.04` in the shader, and in the software renderer, that made the edges of all round shapes too strong. Why it was there isn't recorded. Without it, the average error of circles went from 16.6 to 3.6 (M4 Pro, Metal). `getPixelDistance()` uses `length()` and not the usual `fwidth()`, which makes the soft edge of a diagonal line up to 1.4 pixels wide. That didn't cost any measurable time.

### Simple shapes have smaller shaders

The normal shader has 2,418 instructions on a Raspberry Pi 4, and that GPU seems to run most of them for every pixel. Plain colours, single layers and kept pixels use a small version (`SIMPLE`): `object-paths` took 184 → 60 ms there, and 14 scenes took on average 14% less GPU time with Metal on the M4 Pro.

- With Metal on GPUs that aren't from Apple, lines and other small shapes don't use it, because lines were 13 to 17% slower on Intel. Paths, layers, kept pixels and large single shapes do
- OpenGL [only makes them when something needs them](#a-window-only-waits-for-one-opengl-shader)

# Custom shaders

### Every custom shader has its own program, made when it's first drawn

Before, the code of all custom shaders was a part of Vezel's own shaders, and you had to define them before the first window opened. Shapes with different shaders could then share a draw call. But with five of them, the first picture of the example took 15.9 s on a Raspberry Pi 4. Mesa ran out of registers with all that code, and compiled each of Vezel's shaders five or six times.

Now you can define them at any time, and an app only pays for the ones that it draws. The first picture of the example comes after 3.8 s on the Pi, and the next five slow frames take 3.9 s together. This is without a shader cache, so the first time that an app runs. Each program only has the code that it needs, and that alone made the difference between 5.7 and 3.8 s.

What it costs:

- Every time the shader changes, there's a new draw call. In a scene with 400 objects and 200 cables that mixes custom shaders with other shapes, that's 28 calls instead of 3, and 0.68 instead of 0.49 ms per frame (M4 Pro, OpenGL). Four other scenes stayed about the same
- With Metal, the first picture of the example takes 0.97 instead of 0.63 s without a cache
- Two custom shaders can't share functions
- You only find out that a shader is broken when it's first drawn. Then its fallback draws, which JUCE's renderers also use

### Custom shaders have fixed parameters

Every draw can pass 4 colours and 8 numbers, which are in unused fields of the uniforms. plugdata's shaders need at most 3 of both. plugdata's own shaders were rebuilt with this, and were about as fast as before.

### Custom shaders can't read images, fill paths or know the time

Images and paths were built and worked, but were left out for now. There's no function for the time, because it would suggest that a shader animates by itself. Vezel only draws after a `repaint()`, so pass the time as a number.

# Metal

### Textures are only changed directly if the GPU is idle

Otherwise the new pixels wait in a queue, and are copied right before the next frame (`upload()`, `encodeUploads()`). Changing them directly showed the new image in the frame before it: with a busy GPU, 100 of 100 frames were wrong. Putting every change in the queue slowed down normal ones. 32 images with smooth scaling took 10.1 → 1.8 ms per frame (M4 Pro).

### Showing a frame depends on something that Apple doesn't document

`present()` only copies what changed since a drawable was last used. That only works because a drawable keeps its old pixels. If part of a window ever shows old pixels after an update of macOS, look here first.

### The display link comes from JUCE, and not from `CAMetalDisplayLink`

We built a version with Apple's newer API. It showed frames later, and didn't save any measurable time or energy. From `paint()` to the screen took 36.5 ms with JUCE's way and 44.8 ms with the new one during an animation, and 24 to 25 against 45 ms for a single repaint (M4 Pro, 120 Hz). It was only better if the render thread was too slow. Reconsider this if Apple removes `CVDisplayLink`, which is deprecated.

# OpenGL

### Points are in a buffer texture, with a normal texture as fallback

Drivers only have to support 65,536 points in a buffer texture, and OpenGL ES 3.0 doesn't have them, so a check and a fallback were required. It was about 5% faster for waveforms and new paths (M4 Pro). But macOS runs OpenGL on top of Metal, and nobody measured this on Linux or Windows. `gl-texture` in the benchmarks forces the fallback.

### OpenGL or OpenGL ES is chosen when you compile

`VEZEL_GLES` follows `JUCE_OPENGL_ES`, because JUCE also chooses its headers and libraries then. Without that flag, a system that only has OpenGL ES ends up with one of the fallbacks. That was read from the code, not tested.

### Intel GPUs get the uniforms from the vertex shader

`FLAT_CALLS` is only on if the vendor is Intel. The HD 4400 reads the uniforms again for every pixel, which is slow. Together with the plain middle of large shapes, its average GPU time went from 11.9 to 8.3 ms. On other GPUs it made things slower: 19% on the M4 Pro with OpenGL, and up to 18% in some scenes on a Raspberry Pi 4. AMD wasn't measured, so it's off there. The UHD 630 is 4% faster on average, but 10% slower in `overdraw`.

### Intel Macs read the uniforms as an array of `vec4`

The driver of the Iris 6100 returns the wrong number from an array of structs, and drew 62 of 65 scenes wrong. With `VECTOR_CALLS` all of them are right. It's on for all Intel GPUs on Macs, also those without the mistake, because it was 1.5% faster on the UHD 630.

### With OpenGL, only Linux with JUCE 9 copies just the changed pixels to the window

Metal and OpenGL keep the last frame in their own framebuffer. To copy only a part of it, Vezel has to know how old the pixels in the window are. For OpenGL, only EGL can tell that (`getBufferAge()`), which JUCE uses on Linux since version 9. Everywhere else, and with JUCE 8, OpenGL copies the whole window. Metal only copies what changed.

### The direction of a round joint is calculated separately

The vertex shader uses `atan(abs(turn), ...)` and adds the sign itself. `atan()` can do that on its own, but then half of the circle was missing with Mesa on Linux if a line turns straight back.

### A window only waits for one OpenGL shader

The shader for paths can draw everything except effects. It's the slowest one in use, but a window opens when it's ready. Only two very small ones are also made before that: for opaque areas, and for copying the frame to the window. The others are made when something needs them (`updateShaders()`).

- On Windows with JUCE, the driver makes those in the background (`GL_KHR_parallel_shader_compile`), one at a time. Until then, the shader for paths draws instead. With an RTX 4070 SUPER, the first picture of the icons comes after 0.5 to 0.6 s, and without this after 0.8 to 1.0 s. But the driver isn't really done when it says so: asking for the result still takes 88 to 156 ms for the two largest shaders. So the first time, a window stands still twice, for about 100 to 160 ms. With the thread that we had before (see below) it didn't
- Mesa has that extension too, but still makes the window wait. On a Raspberry Pi 4, using it made the first picture 0.4 to 0.5 s later, and the longest wait of the icons after that went from 0.75 to 0.98 s. On a ThinkPad with an HD 4400 it doesn't help either: the first picture comes after 0.68 s in both cases, and the longest wait after that went from 0.14 to 0.16 s. So other systems don't use it. But they do make at most one of these shaders per frame, and none in the first one. With the example, that made the first picture on the Pi come after 5.7 instead of 8.8 s
- Before this, another thread made the shaders, with its own context. The first picture of the icons in the benchmark took 2.2 s with it on the Pi, and 1.9 s now. The longest frame after that went from 0.28 to 0.75 s. On the ThinkPad, the first picture went from 0.46 to 0.68 s, and the longest frame after that from 0.03 to 0.14 s. That only happens if the shaders aren't cached yet, so the first time an app runs and after an update. The thread took about 200 lines, with a lock for the whole process, a hidden window for every shader on Windows, and a workaround for a crash in Mesa. We decided that slow compilers in drivers aren't worth that much code, or the complexity of two OpenGL contexts on two threads. We prefer a slow first picture on such a device
- Nothing can be drawn without the shader for paths, and compiling it still takes long the first time. That's why the first picture takes 1.9 s on the Pi, and 0.5 s if the shaders are cached
- [Custom shaders](#every-custom-shader-has-its-own-program-made-when-its-first-drawn) always have to be ready before they're drawn, because nothing else can draw them

### The depth buffer is attached after the clear, and that is still an open question

According to the source of Mesa, a Raspberry Pi then saves and loads the whole framebuffer one extra time. Attaching it earlier wasn't tried, and the cost wasn't measured (`endFrame()` and `startDepthTest()` in `VZBackendGL.cpp`).

### Vezel's windows recover if JUCE closes their OpenGL context

On Linux, JUCE 9 (up to at least 9.0.7) ends the connection with EGL if one window closes, and all others stop drawing. The mistake is in JUCE, but Vezel notices it and makes new contexts (`isLost()`, `replaceContexts()`). That takes 0.14 s on the HD 4400 and 0.45 s on a Raspberry Pi 4. A `juce::OpenGLContext` of the app itself doesn't recover.

# Without JUCE

### Text needs FreeType, HarfBuzz and libraqm, but you can leave them out

Without any layout of text you can't draw a normal label, so `VZFonts.cpp` has its own. The libraries aren't easy to get on Windows. With `VEZEL_FREETYPE=OFF`, an app derives its own class from `VZTypeface`, and Vezel still does the alignment.

### Recording and drawing happen on one thread, and images keep their own texture

`VZContext` is a first version, so an app that wants a render thread has to make one. Images are simpler than with JUCE. JUCE often makes new images and can change their pixels at any time, so only `vezel_juce` needs a cache that listens for that.

# The software renderer

This is `VZBackendSoftware.cpp`, for drawing without a GPU and without JUCE. It has nothing to do with the [threaded renderer](#the-threaded-renderer-keeps-the-outlines-of-whole-labels), which is JUCE's own.

### It's as accurate as the GPU, and fast where that takes little code

Computers that can't run OpenGL 3.2 or OpenGL ES 3.0 are rare. What is left is virtual machines, remote desktops and drawing on a server. So at first it only had to look right, and it doesn't have to beat a library like Blend2D. But a repaint shouldn't make an app slow either, so it was reviewed once for speed and accuracy. These are the times of 70 scenes compared to before that:

| | 1 thread | Default threads |
|---|---|---|
| Ryzen 7 3700X | 0.78 | 0.37 (4) |
| M4 Pro | 0.95 | 0.42 (4) |
| Raspberry Pi 4 | 0.88 | 0.61 (2) |
| Core i7-4600U | 0.86 | 0.65 (2) |

The average error went from 3.75 to 1.56 levels of 255, and is 3.17 for Metal and OpenGL. Most of that came from text and round shapes:

- Small shapes and glyphs are at steps of 1/16 of a pixel, and not 1/4. The error of small text went from 10.6 to 2.4. On average this costs no time, but zooming text takes 1.14 to 1.23 times as long with one thread, because it makes more masks
- Round shapes use the same formula as the GPU. Their exact edges would lower the error to 1.44, but made small round shapes 2 to 2.4 times slower
- Images use plain bilinear interpolation, like OpenGL ES. [Metal and OpenGL do more](#enlarged-images-get-extra-interpolation-but-not-on-opengl-es), so enlarged images look a little better there

Effects of SVG images are the slowest part that's left. They still run on one thread.

### It draws with several threads, but only while there is a lot to draw

The frame is split into bands of 32 rows, and every thread takes the next one (`drawShapes()`). `VZRasterizer` gets the real position of a band and not one that starts at 0, so 210 scenes have exactly the same pixels with 1, 2, 3, 4 and 8 threads.

| Time for all scenes, in ms | 1 thread | 2 | 4 |
|---|---|---|---|
| Ryzen 7 3700X | 2472 | 1639 | 1243 |
| M4 Pro | 827 | 512 | 355 |
| Raspberry Pi 4 | 4254 | 2772 | 2116 |
| Core i7-4600U | 1102 | 788 | 723 |

- By default it takes half of the processor, up to 4 threads. More hardly helps: 8 threads took 1040 ms on the Ryzen. On the two cores of the i7, 4 threads use 48% more processor time than 2, for 8% less waiting. `VZContext::createSoftware()` takes another number
- With less than 50,000 pixels to draw, everything stays on one thread. Starting the others would take longer
- `std::async` starts the threads for each frame, so nothing runs in between, and no code has to stop them. A pool was 0 to 4% faster, for about 65 more lines
- With one thread, a path with very many edges is slower: `huge-path` takes 1.35 times as long on the M4 Pro, because every band goes through all edges. With 4 threads it takes 0.55 times as long

### It's a backend, just like Metal and OpenGL

`VZRenderer` does most of the work for all three, such as clips, layers and finding hidden shapes. Only the GPU has kept pixels, because the software renderer has its own masks, and only the GPU draws opaque parts first with a depth test. An earlier version was a separate renderer for `VZGraphics`, and had to do all of that again. The backend asks for plain edges instead of cells with curves (`wantsEdges()`), and for lines as outlines. It reads the shapes where `VZRenderer` stored them, and skips the chunks for the GPU. That last step hardly saved any code or time: 3 lines, and 1.5 to 2.4% (M4 Pro, 56 scenes).

### A mask is found by where its shape is stored

The pixels of a path are kept as a mask, and the key is the place of the shape in the ring buffer. The obvious way is a hash of all edges, but then every frame reads all of them. This took 7% less time on average, and 32% less for moving text (M4 Pro). The price is that a mask has to be made again if its shape moves to another place.

The masks take 67 lines. Without them, one thread takes 1.16 times as long on average, and up to 3.2 times for text.

### Opaque rectangles have their own loop

It looks like something that a compiler does by itself, but backgrounds depend on it. If the loop over the rows also calls another function, the processor no longer sees one long write. On the M4 Pro, saving a single extra register for each row made the same fill 2 to 2.8 times slower.

### Crossing edges only get extra samples in paths with at most 64 edges

Without them, 138 and 183 of 3.2 million pixels were too far off in our comparison with the two fill rules. With them for every path, waveforms became much slower.

### JUCE apps don't use it, and it can't run custom shaders

If the GPU doesn't work, `VZSurface` uses JUCE's own renderers. Those were there first, and they can use the system's text and Direct2D. Custom shaders use their fallback, because running them would need a compiler for the CPU.

This may be worth changing. In the [comparison with other renderers](vezel-pipeline.html), Vezel's own renderer took 0.3 to 0.6 times as long as JUCE's on several threads, on all five computers. On a Raspberry Pi 4 it was even faster than OpenGL (0.8 times as long).

# With JUCE

### `VZGraphics` is optional

An app only needs a `VZSurface`. Normal `juce::Graphics` code works, and `VZGraphics` and `VZComponentPainter` are extras for when you need more speed or functions. This makes it easy to start with Vezel, and is a requirement of this project.

### JUCE 8.0.9 and newer are supported

Older versions don't have some functions for fonts and images, and stop with a clear error. Supporting JUCE 8 costs almost nothing for JUCE 9. The checks for `0x8000d` are there because 8.0.13 changed a class and the unit of glyph sizes.

### `renderToImage()` draws again, with JUCE's software renderer

Reading pixels back from the GPU is gone, so Metal can keep its framebuffer where only the GPU can use it. This is a requirement of this project. For a part of 48x48 pixels it's also faster: 0.19 → 0.04 ms (M4 Pro, Metal). Custom shaders use their fallback there, so they can look different from the screen. It draws at the scale of the screen and then makes the image smaller. Some components keep images for one scale, and would throw those away every time.

### Direct2D comes before the threaded renderer on Windows

If OpenGL doesn't work, JUCE's Direct2D was faster than Vezel's threaded renderer in 11 of 13 scenes on a laptop with a Radeon 740M. Only the order in `getAvailableRenderers()` changed. New types go at the end of `RendererType`, because apps save the number in their settings.

### After two failures, a window moves on to the next renderer

Creating the framebuffer can fail once during a resize, so the first time Vezel only tries again. Before, it kept trying forever and showed nothing. The window doesn't go back by itself, also if the problem was temporary.

### The threaded renderer keeps the outlines of whole labels

It runs JUCE's software renderer on more than one thread, in tiles. JUCE can't draw text that way, so `VZTextOutlines` turns it into paths. It finds a label without its position, because scrolling text otherwise did all of its layout again. A text editor took 75.6 → 16.9 ms on a Raspberry Pi 4.

It doesn't keep the pixels of a label. That [was faster](#optimisations-that-werent-worth-their-code), but this renderer only runs if Metal, OpenGL and Direct2D don't work, or if the app chooses it.

### The threaded renderer uses some of JUCE's internals, but not its glyph cache

That cache isn't safe on several threads. `VZSoftwareContext` does use JUCE's `RenderingHelpers` for the clip region and the transform, although those can change between versions. The first version kept its own copy of that state, which was double work. JUCE has an official switch for this header. Drawing with many changes of the state took 2.1 → 1.2 ms (M4 Pro).

### The threaded renderer skips what is outside of a tile, early

Every tile goes through the whole recording, so 1,200 widgets became 7,200 outlines. Now a tile first checks the bounds (`canSeeOutline()`). JUCE also makes a table with a row for every line of the clip region, which took about 270 KB for a circle of 24 pixels. Vezel limits that to the height of the shape (`getVisibleArea()`), which made this renderer 1.44 times as fast on average (M4 Pro).

### Closing a window waits for the Metal thread

It's a `std::thread` that always gets to finish. `juce::Thread` stopped it by force after 5 seconds.

# Effects

### Effects are a graph that you can use again

`VZEffects` came from SVG filters, which needed all of this already. Now any drawing can use the same effects, and `drawSVG()` translates a filter to the same graph, so there's only one way through the renderers. A graph is a normal value: you can copy it, and keep it for as long as you like. An operation returns a small handle (`VZEffects::Result`), and the last one is drawn if you don't choose another. A list of effects would be simpler, but can't draw a shadow behind its own source, for example.

### An effect becomes shader passes when it's drawn

The graph only says what should happen (`std::variant` in `VZEffects::Node`). `VZEffectDrawing::getPlan()` turns it into passes when the size in pixels is known, so a recording stays sharp at every scale. That's also why an exported SVG still has the original filters. It works out which part is visible, and uses a lower resolution if an effect needs too many pixels.

### You don't have to give an effect its size

Vezel works out the area of every result, for example three times sigma around a blur. With SVG you have to choose that area yourself, and a blur gets cut off if it's too small. Only `flood()`, `tile()` and `turbulence()` need an area, because they would be endless without one. An empty drawing has no area either, so a shadow or blur of it draws nothing.

- The area is rounded to whole pixels with a tolerance of 0.01 pixel. Without that, a rounding error could add a row of pixels, and an exported drawing got a different size from the original
- A convolution spreads its input, so its result is larger. That only works with transparent edges (`EdgeMode::none`), which is the default for apps. SVG files use `duplicate`, as in the standard, and then the result keeps the size of the input

### Effects use sRGB, and SVG files use linear colours

That's the standard for SVG, but on other drawings it makes a blur or a mix look different from what designers and CSS expect. `setColourSpace()` changes it. A result that several effects use gets converted at most once.

### An effect has limits

A shader gets 64 values of four numbers (`maxValues`). That's enough for a transfer table with 48 entries, and a kernel with 224. A longer table is sampled when it's drawn, but exported completely. A larger kernel does nothing. Turbulence has at most 9 octaves, because more of them are smaller than a colour step.

### The contents of an effect only get a plain colour from outside

They're recorded separately, with the current colour, font and image quality. A gradient or an image that was set before isn't passed on. Set it inside of the drawing.

### Shadows and effects only share their buffer

On the CPU, both use `VZEffectMath::Buffer`. They also shared the code that reads between pixels for a while, but that made the masks of large shadows 10% slower. Now a shadow prepares a whole row at once, and large masks are still 6% slower than before (717 → 763 µs, M4 Pro). A shadow also has its own blur, because it has to [look like the ones in plugdata](#shadows-look-like-the-ones-in-plugdata-and-not-like-a-gaussian-blur).

# SVG

### Vezel reads SVG with its own code

It's written from the specification. Code from plugdata wasn't possible, because that came from a GPLv3 project. NanoSVG was used for a while, but it turns a file into separate shapes, which doesn't work for groups, masks and filters. Without it, the code went from 5,225 to 2,306 lines. JUCE's XML parser isn't used either: our first own parser was 2.5 to 3 times as fast. There's no separate XML class, which is a matter of taste (`readSVG()` in `VZSVG.cpp`).

### A small SVG file can't take all memory or time

With nested `<use>` elements, CSS variables or long selectors, a file of 1 KB could hang the app or fill its memory. So there are limits that a normal file doesn't reach: 200,000 elements, 100 levels, 50 million tries to match a selector, 50 MB of text from CSS variables, and 100 million pixels for patterns. Above a limit, the rest is missing or has no style.

At most 64 effects can be inside each other, because Metal draws on a thread of macOS with a stack of only 512 KB. Elements next to each other with a blend mode also count, because each one blends with a drawing of everything before it.

### Chrome decides how sizes and paths from CSS work

Vezel follows Chrome, also where Chrome ignores them. It leaves out scripts, `:hover`, `calc()` and the layout of HTML. With JUCE it does draw the text of HTML, which is enough for diagrams from draw.io. Without JUCE it doesn't, because that needs text on more than one line. `drawSVG()` reads the file every time. It's a drawing function, so use a `VZComponentPainter` that caches if you draw an image often.

### Filters have their own shader, and share its source with the CPU

Custom shaders can't read images, so they can't do filters. The shader is only compiled when a filter needs it, which takes about 60 ms with Metal and 200 ms with OpenGL (M4 Pro). `VEZEL_EFFECT_SHADER` in `VZEffects.cpp` is compiled as Metal, GLSL and C++. So JUCE's renderers give the same result, with little code.

### An exported drawing gets its filters from the recording

`createSVG()` works out the XML of a filter from the recorded effects, when it writes the file. Before, `drawSVG()` saved that XML already while it recorded, but only if a flag said that the drawing was for an SVG. So a recording that was made for the screen lost its filters in an SVG. This took 137 more lines, and exporting a filter went from 1.18 to 0.98 ms (M4 Pro). That was before the effects worked on any drawing, which replaced a part of it.

### A blur makes the image smaller first

`VZEffectDrawing::addBlur()` does that until the radius (sigma) is at most 4 pixels, and enlarges the result smoothly. The limit is the same on the CPU and the GPU. 48 small blurs took the GPU 8.1 → 0.45 ms, and JUCE's renderers 4,000 → 12 ms. It stays within about 2 colour steps of an exact blur (M4 Pro).

### Fonts inside an SVG use a private function of JUCE

With the public function of JUCE 9, a damaged font can crash the app, and a font replaces the system font with the same name everywhere. `VZTypefaceLoader` avoids that, but a new version of JUCE can break it. It would be better to fix this in JUCE.

### Text and filters are only worked out once

Measuring and drawing share the same layout (`TextLayout`), and CSS filters become a list of effects directly, without making SVG elements first. This was also meant to make the code shorter, which didn't work: it saved four lines. We kept it for the speed, 2.14 → 1.41 ms for effects and 3.72 → 1.87 ms for text (M4 Pro, Metal).

# Tests and benchmarks

### JUCE is measured directly, and not through Vezel

Every scene is compiled twice, for `VZGraphics` and for a small class around `juce::Graphics` (`JUCECanvas`). So the numbers of JUCE have nothing of Vezel in them, except for SVG images. A requirement of this project, to compare with plain JUCE and other JUCE renderers.

### Correct drawing and speed are in separate files

`RenderingTests.cpp` only checks if everything is drawn correctly, and everything about speed is in `Benchmarks.cpp`. That includes the checks for unnecessary work (`--check`), although those pass or fail like a test. A requirement of this project.

### Always compare images as well

Most tests use a fake GPU (`TestBackend.h`), so they don't run the shaders. They all passed while OpenGL drew 50 of 56 scenes wrong on the UHD 630. So also use `--verify`, which compares every scene with JUCE, or `--capture` before and after a change. `testPixels()` does run the real shaders, but it only prints a message if the GPU doesn't work.

### The same tests run with and without JUCE, and on iOS

There are two sets of types, and testing only one had already hidden a mistake. `SharedTests.h` has what works for both. iOS only lets an app on the screen use the GPU, so there the same tests run inside of a small app (`TestMain.h`, `run-ios.sh`).

### The GPU is kept busy, and also measured at 60 frames per second

A GPU that has little to do lowers its clock, and then the same frame takes up to 3 times as long. So `keepGPUBusy()` gives it other work between frames, only on macOS and iOS. On the RTX 4070 SUPER, `overdraw` took 7.19 ms at a low clock and 0.84 ms at full speed, so don't compare GPU times between devices.

But drawing one frame right after the other can also mislead. 2,500 connections seemed to go from 14.6 to 84 ms on the UHD 630, which looked like the largest problem we had. At the pace of the display, it was 14.5 against 14.1 ms. So measure with `--fps=60` too before you decide, `--report` does both. With OpenGL, the benchmarks also wait for each frame (`glFinish()`), so they can't show if an app would have to wait for a texture that is still in use.

### A difference only counts if it's larger than 2%

With `--versus`, two renderers take turns, and the 95% range has to exclude 1 over at least 5 rounds. Two separate runs (`--baseline`) can be more than 10% different without any change, so include something that you didn't change. Every scene first draws at least 4 frames, because kept pixels need that. Without it, slow GPUs measured a cache that was still empty.

# Ideas that didn't work

These aren't in the code. Look here before you try something similar.

| Idea | What we measured | Where |
|---|---|---|
| Distance fields for small shapes, not only for text | A star of 24 pixels took 62 ns, 45 ns with kept pixels, and 181 ns from its curves. Rounds off corners | Device not recorded |
| Straight lines instead of curves in the path shader | No faster, and 1.13 times as long for large labels. The average error went from 0.43 to 4.28 | M4 Pro, Metal |
| Cells that follow slanted edges | 22% less GPU time in one scene on the Pi and 18% on the RTX, the same in the others. 50 more lines, and 21% more CPU time for a huge path that changes | Raspberry Pi 4, RTX 4070 SUPER |
| Extra bands that end at horizontal edges | 9% less GPU time in a scene with text, 1.5 times the CPU time for letters | M4 Pro |
| Bands that share their list of curves, like Slug | 1 to 25% less data, 11 to 15% more time for new paths, no gain on the GPU | M4 Pro, Metal |
| One shape for each arc, like vger | 0.093 ms on the GPU, 0.078 ms with lines | M4 Pro |
| Reading 4 curves at once | 0 to 3%, and 7% in one scene with OpenGL | M4 Pro |
| A shader for paths with only straight lines | At most 5% | M4 Pro, Metal |
| Taking the samples for overlaps in 2 or 4 groups | `moving-paths` 0.78 → 0.93 and 1.19 ms | M4 Pro |
| Separate draw calls for fills and other shapes | 10% less GPU time, 30% more CPU time | M4 Pro, Metal |
| A smaller OpenGL shader for paths on Intel | 2,500 connections 86 → 115 ms, one frame right after the other | UHD 630 |
| Only looking for hidden pixels if something is behind a shape | 19 to 41% less GPU time for widgets, dialogs and components on the UHD 630, but lines and cables 11 to 13% slower on Windows | UHD 630, Windows PC |
| The opaque inside of paths also hides what is behind it | Up to 42% slower | M4 Pro |
| The render thread leaves out draw calls outside of the repainted area | No difference, the GPU already skips them almost for free | M4 Pro |
| Triangle lists without any unused parts | No gain on the GPU, 3% more CPU time. Smaller chunks did help later | M4 Pro |
| Splitting large draw calls with Metal | 7 to 14% faster with triangles, no difference since paths are drawn from curves | M4 Pro |
| Keeping the OpenGL context active on Windows | 9% less of a CPU core, but another OpenGL window went from 144 to 2 frames per second. Belongs in JUCE | Windows PC |
| Ignoring vsync on Windows unless the window fills the screen | 144 frames per second with and without it | Windows PC |
| Telling macOS which part of a window changed (`setDirtyRect:`) | No gain to see, but too much noise to be sure. It's a private API | M4 Pro |
| Leaving out a `saveState()` and `restoreState()` with nothing in between | 23% less CPU time in one scene, which is only about 0.02 ms. Makes recording more complicated | M4 Pro |
| A plain memory copy for the tiles of the threaded renderer | 5% of 1.7 ms, because it mostly waits for memory | M4 Pro |
| Only keeping a path when it's drawn for the second time | Not measured. Was for cables that change in every frame, and the current cache doesn't need it | |
| Combining all paths in a tile, like nanovgXC once did | Not measured. nanovgXC removed it because it was slightly slower | |
| Newer parts of C++, such as `std::simd` and `std::function_ref` | Not measured. Apple's library doesn't have most of them, so Vezel stays on C++20 | |

# Optimisations that weren't worth their code

These worked, and were in the code for a while. But they gained too little, or only helped in rare cases, so Vezel is shorter without them.

| Optimisation | Lines | What it gained |
|---|---|---|
| A shader for lines with an uneven scale, which gives them their width before the transform. The idea came from UVI's JUCE renderer for Metal | 103 | 37% less time with Metal and 41% less with OpenGL, if the scale changes in every frame (M4 Pro). Less exact, and the first line took about 40 ms to compile the shader |
| Keeping the pixels of labels in the threaded renderer | 154 | 1,200 labels that stay in place: 2.05 → 1.06 ms (M4 Pro). All benchmarks together took 2.5% less time on a Ryzen 7 3700X and 4% less on a Raspberry Pi 4, with moving text as the largest gain (29.9 → 24.6 and 94 → 60 ms). It needed its own loop to blend them, because JUCE's function was 4 times slower |
| Remembering the fallback font of each character, because JUCE makes a new typeface every time | 31 | Never measured. Only matters for new text, and not with plugdata's version of JUCE |
| Copying only the changed pixels to the window on Linux with JUCE 8, through GLX | 27 | Nothing that we could measure |
| Always reading both points of an edge on OpenGL ES | 13 | 3 to 7% less GPU time in five scenes (Raspberry Pi 4). Never measured on another ES device, and up to 59% slower with OpenGL on the HD 4400 |
| Preparing new paths with less work in `VZPathEncoder` | 25 | New paths: 5% faster (M4 Pro), 1.2% (Core i7-4600U) |

# Known differences that we accept

### In how it looks

- A few pixels where edges cross are still wrong: 36 and 37 in our comparison with the two fill rules, which were 178 and 210
- If two edges of a path are in the same place, and each covers only a part of the pixel, the pixel can have the wrong strength. That follows from the limit of 1.01 pixels in `getPathCoverage()`
- A path that needs more than 2,097,152 points isn't drawn at all. With OpenGL, the limit is lower if textures can't be 8,192 pixels high. A star with 8,192 points was too much, because its long edges cross so many bands
- Circles of a few pixels are less accurate, also with `VEZEL_ACCURATE_EDGES`
- JUCE's software renderer only has a few colour steps in a gradient that ends in a very small circle. Vezel draws it smoothly on purpose
- A tiled image can't be larger than the largest texture, and emoji can have a slightly different size and place than with Core Graphics
- An exported SVG doesn't have the blend modes of JUCE's images. Those inside of an SVG image from `drawSVG()` do work

### In speed

- **Slow GPUs**: a good CPU renderer can be faster there. Blend2D on all cores took on average 0.4 times as long as Vezel with OpenGL on the Raspberry Pi 4, and 0.6 times on the HD 4400. Vezel was faster on the other three computers
- **Text that changes in every frame**: 1,000 new labels take 5.2 ms on an M4 Pro, and Skia Ganesh 0.8 ms. Nearly all of it is JUCE's text layout. Skia only places one letter after the other in this test
- **Raspberry Pi 4**: JUCE's software renderer takes on average 2.4 times as long as Vezel, but Vezel was slower in 18 of 68 scenes, up to 4.6 times. Those have large or complicated paths, and need another way to draw curves on that GPU. Of the 13 common scenes, only the level meters were slower
- **UHD 630 with thousands of objects**: slower than the older version with triangles. 16,000 objects took 8.8 → 23.6 ms with OpenGL, and 7.9 → 10.0 ms with Metal (8.3 → 11.5 in another run). With 2,000 they were about the same. Later changes do less work for each shape, but this wasn't measured again
- **OpenGL on Macs**: small problems that only exist there are left alone, because Metal is the default. Cables take the render thread 6 to 10 ms with OpenGL on Intel Macs, and less than 1 ms with Metal

# Choices without a known reason

Nobody wrote down why these are the way they are. So they may be good places to look for improvements, but measure them first.

| Choice | Where |
|---|---|
| Colours are blended in 8 bits, without gamma correction. JUCE does the same, but that isn't written down as the reason | `VZShaders.cpp` |
| Text takes 4 samples for each pixel on every GPU, and has no hinting or LCD rendering. Below 2 pixels, text is too dark | `sampleGlyph()` |
| Images that get smaller are a bit sharper than normal (a bias of -0.5), which can flicker. Not on OpenGL ES | `sampleImage()` |
| Lines use the large shader with Metal on all GPUs that aren't from Apple. Only Intel was measured, not AMD | `VZBackendMetal.mm`, `draw()` |
| Shaders are always compiled when the app runs, also Vezel's own ones with Metal | `VZBackendMetal.mm`, `compile()` |
| Metal has two frames on the way to the GPU, where three is usual. It waits at most 500 ms for each when a window closes | `numFrames`, `waitUntilIdle()` |
| OpenGL writes points and uniforms into buffers that the GPU can still be using, so the driver has to solve that. It also keeps a copy of all points on the CPU | `VZBackendGL.cpp` |
| The ring buffer has no protection against overwriting a frame that the GPU still draws, once it has its largest size | `addPoints()` |
| Paths, kept pixels and images are only compared by a 64-bit hash. Two shapes with the same hash would draw the wrong one | `VZPathCache`, `VZTileCache` |
| At most 8 areas are repainted separately. They're combined if that adds fewer than 64x64 pixels. For Metal it's 400x400, because a copy takes about as long as that | `addArea()`, `takeDamage()` |
| The bands of a path are horizontal or vertical, whichever is less work. That adds a second case to the shader | `makeCells()`, `SWAPPED` |
| A line can't be wider than 1,000 logical pixels | `getVisibleWidth()` |
| A layer with more than 32 shapes always gets a texture. Comparing more "isn't worth the time", without a number | `hasOverlap()` |
| Textures of layers are as wide as the window, or wider if a filter needs more. Their height has steps of 256 pixels, and they stay for 120 frames | `VZBackend.cpp` |
| Every emoji has its own texture, so each needs its own draw call and large ones are blurry. It has 128 pixels per em, but an image from the font can keep its own size | `getGlyphShape()` |
| The width of a line has 8 steps for every doubling, to choose its number of parts | `getLine()` |
| The shadow of a path is at most 2,048 pixels. Its spread makes the shape larger from the middle, instead of moving the edges | `addPath()` |
| All shadows are blurred on the CPU | `getBlurred()` |
| The threaded renderer uses at most 4 threads and half of the CPU cores | `VZThreadedRenderer` |
| Without JUCE, every frame draws the whole window. OpenGL also copies the framebuffer of the app in and out | `VZContext::endFrame()` |
| Without JUCE, a font from memory is copied | `createFromData()` |
| Without JUCE, Vezel has its own code to write PNG images | `encodePNG()` in `VZTypes.cpp` |
| A minimised window is checked every 200 ms (not on Linux), and a window waits for OpenGL for 50 checks of 100 ms before it uses a fallback. JUCE doesn't tell us, but the numbers have no reason | `recordFrame()`, `timerCallback()` |
| SVG: about 100 embedded fonts are kept, and then all of them go. Filters of a rotated element are calculated upright, which makes them softer | `VZEmbeddedFonts`, `loadTypeface()`, `getPlan()` |
