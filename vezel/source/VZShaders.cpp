/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on NanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

// The shader that draws everything, for both Metal and OpenGL. It's written in GLSL, and Metal gets the types and functions that
// have another name there. OpenGL compiles it once per stage, with VERTEX_SHADER or FRAGMENT_SHADER defined, and these options:
// PATHS         if there are cells of paths, other shapes are faster without this
// SINGLE_CALL   for drawing one call. The GPU can load its uniforms ahead of time, which is faster for big fills
// SIMPLE        for colours, layers and tiles. Some GPUs run most of the shader for every pixel, also if the paint doesn't need it
// SOLID_COLOUR  for filling with one colour
// OPAQUE_AREAS  for the rectangles from VZBackend::fillOpaque()
// FLAT_CALLS    if the vertex shader has to pass on the uniforms, because it takes too long to read them for every pixel
// EFFECTS       for the passes of VZEffects
// POINT_BUFFER  if the points are in a buffer instead of a normal texture
// VECTOR_CALLS  if the driver can't read single numbers from an array of structs
// CUSTOM_SHADER is the function of a VZShader, which then draws everything
// Metal compiles all of it at once, and has a function for each of the other options
// CUSTOM_FUNCTIONS is where getShaderSource() puts the source of a VZShader, and EFFECT_FUNCTIONS is for the one in VZEffects.cpp
static constexpr auto shaderSource = R"(
#ifdef __METAL_VERSION__
#include <metal_stdlib>
using namespace metal;

#ifndef CUSTOM_SHADER // that only needs its own fragment shader
#define VERTEX_SHADER
#endif
#define FRAGMENT_SHADER
#define dFdx dfdx
#define dFdy dfdy
#define getPoint(index) points[index]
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

float atan(float y, float x) { return atan2(y, x); }

vec4 texture(sampler2D t, vec2 pos) { return t.image.sample(t.settings, pos); }
vec4 texture(sampler2D t, vec2 pos, float offset) { return t.image.sample(t.settings, pos, bias(offset)); }
vec4 textureLod(sampler2D t, vec2 pos, float lod) { return t.image.sample(t.settings, pos, level(lod)); }
vec4 texelFetch(sampler2D t, ivec2 pos, int lod) { return t.image.read(uint2(pos), lod); }
uint2 textureSize(sampler2D t, int lod) { return uint2(t.image.get_width(lod), t.image.get_height(lod)); }
#elif defined(GL_ES)
precision highp float;
precision highp int;
#define noperspective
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
#define CONICAL_RAMP 11
#define PIXEL_IMAGE 12
#define LAYER 13
#define SHADOW 14

// Mirrors VZTransform, with padding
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

#ifndef VECTOR_CALLS
#define getCall(index) calls[index]
#endif

vec2 transformPoint(Transform t, vec2 p)
{
    return vec2(p.x * t.mat00 + p.y * t.mat01 + t.mat02, p.x * t.mat10 + p.y * t.mat11 + t.mat12);
}

// How large a pixel is before the transform, horizontally and vertically. If it's rotated, this is a square with the same size
vec2 getPixelSize(Transform t, vec4 view)
{
    vec2 size = view.xy * view.zw;
    return vec2(length(vec2(t.mat11, t.mat01) * size), length(vec2(t.mat10, t.mat00) * size)) / abs(t.mat00 * t.mat11 - t.mat01 * t.mat10);
}

#ifdef __METAL_VERSION__
constant bool isSimple [[function_constant(0)]];
#elif defined(SIMPLE)
const bool isSimple = true;
#else
const bool isSimple = false;
#endif

// From a VZColour, with premultiplied alpha
vec4 convertColour(int argb)
{
#ifdef __METAL_VERSION__
    vec4 colour = unpack_unorm4x8_to_float(uint(argb)).bgra;
#else
    vec4 colour = vec4((argb >> 16) & 0xFF, (argb >> 8) & 0xFF, argb & 0xFF, (argb >> 24) & 0xFF) / 255.0f;
#endif
    return vec4(colour.rgb * colour.a, colour.a);
}

// What gets drawn later is closer, all of these are exact with 24 bits. See VZBackend::fillOpaque()
float getDepth(int order)
{
#ifdef __METAL_VERSION__
    return 1.0f - float(order) / 16777216.0f;
#else
    return 1.0f - float(order) / 8388608.0f; // starts at -1 instead of 0
#endif
}

#ifndef __METAL_VERSION__
#ifndef OPAQUE_AREAS
#ifdef VECTOR_CALLS
layout(std140) uniform Calls {
    vec4 calls[CALLS_PER_BLOCK * 10];
};

Transform getTransform(int i)
{
    vec4 a = calls[i], b = calls[i + 1];
    return Transform(a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w);
}

Uniforms getCall(int index)
{
    int i = index * 10;
    vec4 a = calls[i + 5], b = calls[i + 6];
    return Uniforms(getTransform(i), getTransform(i + 2), floatBitsToInt(calls[i + 4]), a.xy, a.z, floatBitsToInt(a.w), b.xy, b.z, b.w, calls[i + 7], getTransform(i + 8));
}
#else
layout(std140) uniform Calls {
    Uniforms calls[CALLS_PER_BLOCK];
};
#endif
#endif

// The size of the target in logical pixels, and 1 / its size in physical pixels
uniform vec4 view;

// Mirrors VZPathPoint. OpenGL 3.2 and ES 3 can only read this many of them from a texture
#ifdef POINT_BUFFER
uniform samplerBuffer points;
#define getPoint(index) texelFetch(points, index)
#else
uniform highp sampler2D points;

vec4 getPoint(int index)
{
    uint i = uint(index), n = uint(POINTS_PER_ROW); // unsigned, because that divides faster
    return texelFetch(points, ivec2(i % n, i / n), 0);
}
#endif
#endif

// Mirrors VZCellFlags, the last one is only for the shaders
#define SWAPPED 2
#define ONLY_LINES 4
#define OVERLAPS 8
#define ROTATED 16

#ifdef __METAL_VERSION__
struct VertexOutput {
    vec4 gl_Position [[position]];
    vec4 texCoords [[center_no_perspective]], localPos [[center_no_perspective]];
    ivec2 cell [[flat]];
    int callIndex [[flat]];
};
#endif

