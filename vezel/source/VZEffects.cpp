/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <numeric>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <variant>
#include <vector>

static float toRadians(float const degrees) { return degrees * (std::numbers::pi_v<float> / 180.0f); }

// Just enough of GLSL to run the shader of the effects on the CPU
namespace VZEffectMath {
struct vec2 {
    vec2() = default;
    explicit vec2(float const v) : x(v), y(v) { }
    vec2(float const v1, float const v2) : x(v1), y(v2) { }
    static vec2 map(auto const& f, auto const&... v) { return { f(v.x...), f(v.y...) }; }

    float x = 0.0f, y = 0.0f;
};

struct vec3 {
    vec3() = default;
    explicit vec3(float const v) : x(v), y(v), z(v) { }
    vec3(float const v1, float const v2, float const v3) : x(v1), y(v2), z(v3) { }
    static vec3 map(auto const& f, auto const&... v) { return { f(v.x...), f(v.y...), f(v.z...) }; }

    float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct vec4 {
    vec4() = default;
    explicit vec4(float const v) : x(v), y(v), z(v), w(v) { }
    vec4(float const v1, float const v2, float const v3, float const v4) : x(v1), y(v2), z(v3), w(v4) { }
    vec4(vec3 const& v, float const v4) : x(v.x), y(v.y), z(v.z), w(v4) { }
    static vec4 map(auto const& f, auto const&... v) { return { f(v.x...), f(v.y...), f(v.z...), f(v.w...) }; }
    float operator[](int const i) const { return i == 0 ? x : i == 1 ? y : i == 2 ? z : w; }

    float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
};

template<typename T>
concept Vector = std::is_same_v<T, vec2> || std::is_same_v<T, vec3> || std::is_same_v<T, vec4>;

template<Vector V> V operator+(V const& a, V const& b) { return V::map(std::plus<>(), a, b); }
template<Vector V> V operator-(V const& a, V const& b) { return V::map(std::minus<>(), a, b); }
template<Vector V> V operator*(V const& a, V const& b) { return V::map(std::multiplies<>(), a, b); }
template<Vector V> V operator+(V const& a, float const b) { return a + V(b); }
template<Vector V> V operator-(V const& a, float const b) { return a - V(b); }
template<Vector V> V operator*(V const& a, float const b) { return a * V(b); }
template<Vector V> V operator/(V const& a, float const b) { return a * V(1.0f / b); }

template<Vector V> V min(V const& a, V const& b) { return V::map([](float const x, float const y) { return std::min(x, y); }, a, b); }
template<Vector V> V max(V const& a, V const& b) { return V::map([](float const x, float const y) { return std::max(x, y); }, a, b); }
template<Vector V> V clamp(V const& v, V const& low, V const& high) { return min(max(v, low), high); }
template<Vector V> V mix(V const& a, V const& b, float const amount) { return a + (b - a) * amount; }
template<Vector V> V abs(V const& v) { return V::map([](float const x) { return std::abs(x); }, v); }
template<Vector V> V floor(V const& v) { return V::map([](float const x) { return std::floor(x); }, v); }
template<Vector V> V step(V const& edge, V const& v) { return V::map([](float const e, float const x) { return x < e ? 0.0f : 1.0f; }, edge, v); }
template<Vector V> V mod(V const& a, V const& b) { return V::map([](float const x, float const y) { return x - y * std::floor(x / y); }, a, b); }
inline float dot(vec2 const& a, vec2 const& b) { return a.x * b.x + a.y * b.y; }
inline float dot(vec3 const& a, vec3 const& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float dot(vec4 const& a, vec4 const& b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
inline vec3 normalize(vec3 const& v) { return v / std::sqrt(dot(v, v)); }
inline float mix(float const a, float const b, float const amount) { return a + (b - a) * amount; }
inline float mod(float const a, float const b) { return a - b * std::floor(a / b); }
inline float min(float const a, float const b) { return std::min(a, b); }
inline float max(float const a, float const b) { return std::max(a, b); }
inline float abs(float const x) { return std::abs(x); }
inline float floor(float const x) { return std::floor(x); }
inline float pow(float const x, float const exponent) { return std::pow(x, exponent); }
inline float sqrt(float const x) { return std::sqrt(x); }

inline vec3 rgb(vec4 const& c) { return { c.x, c.y, c.z }; }

// An effect draws colours, and the mask of a shadow only needs opacity
template<typename Pixel>
struct Buffer {
    Buffer() = default;
    explicit Buffer(VZRectangle<int> const& allPixels)
        : area(allPixels)
        , pixels(static_cast<size_t>(area.getWidth()) * static_cast<size_t>(area.getHeight()))
    {
    }

    // With an empty pixel on every side, so that everything outside of it is transparent as well
    Buffer(VZRectangle<int> const& inside, auto const& getPixel)
        : Buffer(inside.expanded(1))
    {
        for (int y = 0; y < inside.getHeight(); y++)
            for (int x = 0; x < inside.getWidth(); x++)
                getRow(y)[x] = getPixel(x, y);
    }

    Pixel* getRow(int const y) { return pixels.data() + static_cast<ptrdiff_t>(y + 1) * area.getWidth() + 1; }

    VZRectangle<int> area;
    std::vector<Pixel> pixels;
};

struct ShaderInputs {
    vec4 getInput(int const index, vec2 const pos) const
    {
        auto const* buffer = inputs[static_cast<size_t>(index)];
        if (!buffer || buffer->pixels.empty())
            return {};

        auto const width = buffer->area.getWidth(), height = buffer->area.getHeight();
        auto const limit = [](float const value, int const size) { return std::max(0.0f, std::min(static_cast<float>(size - 1), value)); }; // also if it isn't a number
        auto const x = limit(pos.x - 0.5f - static_cast<float>(buffer->area.getX()), width);
        auto const y = limit(pos.y - 0.5f - static_cast<float>(buffer->area.getY()), height);
        auto const column = static_cast<int>(x), row = static_cast<int>(y);
        auto const* pixel = buffer->pixels.data() + static_cast<ptrdiff_t>(row) * width + column;
        auto const right = x - static_cast<float>(column), down = y - static_cast<float>(row);
        auto const mixRow = [right](vec4 const* p) { return right > 0.0f ? mix(p[0], p[1], right) : p[0]; };
        return down > 0.0f ? mix(mixRow(pixel), mixRow(pixel + width), down) : mixRow(pixel);
    }

    vec4 getNoiseValue(float const x, float const y) const
    {
        VZColour const c(noise[static_cast<size_t>(y) * 256 + static_cast<size_t>(std::max(0.0f, x))]);
        return { c.getFloatRed(), c.getFloatGreen(), c.getFloatBlue(), c.getFloatAlpha() };
    }

    vec4 const* values;
    std::array<Buffer<vec4> const*, 2> inputs;
    uint32_t const* noise = nullptr;
};
}

// A snapshot of a graph with its sources and regions resolved for this drawing.
struct VZEffectDrawing : VZEffects {
    using VZEffects::Node;
    using VZEffects::nodes;

    int output = 0;
    VZRectangle<float> area;
    enum class Kind { Filter, Mask, Blend } kind = Kind::Filter;
    // Preserve compact CSS spelling for imported chains. Execution uses only the typed operations.
    struct CSS {
        std::string filter, colour, fontSize;
    } css;

    explicit VZEffectDrawing(VZEffects effects = {})
        : VZEffects(std::move(effects))
    {
    }

    VZEffectDrawing(VZGraphics& g, VZGraphics::DrawFunction const& draw, VZEffects effects = {});
    static Node recordSource(VZGraphics& g, VZGraphics::DrawFunction const& draw);

    int add(Node node)
    {
        nodes.push_back(std::move(node));
        output = static_cast<int>(nodes.size()) - 1;
        return output;
    }

    // Default output bounds for native drawings and CSS functions. SVG primitives can supply their own.
    static VZRectangle<float> getBounds(Node const& node, VZRectangle<float> const inputArea)
    {
        if (inputArea.isEmpty())
            return inputArea;
        if (auto* b = std::get_if<Node::Blur>(&node.op))
            return inputArea.expanded(3 * b->sigma.x, 3 * b->sigma.y);
        if (auto* move = std::get_if<Node::Offset>(&node.op))
            return inputArea + move->distance;
        if (auto* shadow = std::get_if<DropShadow>(&node.op))
            return inputArea.getUnion(inputArea.expanded(3 * shadow->sigma.x, 3 * shadow->sigma.y) + shadow->offset);
        if (auto* m = std::get_if<Node::Morphology>(&node.op); m && m->dilate)
            return inputArea.expanded(m->radius.x, m->radius.y);
        if (auto* d = std::get_if<Node::Displacement>(&node.op))
            return inputArea.expanded(std::abs(d->scale) * 0.5f);
        if (auto* c = std::get_if<Convolution>(&node.op); c && c->edges == EdgeMode::none && !c->preserveAlpha)
            return { inputArea.getX() + c->targetX - c->width + 1, inputArea.getY() + c->targetY - c->height + 1, inputArea.getWidth() + c->width - 1, inputArea.getHeight() + c->height - 1 };
        return inputArea;
    }

    VZRectangle<float> areaOf(int index) const { return index < 0 ? area : nodes[index].area; }
    auto const& drawing(int index) const { return std::get<Node::Source>(nodes[index].op).drawing; }

    // The CPU and both shader languages switch on the same IDs.
#define VEZEL_EFFECT_TYPES(X) \
    X(COPY, 0) \
    X(SHRINK, 1) \
    X(ENLARGE, 2) \
    X(BLUR, 3) \
    X(TO_LINEAR, 4) \
    X(TO_SRGB, 5) \
    X(COLOUR_MATRIX, 6) \
    X(TRANSFER, 7) \
    X(COMPOSITE, 8) \
    X(MASK, 9) \
    X(BLEND, 10) \
    X(MORPHOLOGY, 11) \
    X(FLOOD, 12) \
    X(TURBULENCE, 13) \
    X(DISPLACEMENT, 14) \
    X(LIGHTING, 15) \
    X(CONVOLUTION, 16) \
    X(TILE, 17)

    enum Type {
#define VEZEL_EFFECT_ENUM(name, id) name = id,
        VEZEL_EFFECT_TYPES(VEZEL_EFFECT_ENUM)
#undef VEZEL_EFFECT_ENUM
        SOURCE // replay a recording instead of running a shader
    };

    static constexpr int maxValues = 64;
    using vec4 = VZEffectMath::vec4;

    static vec4 getColour(VZColour colour, bool linear);

    static std::vector<vec4> getMatrix(Node::Matrix const& m)
    {
        using enum Node::Matrix::Type;
        auto const& [type, numbers] = m;
        auto const first = numbers.empty() ? 0.0f : numbers.front();
        vec4 const alpha(0.0f, 0.0f, 0.0f, 1.0f);
        if (type == luminanceToAlpha)
            return { {}, {}, {}, vec4(0.2126f, 0.7152f, 0.0722f, 0.0f), {} };
        if (type == saturate || type == hueRotate) {
            // The colour without its saturation, and what that and a rotation add to it
            auto const angle = toRadians(first);
            auto const c = type == saturate ? (numbers.empty() ? 1.0f : first) : std::cos(angle);
            auto const s = type == saturate ? 0.0f : std::sin(angle);
            return { vec4(0.213f + c * 0.787f - s * 0.213f, 0.715f - c * 0.715f - s * 0.715f, 0.072f - c * 0.072f + s * 0.928f, 0.0f),
                vec4(0.213f - c * 0.213f + s * 0.143f, 0.715f + c * 0.285f + s * 0.140f, 0.072f - c * 0.072f - s * 0.283f, 0.0f),
                vec4(0.213f - c * 0.213f - s * 0.787f, 0.715f - c * 0.715f + s * 0.715f, 0.072f + c * 0.928f + s * 0.072f, 0.0f), alpha, {} };
        }
        if (numbers.size() != 20)
            return { vec4(1.0f, 0.0f, 0.0f, 0.0f), vec4(0.0f, 1.0f, 0.0f, 0.0f), vec4(0.0f, 0.0f, 1.0f, 0.0f), alpha, {} };

        auto const getRow = [&](size_t const row) { return vec4(numbers[row * 5], numbers[row * 5 + 1], numbers[row * 5 + 2], numbers[row * 5 + 3]); };
        return { getRow(0), getRow(1), getRow(2), getRow(3), vec4(numbers[4], numbers[9], numbers[14], numbers[19]) };
    }

    static std::vector<vec4> getTransfer(ComponentTransfer const& functions)
    {
        constexpr size_t limit = 48;
        std::vector<vec4> values(4 + limit);
        for (size_t i = 0; i < functions.size(); ++i) {
            auto const& f = functions[i];
            using enum Transfer::Type;
            if ((f.type == table || f.type == discrete) && !f.table.empty()) {
                auto const size = f.table.size(), count = std::min(limit, size);
                values[i] = { f.type == table ? 1.0f : 2.0f, static_cast<float>(count), 0, 0 };
                auto const entry = [&](size_t j) {
                    if (j >= count)
                        return 0.0f;
                    if (f.type == discrete || size == count)
                        return f.table[(j * 2 + 1) * size / (count * 2)];
                    // Too many for the shader, so this samples them
                    auto const position = static_cast<float>(j * (size - 1)) / static_cast<float>(count - 1);
                    auto const first = std::min(static_cast<size_t>(position), size - 2);
                    return std::lerp(f.table[first], f.table[first + 1], position - static_cast<float>(first));
                };
                for (size_t j = 0; j < count; j += 4)
                    values[4 + (i * limit + j) / 4] = { entry(j), entry(j + 1), entry(j + 2), entry(j + 3) };
            } else if (f.type == Transfer::Type::linear) {
                values[i] = { 3, f.slope, f.intercept, 0 };
            } else if (f.type == gamma) {
                values[i] = { 4, f.amplitude, f.exponent, f.offset };
            }
        }
        return values;
    }

    static std::vector<vec4> getKernel(Convolution const& c)
    {
        auto divisor = c.divisor;
        if (divisor == 0.0f)
            divisor = std::accumulate(c.kernel.begin(), c.kernel.end(), 0.0f);
        if (divisor == 0.0f)
            divisor = 1.0f;

        std::vector<vec4> values(4 + (c.kernel.size() + 3) / 4);
        values[0] = vec4(c.width, c.height, c.targetX, c.targetY);
        values[1].x = c.bias;
        values[2] = vec4(static_cast<float>(c.edges), c.preserveAlpha, 0, 0);
        auto const entry = [&](size_t i) { return i < c.kernel.size() ? c.kernel[c.kernel.size() - i - 1] / divisor : 0.0f; };
        for (size_t i = 0; i < c.kernel.size(); i += 4)
            values[4 + i / 4] = { entry(i), entry(i + 1), entry(i + 2), entry(i + 3) };
        return values;
    }

    static std::vector<vec4> getLight(Lighting const& light, bool linear)
    {
        vec4 direction;
        if (light.light == Lighting::Light::distant) {
            auto const a = toRadians(light.azimuth), e = toRadians(light.elevation);
            direction = { std::cos(a) * std::cos(e), std::sin(a) * std::cos(e), std::sin(e), 0 };
        } else {
            auto const& p = light.position;
            direction = { p[0], p[1], p[2], static_cast<float>(light.light) };
        }
        auto const& p = light.pointsAt;
        auto const cosine = light.coneAngle == 90 ? 0.0f : std::cos(toRadians(light.coneAngle));
        return { vec4(light.surfaceScale, light.constant, light.specularExponent, light.specular), direction,
            vec4(p[0], p[1], p[2], cosine), vec4(rgb(getColour(light.colour, linear)), light.focus) };
    }

    static std::vector<vec4> getTurbulence(Turbulence const& noise, VZRectangle<float> partArea)
    {
        auto frequency = noise.frequency;
        vec4 stitch(0.0f);
        if (noise.stitch) {
            // Changes the frequency so that a whole number of them fits
            auto const adjust = [](float const value, float const size) {
                if (value <= 0.0f || size <= 0.0f)
                    return value;
                auto const low = std::floor(size * value) / size, high = std::ceil(size * value) / size;
                return low > 0.0f && value / low < high / value ? low : high;
            };
            frequency = { adjust(frequency.x, partArea.getWidth()), adjust(frequency.y, partArea.getHeight()) };
            auto const width = std::round(partArea.getWidth() * frequency.x), height = std::round(partArea.getHeight() * frequency.y);
            stitch = vec4(width, height, std::trunc(partArea.getX() * frequency.x) + width, std::trunc(partArea.getY() * frequency.y) + height);
        }
        return { vec4(frequency.x, frequency.y, noise.octaves, noise.fractalNoise), stitch };
    }

    static std::vector<vec4> getComposite(Composite const& c)
    {
        if (c.op == Operator::arithmetic)
            return { { c.k2, 0, c.k3, 0 }, { c.k1, c.k4, 0, 0 } };

        // The two weights for each input depend on the alpha of the other input.
        static vec4 const weights[] { { 1, 0, 1, -1 }, { 0, 1, 0, 0 }, { 1, -1, 0, 0 },
            { 0, 1, 1, -1 }, { 1, -1, 1, -1 }, { 1, 0, 1, 0 } };
        return { weights[static_cast<size_t>(c.op)], {} };
    }

    // One draw, everything is in pixels now
    struct Pass {
        Type type;
        std::array<int, 2> inputs; // in the list of passes
        VZRectangle<int> region; // the result is transparent outside of this
        VZTransform toInput;
        VZPoint<float> reach; // how far from a pixel it looks at its input
        std::vector<vec4> values;
        int seed = 0;
        std::shared_ptr<VZGraphics const> source;
        VZRectangle<int> area {}; // what the passes after it need
        size_t lastUse = 0; // the CPU can release the pixels after this pass
    };

    struct Plan {
        std::vector<Pass> passes; // the last one is the result
        VZTransform sourceTransform; // from the coordinates of the effects to pixels, for the sources
    };

    // Works out how to draw the visible part. If an effect needs more pixels than the limit, it uses a lower resolution
    Plan getPlan(VZTransform const& toPixels, VZRectangle<int> const visible, int const maxSize, int64_t const maxPixels, float const resolution = 1.0f) const
    {
        // Most effects can't be rotated, so then only the result is
        auto const needsTransform = toPixels.mat01 != 0.0f || toPixels.mat10 != 0.0f || resolution < 1.0f;
        auto const scaleX = std::hypot(toPixels.mat00, toPixels.mat10) * resolution, scaleY = std::hypot(toPixels.mat01, toPixels.mat11) * resolution;
        auto const t = needsTransform ? VZTransform::scale(scaleX, scaleY) : toPixels;
        auto const needed = visible.toFloat().transformedBy(toPixels.inverted()).transformedBy(t).expanded(static_cast<float>(maxSize));
        // The tolerance is for edges that are on whole pixels, apart from rounding errors
        auto const getRegion = [&](VZRectangle<float> const& userArea) {
            auto const region = userArea.transformedBy(t).getIntersection(needed);
            return region.isEmpty() ? VZRectangle<int>() : region.reduced(0.01f).getSmallestIntegerContainer();
        };

        Plan plan { .sourceTransform = t };
        auto& passes = plan.passes;
        auto const add = [&passes](Pass pass) {
            passes.push_back(std::move(pass));
            return static_cast<int>(passes.size()) - 1;
        };
        auto const addCopy = [&](int const input, VZRectangle<int> const& region, VZTransform const& toInput) {
            return add({ COPY, { input, -1 }, region, toInput, { 1.0f, 1.0f }, { vec4(toInput.mat00, toInput.mat01, toInput.mat02, 0.0f), vec4(toInput.mat10, toInput.mat11, toInput.mat12, 0.0f) } });
        };

        auto const fullRegion = getRegion(area);
        struct Result {
            int pass;
            std::optional<bool> linear; // alpha alone is the same in both spaces
            int converted = -1;
        };
        std::vector<Result> results;
        auto const required = std::span(nodes).first(static_cast<size_t>(output) + 1);
        results.reserve(required.size());
        passes.reserve(required.size());
        // A shared input needs at most one conversion, even if several branches request it.
        auto const getInput = [&](int index, std::optional<bool> linear) {
            if (index < 0)
                return -1;
            auto& result = results[index];
            if (result.pass < 0 || !linear || !result.linear || result.linear == linear)
                return result.pass;
            if (result.converted < 0)
                result.converted = add({ *linear ? TO_LINEAR : TO_SRGB, { result.pass, -1 }, passes[result.pass].region });
            return result.converted;
        };
        auto const blur = [&](int input, VZPoint<float> sigma, VZRectangle<int> region) {
            auto const limit = 532.0f * resolution; // the same as in Chrome
            return input < 0 ? -1 : addBlur(passes, input, std::clamp(sigma.x * scaleX, 0.0f, limit), std::clamp(sigma.y * scaleY, 0.0f, limit), region);
        };
        auto const offset = [&](int input, VZPoint<float> d, VZRectangle<int> region) {
            return addCopy(input, region, VZTransform::translation(-d.x * t.mat00, -d.y * t.mat11));
        };
        // From the middle of the first pixel to the middle of the last one
        auto const getEdges = [](VZRectangle<int> const& region) {
            auto const r = region.toFloat().reduced(0.5f);
            return vec4(r.getX(), r.getY(), r.getRight(), r.getBottom());
        };

        for (auto const& node : required) {
            auto const& op = node.op;
            // Displacement converts only the map. The displaced image stays in its own colour space.
            auto const keepSpace = node.is<Node::Offset>() || node.is<Node::Tile>() || node.is<Node::Displacement>();
            auto const input = getInput(node.input, keepSpace ? std::nullopt : std::optional(node.linear));
            auto const second = getInput(node.second, node.linear);
            auto const region = getRegion(node.area).getIntersection(fullRegion);
            auto space = keepSpace && node.input >= 0 ? results[node.input].linear : std::optional(node.linear);
            if ((node.is<Node::Blur>() || node.is<Node::Morphology>()) && node.input >= 0 && !results[node.input].linear)
                space.reset();
            Pass pass { .inputs = { input, second }, .region = region };
            auto& values = pass.values;

            if (auto* source = std::get_if<Node::Source>(&op)) {
                pass.type = SOURCE;
                pass.source = source->drawing;
                space = false;
            } else if (node.is<Node::Alpha>()) {
                pass.type = COLOUR_MATRIX;
                values = { {}, {}, {}, vec4(0, 0, 0, 1), {} };
                space.reset();
            } else if (auto* move = std::get_if<Node::Offset>(&op)) {
                results.push_back({ offset(input, move->distance, region), space });
                continue;
            } else if (auto* b = std::get_if<Node::Blur>(&op)) {
                results.push_back({ blur(input, b->sigma, region), space });
                continue;
            } else if (auto* shadow = std::get_if<DropShadow>(&op)) {
                auto const c = getColour(shadow->colour, node.linear);
                auto const tintArea = getRegion(areaOf(node.input).getIntersection(node.area)).getIntersection(fullRegion);
                auto const tint = add({ COLOUR_MATRIX, { input, -1 }, tintArea, {}, {},
                    { {}, {}, {}, vec4(0, 0, 0, c.w), vec4(rgb(c), 0.0f) } });
                pass.type = COMPOSITE;
                pass.inputs[1] = offset(blur(tint, shadow->sigma, region), shadow->offset, region);
                values = getComposite({});
            } else if (auto* m = std::get_if<Node::Morphology>(&op)) {
                // Does one direction at a time
                auto const direction = m->dilate ? 1.0f : -1.0f;
                auto const radiusX = std::min(100.0f, std::round(m->radius.x * scaleX)), radiusY = std::min(100.0f, std::round(m->radius.y * scaleY));
                auto rowArea = input < 0 ? VZRectangle<int>() : passes[static_cast<size_t>(input)].region;
                if (m->dilate)
                    rowArea = rowArea.expanded(static_cast<int>(radiusX), 0);
                auto const first = add({ MORPHOLOGY, { input, -1 }, rowArea, {}, { radiusX, 0.0f }, { vec4(1.0f, 0.0f, radiusX, direction) } });
                pass.type = MORPHOLOGY;
                pass.inputs[0] = first;
                pass.reach = { 0.0f, radiusY };
                values = { vec4(0.0f, 1.0f, radiusY, direction) };
            } else if (auto* d = std::get_if<Node::Displacement>(&op)) {
                pass.type = DISPLACEMENT;
                auto const channel = [](Channel c) { return vec4(c == Channel::red, c == Channel::green, c == Channel::blue, c == Channel::alpha); };
                pass.reach = { std::abs(d->scale * scaleX) * 0.5f + 1.0f, std::abs(d->scale * scaleY) * 0.5f + 1.0f };
                values = { vec4(d->scale * t.mat00, d->scale * t.mat11, 0, 0), channel(d->x), channel(d->y) };
            } else if (auto* noise = std::get_if<Turbulence>(&op)) {
                pass.type = TURBULENCE;
                pass.seed = noise->seed;
                values = getTurbulence(*noise, node.area);
                auto const toUser = t.inverted();
                values.push_back(vec4(toUser.mat00, toUser.mat11, toUser.mat02, toUser.mat12));
            } else if (auto* lighting = std::get_if<Lighting>(&op)) {
                pass.type = LIGHTING;
                values = getLight(*lighting, node.linear);
                auto const scale = std::sqrt(scaleX * scaleY);
                values[0].x *= scale;
                if (values[1].w > 0.0f) {
                    auto const light = VZPoint<float>(values[1].x, values[1].y).transformedBy(t), target = VZPoint<float>(values[2].x, values[2].y).transformedBy(t);
                    values[1] = vec4(light.x, light.y, values[1].z * scale, values[1].w);
                    auto const direction = VZEffectMath::vec3(target.x, target.y, values[2].z * scale) - rgb(values[1]);
                    values[2] = vec4(dot(direction, direction) > 0.0f ? normalize(direction) : direction, values[2].w);
                }
                values.push_back(getEdges(input < 0 ? VZRectangle<int>() : passes[static_cast<size_t>(input)].region));
                pass.reach = { 1.0f, 1.0f };
            } else if (auto* kernel = std::get_if<Convolution>(&op)) {
                pass.type = CONVOLUTION;
                values = getKernel(*kernel);
                values[1].z = t.mat00;
                values[1].w = t.mat11;
                values[3] = getEdges(input < 0 ? VZRectangle<int>() : passes[static_cast<size_t>(input)].region);
                pass.reach = VZPoint<float>(values[0].x * scaleX, values[0].y * scaleY) + VZPoint<float>(1.0f, 1.0f);
            } else if (node.is<Node::Tile>()) {
                pass.type = TILE;
                auto const tile = getRegion(areaOf(node.input)).toFloat();
                values = { vec4(tile.getX(), tile.getY(), std::max(1.0f, tile.getWidth()), std::max(1.0f, tile.getHeight())) };
                pass.reach = { 1.0e6f, 1.0e6f };
            } else if (auto* colour = std::get_if<Node::Flood>(&op)) {
                pass.type = FLOOD;
                auto const c = getColour(colour->colour, node.linear);
                values = { vec4(rgb(c) * c.w, c.w) };
            } else if (auto* mode = std::get_if<BlendMode>(&op)) {
                pass.type = BLEND;
                values = { vec4(static_cast<float>(*mode), 0, 0, 0) };
            } else if (auto* mask = std::get_if<Node::Mask>(&op)) {
                pass.type = MASK;
                values = { mask->luminance ? vec4(0.2126f, 0.7152f, 0.0722f, 0) : vec4(0, 0, 0, 1) };
            } else if (auto* composite = std::get_if<Composite>(&op)) {
                pass.type = COMPOSITE;
                values = getComposite(*composite);
            } else if (auto* matrix = std::get_if<Node::Matrix>(&op)) {
                pass.type = COLOUR_MATRIX;
                values = getMatrix(*matrix);
            } else {
                pass.type = TRANSFER;
                values = getTransfer(*std::get<Node::Functions>(op));
            }
            results.push_back({ add(std::move(pass)), space });
        }

        auto result = getInput(output, false);
        if (needsTransform && result >= 0)
            result = addCopy(result, visible, toPixels.inverted().followedBy(t));
        if (result < 0)
            return {};

        passes.resize(static_cast<size_t>(result) + 1);
        passes.back().area = passes.back().region.getIntersection(visible);
        auto const limit = needed.getCentre().toInt();
        for (auto i = passes.size(); i-- > 0;) {
            for (auto const input : passes[i].inputs) {
                if (input < 0 || passes[i].area.isEmpty())
                    continue;

                auto& other = passes[static_cast<size_t>(input)];
                other.lastUse = std::max(other.lastUse, i);
                auto const part = passes[i].area.toFloat().transformedBy(passes[i].toInput).expanded(passes[i].reach.x, passes[i].reach.y);
                other.area = other.area.getUnion(part.getIntersection(other.region.toFloat()).getSmallestIntegerContainer());
                if (other.area.getWidth() > maxSize || other.area.getHeight() > maxSize)
                    other.area = other.area.getIntersection(VZRectangle<int>(maxSize, maxSize) + (limit - VZPoint<int>(maxSize / 2, maxSize / 2)));
            }
        }

        auto const isTooLarge = [maxPixels](Pass const& pass) { return static_cast<int64_t>(pass.area.getWidth()) * pass.area.getHeight() > maxPixels; };
        return resolution > 0.01f && std::ranges::any_of(passes, isTooLarge) ? getPlan(toPixels, visible, maxSize, maxPixels, resolution * 0.5f) : plan;
    }

    // Which direction every gradient of the noise has, and in which order they are. The numbers have to be the same as in the
    // SVG standard. It's an image of 256x3: the order, two channels, and the other two
    static std::array<uint32_t, 256 * 3> getNoise(int const seed)
    {
        auto random = static_cast<int64_t>(seed <= 0 ? -static_cast<int64_t>(seed % 2147483646) + 1 : std::min(seed, 2147483646));
        auto const getNext = [&random] {
            random = 16807 * (random % 127773) - 2836 * (random / 127773);
            return random += random <= 0 ? 2147483647 : 0;
        };

        std::array<std::array<std::array<uint8_t, 2>, 256>, 4> gradients;
        for (auto& channel : gradients) {
            for (auto& gradient : channel) {
                auto const x = static_cast<double>(getNext() % 512 - 256) / 256.0, y = static_cast<double>(getNext() % 512 - 256) / 256.0;
                auto const length = std::max(1.0e-9, std::hypot(x, y));
                gradient = { static_cast<uint8_t>(std::lround((x / length + 1.0) * 127.5)), static_cast<uint8_t>(std::lround((y / length + 1.0) * 127.5)) };
            }
        }

        std::array<uint8_t, 256> order;
        for (size_t i = 0; i < 256; i++)
            order[i] = static_cast<uint8_t>(i);
        for (size_t i = 255; i > 0; i--)
            std::swap(order[i], order[static_cast<size_t>(getNext() % 256)]);

        std::array<uint32_t, 256 * 3> result;
        for (size_t i = 0; i < 256; i++) {
            result[i] = VZColour(order[i], order[i], order[i]).getARGB();
            for (size_t row = 0; row < 2; row++)
                result[256 * (row + 1) + i] = VZColour(gradients[row * 2][i][0], gradients[row * 2][i][1], gradients[row * 2 + 1][i][0], gradients[row * 2 + 1][i][1]).getARGB();
        }
        return result;
    }

    // Runs one effect on the CPU. The noise is only for TURBULENCE
    static VZEffectMath::Buffer<vec4> run(Type type, std::span<vec4 const> values, std::array<VZEffectMath::Buffer<vec4> const*, 2> const& inputs, uint32_t const* noise, VZRectangle<int> const& area);

    // Draws on the CPU, to an image of the size of the last pass. Draw the sources only when their pixels are needed.
    static void render(std::vector<Pass> const& passes, auto const& drawSource, VZImage const& target);

private:
    // Blurs or enlarges by adding whole rows, which is a lot faster than running the shader for every pixel
    static void addRows(Type type, std::span<vec4 const> values, VZEffectMath::Buffer<vec4> const& input, std::span<vec4> target, VZPoint<int> start);

    // A large blur works on a smaller image, that hardly makes a difference
    static int addBlur(std::vector<Pass>& passes, int input, float const sigmaX, float const sigmaY, VZRectangle<int> const& region)
    {
        constexpr auto maxSigma = 4.0f;
        auto const source = input;

        auto const add = [&](Type const type, VZRectangle<int> const& passRegion, VZTransform const& toInput, VZPoint<float> const reach, std::vector<vec4> values) {
            passes.push_back({ type, { input, -1 }, passRegion, toInput, reach, std::move(values) });
            input = static_cast<int>(passes.size()) - 1;
        };
        auto const addDirection = [&](VZPoint<float> const direction, float sigma, float const factor, VZRectangle<int>& blurred) {
            if (sigma < 0.1f) // not visible, and the weights would be 0
                return;

            // SHRINK and ENLARGE blur it a bit as well
            if (factor > 1.0f)
                sigma = std::sqrt(square(sigma / factor) - (1.0f - 1.0f / square(factor)) / 12.0f - 1.0f / 3.0f);

            // A sample in between two pixels gets both of them at once
            auto const radius = static_cast<int>(std::ceil(sigma * 3.0f));
            auto const getWeight = [&](int const i) { return i > radius ? 0.0f : std::exp(-0.5f * square(static_cast<float>(i) / sigma)); };
            auto total = getWeight(0);
            for (int i = 1; i <= radius; i++)
                total += getWeight(i) * 2.0f;

            std::vector<vec4> values { vec4(direction.x, direction.y, getWeight(0) / total, static_cast<float>((radius + 1) / 2)) };
            for (int i = 1; i <= radius; i += 2) {
                auto const weight = getWeight(i) + getWeight(i + 1);
                values.push_back(vec4(static_cast<float>(i) + getWeight(i + 1) / weight, weight / total, 0.0f, 0.0f));
            }
            blurred = blurred.expanded(static_cast<int>(direction.x) * radius, static_cast<int>(direction.y) * radius);
            add(BLUR, blurred, {}, direction * static_cast<float>(radius), std::move(values));
        };

        auto factorX = 1.0f, factorY = 1.0f;
        while (sigmaX / factorX > maxSigma)
            factorX *= 2.0f;
        while (sigmaY / factorY > maxSigma)
            factorY *= 2.0f;

        auto const isSmaller = factorX > 1.0f || factorY > 1.0f;
        auto const toLarge = VZTransform::scale(factorX, factorY);
        auto blurred = passes[static_cast<size_t>(input)].region.toFloat().transformedBy(toLarge.inverted()).getSmallestIntegerContainer();
        if (isSmaller)
            add(SHRINK, blurred, toLarge, {}, { vec4(factorX, factorY, std::max(1.0f, factorX * 0.5f), std::max(1.0f, factorY * 0.5f)) });
        addDirection({ 1.0f, 0.0f }, sigmaX, factorX, blurred);
        addDirection({ 0.0f, 1.0f }, sigmaY, factorY, blurred);

        if (factorX > 1.0f)
            add(ENLARGE, { region.getX(), blurred.getY(), region.getWidth(), blurred.getHeight() }, VZTransform::scale(1.0f / factorX, 1.0f), { 2.0f, 0.0f }, { vec4(1.0f, 0.0f, 1.0f / factorX, 0.0f) });
        if (factorY > 1.0f)
            add(ENLARGE, region, VZTransform::scale(1.0f, 1.0f / factorY), { 0.0f, 2.0f }, { vec4(0.0f, 1.0f, 1.0f / factorY, 0.0f) });
        if (input != source)
            passes.back().region = passes.back().region.getIntersection(region);
        else if (!region.contains(passes[static_cast<size_t>(input)].region))
            add(COPY, region, {}, {}, { vec4(1.0f, 0.0f, 0.0f, 0.0f), vec4(0.0f, 1.0f, 0.0f, 0.0f) });
        return input;
    }

    static float square(float const x) { return x * x; }
};

// This is GLSL, Metal and C++ at the same time, so it can't use everything that they have. Both getInput() and the result are
// premultiplied. A position is in the pixels of the input, and in the middle of a pixel you get exactly that pixel
#define VEZEL_EFFECT_ID(name, id) "#define " #name " " #id "\n"
#define VEZEL_EFFECT_SHADER(...)                                                                 \
    inline constexpr auto effectShaderSource = VEZEL_EFFECT_TYPES(VEZEL_EFFECT_ID) #__VA_ARGS__; \
    namespace VZEffectMath {                                                                     \
    struct EffectShader : ShaderInputs {                                                         \
        using enum VZEffectDrawing::Type;                                                              \
        __VA_ARGS__                                                                              \
    };                                                                                           \
    }

// clang-format off
VEZEL_EFFECT_SHADER(
vec4 premultiply(vec4 c)
{
    c = clamp(c, vec4(0.0f), vec4(1.0f));
    return vec4(rgb(c) * c.w, c.w);
}

vec4 unpremultiply(vec4 c)
{
    return c.w > 0.0f ? vec4(rgb(c) / c.w, c.w) : vec4(0.0f);
}

float toLinear(float c)
{
    return c <= 0.04045f ? c / 12.92f : pow((c + 0.055f) / 1.055f, 2.4f);
}

float toSRGB(float c)
{
    return c <= 0.0031308f ? c * 12.92f : 1.055f * pow(c, 1.0f / 2.4f) - 0.055f;
}

vec4 getCopy(vec2 pos)
{
    vec4 p = vec4(pos.x, pos.y, 1.0f, 0.0f);
    return getInput(0, vec2(dot(values[4], p), dot(values[5], p)));
}

vec4 getSmaller(vec2 pos)
{
    vec2 factor = vec2(values[4].x, values[4].y);
    vec2 numSamples = vec2(values[4].z, values[4].w);
    vec2 start = floor(pos) * factor;
    vec4 sum = vec4(0.0f);
    for (int y = 0; y < int(numSamples.y); y++)
        for (int x = 0; x < int(numSamples.x); x++)
            sum = sum + getInput(0, start + vec2((float(x) + 0.5f) * factor.x / numSamples.x, (float(y) + 0.5f) * factor.y / numSamples.y));
    return sum / (numSamples.x * numSamples.y);
}

// In one direction, with a cubic B-spline because that's smooth. A sample in between two pixels gets both of them at once
vec4 getLarger(vec2 pos)
{
    vec2 direction = vec2(values[4].x, values[4].y);
    vec2 start = pos * (vec2(1.0f) - direction);
    float along = dot(pos, direction) * values[4].z;
    float middle = floor(along - 0.5f) + 0.5f;
    float t = along - middle;
    float u = 1.0f - t;
    float last = t * t * t / 6.0f;
    float second = t * t * t * 0.5f - t * t + 2.0f / 3.0f;
    float amount = u * u * u / 6.0f + second;
    vec4 before = getInput(0, start + direction * (middle - 1.0f + second / amount));
    vec4 after = getInput(0, start + direction * (middle + 1.0f + last / (1.0f - amount)));
    return mix(after, before, amount);
}

vec4 getBlur(vec2 pos)
{
    vec2 direction = vec2(values[4].x, values[4].y);
    vec4 sum = getInput(0, pos) * values[4].z;
    int numPairs = int(values[4].w);
    for (int i = 0; i < numPairs; i++) {
        vec4 pair = values[5 + i];
        vec2 offset = direction * pair.x;
        sum = sum + (getInput(0, pos - offset) + getInput(0, pos + offset)) * pair.y;
    }
    return sum;
}

vec4 getMatrix(vec4 c)
{
    return premultiply(vec4(dot(values[4], c), dot(values[5], c), dot(values[6], c), dot(values[7], c)) + values[8]);
}

float getTableValue(int channel, int index)
{
    return values[8 + channel * 12 + index / 4][index % 4];
}

float getTransfer(int channel, float c)
{
    vec4 f = values[4 + channel];
    int type = int(f.x);
    if (type == 1) {
        float position = c * (f.y - 1.0f);
        float index = min(floor(position), f.y - 1.0f);
        return mix(getTableValue(channel, int(index)), getTableValue(channel, int(min(index + 1.0f, f.y - 1.0f))), position - index);
    }
    if (type == 2)
        return getTableValue(channel, int(min(floor(c * f.y), f.y - 1.0f)));
    if (type == 3)
        return c * f.y + f.z;
    if (type == 4)
        return f.y * pow(c, f.z) + f.w;
    return c;
}

vec4 getComposite(vec4 a, vec4 b)
{
    vec4 c = a * (values[4].x + values[4].y * b.w) + b * (values[4].z + values[4].w * a.w) + a * b * values[5].x + values[5].y;
    c = clamp(c, vec4(0.0f), vec4(1.0f));
    return vec4(min(rgb(c), vec3(c.w)), c.w);
}

float getLuminance(vec3 c)
{
    return dot(c, vec3(0.3f, 0.59f, 0.11f));
}

vec3 withLuminance(vec3 c, float luminance)
{
    c = c + (luminance - getLuminance(c));
    float low = min(c.x, min(c.y, c.z));
    float high = max(c.x, max(c.y, c.z));
    if (low < 0.0f)
        c = vec3(luminance) + (c - vec3(luminance)) * (luminance / (luminance - low));
    if (high > 1.0f)
        c = vec3(luminance) + (c - vec3(luminance)) * ((1.0f - luminance) / (high - luminance));
    return c;
}

vec3 withSaturation(vec3 c, vec3 other)
{
    float low = min(c.x, min(c.y, c.z));
    float high = max(c.x, max(c.y, c.z));
    float saturation = max(other.x, max(other.y, other.z)) - min(other.x, min(other.y, other.z));
    return high > low ? (c - vec3(low)) * (saturation / (high - low)) : vec3(0.0f);
}

float getHardLight(float a, float b)
{
    return a <= 0.5f ? 2.0f * a * b : 1.0f - 2.0f * (1.0f - a) * (1.0f - b);
}

float getBlendedChannel(int mode, float a, float b)
{
    switch (mode) {
    case 1: return a * b;
    case 2: return a + b - a * b;
    case 3: return getHardLight(b, a);
    case 4: return min(a, b);
    case 5: return max(a, b);
    case 6: return b <= 0.0f ? 0.0f : a >= 1.0f ? 1.0f : min(1.0f, b / (1.0f - a));
    case 7: return b >= 1.0f ? 1.0f : a <= 0.0f ? 0.0f : 1.0f - min(1.0f, (1.0f - b) / a);
    case 8: return getHardLight(a, b);
    case 9: {
        if (a <= 0.5f)
            return b - (1.0f - 2.0f * a) * b * (1.0f - b);
        float d = b <= 0.25f ? ((16.0f * b - 12.0f) * b + 4.0f) * b : sqrt(b);
        return b + (2.0f * a - 1.0f) * (d - b);
    }
    case 10: return abs(a - b);
    case 11: return a + b - 2.0f * a * b;
    }
    return a;
}

vec4 getBlended(vec4 top, vec4 bottom)
{
    int mode = int(values[4].x);
    vec3 a = rgb(unpremultiply(top));
    vec3 b = rgb(unpremultiply(bottom));
    vec3 c = vec3(getBlendedChannel(mode, a.x, b.x), getBlendedChannel(mode, a.y, b.y), getBlendedChannel(mode, a.z, b.z));
    if (mode == 12)
        c = withLuminance(withSaturation(a, b), getLuminance(b));
    if (mode == 13)
        c = withLuminance(withSaturation(b, a), getLuminance(b));
    if (mode == 14)
        c = withLuminance(a, getLuminance(b));
    if (mode == 15)
        c = withLuminance(b, getLuminance(a));
    return top * (1.0f - bottom.w) + bottom * (1.0f - top.w) + vec4(c, 1.0f) * (top.w * bottom.w);
}

vec4 getMorphology(vec2 pos)
{
    vec2 direction = vec2(values[4].x, values[4].y);
    int radius = int(values[4].z);
    vec4 result = getInput(0, pos);
    for (int i = 1; i <= radius; i++) {
        vec4 a = getInput(0, pos - direction * float(i));
        vec4 b = getInput(0, pos + direction * float(i));
        result = values[4].w > 0.0f ? max(result, max(a, b)) : min(result, min(a, b));
    }
    return result;
}

float getOrder(float index)
{
    return floor(getNoiseValue(mod(index, 256.0f), 0.0f).x * 255.0f + 0.5f);
}

vec4 getSlope(float index, vec2 offset)
{
    vec4 a = getNoiseValue(index, 1.0f) * 2.0f - 1.0f;
    vec4 b = getNoiseValue(index, 2.0f) * 2.0f - 1.0f;
    return vec4(a.x, a.z, b.x, b.z) * offset.x + vec4(a.y, a.w, b.y, b.w) * offset.y;
}

vec4 getNoise(vec2 pos, vec4 stitch)
{
    vec2 size = vec2(stitch.x, stitch.y);
    vec2 end = vec2(stitch.z, stitch.w);
    vec2 cell = floor(pos);
    vec2 next = cell + 1.0f;
    vec2 offset = pos - cell;
    cell = cell - size * step(end, cell);
    next = next - size * step(end, next);

    float left = getOrder(cell.x);
    float right = getOrder(next.x);
    vec2 amount = offset * offset * (vec2(3.0f) - offset * 2.0f);
    vec4 top = mix(getSlope(getOrder(left + cell.y), offset), getSlope(getOrder(right + cell.y), offset - vec2(1.0f, 0.0f)), amount.x);
    vec4 bottom = mix(getSlope(getOrder(left + next.y), offset - vec2(0.0f, 1.0f)), getSlope(getOrder(right + next.y), offset - vec2(1.0f, 1.0f)), amount.x);
    return mix(top, bottom, amount.y);
}

vec4 getTurbulence(vec2 pos)
{
    vec2 p = (pos * vec2(values[6].x, values[6].y) + vec2(values[6].z, values[6].w)) * vec2(values[4].x, values[4].y);
    vec4 stitch = values[5];
    vec4 sum = vec4(0.0f);
    float amplitude = 1.0f;
    int numOctaves = int(values[4].z);
    for (int i = 0; i < numOctaves; i++) {
        vec4 noise = getNoise(p, stitch);
        sum = sum + (values[4].w > 0.0f ? noise : abs(noise)) * amplitude;
        p = p * 2.0f;
        stitch = stitch * 2.0f;
        amplitude = amplitude * 0.5f;
    }
    return premultiply(values[4].w > 0.0f ? sum * 0.5f + 0.5f : sum);
}

vec4 getDisplaced(vec2 pos)
{
    vec4 map = unpremultiply(getInput(1, pos));
    return getInput(0, pos + vec2(dot(map, values[5]) - 0.5f, dot(map, values[6]) - 0.5f) * vec2(values[4].x, values[4].y));
}

float getHeight(vec2 pos)
{
    return getInput(0, clamp(pos, vec2(values[8].x, values[8].y), vec2(values[8].z, values[8].w))).w;
}

vec4 getLight(vec2 pos)
{
    float topLeft = getHeight(pos + vec2(-1.0f, -1.0f));
    float topRight = getHeight(pos + vec2(1.0f, -1.0f));
    float bottomLeft = getHeight(pos + vec2(-1.0f, 1.0f));
    float bottomRight = getHeight(pos + vec2(1.0f, 1.0f));
    float x = topRight - topLeft + bottomRight - bottomLeft + 2.0f * (getHeight(pos + vec2(1.0f, 0.0f)) - getHeight(pos + vec2(-1.0f, 0.0f)));
    float y = bottomLeft - topLeft + bottomRight - topRight + 2.0f * (getHeight(pos + vec2(0.0f, 1.0f)) - getHeight(pos + vec2(0.0f, -1.0f)));
    float surfaceScale = values[4].x;
    vec3 normal = normalize(vec3(x * surfaceScale * -0.25f, y * surfaceScale * -0.25f, 1.0f));

    vec3 light = rgb(values[5]);
    float strength = values[4].y;
    if (values[5].w > 0.0f)
        light = normalize(light - vec3(pos.x, pos.y, surfaceScale * getHeight(pos)));
    if (values[5].w > 1.0f) {
        float inside = 0.0f - dot(light, rgb(values[6]));
        strength *= min(max(inside - max(values[6].w, 0.0f), 0.0f) / 0.016f, 1.0f) * pow(max(inside, 0.000001f), values[7].w); // with a slightly soft edge
    }

    if (values[4].w > 0.0f) {
        vec3 middle = normalize(light + vec3(0.0f, 0.0f, 1.0f));
        vec3 c = min(rgb(values[7]) * (strength * pow(max(dot(normal, middle), 0.000001f), values[4].z)), vec3(1.0f));
        return vec4(c, max(c.x, max(c.y, c.z)));
    }
    return vec4(min(rgb(values[7]) * (strength * max(dot(normal, light), 0.0f)), vec3(1.0f)), 1.0f);
}

vec4 getConvolution(vec2 pos)
{
    int width = int(values[4].x);
    int height = int(values[4].y);
    int edges = int(values[6].x);
    bool keepAlpha = values[6].y > 0.0f;
    vec2 first = vec2(values[7].x, values[7].y);
    vec2 last = vec2(values[7].z, values[7].w);
    vec4 sum = vec4(0.0f);
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            vec2 p = pos + vec2(float(x) - values[4].z, float(y) - values[4].w) * vec2(values[5].z, values[5].w);
            if (edges == 1)
                p = clamp(p, first, last);
            if (edges == 2)
                p = first + mod(p - first, last - first + 1.0f);
            vec4 c = getInput(0, p);
            int i = y * width + x;
            sum = sum + (keepAlpha ? unpremultiply(c) : c) * values[8 + i / 4][i % 4];
        }
    }

    float alpha = getInput(0, pos).w;
    if (keepAlpha)
        return premultiply(vec4(rgb(sum) + values[5].x, alpha));
    sum = clamp(sum + values[5].x * alpha, vec4(0.0f), vec4(1.0f));
    return vec4(min(rgb(sum), vec3(sum.w)), sum.w);
}

vec4 getEffect(int type, vec2 pos)
{
    switch (type) {
    case COPY: return getCopy(pos);
    case SHRINK: return getSmaller(pos);
    case ENLARGE: return getLarger(pos);
    case BLUR: return getBlur(pos);
    case FLOOD: return values[4];
    case TURBULENCE: return getTurbulence(pos);
    case LIGHTING: return getLight(pos);
    case CONVOLUTION: return getConvolution(pos);
    case MORPHOLOGY: return getMorphology(pos);
    case DISPLACEMENT: return getDisplaced(pos);
    case TILE: {
        vec2 start = vec2(values[4].x, values[4].y);
        return getInput(0, start + mod(pos - start, vec2(values[4].z, values[4].w)));
    }
    }

    vec4 c = getInput(0, pos);
    if (type == COMPOSITE)
        return getComposite(c, getInput(1, pos));
    if (type == BLEND)
        return getBlended(c, getInput(1, pos));
    if (type == MASK)
        return c * dot(values[4], getInput(1, pos));

    c = unpremultiply(c);
    if (type == COLOUR_MATRIX)
        return getMatrix(c);
    if (type == TO_LINEAR)
        return premultiply(vec4(toLinear(c.x), toLinear(c.y), toLinear(c.z), c.w));
    if (type == TO_SRGB)
        return premultiply(vec4(toSRGB(c.x), toSRGB(c.y), toSRGB(c.z), c.w));
    return premultiply(vec4(getTransfer(0, c.x), getTransfer(1, c.y), getTransfer(2, c.z), getTransfer(3, c.w)));
}
)
// clang-format on

#undef VEZEL_EFFECT_SHADER
#undef VEZEL_EFFECT_ID
#undef VEZEL_EFFECT_TYPES

namespace VZEffectMath {
inline VZColour toColour(vec4 const& c)
{
    auto const toByte = [](float const value) { return static_cast<uint8_t>(std::lrint(std::clamp(value, 0.0f, 1.0f) * 255.0f)); };
    return { toByte(c.x), toByte(c.y), toByte(c.z), toByte(c.w) };
}

inline VZColour fromLinear(vec4 const& c)
{
    EffectShader shader;
    return toColour({ shader.toSRGB(c.x), shader.toSRGB(c.y), shader.toSRGB(c.z), c.w });
}
}

inline VZEffectMath::vec4 VZEffectDrawing::getColour(VZColour c, bool linear)
{
    auto const convert = [linear](float value) { return linear ? VZEffectMath::EffectShader().toLinear(value) : value; };
    return { convert(c.getFloatRed()), convert(c.getFloatGreen()), convert(c.getFloatBlue()), c.getFloatAlpha() };
}

inline void VZEffectDrawing::addRows(Type const type, std::span<vec4 const> const values, VZEffectMath::Buffer<vec4> const& input, std::span<vec4> const target, VZPoint<int> const start)
{
    auto const add = [&](VZPoint<int> const position, float const weight) {
        auto const part = VZRectangle<int>(position.x, position.y, static_cast<int>(target.size()), 1).getIntersection(input.area);
        if (part.isEmpty() || weight == 0.0f)
            return;
        auto* to = target.data() + part.getX() - position.x;
        auto const* from = input.pixels.data() + static_cast<ptrdiff_t>(part.getY() - input.area.getY()) * input.area.getWidth() + part.getX() - input.area.getX();
        for (int i = 0; i < part.getWidth(); i++)
            to[i] = to[i] + from[i] * weight;
    };

    if (type == ENLARGE) {
        auto const position = (static_cast<float>(start.y) + 0.5f) * values[0].z - 0.5f;
        auto const row = std::floor(position), t = position - row, u = 1.0f - t;
        std::array const weights { u * u * u / 6.0f, t * t * t * 0.5f - t * t + 2.0f / 3.0f, u * u * u * 0.5f - u * u + 2.0f / 3.0f, t * t * t / 6.0f };
        for (int i = 0; i < 4; i++)
            add({ start.x, static_cast<int>(row) - 1 + i }, weights[static_cast<size_t>(i)]);
        return;
    }

    add(start, values[0].z);
    VZPoint<int> const direction(static_cast<int>(values[0].x), static_cast<int>(values[0].y));
    for (int i = 1; i < static_cast<int>(values.size()); i++) {
        // Every sample is in between two pixels
        auto const second = i * 2, first = second - 1;
        auto const amount = values[static_cast<size_t>(i)].x - static_cast<float>(first), weight = values[static_cast<size_t>(i)].y;
        for (auto const side : { -1, 1 }) {
            add(start + direction * (first * side), weight * (1.0f - amount));
            add(start + direction * (second * side), weight * amount);
        }
    }
}

inline VZEffectMath::Buffer<VZEffectMath::vec4> VZEffectDrawing::run(Type const type, std::span<vec4 const> const values, std::array<VZEffectMath::Buffer<vec4> const*, 2> const& inputs, uint32_t const* const noise, VZRectangle<int> const& area)
{
    using namespace VZEffectMath;
    if (type == BLUR || (type == ENLARGE && values[0].y > 0.0f)) {
        Buffer<vec4> result(area.expanded(1));
        for (int y = 0; y < area.getHeight() && inputs[0]; y++)
            addRows(type, values, *inputs[0], { result.getRow(y), static_cast<size_t>(area.getWidth()) }, area.getPosition() + VZPoint<int>(0, y));
        return result;
    }

    std::array<vec4, maxValues> shaderValues;
    std::ranges::copy(values, shaderValues.begin() + 4);
    EffectShader shader;
    shader.values = shaderValues.data();
    shader.inputs = inputs;
    shader.noise = noise;
    auto const origin = area.getPosition().toFloat() + VZPoint<float>(0.5f, 0.5f);
    return Buffer<vec4>(area, [&](int const x, int const y) {
        auto const c = shader.getEffect(type, vec2(origin.x + static_cast<float>(x), origin.y + static_cast<float>(y)));
        auto const limit = [](float const value) { return value > 0.0f ? std::min(value, 1.0f) : 0.0f; }; // like a texture, also if it isn't a number
        return vec4(limit(c.x), limit(c.y), limit(c.z), limit(c.w));
    });
}

void VZEffectDrawing::render(std::vector<Pass> const& passes, auto const& drawSource, VZImage const& target)
{
    using namespace VZEffectMath;

    std::vector<Buffer<vec4>> buffers(passes.size());
    for (size_t i = 0; i < passes.size(); i++) {
        auto const& pass = passes[i];
        if (pass.area.isEmpty())
            continue;

        if (pass.source) {
            auto const image = drawSource(*pass.source, pass.area);
            VZImage::BitmapData const source(image, VZImage::BitmapData::readOnly);
            buffers[i] = Buffer<vec4>(pass.area, [&](int const x, int const y) {
                auto const* p = source.getPixelPointer(x, y);
                return vec4(p[2], p[1], p[0], p[3]) / 255.0f;
            });
            continue;
        }

        auto const noise = pass.type == TURBULENCE ? getNoise(pass.seed) : std::array<uint32_t, 256 * 3>();
        auto const getInput = [&](int const input) { return input < 0 ? nullptr : &buffers[static_cast<size_t>(input)]; };
        buffers[i] = run(pass.type, pass.values, { getInput(pass.inputs[0]), getInput(pass.inputs[1]) }, noise.data(), pass.area);
        for (auto const input : pass.inputs)
            if (input >= 0 && passes[static_cast<size_t>(input)].lastUse == i)
                buffers[static_cast<size_t>(input)] = {};
    }

    auto& result = buffers.back();
    VZImage::BitmapData const pixels(target, VZImage::BitmapData::writeOnly);
    for (int y = 0; y < pixels.height; y++) {
        auto const* pixel = result.getRow(y);
        for (int x = 0; x < pixels.width; x++) {
            auto const c = *pixel++ * 255.0f + 0.5f;
            auto* p = pixels.getPixelPointer(x, y);
            p[0] = static_cast<uint8_t>(c.z), p[1] = static_cast<uint8_t>(c.y), p[2] = static_cast<uint8_t>(c.x), p[3] = static_cast<uint8_t>(c.w);
        }
    }
}

static VZImage rasterize(VZPath const& path, VZTransform const& transform, int width, int height); // only the alpha channel

// The opacity of a few shadows on top of each other, blurred on the CPU. Renderers keep these as an image, so drawing a shadow only copies pixels
class VZShadowMask {
public:
    using Layer = VZGraphics::ShadowLayer;

