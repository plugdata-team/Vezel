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

- The source needs a function with the same name as the shader, that returns a premultiplied colour. It can have more functions, but all shaders are compiled together, so their names have to be unique.
- The fallback draws with JUCE's renderers and in SVG images. It's also used if the source for the current renderer is empty or doesn't compile. You find the compile error in the log, with line numbers of your own source.
- **Create all shaders before the first `VZSurface`**, by making them global or static. If you're too late, there's a message in the log, `isRegistered()` returns false, and it always draws the fallback.
- `strokeWithShader()` draws along a path. For the fastest drawing, keep the `std::shared_ptr<Path>` and don't change the path.
- Every draw can have 4 colours and 8 numbers. Shaders can't read images yet.
- Clipping, transforms and opacity work without doing anything for it. Shaders are drawn together with everything else, so many small ones are still fast.

Metal knows the GLSL names `vec2`, `vec3`, `vec4`, `ivec4`, `mat2` and `mat3`, so one source often works for both. You can use the normal math functions, and these:

| Function | |
| --- | --- |
| `getColour(i)` | A colour from the parameters, premultiplied |
| `getValue(i)` | A number from the parameters |
| `getPosition()` | From the middle of the area, in logical pixels |
| `getExtent()` | Half of the size of the area |
| `getScale()` | How much the transform enlarges it, without the scale of the display |
| `getLinePosition()` | For strokes: x goes from -0.5 to 0.5 across the line, y is the distance from the start, in thicknesses |
| `getLineLength()` | For strokes: the length, in thicknesses |
| `getLineThickness()` | For strokes: in physical pixels |
| `getCoverage(distance)` | Antialiased edge: 1 where the distance is negative, 0 where it's positive. Leave some space around your shape for it |
| `sdRoundedRect(position, extent, radius)` | Distance to a rounded rectangle |
| `sdSegment(position, a, b)` | Distance to a line |
| `getDashes(position, period, size)` | Dashes with round ends, for strokes |

[PlugdataShaders.h](example/PlugdataShaders.h) has bigger examples: a connection cord, object flags, corner handles and a glow.