#if defined(VERTEX_SHADER) && !defined(OPAQUE_AREAS)
#    ifdef __METAL_VERSION__
#        define OUT(name) result.name
#        define FINISH return result
#    else
noperspective out vec4 texCoords, localPos;
flat out ivec2 cell;
flat out int callIndex;
#        ifdef FLAT_CALLS
flat out ivec4 callColours;
flat out vec4 callScissor, callSize, callValues;
#        endif

#        define OUT(name) name
#        define FINISH return
#    endif

// Mirrors VZGeometry::Kind
#    define QUADS 0
#    define LINE 1
#    define CELLS 2
#    define WIDE_LINE 3

// Only custom shaders draw wide lines, and apart from those they only draw quads. In Metal they all share one vertex shader
#    ifdef __METAL_VERSION__
constant bool drawsWideLines = true, drawsPaths = true;
#    elif defined(CUSTOM_SHADER)
const bool drawsWideLines = true, drawsPaths = false;
#    else
const bool drawsWideLines = false, drawsPaths = true;
#    endif

// Mirrors VZLineFlags
#    define LINE_START 1
#    define LINE_END 2
#    define CORNER 4
#    define PART 8
#    define HIDDEN 16
#    define PART_COUNT 32

// Mirrors VZLineStyle
#    define MITERED 1
#    define ROUND_JOINT 2
#    define SQUARE_CAP 4
#    define ROUND_CAP 8
#    define SEPARATE 16

// The left side of a line that goes in this direction
vec2 getNormal(vec2 d)
{
    return vec2(d.y, -d.x);
}

float getTurn(vec2 a, vec2 b)
{
    return a.x * b.y - a.y * b.x;
}

// From the normals on both sides of a corner to where the edges meet
vec2 getMiter(vec2 a, vec2 b)
{
    vec2 sum = a + b;
    return sum * (2.0f / max(dot(sum, sum), 0.0067f));
}

// Moves the points before the line gets its width, so that stays the same
#    define getLinePoint(i) transformPoint(getCall(index).transform, getPoint(i).xy)

// The direction and speed of a curve, from its start, control and end points
vec2 getSlope(vec4 p01, vec4 p23, float t)
{
    float s = 1.0f - t;
    return 3.0f * (s * s * (p01.zw - p01.xy) + 2.0f * s * t * (p23.xy - p01.zw) + t * t * (p23.zw - p23.xy));
}

// The length of a curve until t, the same as VZWideLineEncoder::getLength()
float getCurveLength(vec4 p01, vec4 p23, float t)
{
    vec4 position = vec4(0.1834346425f, 0.5255324099f, 0.7966664774f, 0.9602898565f), weight = vec4(0.3626837834f, 0.3137066459f, 0.2223810345f, 0.1012285363f);
    float result = 0.0f, middle = t * 0.5f;
    for (int i = 0; i < 4; i++)
        result += weight[i] * (length(getSlope(p01, p23, middle - middle * position[i])) + length(getSlope(p01, p23, middle + middle * position[i])));
    return result * middle;
}

