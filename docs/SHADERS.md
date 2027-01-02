# Writing shaders for Vezel

A shader has a name, a Metal version, an OpenGL version, and a fallback:

```cpp
static constexpr auto circleSource = R"(
vec4 circle()
{
    return getColour(0) * getCoverage(length(getPosition()) - getExtent().x);
}
)";

static VZShader const circle("circle", circleSource, circleSource, [](VZGraphics& g, VZShader::Shape const& shape, VZShader::Parameters const& parameters) {
    g.setColour(parameters.colours[0]);
    g.fillEllipse(shape.area);
});

g.fillWithShader(circle, { 10.0f, 10.0f, 50.0f, 50.0f }, { { juce::Colours::orange } });
```

- The source needs a function with the same name as the shader, that returns a premultiplied colour. It can have more functions, but with other names than those of Vezel. Every shader is compiled on its own, so it can't use the functions of another one: put what they share in a string that you add to both.
- The fallback draws with JUCE's renderers, the software renderer and in SVG images. It's also used if the source for the current renderer is empty or doesn't compile. Vezel finds that out when it draws the shader for the first time, so that frame leaves it out. The window then repaints itself with the fallback, but if you use a `VZContext`, you have to draw the next frame yourself. You find the compile error in the log, with line numbers of your own source.
- You can create a shader at any time, and delete it when you don't draw it anymore. Keep it for as long as you use it, because every new one has to be compiled again. So don't make one in `paint()`: if it doesn't compile, the window keeps repainting and never draws the fallback. The frame that draws it for the first time waits for that, which can take a second on a slow device like a Raspberry Pi.
- `strokeWithShader()` draws along a path. The GPU follows its curves and keeps them in its memory, also when the line moves, rotates or zooms a bit with `addTransform()`. You can keep the same `std::shared_ptr<Path>`, so it doesn't get copied. Don't change the path after you've drawn it, because the render thread can still use it.
- `fillWithShader()` can leave out a rectangle, the `hole`. That's faster for a shape that is empty in the middle, such as an outline.
- Every draw can have 4 colours and 8 numbers. Shaders can't read images yet.
- Clipping, transforms and opacity work without doing anything for it. Shapes with the same shader are drawn together, so many small ones are still fast.

Metal knows the GLSL names `vec2`, `vec3`, `vec4`, `ivec4`, `mat2` and `mat3`, so one source often works for both. The OpenGL version is also used for OpenGL ES 3, where you have to write `1.0` instead of `1` for a `float`. You can use the normal math functions, and these:

| Function | |
| --- | --- |
| `getColour(i)` | A colour from the parameters, premultiplied |
| `getValue(i)` | A number from the parameters |
| `getPosition()` | From the middle of the area, before the transform. For strokes: in the coordinates of the path |
| `getExtent()` | Half of the size of the area |
| `getScale()` | How much the transform enlarges it, without the scale of the display |
| `getLinePosition()` | For strokes: x goes from -0.5 to 0.5 across the line, y is the distance from the start, in thicknesses. There's half a thickness of extra space at both ends, to draw your own line ends |
| `getLineLength()` | For strokes: the length, in thicknesses. If a path has more than one line, each of them has its own start and length |
| `getLineThickness()` | For strokes: in physical pixels |
| `getCoverage(distance)` | Antialiased edge: 1 where the distance is negative, 0 where it's positive. Leave some space around your shape for it |
| `sdRoundedRect(position, extent, radius)` | Distance to a rounded rectangle |
| `sdSegment(position, a, b)` | Distance to a line |
| `getDashes(position, period, size)` | Dashes with round ends, for strokes |

[demo.h](../example/demo.h) has bigger examples: northern lights, a planet, neon knobs and glowing cables.

## Coming from Shadertoy

Many shaders from [Shadertoy](https://www.shadertoy.com) only need a few extra lines, if they don't use images or buffers:

```cpp
static constexpr auto wavesSource = R"(
#define iResolution vec3(getExtent() * 2.0, 1.0)
#define iTime getValue(0)

// Put the other functions of the shader here

vec4 waves()
{
    vec2 fragCoord = getPosition() * vec2(1.0, -1.0) + getExtent();
    vec4 fragColor;

    // And what's in mainImage() here, for example:
    vec2 uv = fragCoord / iResolution.xy;
    float wave = 0.5 + 0.2 * sin(uv.x * 9.0 + iTime);
    fragColor = vec4(mix(vec3(0.1, 0.2, 0.5), vec3(0.3, 0.8, 0.9), smoothstep(wave, wave + 0.02, uv.y)), 1.0);

    return vec4(fragColor.rgb, 1.0);
}
)";
```

- Give the time in seconds as the first number: `g.fillWithShader(waves, area, { {}, { time } })`. Vezel only draws when something changes, so repaint for as long as it has to move. You can do the same for `iMouse`, with two more numbers.
- This is for `fillWithShader()`. `iResolution` and `fragCoord` are in the coordinates of your component, not in pixels.
- Metal doesn't know `in`, `out`, `inout`, `mat4`, `ivec3`, `inversesqrt()`, `radians()`, `lessThan()` and arrays like `float[3](1.0, 2.0, 3.0)`. Leave out `in`, and let a function return its result instead of using `out`.
- OpenGL ES doesn't convert whole numbers, so write `2.0 * x` instead of `2 * x`.
- Check the license of a shader before you use it. Many don't allow commercial use.
