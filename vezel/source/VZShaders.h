/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on NanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once

// The shader that draws everything, for both Metal and OpenGL. It's written in GLSL, and Metal gets the types and functions that
// have another name there. OpenGL compiles it once per stage, with VERTEX_SHADER or FRAGMENT_SHADER defined, and these options:
// SINGLE_CALL   for drawing one call. The GPU can load its uniforms ahead of time, which is faster for big fills
// SOLID_COLOUR  for filling with one opaque colour
// Metal compiles all of it at once, and has a function for each of the options
// CUSTOM_FUNCTIONS and CUSTOM_CASES are where VZBackend::compileShaders() puts the source of every VZShader
static constexpr auto shaderSource = R"(
#ifdef __METAL_VERSION__
#include <metal_stdlib>
using namespace metal;

#define VERTEX_SHADER
#define FRAGMENT_SHADER
#define dFdx dfdx
#define dFdy dfdy
typedef float2 vec2;
typedef float3 vec3;
typedef float4 vec4;
typedef int2 ivec2;
typedef int4 ivec4;
typedef float2x2 mat2;
typedef float3x3 mat3;

struct sampler2D {
    texture2d<float> image;
    sampler settings;
};

// Unlike fmod(), the result is never negative
template<typename X, typename Y>
X mod(X x, Y y) { return x - y * floor(x / y); }

vec4 texture(sampler2D t, vec2 pos) { return t.image.sample(t.settings, pos); }
vec4 texture(sampler2D t, vec2 pos, float offset) { return t.image.sample(t.settings, pos, bias(offset)); }
vec4 textureLod(sampler2D t, vec2 pos, float lod) { return t.image.sample(t.settings, pos, level(lod)); }
vec4 texelFetch(sampler2D t, ivec2 pos, int lod) { return t.image.read(uint2(pos), lod); }
uint2 textureSize(sampler2D t, int lod) { return uint2(t.image.get_width(lod), t.image.get_height(lod)); }
#elif defined(GL_ES)
precision highp float;
precision highp int;
#endif

// Mirrors VZPaintType
#define GRADIENT 0
#define IMAGE 1
#define ALPHA_IMAGE 2
#define TEXT 3
#define ROUNDED_RECT 4
#define COLOUR 5
#define DOT_GRID 6
#define RECT 7
#define DASHED_LINE 8
#define GRADIENT_TEXT 9
#define COLOUR_RAMP 10
#define PIXEL_IMAGE 11
#define LAYER 12

// Mirrors juce::AffineTransform, with padding
struct Transform {
    float mat00, mat01, mat02, mat10, mat11, mat12, extra1, extra2;
};

// Mirrors VZBackend::Uniforms
struct Uniforms {
    Transform scissorTransform, paintTransform;
    ivec4 colours;
    vec2 scissorExtent;
    float scissorRadius;
    int type;
    vec2 extent;
    float strokeMultiplier, lineLength;
    vec4 values;
    Transform transform; // the extra values are where the layer is in its texture
};

vec2 transformPoint(Transform t, vec2 p)
{
    return vec2(p.x * t.mat00 + p.y * t.mat01 + t.mat02, p.x * t.mat10 + p.y * t.mat11 + t.mat12);
}

#ifndef __METAL_VERSION__
layout(std140) uniform Calls {
    Uniforms calls[CALLS_PER_BLOCK];
};
#endif

#ifdef VERTEX_SHADER
#    ifdef __METAL_VERSION__
struct Vertex {
    vec2 position [[attribute(0)]];
    vec4 tcoord [[attribute(1)]];
    uint call [[attribute(2)]];
};

struct VertexOutput {
    vec4 gl_Position [[position]];
    vec4 texCoords, localPos;
    uint callIndex [[flat]];
};