// After the transform
vec2 getDirection(Transform t, vec2 d)
{
    return normalize(vec2(d.x * t.mat00 + d.y * t.mat01, d.x * t.mat10 + d.y * t.mat11));
}

)" // MSVC can't have more than 16380 characters in one string
R"(
// Has no vertices, only 64 numbers for every chunk of a shape: some parts that are behind each other in the points, with four corners each.
// See VZBackend::arrange()
#    ifdef __METAL_VERSION__
vertex VertexOutput vertexShader(uint gl_VertexID [[vertex_id]], constant vec4& view [[buffer(0)]], constant Uniforms* calls [[buffer(1)]],
    device const vec4* points [[buffer(2)]], constant int& firstChunk [[buffer(3)]])
{
    VertexOutput result;
#    else
#        ifdef GL_ES
uniform int firstChunk;
#        endif

void main()
{
#        ifndef GL_ES
    int firstChunk = 0; // gl_VertexID starts at the base vertex instead, which OpenGL ES 3.0 doesn't have
#        endif
#    endif
    vec4 chunk = getPoint(firstChunk + int(gl_VertexID) / 64);
    int part = int(gl_VertexID) % 64 / 4, id = int(gl_VertexID) % 4, index = int(chunk.x), first = int(chunk.y), kind = int(chunk.z) % 4;
    vec2 pos = vec2(0.0f);
    vec4 coords = vec4(0.5f, 1.0f, 0.0f, 0.0f);
    OUT(callIndex) = index;
#    ifdef FLAT_CALLS
    callColours = getCall(index).colours;
    callScissor = vec4(getCall(index).scissorExtent, getCall(index).scissorRadius, float(getCall(index).type & 0xFF));
    callSize = vec4(getCall(index).extent, getCall(index).strokeMultiplier, getCall(index).lineLength);
    callValues = getCall(index).values;
#    endif
    OUT(cell) = ivec2(0);

    if (part >= int(chunk.z) / 4) {
        // This chunk has fewer parts than the others, so there's nothing to draw
    } else if (drawsWideLines && kind == WIDE_LINE) {
        // A part of a curve, see VZWideLineEncoder. Its corners are also those of the next part. The end of the chunk can be past the end of the curve
        Transform t = getCall(index).transform;
        vec4 p01 = getPoint(first), p23 = getPoint(first + 1), neighbours = getPoint(first + 2), info = getPoint(first + 3);
        float current = min(info.y + float(int(gl_VertexID) % 64 / 2), info.z), u = current / info.z, s = 1.0f - u, side = id % 2 == 0 ? 1.0f : -1.0f;
        bool isStart = current == 0.0f;
        vec2 slope = getSlope(p01, p23, u), next = isStart ? neighbours.xy : neighbours.zw;
        vec2 d = getDirection(t, dot(slope, slope) == 0.0f ? p23.zw - p01.xy : slope), offset = getNormal(d);
        float halfWidth = (getCall(index).strokeMultiplier - 0.5f) * view.x * view.z;

        // The length of the line, and the position across and along it with space for a round cap on both sides. All of it in line thicknesses
        coords.yzw = vec3(info.w * getCall(index).lineLength, -0.5f * side, (info.x + getCurveLength(p01, p23, u)) * getCall(index).lineLength);
        pos = transformPoint(t, s * s * s * p01.xy + 3.0f * s * s * u * p01.zw + 3.0f * s * u * u * p23.xy + u * u * u * p23.zw);
        if (isStart || current == info.z) {
            if (dot(next, next) == 0.0f) {
                pos += (isStart ? -halfWidth : halfWidth) * d;
                coords.w += isStart ? -0.5f : 0.5f;
            } else {
                offset = getMiter(offset, getNormal(getDirection(t, next)));
            }
        }
        pos += offset * side * halfWidth;
    } else if (!drawsPaths || kind != LINE) {
        vec4 area = getPoint(first + part * 2), info = getPoint(first + part * 2 + 1);
        bool isRight = id % 2 == 0, isBottom = id > 1;
        if (drawsPaths && kind == CELLS) {
            Transform t = getCall(index).transform;
            vec2 size = getPixelSize(t, view);
            int flags = int(info.w);
            bool isSwapped = (flags & SWAPPED) != 0;
            if (info.y == 0.0f && getCall(index).lineLength != 0.0f && (int(info.z) & 1) == 0)
                area = vec4(0.0f); // a hole, with the even-odd rule

            bool isRotated = (t.mat01 != 0.0f || t.mat10 != 0.0f) && (t.mat00 != 0.0f || t.mat11 != 0.0f);
            if (info.y == 0.0f && !isRotated) {
                flags = 0; // completely inside, so it's a normal rectangle
            } else {
                // The top left of the pixel and the size of the path, in pixels
                coords = vec4(vec2(isRight ? area.z : area.x, isBottom ? area.w : area.y) / size - 0.5f, 1.0f / size);
                if (isSwapped)
                    coords = coords.yxwz;
            }
            if (isRotated) {
                // Rounding would leave gaps between bands, so make them a bit larger. The fragment shader finds out which one a pixel is in
                coords.xy = isSwapped ? area.xz : area.yw;
                area += (isSwapped ? vec4(-1.0f, 0.0f, 1.0f, 0.0f) : vec4(0.0f, -1.0f, 0.0f, 1.0f)) * (0.02f * size.xyxy + abs(area) * 1.5e-7f);
                flags += ROTATED;
            }
            // Smaller is faster, so these are packed. See VZPathPoint for the limits
            OUT(cell) = ivec2((int(chunk.w) + int(info.x)) | (flags << 24), min(int(info.y), 0xFFFF) | (int(info.z) * 0x10000));
        } else {
            coords.xy = vec2(isRight ? info.z : info.x, isBottom ? info.w : info.y);
        }
        pos = transformPoint(getCall(index).transform, vec2(isRight ? area.z : area.x, isBottom ? area.w : area.y));
    } else {
        // A straight part of a line, or a part of a corner or a cap
        int current = first + part;
        vec4 point = getPoint(current);
        int flags = int(point.w), style = int(getCall(index).values.w);
        float fringe = view.x * view.z, width = getCall(index).strokeMultiplier * fringe; // from the middle to the outside of the fringe
        bool isRoundCap = (style & ROUND_CAP) != 0, isSeparate = (style & SEPARATE) != 0;
        float capLength = isRoundCap ? 0.0f : (style & SQUARE_CAP) != 0 ? width - fringe : -0.5f * fringe;
        float side = id % 2 == 0 ? width : -width;
        coords.x = id % 2 == 0 ? 0.0f : 1.0f;

        if ((flags & HIDDEN) == 0) {
            // Everything that touches a corner or a cap gets its position from the same calculation. If it's a bit different, rounding leaves gaps
            bool isPart = (flags & PART) != 0, isEnd = isPart ? (flags & LINE_START) == 0 : id > 1;
            bool isCap = (flags & (isEnd ? LINE_END : LINE_START)) != 0;
            int corner = isPart ? current - int(point.x) : isEnd ? current + 1 : current;
            vec4 cornerPoint = getPoint(corner);
            vec2 p = getLinePoint(corner);
            vec2 d1 = normalize(p - getLinePoint(isCap && !isEnd ? corner : corner - 1)), d2 = normalize(getLinePoint(isCap && isEnd ? corner : corner + 1) - p);
            vec2 n1 = getNormal(d1), n2 = getNormal(d2), miter = getMiter(n1, n2);
            vec2 d = isEnd ? d1 : -d2, offset = isEnd ? n1 : n2;
            float size = side, forward = 0.0f;

            if (!isPart) {
                // The start and then the end of a straight part, first on the left side. Almost straight parts can meet in the middle, and so
                // can the inside of a corner if nothing gets drawn twice
                if (isCap)
                    forward = capLength;
                else if ((int(cornerPoint.w) & CORNER) == 0 || (isSeparate && getTurn(n1, n2) * side < 0.0f))
                    offset = miter;
            } else if (isCap && !isRoundCap) {
                forward = capLength + (id > 1 ? fringe : 0.0f);
                coords.y = id > 1 ? 0.0f : 1.0f;
            } else {
                vec2 n = isEnd ? n1 : -n2, next = isCap ? -n : n2;
                bool turnsLeft = !isCap && getTurn(n, next) < 0.0f;
                float u = turnsLeft ? 1.0f : 0.0f;
                size = turnsLeft ? -width : width;
                coords.x = u;

                if (id == 1) {
                    // Rounding never puts the centre exactly on the edge of the straight part, which leaves gaps. So this goes over it a bit, or
                    // stays next to it if nothing gets drawn twice
                    offset = normalize((isCap ? -d : d2) - d);
                    size = isSeparate ? (isCap ? -0.02f : 0.0f) * fringe : 0.02f * fringe;
                    coords.x = 0.5f;
                } else if (point.y < 0.0f) {
                    // What is in between the straight parts and the other parts of this corner or cap
                    bool isMiter = id == 2 && !isCap;
                    offset = id == 0 ? n : isMiter ? miter : next;
                    size = isMiter ? -size : size;
                    coords.x = id == 0 || (id == 3 && !isCap) ? u : 1.0f - u;
                } else {
                    // Two triangles between the centre and three points around the outside
                    float around = point.y + (id == 0 ? 0.0f : id == 3 ? 1.0f : 0.5f), count = float(flags / PART_COUNT);
                    if (around == 0.0f) {
                        offset = n;
                    } else if (around == count) {
                        offset = next;
                    } else if (isCap || (style & ROUND_JOINT) != 0) {
                        float total = isCap ? 3.14159265f : atan(abs(getTurn(n, next)), dot(n, next)) * (turnsLeft ? -1.0f : 1.0f), angle = total * around / count, step = total * 0.5f / count;
                        offset = (n * cos(angle) - getNormal(n) * sin(angle)) * (1.0f + step * step / 12.0f); // as much outside of the circle as inside of it
                    } else {
                        vec2 middle = (n + next) * 0.5f;
                        float middleSize = dot(middle, middle), miterLimit = getCall(index).values.z;
                        offset = (style & MITERED) != 0 && middleSize * miterLimit * miterLimit >= 1.0f ? middle / middleSize : middle;
                    }
                }
            }
            pos = p + offset * size + d * forward;
        }
    }

    OUT(texCoords) = coords;
    OUT(localPos) = vec4(transformPoint(getCall(index).scissorTransform, pos), transformPoint(getCall(index).paintTransform, pos));
    pos += vec2(getCall(index).transform.extra1, getCall(index).transform.extra2);
    OUT(gl_Position) = vec4(2.0f * pos.x / view.x - 1.0f, 1.0f - 2.0f * pos.y / view.y, getDepth(getCall(index).type >> 8), 1.0f);
    FINISH;
}
#endif // VERTEX_SHADER
)" // MSVC can't have more than 16380 characters in one string
R"(
#ifndef CUSTOM_SHADER
// Fills with one colour, that already has its alpha in it
#ifdef __METAL_VERSION__
fragment vec4 solidFragmentShader(constant vec4& solidColour [[buffer(3)]])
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