    // Without a path, it's for every rectangle with these corners. If the renderer can enlarge images for free, large shadows get fewer pixels
    VZShadowMask(std::span<Layer const> const shadowLayers, float const corners, VZPath const& shape, float const newPixelScale, bool const canEnlarge)
        : layers(shadowLayers.begin(), shadowLayers.end())
        , cornerSize(corners)
        , path(shape)
        , pixelScale(newPixelScale)
    {
        constexpr float enoughPixels = 17.0f;
        auto const smallest = std::ranges::min_element(layers, {}, &Layer::radius);
        if (canEnlarge && smallest != layers.end())
            scale *= std::min(1.0f, enoughPixels / static_cast<float>(getRadius(*smallest) + 1));

        if (path.isEmpty())
            setRectangleBounds();
        else
            setPathBounds();
    }

    bool isFor(std::span<Layer const> const otherLayers, float const otherCornerSize, VZPath const& otherPath, float const otherScale) const
    {
        auto const getPixelRadius = [this](Layer const& layer) { return static_cast<int>(std::lrint(layer.radius * pixelScale)); };
        auto const isSameLayer = [&](Layer const& a, Layer const& b) { return getPixelRadius(a) == getPixelRadius(b) && a.opacity == b.opacity && a.offset == b.offset && a.spread == b.spread; };
        return std::abs(pixelScale - otherScale) < pixelScale * 0.0001f && cornerSize == otherCornerSize && std::ranges::equal(layers, otherLayers, isSameLayer) && path == otherPath;
    }

