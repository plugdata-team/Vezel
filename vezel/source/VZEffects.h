/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once

#include "VZTypes.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <variant>
#include <vector>

class VZGraphics;

// A reusable graph for VZGraphics::drawWithEffects. Lengths are in drawing coordinates.
// Each operation returns a handle to its result. Only use handles from this graph.
class VZEffects {
public:
    class Result {
        friend class VZEffects;
        friend class VZGraphics;
        explicit Result(int const i)
            : index(i)
        {
        }

        int index;
    };

    enum class ColourSpace { sRGB, linearRGB };
    enum class BlendMode { normal, multiply, screen, overlay, darken, lighten, colourDodge, colourBurn,
        hardLight, softLight, difference, exclusion, hue, saturation, colour, luminosity };
    enum class Operator { over, in, out, atop, xorOp, lighter, arithmetic };
    enum class Channel { red, green, blue, alpha };
    enum class EdgeMode { none, duplicate, wrap };

    struct DropShadow {
        VZPoint<float> offset, sigma;
        VZColour colour;
    };

    struct Composite {
        Operator op = Operator::over;
        float k1 = 0, k2 = 0, k3 = 0, k4 = 0; // for arithmetic
    };

    struct Transfer {
        enum class Type { identity, table, discrete, linear, gamma };
        Type type = Type::identity;
        std::vector<float> table; // drawn with at most 48 entries
        float slope = 1, intercept = 0;
        float amplitude = 1, exponent = 1, offset = 0;
    };
    using ComponentTransfer = std::array<Transfer, 4>; // red, green, blue, alpha

    struct Convolution {
        int width = 0, height = 0;
        std::vector<float> kernel; // row by row, at most 224 entries
        float divisor = 0, bias = 0; // zero uses the sum of the kernel, or 1 if the sum is zero
        int targetX = -1, targetY = -1; // the middle if it's negative
        EdgeMode edges = EdgeMode::none; // with the other ones, the result isn't larger than the input
        bool preserveAlpha = false;

        bool isValid() const
        {
            return width > 0 && height > 0 && width <= 224 && height <= 224
                && kernel.size() <= 224 && static_cast<int>(kernel.size()) == width * height;
        }
    };

    struct Turbulence {
        VZPoint<float> frequency;
        int octaves = 1, seed = 0; // 0 to 9 octaves
        bool fractalNoise = false, stitch = false;
    };

    struct Lighting {
        enum class Light { distant, point, spot };
        Light light = Light::distant;
        VZColour colour = VZColours::white;
        float surfaceScale = 1, constant = 1;
        bool specular = false;
        float specularExponent = 1;
        float azimuth = 0, elevation = 0; // degrees
        std::array<float, 3> position {}, pointsAt {};
        float focus = 1, coneAngle = 90;
    };

    VZEffects()
    {
        nodes.reserve(4);
        nodes.emplace_back(); // the source
    }

    // A single blur, ready to draw.
    static VZEffects blur(float const sigma)
    {
        VZEffects effects;
        effects.blur(effects.source(), sigma);
        return effects;
    }

    Result source() const { return Result(0); }
    Result sourceAlpha() { return append({ Node::Alpha {}, 0 }); }
    Result blur(Result const input, float const sigma) { return blur(input, { sigma, sigma }); }
    Result blur(Result const input, VZPoint<float> const sigma) { return append({ Node::Blur { getPositive(sigma) }, input.index }); }
    Result offset(Result const input, VZPoint<float> const distance) { return append({ Node::Offset { distance }, input.index }); }
    Result dropShadow(Result const input, DropShadow const& shadow) { return append({ DropShadow { shadow.offset, getPositive(shadow.sigma), shadow.colour }, input.index }); }
    Result blend(Result const top, Result const bottom, BlendMode const mode) { return append({ mode, top.index, bottom.index }); }
    Result composite(Result const top, Result const bottom, Composite const& operation) { return append({ operation, top.index, bottom.index }); }
    Result displace(Result const input, Result const map, float const scale, Channel const x = Channel::alpha, Channel const y = Channel::alpha) { return append({ Node::Displacement { scale, x, y }, input.index, map.index }); }
    Result morphology(Result const input, VZPoint<float> const radius, bool const dilate) { return append({ Node::Morphology { getPositive(radius), dilate }, input.index }); }
    Result transfer(Result const input, ComponentTransfer functions) { return append({ std::make_shared<ComponentTransfer const>(std::move(functions)), input.index }); }
    Result lighting(Result const input, Lighting const& light) { return append({ light, input.index }); }
    Result flood(VZColour const colour, VZRectangle<float> const area) { return append({ Node::Flood { colour }, -1, -1, area }); }
    Result tile(Result const input, VZRectangle<float> const area) { return append({ Node::Tile {}, input.index, -1, area }); }

    // Four rows of five, including the bias
    Result colourMatrix(Result const input, std::array<float, 20> const& rows) { return append({ Node::Matrix { Node::Matrix::Type::matrix, { rows.begin(), rows.end() } }, input.index }); }

    // Returns the input if the dimensions or kernel size are invalid.
    Result convolve(Result const input, Convolution convolution)
    {
        if (!convolution.isValid())
            return input;
        if (convolution.targetX < 0)
            convolution.targetX = convolution.width / 2;
        if (convolution.targetY < 0)
            convolution.targetY = convolution.height / 2;
        return append({ std::move(convolution), input.index });
    }

    Result turbulence(Turbulence noise, VZRectangle<float> const area)
    {
        noise.octaves = std::clamp(noise.octaves, 0, 9);
        return append({ noise, -1, -1, area });
    }

    // Applies to subsequent operations. The source and final output are in sRGB.
    void setColourSpace(ColourSpace space) { linear = space == ColourSpace::linearRGB; }

private:
    friend struct VZEffectDrawing;
    friend class VZGraphics;

    struct Node {
        struct Source {
            std::shared_ptr<VZGraphics const> drawing;
            std::string href, aspectRatio, rendering;
        };
        struct Alpha { };
        struct Tile { };
        struct Mask { bool luminance; };
        struct Blur { VZPoint<float> sigma; };
        struct Offset { VZPoint<float> distance; };
        struct Morphology {
            VZPoint<float> radius;
            bool dilate;
        };
        struct Displacement {
            float scale;
            Channel x, y;
        };
        struct Flood { VZColour colour; };
        struct Matrix {
            enum class Type { matrix, saturate, hueRotate, luminanceToAlpha };
            Type type;
            std::vector<float> values;
        };

        using Functions = std::shared_ptr<ComponentTransfer const>;
        using Operation = std::variant<Source, Alpha, Tile, Mask, Blur, Offset, Morphology, Displacement, Flood,
            Matrix, Functions, DropShadow, Composite, BlendMode, Convolution, Turbulence, Lighting>;

        Operation op;
        int input = -1, second = -1; // -1 is transparent
        VZRectangle<float> area {}; // outside this region the result is transparent
        bool linear = false;

        template<typename T>
        bool is() const { return std::holds_alternative<T>(op); }
    };

    static VZPoint<float> getPositive(VZPoint<float> const p) { return { std::max(0.0f, p.x), std::max(0.0f, p.y) }; }

    Result append(Node node)
    {
        if (node.input >= static_cast<int>(nodes.size()) || node.second >= static_cast<int>(nodes.size())) {
            jassertfalse;
            return source();
        }
        node.linear = linear;
        nodes.push_back(std::move(node));
        return Result(static_cast<int>(nodes.size()) - 1);
    }

    std::vector<Node> nodes;
    bool linear = false;
};