// Rectangles with an opaque colour. They have two points: the position of their sides in pixels, and then the colour and the order
#ifdef __METAL_VERSION__
struct OpaqueVertex {
    vec4 gl_Position [[position]];
    int colour [[flat]];
};

vertex OpaqueVertex opaqueVertexShader(uint gl_VertexID [[vertex_id]], constant vec4& view [[buffer(0)]], device const vec4* points [[buffer(2)]], constant int& firstArea [[buffer(3)]])
{
    OpaqueVertex result;
#elif defined(VERTEX_SHADER) && defined(OPAQUE_AREAS)
uniform int firstArea;
flat out int colour;

#    define OUT(name) name
#    define FINISH return

void main()
{
#endif
#if defined(__METAL_VERSION__) || (defined(VERTEX_SHADER) && defined(OPAQUE_AREAS))
    int id = int(gl_VertexID) % 4, first = firstArea + int(gl_VertexID) / 4 * 2;
    vec4 area = getPoint(first), info = getPoint(first + 1);
    vec2 pos = vec2(id % 2 == 0 ? area.z : area.x, id > 1 ? area.w : area.y) * view.zw;
    OUT(colour) = int(info.x) | -0x1000000; // the fragment shader unpacks this, because four floats are slower
    OUT(gl_Position) = vec4(2.0f * pos.x - 1.0f, 1.0f - 2.0f * pos.y, getDepth(int(info.y)), 1.0f);
    FINISH;
}
#endif

#ifdef __METAL_VERSION__
fragment vec4 opaqueFragmentShader(OpaqueVertex in [[stage_in]])
{
    return convertColour(in.colour);
}
#elif defined(FRAGMENT_SHADER) && defined(OPAQUE_AREAS)
flat in int colour;
out vec4 outColour;

void main()
{
    outColour = convertColour(colour);
}
#endif

#if defined(__METAL_VERSION__) || (defined(FRAGMENT_SHADER) && defined(EFFECTS))
#    ifdef __METAL_VERSION__
struct EffectShader {
    constant vec4* values;
    sampler2D tex, tex2;
#    else
uniform sampler2D tex, tex2;
uniform vec4 values[64];
noperspective in vec4 localPos;
out vec4 outColour;
#    endif

// The first two values are the area of each input, from the middle of the first pixel to the middle of the last one. The third is
// where they are in their texture, and the fourth has the type of the effect
vec4 getInput(int index, vec2 pos)
{
    vec4 area = values[index];
    pos = clamp(pos, area.xy, area.zw) + (index == 0 ? values[2].xy : values[2].zw);
    vec2 size = index == 0 ? vec2(textureSize(tex, 0)) : vec2(textureSize(tex2, 0));
#    ifndef __METAL_VERSION__
    pos.y = size.y - pos.y; // OpenGL draws upside down
#    endif
    return index == 0 ? textureLod(tex, pos / size, 0.0f) : textureLod(tex2, pos / size, 0.0f);
}

vec4 getNoiseValue(float x, float y)
{
    return texelFetch(tex2, ivec2(int(x), int(y)), 0);
}

vec3 rgb(vec4 c)
{
    return c.rgb;
}

EFFECT_FUNCTIONS

#    ifdef __METAL_VERSION__
};

fragment vec4 effectShader(VertexOutput in [[stage_in]], constant vec4* values [[buffer(3)]], texture2d<float> image [[texture(0)]], texture2d<float> image2 [[texture(1)]], sampler settings [[sampler(0)]])
{
    return EffectShader { values, { image, settings }, { image2, settings } }.getEffect(int(values[3].x), floor(in.localPos.zw) + 0.5f);
}
#    else
void main()
{
    outColour = getEffect(int(values[3].x), floor(localPos.zw) + 0.5f);
}
#    endif
#endif
#endif // CUSTOM_SHADER

#if defined(FRAGMENT_SHADER) && !defined(SOLID_COLOUR) && !defined(OPAQUE_AREAS) && !defined(EFFECTS)
#    ifdef __METAL_VERSION__
// Inputs can't be global in Metal, so all functions are in a struct that has them
struct FragmentShader {
    constant Uniforms& uniforms;
    sampler2D tex;
    vec4 view;
    device const vec4* points;
    vec4 gl_FragCoord, texCoords, localPos;
    ivec2 cell;
    float pathCoverage;
#    else
uniform sampler2D tex;
uniform int singleCall;
noperspective in vec4 texCoords, localPos;
flat in ivec2 cell;
flat in int callIndex;
out vec4 outColour;
float pathCoverage;

#        ifdef FLAT_CALLS
flat in ivec4 callColours;
flat in vec4 callScissor, callSize, callValues;
Uniforms uniforms; // without the transforms, those are rarely needed
#            define uniformTransforms getCall(callIndex)
#        elif defined(SINGLE_CALL)
#            define uniforms getCall(singleCall)
#        else
#            define uniforms getCall(callIndex)
#        endif
#    endif
#    ifndef FLAT_CALLS
#        define uniformTransforms uniforms
#    endif

// fringeCoord  x is the coverage from 0 to 1 and back to 0 across a line, y the coverage at its ends. Text and shadows use it as texture coordinates
// scissorPos   the position relative to the scissor
// paintPos     the position relative to the paint
// cell...      its first curve, the number of curves, the winding on its left side and flags, which are 0 if this isn't a path
// pathCoverage how much of the pixel is inside of that path
#    define fringeCoord texCoords.xy
#    define scissorPos localPos.xy
#    define paintPos localPos.zw
#    define cellStart (cell.x & 0xFFFFFF)
#    define cellCurves (cell.y & 0xFFFF)
#    define cellWinding (cell.y >> 16)
#    define cellFlags (cell.x >> 24)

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

// How much a distance changes over one pixel
float getPixelDistance(float d)
{
    return max(length(vec2(dFdx(d), dFdy(d))), 2e-6f);
}

// How much of the pixel is inside of an edge. The distance is in pixels and negative on the inside, `change` is the direction in which it gets larger
float getEdgeCoverage(float d, vec2 change)
{
#    if ACCURATE_EDGES
    change = max(abs(change) / max(length(change), 2e-6f), vec2(1e-4f));
    float depth = max((change.x + change.y) * 0.5f - abs(d), 0.0f); // how far the edge is past the first corner of the pixel
    float corner = min(depth, min(change.x, change.y)), area = corner * (depth - 0.5f * corner) / (change.x * change.y);
    return d < 0.0f ? 1.0f - area : area;
#    else
    return clamp(0.5f - d, 0.0f, 1.0f);
#    endif
}

// Turns the distance to an edge into 1 inside and 0 outside, with a pixel of antialiasing in between
float getCoverage(float d)
{
    return getEdgeCoverage(d / getPixelDistance(d), vec2(dFdx(d), dFdy(d)));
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
    if (cellFlags != 0)
        return pathCoverage;
    float slope = uniforms.strokeMultiplier;
#    if ACCURATE_EDGES
    if (slope == 0.0f)
        return 1.0f; // this isn't a line
    float pos = (fringeCoord.x * 2.0f - 1.0f) * slope, side = slope - 0.5f; // in pixels, from the middle of the line
    vec2 change = vec2(dFdx(pos), dFdy(pos));
    if (abs(pos) > side - 0.7072f)
        return (getEdgeCoverage(pos - side, change) - getEdgeCoverage(pos + side, change)) * min(1.0f, fringeCoord.y);
#    endif
    return min(1.0f, (1.0f - abs(fringeCoord.x * 2.0f - 1.0f)) * slope) * min(1.0f, fringeCoord.y);
}

vec4 sampleRow(vec3 x, float y, vec3 weights)
{
    return textureLod(tex, vec2(x.x, y), 0.0f) * weights.x + textureLod(tex, vec2(x.y, y), 0.0f) * weights.y + textureLod(tex, vec2(x.z, y), 0.0f) * weights.z;
}

vec4 textureMitchellNetravali(vec2 pos, vec2 texSize)
{
    vec2 texel = floor(pos * texSize - 0.5f) + 0.5f;
    vec2 f = pos * texSize - texel;

    // The weights of 4 texels in each direction, with B = 1/2 and C = 1/6
    vec2 w0 = (0.5f + f * (-2.5f + f * (3.5f - 1.5f * f))) / 6.0f;
    vec2 w2 = (0.5f + f * (2.5f + f * (8.5f - 6.5f * f))) / 6.0f;
    vec2 w3 = f * f * (1.5f * f - 1.0f) / 6.0f;
    vec2 w12 = 1.0f - w0 - w3;

    // Sample both middle texels at once with bilinear filtering, so 9 samples are enough
    vec2 p0 = (texel - 1.0f) / texSize, p12 = (texel + w2 / w12) / texSize, p3 = (texel + 2.0f) / texSize;
    vec3 x = vec3(p0.x, p12.x, p3.x), weights = vec3(w0.x, w12.x, w3.x);
    return sampleRow(x, p0.y, weights) * w0.y + sampleRow(x, p12.y, weights) * w12.y + sampleRow(x, p3.y, weights) * w3.y;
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
        return index == 4 ? uniformTransforms.scissorTransform.extra1 : uniformTransforms.scissorTransform.extra2;
    return index == 6 ? uniformTransforms.paintTransform.extra1 : uniformTransforms.paintTransform.extra2;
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
    return 1.0f / length(vec2(uniformTransforms.paintTransform.mat00, uniformTransforms.paintTransform.mat10));
}

// Across the line from -0.5 to 0.5, and along it from the start. Both in line thicknesses, it sticks out by 0.5 at both ends
vec2 getLinePosition()
{
    return texCoords.zw;
}

// In line thicknesses
float getLineLength()
{
    return texCoords.y;
}

// In physical pixels
float getLineThickness()
{
    return uniforms.strokeMultiplier * 2.0f - 1.0f;
}

CUSTOM_FUNCTIONS

// Only radial gradients have a radius. A repeating ramp needs the unclamped position.
float getGradientPosition()
{
    float radius = uniforms.values.x;
    float d = radius > 0.0f ? length(paintPos) - radius : paintPos.y - uniforms.extent.y;
    return d / uniforms.values.y + 0.5f;
}

float getRampPosition(float t)
{
    if (uniforms.colours[2] == 1)
        return abs(t - 2.0f * floor(t * 0.5f + 0.5f));
    return uniforms.colours[2] == 2 ? t - floor(t) : clamp(t, 0.0f, 1.0f);
}

// Hides the steps between two colours that are almost the same. It adds up to half a step of noise. The GPU clamps colours before it
// blends them, so what gets below 0 makes the alpha higher instead. Otherwise black shadows would still have steps
vec4 dither(vec4 colour)
{
    float noise = (fract(dot(gl_FragCoord.xy, vec2(0.7548776662f, 0.5698402910f))) - 0.5f) / 255.0f;
    return vec4(colour.rgb + noise, colour.a - min(colour.g + noise, 0.0f));
}

// Where the largest circle between the first and the last one goes through this pixel, or -1 if there is none
float getConicalPosition()
{
    vec2 d = uniforms.extent; // between the centres
    float radius = uniforms.values.x, growth = uniforms.values.y;
    float a = dot(d, d) - growth * growth, b = dot(paintPos, d) + radius * growth, c = dot(paintPos, paintPos) - radius * radius;
    float root = b * b - a * c;
    if (root < 0.0f)
        return -1.0f;
    root = sqrt(root);
    vec2 t = abs(a) < 1e-4f * dot(d, d) ? vec2(c / (2.0f * b)) : vec2(b + root, b - root) / a;
    t = vec2(max(t.x, t.y), min(t.x, t.y));
    if (radius + t.x * growth >= 0.0f)
        return getRampPosition(t.x);
    return radius + t.y * growth >= 0.0f ? getRampPosition(t.y) : -1.0f;
}

vec4 getLayerColour()
{
    ivec2 pos = ivec2(paintPos);
#    ifndef __METAL_VERSION__
    pos.y = textureSize(tex, 0).y - 1 - pos.y; // OpenGL draws upside down
#    endif
    return texelFetch(tex, pos, 0) * getColour(0) * strokeMask(); // white with an opacity, or the colour of a tile
}

// These are apart from the others, because more cases in one switch make everything slower
vec4 getRareColour(int type, vec4 innerColour)
{
    vec2 extent = uniforms.extent;

    switch (type) {
    case GRADIENT_TEXT:
        return mix(innerColour, getColour(1), clamp(getGradientPosition(), 0.0f, 1.0f)) * sampleGlyph(fringeCoord);
    case COLOUR_RAMP: // the image has a size of 256x256
        return textureLod(tex, vec2(getRampPosition(getGradientPosition()) * 255.0f + 0.5f, float(uniforms.colours[1]) + 0.5f) / 256.0f, 0.0f) * innerColour.a * strokeMask();
    case CONICAL_RAMP: {
        float position = getConicalPosition();
        return position < 0.0f ? vec4(0.0f) : textureLod(tex, vec2(position * 255.0f + 0.5f, float(uniforms.colours[1]) + 0.5f) / 256.0f, 0.0f) * innerColour.a * strokeMask();
    }
    case PIXEL_IMAGE:
        return texelFetch(tex, ivec2(clamp(paintPos, vec2(0.0f), extent - 1.0f)), 0) * innerColour.a * strokeMask();
    case LAYER:
        return getLayerColour();
    case SHADOW:
        return innerColour * textureLod(tex, fringeCoord, 0.0f).r;
    }
    return vec4(0.0f);
}

)" // MSVC can't have more than 16380 characters in one string
R"(
vec4 getPaintColour()
{
    vec2 extent = uniforms.extent;
    float radius = uniforms.values.x, feather = uniforms.values.y;
    vec4 innerColour = getColour(0);

    switch (uniforms.type & 0xFF) {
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
        float d = sdRoundedRect(paintPos, extent, radius);
        vec2 change = vec2(dFdx(d), dFdy(d));
#    if ACCURATE_EDGES // dFdx(d) is wrong if the next pixel is on the other side of a small shape
        vec2 corner = abs(paintPos) - extent + radius;
        vec2 direction = max(corner.x, corner.y) > 0.0f ? normalize(max(corner, vec2(0.0f))) : corner.x > corner.y ? vec2(1.0f, 0.0f) : vec2(0.0f, 1.0f);
        direction *= step(vec2(0.0f), paintPos) * 2.0f - 1.0f;
        change = vec2(dot(dFdx(paintPos), direction), dot(dFdy(paintPos), direction));
#    endif
        float pixelDistance = max(length(change), 2e-6f);
        return mix(getColour(1), innerColour, getEdgeCoverage((d + 1.0f) / pixelDistance, change)) * getEdgeCoverage(d / pixelDistance, change);
    }
    case DASHED_LINE:
        return innerColour * getDashes(paintPos, radius, 0.45f);
    case DOT_GRID: {
        // Dots that are only on a major column or row are regular, dots on neither are hidden
        float spacing = extent.x, majorInterval = feather;
        vec2 dotIndex = floor(paintPos / spacing + 0.5f);
        vec2 major = step(abs(dotIndex - floor(dotIndex / majorInterval + 0.5f) * majorInterval), vec2(0.5f));
        float d = length(paintPos - dotIndex * spacing) - radius;
        float coverage = clamp(0.5f - d / fwidth(paintPos.x), 0.0f, 1.0f) * max(major.x, major.y);
        vec4 dotColour = (major.x * major.y > 0.5f ? getColour(2) : innerColour) * coverage;
        return getColour(1) * (1.0f - dotColour.a) + dotColour;
    }
    case GRADIENT:
        return dither(mix(innerColour, getColour(1), clamp(getGradientPosition(), 0.0f, 1.0f))) * strokeMask();
    case IMAGE:
        if (uniforms.colours[3] != 0)
            return getRareColour(uniforms.colours[3], innerColour);
        return sampleImage(paintPos / extent) * innerColour.a * strokeMask();
    case ALPHA_IMAGE:
        return innerColour * texture(tex, paintPos / extent).r * strokeMask();
    }
    return vec4(0.0f);
}