    // The part of a shadow before the middle of the rectangle, the middle, and the part after it. The middle is one pixel that gets stretched
    struct Part {
        float start, end, maskStart, maskEnd;
    };
    using Parts = std::array<Part, 3>;

    // Rectangles stretch a single pixel between the corners, and leave out the middle because whatever is there covers the shadow.
    // Parts that don't fit get cut off halfway. Paths use the whole mask. The area and the positions are in pixels of the mask
    void forEachPiece(VZRectangle<float> const& area, auto const& draw) const
    {
        if (!path.isEmpty()) {
            auto const r = bounds.toFloat();
            draw(0, 0, Part { r.getX(), r.getRight(), 0.0f, r.getWidth() }, Part { r.getY(), r.getBottom(), 0.0f, r.getHeight() });
            return;
        }

        auto const columns = getParts(area.getX(), area.getRight(), outside.left, inside.left, inside.right, outside.right);
        auto const rows = getParts(area.getY(), area.getBottom(), outside.top, inside.top, inside.bottom, outside.bottom);
        for (size_t row = 0; row < rows.size(); row++)
            for (size_t column = 0; column < columns.size(); column++)
                if ((row != 1 || column != 1) && columns[column].start < columns[column].end && rows[row].start < rows[row].end)
                    draw(row, column, columns[column], rows[row]);
    }