#        define IN(name) vert.name
#        define OUT(name) result.name
vertex VertexOutput vertexShader(Vertex vert [[stage_in]], constant vec2& viewSize [[buffer(1)]], constant Uniforms* calls [[buffer(2)]])
{
    VertexOutput result;
#    else
uniform vec2 viewSize;
in vec2 position;
in vec4 tcoord;
in uint call;
out vec4 texCoords, localPos;
flat out int callIndex;

#        define IN(name) name
#        define OUT(name) name
void main()
{
#    endif
    // One draw covers many calls, so every vertex has the index of its call
    int index = int(IN(call));
    vec2 pos = transformPoint(calls[index].transform, IN(position));
    OUT(callIndex) = index;
    // 1 is 1 << 14 in VZVertex, which arrives here as 0.5
    OUT(texCoords) = vec4(IN(tcoord).xy * 2.0f, IN(tcoord).zw);
    OUT(localPos) = vec4(transformPoint(calls[index].scissorTransform, pos), transformPoint(calls[index].paintTransform, pos));
    pos += vec2(calls[index].transform.extra1, calls[index].transform.extra2);
    OUT(gl_Position) = vec4(2.0f * pos.x / viewSize.x - 1.0f, 1.0f - 2.0f * pos.y / viewSize.y, 0.0f, 1.0f);
#    ifdef __METAL_VERSION__
    return result;
#    endif
}
#endif // VERTEX_SHADER

// Fills with one opaque colour
#ifdef __METAL_VERSION__
fragment vec4 solidFragmentShader(constant vec4& solidColour [[buffer(1)]])
{
    return solidColour;
}
#elif defined(FRAGMENT_SHADER) && defined(SOLID_COLOUR)
uniform vec4 solidColour;
out vec4 outColour;

void main()
{
    outColour = solidColour;
}
#endif

#if defined(FRAGMENT_SHADER) && !defined(SOLID_COLOUR)
#    ifdef __METAL_VERSION__
// Inputs can't be global in Metal, so all functions are in a struct that has them
struct FragmentShader {
    constant Uniforms& uniforms;
    sampler2D tex;
    vec4 texCoords, localPos;
#    else
uniform sampler2D tex;
uniform int singleCall;
in vec4 texCoords, localPos;
flat in int callIndex;
out vec4 outColour;

#        ifdef SINGLE_CALL
#            define uniforms calls[singleCall]
#        else
#            define uniforms calls[callIndex]
#        endif
#    endif

// fringeCoord  x is the coverage from 0 to 1 and back to 0 across a line, y the coverage at its ends. Text uses it as texture coordinates
// scissorPos   the position relative to the scissor
// paintPos     the position relative to the paint
#    define fringeCoord texCoords.xy
#    define scissorPos localPos.xy
#    define paintPos localPos.zw

vec4 convertColour(int argb)
{
    vec4 colour = vec4((argb >> 16) & 0xFF, (argb >> 8) & 0xFF, argb & 0xFF, (argb >> 24) & 0xFF) / 255.0f;
    return vec4(colour.rgb * colour.a, colour.a);
}

// The distance to the edge of a shape, negative on the inside
float sdRoundedRect(vec2 pt, vec2 ext, float rad)
{
    vec2 d = abs(pt) - (ext - vec2(rad));
    return min(max(d.x, d.y), 0.0f) + length(max(d, vec2(0.0f))) - rad;
}

float sdSegment(vec2 p, vec2 a, vec2 b)
{
    vec2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / dot(ba, ba), 0.0f, 1.0f);
    return length(pa - ba * h);
}

// Turns the distance to an edge into 1 inside and 0 outside, with some pixels of antialiasing in between
float getCoverage(float d, float numPixels)
{
    return clamp(0.5f - d / max(fwidth(d) * numPixels, 2e-6f), 0.0f, 1.0f);
}

float getCoverage(float d)
{
    return getCoverage(d, 1.0f);
}

// The length is that of a dash and the space behind it
float getDashes(vec2 pos, float dashLength, float thickness)
{
    vec2 start = vec2(0.0f, dashLength * 0.25f + thickness), end = vec2(0.0f, dashLength * 0.75f - thickness);
    return getCoverage(sdSegment(vec2(pos.x, mod(pos.y, dashLength)), start, end) - thickness);
}

// Stroke - from [0..1] to clipped pyramid, where the slope is 1px.
float strokeMask()
{
    return min(1.0f, (1.0f - abs(fringeCoord.x * 2.0f - 1.0f)) * uniforms.strokeMultiplier) * min(1.0f, fringeCoord.y);
}

float mitchell(float x, float B, float C)
{
    x = abs(x);
    if (x < 1.0f)
        return ((12.0f - 9.0f * B - 6.0f * C) * x * x * x + (-18.0f + 12.0f * B + 6.0f * C) * x * x + (6.0f - 2.0f * B)) / 6.0f;
    if (x < 2.0f)
        return ((-B - 6.0f * C) * x * x * x + (6.0f * B + 30.0f * C) * x * x + (-12.0f * B - 48.0f * C) * x + (8.0f * B + 24.0f * C)) / 6.0f;
    return 0.0f;
}

vec4 textureMitchellNetravali(vec2 pos, vec2 texSize)
{
    const float B = 1.0f / 2.0f;
    const float C = 1.0f / 6.0f;

    vec2 samplePos = pos * texSize;
    vec2 texPos1 = floor(samplePos - 0.5f) + 0.5f;
    vec2 f = samplePos - texPos1;

    // Calculate weights for 4 taps in each direction
    float wx[4], wy[4];
    for (int i = 0; i < 4; i++) {
        wx[i] = mitchell(f.x - float(i - 1), B, C);
        wy[i] = mitchell(f.y - float(i - 1), B, C);
    }

    // Sample both middle taps at once with bilinear filtering, so 9 samples are enough
    float wx12 = wx[1] + wx[2];
    float wy12 = wy[1] + wy[2];
    vec2 offset12 = vec2(wx[2] / (wx12 + 0.0001f), wy[2] / (wy12 + 0.0001f));

    vec2 texPos0 = (texPos1 - 1.0f) / texSize;
    vec2 texPos3 = (texPos1 + 2.0f) / texSize;
    vec2 texPos12 = (texPos1 + offset12) / texSize;

    vec4 result = vec4(0.0f);
    result += textureLod(tex, vec2(texPos0.x, texPos0.y), 0.0f) * wx[0] * wy[0];
    result += textureLod(tex, vec2(texPos12.x, texPos0.y), 0.0f) * wx12 * wy[0];
    result += textureLod(tex, vec2(texPos3.x, texPos0.y), 0.0f) * wx[3] * wy[0];
    result += textureLod(tex, vec2(texPos0.x, texPos12.y), 0.0f) * wx[0] * wy12;
    result += textureLod(tex, vec2(texPos12.x, texPos12.y), 0.0f) * wx12 * wy12;
    result += textureLod(tex, vec2(texPos3.x, texPos12.y), 0.0f) * wx[3] * wy12;
    result += textureLod(tex, vec2(texPos0.x, texPos3.y), 0.0f) * wx[0] * wy[3];
    result += textureLod(tex, vec2(texPos12.x, texPos3.y), 0.0f) * wx12 * wy[3];
    result += textureLod(tex, vec2(texPos3.x, texPos3.y), 0.0f) * wx[3] * wy[3];
    return result;
}

// Only interpolates smoothly when it's enlarged
vec4 sampleImage(vec2 pos)
{
#    ifdef GL_ES // Don't do extra interpolation on embedded platforms, it's too slow
    return texture(tex, pos);
#    else
    vec2 texSize = vec2(textureSize(tex, 0));
    if (max(length(dFdx(pos) * texSize), length(dFdy(pos) * texSize)) < 0.995f)
        return textureMitchellNetravali(pos, texSize);
    return texture(tex, pos, -0.5f);
#    endif
}

float sampleGlyph(vec2 pos)
{
    // Averages four samples per pixel
    vec2 dx = dFdx(pos) / 4.0f;
    vec2 dy = dFdy(pos) / 4.0f;
    vec4 distances = vec4(texture(tex, pos + dx + dy).r, texture(tex, pos + dx - dy).r, texture(tex, pos - dx + dy).r, texture(tex, pos - dx - dy).r);

    // How much the distance changes over half a pixel, the glyph atlas uses the same scale
    float range = (32.0f / 255.0f) * length(dFdx(pos) * vec2(textureSize(tex, 0))) * 0.5f;
    return dot(clamp((distances - 0.5f) / range + 0.5f, vec4(0.0f), vec4(1.0f)), vec4(0.25f));
}

// These are for custom shaders. The colours are premultiplied, and so is the result. Areas and paths are in the coordinates they get
// drawn in, before the transform

vec4 getColour(int index)
{
    return convertColour(uniforms.colours[index]);
}

float getValue(int index)
{
    if (index < 4)
        return uniforms.values[index];
    if (index < 6)
        return index == 4 ? uniforms.scissorTransform.extra1 : uniforms.scissorTransform.extra2;
    return index == 6 ? uniforms.paintTransform.extra1 : uniforms.paintTransform.extra2;
}

// From the middle of the area. In a path, this is the position where the path is drawn
vec2 getPosition()
{
    return paintPos;
}

// Half of the size of the area
vec2 getExtent()
{
    return uniforms.extent;
}

// How much the transform enlarges it, without the scale of the display
float getScale()
{
    return 1.0f / length(vec2(uniforms.paintTransform.mat00, uniforms.paintTransform.mat10));
}

// Across the line from -0.5 to 0.5, and along it from the start. Both in line thicknesses, it sticks out by 0.5 at both ends
vec2 getLinePosition()
{
    return vec2(texCoords.z, texCoords.w * uniforms.lineLength);
}

// In line thicknesses
float getLineLength()
{
    return uniforms.lineLength * 0.5f;
}

// In physical pixels
float getLineThickness()
{
    return uniforms.strokeMultiplier * 2.0f - 1.0f;
}

CUSTOM_FUNCTIONS

// From 0 to 1
float getGradientPosition()
{
    return clamp(sdRoundedRect(paintPos, uniforms.extent, uniforms.values.x) / uniforms.values.y + 0.5f, 0.0f, 1.0f);
}

// These are apart from the others, because more cases in one switch make everything slower
vec4 getRareColour(int type, vec4 innerColour)
{
    vec2 extent = uniforms.extent;

    switch (type) {
    case GRADIENT_TEXT:
        return mix(innerColour, getColour(1), getGradientPosition()) * sampleGlyph(fringeCoord);
    case COLOUR_RAMP: // the image has a size of 256x256
        return textureLod(tex, vec2(getGradientPosition() * 255.0f + 0.5f, float(uniforms.colours[1]) + 0.5f) / 256.0f, 0.0f) * innerColour.a * strokeMask();
    case PIXEL_IMAGE:
        return texelFetch(tex, ivec2(clamp(paintPos, vec2(0.0f), extent - 1.0f)), 0) * innerColour.a * strokeMask();
    case LAYER: {
        ivec2 pos = ivec2(paintPos);
#    ifndef __METAL_VERSION__
        pos.y = textureSize(tex, 0).y - 1 - pos.y; // OpenGL draws upside down
#    endif
        return texelFetch(tex, pos, 0) * innerColour.a * strokeMask();
    }
    }
    return vec4(0.0f);
}

vec4 getPaintColour()
{
    vec2 extent = uniforms.extent;
    float radius = uniforms.values.x, feather = uniforms.values.y;
    vec4 innerColour = getColour(0);

    switch (uniforms.type) {
    case COLOUR:
        return innerColour * strokeMask();
    case TEXT:
        return innerColour * sampleGlyph(fringeCoord);
    case RECT: {
        // Everything is in pixels, so this is how much of the pixel is inside
        vec2 coverage = clamp(extent + 0.5f - abs(paintPos), vec2(0.0f), min(extent * 2.0f, vec2(1.0f)));
        return innerColour * coverage.x * coverage.y;
    }
    case ROUNDED_RECT: {
        // The outline is 1 wide
        float d = sdRoundedRect(paintPos, extent, radius) - 0.04f;
        return mix(getColour(1), innerColour, getCoverage(d + 1.0f)) * getCoverage(d);
    }
    case DASHED_LINE:
        return innerColour * getDashes(paintPos, radius, 0.45f);
    case DOT_GRID: {
        // Dots that are only on a major column or row are regular, dots on neither are hidden
        float spacing = extent.x, majorInterval = feather;
        vec2 dotIndex = floor(paintPos / spacing + 0.5f);
        vec2 major = step(abs(dotIndex - floor(dotIndex / majorInterval + 0.5f) * majorInterval), vec2(0.5f));
        float d = length(paintPos - dotIndex * spacing) - radius - 0.04f;
        float coverage = clamp(0.5f - d / fwidth(paintPos.x), 0.0f, 1.0f) * max(major.x, major.y);
        vec4 dotColour = (major.x * major.y > 0.5f ? getColour(2) : innerColour) * coverage;
        return getColour(1) * (1.0f - dotColour.a) + dotColour;
    }
    case GRADIENT:
        return mix(innerColour, getColour(1), getGradientPosition()) * strokeMask();
    case IMAGE:
        if (uniforms.colours[3] != 0)
            return getRareColour(uniforms.colours[3], innerColour);
        return sampleImage(paintPos / extent) * innerColour.a * strokeMask();
    case ALPHA_IMAGE:
        return innerColour * texture(tex, paintPos / extent).r * strokeMask();
CUSTOM_CASES
    }
    return vec4(0.0f);
}

vec4 shade()
{
    return getPaintColour() * getCoverage(sdRoundedRect(scissorPos, uniforms.scissorExtent, uniforms.scissorRadius) - 0.04f);
}

#    ifdef __METAL_VERSION__
};

fragment vec4 fragmentShader(VertexOutput in [[stage_in]], constant Uniforms* calls [[buffer(0)]], texture2d<float> image [[texture(0)]], sampler settings [[sampler(0)]])
{
    return FragmentShader { calls[in.callIndex], { image, settings }, in.texCoords, in.localPos }.shade();
}

fragment vec4 singleFragmentShader(VertexOutput in [[stage_in]], constant Uniforms& call [[buffer(1)]], texture2d<float> image [[texture(0)]], sampler settings [[sampler(0)]])
{
    return FragmentShader { call, { image, settings }, in.texCoords, in.localPos }.shade();
}
#    else
void main()
{
    outColour = shade();
}
#    endif
#endif // FRAGMENT_SHADER
)";