// Where a curve that only goes in one direction reaches a position on one axis, from 0 to 1. The position is 0 in `c`
float findPosition(float a, float b, float c, float direction, float fallback)
{
    float slope = b + sign(direction) * sqrt(max(b * b - a * c, 0.0f));
    return slope != 0.0f ? clamp(-c / slope, 0.0f, 1.0f) : fallback;
}

// Where an edge is at four heights
vec4 getPositions(vec2 p0, vec2 p1, vec2 p2, bool isLine, vec4 y)
{
    vec2 d = p2 - p0;
    vec4 c = p0.y - y;
    if (isLine)
        return p0.x - c * (d.y != 0.0f ? d.x / d.y : 0.0f);

    vec2 a = p0 - 2.0f * p1 + p2, b = p1 - p0;
    vec4 slope = b.y + sign(d.y) * sqrt(max(b.y * b.y - a.y * c, vec4(0.0f)));
    vec4 t = clamp(-c / (slope + (vec4(1.0f) - abs(sign(slope))) * 1e-9f), vec4(0.0f), vec4(1.0f));
    return (a.x * t + 2.0f * b.x) * t + p0.x;
}

vec4 getInside(vec4 winding)
{
    winding = abs(winding);
    return uniforms.lineLength != 0.0f ? mod(winding, 2.0f) : min(winding, vec4(1.0f)); // even-odd or non-zero
}