    float getScale() const { return pixelScale * scale; } // pixels per point

    VZRectangle<int> const& getBounds() const { return bounds; }

    // Only the geometry stays in the cache once the renderer has made its image
    VZEffectMath::Buffer<float> render() const
    {
        VZEffectMath::Buffer<float> mask(bounds);
        for (auto const& layer : layers) {
            if (path.isEmpty())
                addRectangle(mask.pixels, layer);
            else
                addPath(mask.pixels, layer);
        }
        return mask;
    }

private:
    struct Border {
        int top = 0, left = 0, bottom = 0, right = 0;
    };

    static Parts getParts(float const start, float const end, int const outsideStart, int const insideStart, int const insideEnd, int const outsideEnd)
    {
        auto const half = (end - start) * 0.5f, shift = static_cast<float>(insideStart - insideEnd) * 0.5f; // an offset makes one side longer
        auto const middle = static_cast<float>(outsideStart + insideStart), size = middle + 1.0f + static_cast<float>(insideEnd + outsideEnd);
        auto const depthStart = std::min(static_cast<float>(insideStart), half + shift), depthEnd = std::min(static_cast<float>(insideEnd), half - shift);
        return { { { start - outsideStart, start + depthStart, 0.0f, outsideStart + depthStart },
            { start + depthStart, end - depthEnd, middle + 0.5f, middle + 0.5f },
            { end - depthEnd, end + outsideEnd, size - outsideEnd - depthEnd, size } } };
    }

    void setRectangleBounds()
    {
        auto const getLargest = [](int const current, float const size) { return std::max(current, static_cast<int>(std::ceil(size - 0.001f))); };

        // The shape has to cover the middle, also next to its round corners and soft edges
        auto const covered = getLargest(0, cornerSize * getScale() * 0.3f + 1.0f);
        inside = { covered, covered, covered, covered };
        for (auto const& layer : layers) {
            auto const radius = static_cast<float>(getRadius(layer)), spread = layer.spread * getScale();
            auto const depth = std::max(radius, getCornerSize(layer)) - spread;
            auto const x = layer.offset.x * getScale(), y = layer.offset.y * getScale();
            outside = { getLargest(outside.top, radius + spread - y), getLargest(outside.left, radius + spread - x), getLargest(outside.bottom, radius + spread + y), getLargest(outside.right, radius + spread + x) };
            inside = { getLargest(inside.top, depth + y), getLargest(inside.left, depth + x), getLargest(inside.bottom, depth - y), getLargest(inside.right, depth - x) };
        }

        bounds = { outside.left + outside.right + inside.left + inside.right + 1, outside.top + outside.bottom + inside.top + inside.bottom + 1 };
    }

    void setPathBounds()
    {
        constexpr float maxSize = 2048.0f; // when zooming in, larger ones become blurry
        auto const shape = path.getBounds();
        scale = std::min(scale, maxSize / (std::max({ shape.getWidth(), shape.getHeight(), 1.0f }) * pixelScale));

        VZRectangle<float> area;
        for (auto const& layer : layers)
            area = area.getUnion(((shape.expanded(layer.spread) + layer.offset) * getScale()).expanded(static_cast<float>(getRadius(layer) + 1)));
        bounds = area.getSmallestIntegerContainer();
    }