// Where edges overlap, their areas can't be added up: that counts some parts of the pixel more than once. This looks at 16 positions, four
// at each height, to find out how much that is. It only needs the edges that touch the pixel, and the winding before them
float getOverlapCoverage(float area, float sum, vec2 pixel, vec2 scale, int first, int last, int winding)
{
    vec4 y = vec4(0.125f, 0.375f, 0.625f, 0.875f), x = vec4(0.5f, 2.5f, 1.5f, 3.5f) / 16.0f;
    vec4 w0 = vec4(float(winding)), w1 = w0, w2 = w0, w3 = w0;
    bool isLine = (cellFlags & ONLY_LINES) != 0;
    for (int i = first; i <= last; i++) {
        vec4 p01 = getPoint(cellStart + (isLine ? i : i * 2));
        vec2 p0 = p01.xy * scale - pixel, p1 = p01.zw * scale - pixel, p2 = isLine ? p1 : getPoint(cellStart + i * 2 + 1).xy * scale - pixel;
        if (max(p0.y, p2.y) <= 0.0f || min(p0.y, p2.y) >= 1.0f)
            continue;

        vec4 crossed = step(vec4(p0.y), y) - step(vec4(p2.y), y), position = getPositions(p0, p1, p2, isLine, y);
        w0 += crossed * step(position, x);
        w1 += crossed * step(position, x + 0.25f);
        w2 += crossed * step(position, x + 0.5f);
        w3 += crossed * step(position, x + 0.75f);
    }

    vec4 lows = min(min(w0, w1), min(w2, w3)), highs = max(max(w0, w1), max(w2, w3));
    float low = min(min(lows.x, lows.y), min(lows.z, lows.w)), high = max(max(highs.x, highs.y), max(highs.z, highs.w));
    if (high - low < 1.5f)
        return area;

    vec4 one = vec4(1.0f);
    if (uniforms.lineLength == 0.0f && low * high >= 0.0f) // if everything goes the same way around, the rest of the area is still exact
        return clamp(sum - dot(max(abs(w0), one) + max(abs(w1), one) + max(abs(w2), one) + max(abs(w3), one) - 4.0f, one / 16.0f), 0.0f, 1.0f);
    return dot(getInside(w0) + getInside(w1) + getInside(w2) + getInside(w3), one / 16.0f);
}