    void addPath(std::span<float> const alpha, Layer const& layer) const
    {
        // The spread makes it larger from the middle
        auto const shape = path.getBounds();
        auto const stretch = [&](float const size) { return size > 0.0f ? std::max(0.0f, 1.0f + 2.0f * layer.spread / size) : 1.0f; };
        auto const transform = VZTransform::scale(stretch(shape.getWidth()), stretch(shape.getHeight()), shape.getCentreX(), shape.getCentreY()).translated(layer.offset).scaled(getScale()).translated(-bounds.getPosition());
        auto const pixels = getBlurred(path, transform, bounds.getWidth(), bounds.getHeight(), getRadius(layer));
        for (size_t i = 0; i < pixels.size(); i++)
            addLayer(alpha[i], pixels[i] * layer.opacity);
    }

    // The weights of the blur reach zero one pixel further, so with fewer pixels that has to stay in the same place
    int getRadius(Layer const& layer) const
    {
        auto const radius = static_cast<int>(std::lrint(layer.radius * pixelScale));
        return std::max(0, static_cast<int>(std::lrint(static_cast<float>(radius + 1) * scale)) - 1);
    }

    float getCornerSize(Layer const& layer) const
    {
        return std::max(0.0f, cornerSize + layer.spread) * getScale();
    }

    static void addLayer(float& alpha, float const added)
    {
        alpha += (1.0f - alpha) * added;
    }

    // Everything is the same as next to the corners, also further away from them, where a real shadow would become a bit darker
    void addRectangle(std::span<float> const alpha, Layer const& layer) const
    {
        // One corner, that starts at this pixel. The other sides are outside of it
        auto const radius = getRadius(layer);
        auto const corner = getCornerSize(layer);
        auto const start = radius + 1;
        auto const lastPixel = start + std::max(radius, static_cast<int>(std::ceil(corner))) + 1;
        auto const size = lastPixel + radius + 1;
        VZPath shape;
        shape.addRoundedRectangle(static_cast<float>(start), static_cast<float>(start), size + corner, size + corner, corner);
        auto const pixels = getBlurred(shape, {}, size, size, radius);

        // The distance to the closest side, as a position in the corner
        struct Position {
            int pixel;
            float fraction;
            bool isPastCorner;
            float edge = 0.0f;
        };
        auto const getPosition = [&](float const distance) {
            auto const position = std::clamp(distance + start, 0.0f, static_cast<float>(lastPixel - 1));
            auto const pixel = static_cast<int>(position + 0.001f);
            return Position { pixel, std::max(0.0f, position - pixel), distance > corner };
        };
        auto const pastCorner = getPosition(corner);
        auto const getPositions = [&](int const length, int const before, int const after, float const offset) {
            auto const first = before + (offset - layer.spread) * getScale(), last = length - after + (offset + layer.spread) * getScale();
            std::vector<Position> positions;
            positions.reserve(static_cast<size_t>(length));
            for (int i = 0; i < length; i++)
                positions.push_back(getPosition(std::min(i - first, last - i - 1)));
            return positions;
        };
        std::vector<float> row(size);
        auto const setRow = [&](Position const& y) {
            auto const* line = pixels.data() + static_cast<size_t>(y.pixel) * size;
            for (int x = 0; x < size; x++)
                row[x] = VZEffectMath::mix(line[x], line[x + size], y.fraction);
        };
        auto const sample = [&](Position const& x) { return VZEffectMath::mix(row[x.pixel], row[x.pixel + 1], x.fraction); };

        auto columns = getPositions(bounds.getWidth(), outside.left, outside.right, layer.offset.x);
        setRow(pastCorner);
        for (auto& x : columns) {
            x.edge = sample(x);
            if (x.isPastCorner)
                x.pixel = pastCorner.pixel, x.fraction = pastCorner.fraction;
        }

        auto* result = alpha.data();
        for (auto const& y : getPositions(bounds.getHeight(), outside.top, outside.bottom, layer.offset.y)) {
            setRow(y);
            auto const edge = sample(pastCorner);
            for (auto const& x : columns) {
                auto const shadow = !y.isPastCorner ? sample(x) : x.isPastCorner ? std::min(x.edge, edge) : x.edge;
                addLayer(*result++, shadow * layer.opacity);
            }
        }
    }