// The centre of the pixel in the coordinates of the path. The calculation is the same for every cell, so a pixel is always in exactly one band
vec2 getCentre()
{
    Transform t = uniformTransforms.transform;
    vec2 d = gl_FragCoord.xy;
#    ifndef __METAL_VERSION__
    d.y = 1.0f / view.w - d.y; // OpenGL draws upside down
#    endif
    d = d * view.xy * view.zw - vec2(t.mat02 + t.extra1, t.mat12 + t.extra2);
    return vec2(t.mat11 * d.x - t.mat01 * d.y, t.mat00 * d.y - t.mat10 * d.x) / (t.mat00 * t.mat11 - t.mat01 * t.mat10);
}

// Antialiasing means that a pixel at the edge gets as much colour as the part of it that is inside. This calculates exactly how much that
// is, instead of estimating it with a few samples. For example, with an edge that goes down through the pixel, and one that goes up:
//
//     +---|-----+             +-------|-+             +---|---|-+
//     |   |#####|    minus    |       |#|    equals   |   |###| |
//     |   |#####|             |       |#|             |   |###| |
//     +---|-----+             +-------|-+             +---|---|-+
//
// It starts with the winding of the cell, which has the edges that are further to the left. If parts of the path overlap inside of the
// pixel, adding up their areas would count some of it twice, so only those pixels do use samples. See VZPathEncoder for the cells
float getPathCoverage()
{
    vec2 pixel = texCoords.xy, scale = texCoords.zw;
    if ((cellFlags & ROTATED) != 0) {
        vec2 centre = (cellFlags & SWAPPED) != 0 ? getCentre().yx : getCentre();
        if (centre.y < texCoords.x || centre.y >= texCoords.y)
            return 0.0f;
        pixel = centre * scale - 0.5f;
    }

    float area = float(cellWinding);
    bool onlyLines = (cellFlags & ONLY_LINES) != 0, hasOverlaps = (cellFlags & OVERLAPS) != 0;
    vec2 heights = vec2(0.0f), order = vec2(0.0f); // of the edges that go down and up, and how far those are apart at the top and bottom
    int first = cellCurves, last = -1, winding = cellWinding, windingAfter = 0; // which edges those are, and the winding of the others
    for (int i = 0; i < cellCurves; i++) {
        vec4 p01 = getPoint(cellStart + (onlyLines ? i : i * 2));
        vec2 p0 = p01.xy * scale - pixel, p2 = (onlyLines ? p01.zw : getPoint(cellStart + i * 2 + 1).xy) * scale - pixel;
        float top = clamp(p0.y, 0.0f, 1.0f), bottom = clamp(p2.y, 0.0f, 1.0f), height = bottom - top; // where it enters and leaves the pixel
        if (min(p0.x, p2.x) >= 1.0f)
            break; // curves are sorted by where they start, so the others are on the right too
        if (height == 0.0f)
            continue;

        vec2 d = p2 - p0;
        vec2 inside = vec2(0.0f); // where it enters and leaves the pixel
        float part; // how much it adds to the area
        if (max(p0.x, p2.x) <= 0.0f) {
            part = height;
        } else if (onlyLines) {
            // How much of the pixel is on the right side of the line, on average
            vec2 x = p0.x + (vec2(top, bottom) - p0.y) * d.x / d.y;
            inside = clamp(x, 0.0f, 1.0f);
            vec2 sums = min(x, 0.0f) + inside * (1.0f - 0.5f * inside);
            float width = x.y - x.x;
            part = height * (abs(width) > 0.001f ? (sums.y - sums.x) / width : 1.0f - inside.x);
        } else {
            // The part of the curve that is inside of the pixel
            vec2 p1 = p01.zw * scale - pixel, a = p0 - 2.0f * p1 + p2, b = p1 - p0, ends = clamp(vec2(p0.x, p2.x), 0.0f, 1.0f);
            float t1 = findPosition(a.y, b.y, p0.y - top, d.y, 0.0f), t2 = findPosition(a.y, b.y, p0.y - bottom, d.y, 1.0f);
            float u1 = p0.x == ends.x ? t1 : clamp(findPosition(a.x, b.x, p0.x - ends.x, d.x, 0.0f), t1, t2);
            float u2 = p2.x == ends.y ? t2 : clamp(findPosition(a.x, b.x, p0.x - ends.y, d.x, 1.0f), t1, t2), t = u2 - u1;
            vec2 start = clamp((a * u1 + 2.0f * b) * u1 + p0, vec2(0.0f), vec2(1.0f)), end = clamp((a * u2 + 2.0f * b) * u2 + p0, vec2(0.0f), vec2(1.0f));
            inside = vec2(start.x, end.x);
            float y1 = u1 > t1 ? start.y : top, y2 = u2 < t2 ? end.y : bottom;

            // What is next to a straight line, then the area between that and the curve, and then where the curve is on the left side of the pixel
            part = (y2 - y1) * (1.0f - (start.x + end.x) * 0.5f) - (b.x * d.y - b.y * d.x) * t * t * t / 3.0f;
            part += (p0.x < 0.0f ? y1 - top : 0.0f) + (p2.x < 0.0f ? bottom - y2 : 0.0f);
        }
        area += part;
        if (!hasOverlaps)
            continue;
        if (abs(height) < 1.0f || min(abs(part), abs(height - part)) > 0.0001f) {
            heights += max(vec2(height, -height), vec2(0.0f));
            order += height > 0.0f ? inside : -inside.yx;
            first = min(first, i);
            last = i;
            windingAfter = 0;
        } else if (last < 0) {
            winding += int(round(part)); // completely to the left or right of the pixel
        } else {
            windingAfter += int(round(part)); // the order is that of the whole band, so these can come later
        }
    }

    float sum = abs(area);
    area = uniforms.lineLength != 0.0f ? 1.0f - abs(mod(sum, 2.0f) - 1.0f) : min(sum, 1.0f); // even-odd or non-zero
    bool isCrossing = heights.x + heights.y > 1.01f && order.x * order.y < 0.0f; // the order at the top isn't that at the bottom
    return isCrossing || max(heights.x, heights.y) > 1.01f ? getOverlapCoverage(area, sum, pixel, scale, first, last, winding + windingAfter) : area;
}