    // Every pixel becomes the average of its surroundings, with weights that go down in a straight line
    static std::vector<float> getBlurred(VZPath const& path, VZTransform const& transform, int width, int height, int const radius)
    {
        auto const image = rasterize(path, transform, width, height);

        std::vector<float> pixels(static_cast<size_t>(width) * height), swapped(pixels.size());
        auto const weight = static_cast<float>((radius + 1) * (radius + 1));
        auto const scale = 1.0f / (255.0f * weight * weight);
        VZImage::BitmapData const source(image, VZImage::BitmapData::readOnly);
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++)
                pixels[static_cast<size_t>(y) * width + x] = source.getLinePointer(y)[x];

        for (int direction = 0; radius > 0 && direction < 2; direction++) {
            blurRows(pixels, width, height, radius);
            for (int y = 0; y < height; y++)
                for (int x = 0; x < width; x++)
                    swapped[static_cast<size_t>(x) * height + y] = pixels[static_cast<size_t>(y) * width + x];
            pixels.swap(swapped);
            std::swap(width, height);
        }
        for (auto& pixel : pixels)
            pixel = std::clamp(pixel * scale, 0.0f, 1.0f);
        return pixels;
    }

    // Adds the rows below to each row, and after that the rows above. Together that gives the right weights
    static void blurRows(std::vector<float>& pixels, int const width, int const height, int const radius)
    {
        std::vector<float> sums(width);
        std::vector<float> const empty(width);
        for (bool const upwards : { false, true }) {
            auto const getRow = [&](int const row) { return pixels.data() + static_cast<size_t>(upwards ? height - 1 - row : row) * width; };
            std::ranges::fill(sums, 0.0f);
            for (int row = 0; row < std::min(radius + 1, height); row++)
                for (int x = 0; x < width; x++)
                    sums[x] += getRow(row)[x];

            for (int row = 0; row < height; row++) {
                auto* current = getRow(row);
                auto const* next = row + radius + 1 < height ? getRow(row + radius + 1) : empty.data();
                for (int x = 0; x < width; x++) {
                    auto const old = current[x];
                    current[x] = sums[x];
                    sums[x] += next[x] - old;
                }
            }
        }
    }

    // Everything that it depends on
    std::vector<Layer> layers;
    float cornerSize;
    VZPath path;
    float pixelScale;

    float scale = 1.0f; // relative to the pixels on the screen
    VZRectangle<int> bounds;
    Border outside, inside; // how far the shadow of a rectangle goes from every edge, on both sides of it
};