// How much of the pixel is inside of the clip region
float getScissorCoverage()
{
    if (uniforms.scissorRadius < 0.0f)
        return 1.0f; // everything is inside
    if (uniforms.scissorRadius > 0.0f)
        return getCoverage(sdRoundedRect(scissorPos, uniforms.scissorExtent, uniforms.scissorRadius));

    vec2 x = dFdx(scissorPos), y = dFdy(scissorPos);
    vec2 coverage = clamp((uniforms.scissorExtent - abs(scissorPos)) / max(sqrt(x * x + y * y), vec2(2e-6f)) + 0.5f, vec2(0.0f), vec2(1.0f));
    return coverage.x * coverage.y;
}

vec4 shade(bool hasPaths)
{
#    ifdef CUSTOM_SHADER
    return CUSTOM_SHADER() * getScissorCoverage();
#    else
    pathCoverage = hasPaths && cellFlags != 0 ? getPathCoverage() : 1.0f;
    vec4 colour;
    if (isSimple)
        colour = (uniforms.type & 0xFF) == COLOUR ? getColour(0) * strokeMask() : getLayerColour();
    else
        colour = hasPaths && (uniforms.type & 0xFF) == COLOUR ? getColour(0) * strokeMask() : getPaintColour(); // most paths don't need the rest
    return colour * getScissorCoverage();
#    endif
}

#    ifdef __METAL_VERSION__
};

fragment vec4 fragmentShader(VertexOutput in [[stage_in]], constant vec4& view [[buffer(0)]], constant Uniforms* calls [[buffer(1)]], device const vec4* points [[buffer(2)]],
    texture2d<float> image [[texture(0)]], sampler settings [[sampler(0)]])
{
    return FragmentShader { calls[in.callIndex], { image, settings }, view, points, in.gl_Position, in.texCoords, in.localPos, in.cell, 1.0f }.shade(false);
}

#        ifndef CUSTOM_SHADER
fragment vec4 pathFragmentShader(VertexOutput in [[stage_in]], constant vec4& view [[buffer(0)]], constant Uniforms* calls [[buffer(1)]], device const vec4* points [[buffer(2)]],
    texture2d<float> image [[texture(0)]], sampler settings [[sampler(0)]])
{
    return FragmentShader { calls[in.callIndex], { image, settings }, view, points, in.gl_Position, in.texCoords, in.localPos, in.cell, 1.0f }.shade(true);
}

fragment vec4 singleFragmentShader(VertexOutput in [[stage_in]], constant vec4& view [[buffer(0)]], constant Uniforms& call [[buffer(3)]], device const vec4* points [[buffer(2)]],
    texture2d<float> image [[texture(0)]], sampler settings [[sampler(0)]])
{
    return FragmentShader { call, { image, settings }, view, points, in.gl_Position, in.texCoords, in.localPos, in.cell, 1.0f }.shade(false);
}
#        endif
#    else
void main()
{
#        ifdef FLAT_CALLS
    uniforms.colours = callColours;
    uniforms.scissorExtent = callScissor.xy;
    uniforms.scissorRadius = callScissor.z;
    uniforms.type = int(callScissor.w);
    uniforms.extent = callSize.xy;
    uniforms.strokeMultiplier = callSize.z;
    uniforms.lineLength = callSize.w;
    uniforms.values = callValues;
#        endif
#        ifdef PATHS
    outColour = shade(true);
#        else
    outColour = shade(false);
#        endif
}
#    endif
#endif // FRAGMENT_SHADER
)";

// For all built-in shaders, or for a custom one
static std::string getShaderSource(std::string const& customName = {}, std::string const& customSource = {})
{
    auto source = "#define ACCURATE_EDGES " + std::to_string(VEZEL_ACCURATE_EDGES) + "\n" + (customName.empty() ? "" : "#define CUSTOM_SHADER " + customName + "\n") + shaderSource;
    for (auto const& [name, code] : { std::pair<std::string, std::string_view>("CUSTOM_FUNCTIONS\n", customSource), { "EFFECT_FUNCTIONS\n", effectShaderSource } })
        source.replace(source.find(name), name.size(), code);
    return source;
}
