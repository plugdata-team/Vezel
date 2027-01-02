/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once

#if JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED
#    include <juce_gui_basics/juce_gui_basics.h>

// clang-format off
using VZPath = juce::Path;
using VZColour = juce::Colour;
using VZGradient = juce::ColourGradient;
using VZTransform = juce::AffineTransform;
using VZImage = juce::Image;
using VZPixelFormat = juce::Image::PixelFormat;
using VZString = juce::String;
using VZFont = juce::Font;
using VZJustification = juce::Justification;
using VZFile = juce::File;
template<typename T> using VZPoint = juce::Point<T>;
template<typename T> using VZRectangle = juce::Rectangle<T>;
// clang-format on

#else

// The same functions as the classes of JUCE, as far as Vezel needs them
#    include <algorithm>
#    include <array>
#    include <cassert>
#    include <cmath>
#    include <cstdint>
#    include <filesystem>
#    include <memory>
#    include <string>
#    include <unordered_map>
#    include <utility>
#    include <vector>

#    define jassert(condition) assert(condition)
#    define jassertfalse assert(false)
#    ifdef _MSC_VER
#        define forcedinline __forceinline
#    else
#        define forcedinline inline __attribute__((always_inline))
#    endif

using VZString = std::string; // UTF-8
using VZFile = std::filesystem::path;

enum class VZPixelFormat {
    ARGB, // premultiplied, with the bytes in the order blue, green, red, alpha
    SingleChannel
};

struct VZTransform;

template<typename T>
struct VZPoint {
    T x {}, y {};

    constexpr VZPoint() = default;
    constexpr VZPoint(T const initialX, T const initialY)
        : x(initialX)
        , y(initialY)
    {
    }

    bool operator==(VZPoint const&) const = default;
    VZPoint operator+(VZPoint const other) const { return { x + other.x, y + other.y }; }
    VZPoint operator-(VZPoint const other) const { return { x - other.x, y - other.y }; }
    VZPoint operator-() const { return { -x, -y }; }
    VZPoint operator*(T const factor) const { return { x * factor, y * factor }; }
    VZPoint operator/(T const factor) const { return { x / factor, y / factor }; }
    VZPoint operator/(VZPoint const other) const { return { x / other.x, y / other.y }; }
    VZPoint& operator+=(VZPoint const other) { return *this = *this + other; }
    VZPoint& operator-=(VZPoint const other) { return *this = *this - other; }
    VZPoint& operator/=(T const factor) { return *this = *this / factor; }

    bool isOrigin() const { return x == T() && y == T(); }
    bool isFinite() const { return std::isfinite(x) && std::isfinite(y); }
    T getDotProduct(VZPoint const other) const { return x * other.x + y * other.y; }
    T getDistanceSquaredFromOrigin() const { return getDotProduct(*this); }
    T getDistanceFromOrigin() const { return std::hypot(x, y); }
    T getDistanceSquaredFrom(VZPoint const other) const { return (*this - other).getDistanceSquaredFromOrigin(); }
    T getDistanceFrom(VZPoint const other) const { return (*this - other).getDistanceFromOrigin(); }
    VZPoint transformedBy(VZTransform const& transform) const;

    VZPoint<float> toFloat() const { return { static_cast<float>(x), static_cast<float>(y) }; }
    VZPoint<int> toInt() const { return { static_cast<int>(x), static_cast<int>(y) }; }
};

struct VZTransform {
    float mat00 = 1.0f, mat01 = 0.0f, mat02 = 0.0f;
    float mat10 = 0.0f, mat11 = 1.0f, mat12 = 0.0f;

    VZTransform() = default;
    VZTransform(float const m00, float const m01, float const m02, float const m10, float const m11, float const m12)
        : mat00(m00)
        , mat01(m01)
        , mat02(m02)
        , mat10(m10)
        , mat11(m11)
        , mat12(m12)
    {
    }

    bool operator==(VZTransform const&) const = default;

    static VZTransform translation(float const x, float const y) { return { 1.0f, 0.0f, x, 0.0f, 1.0f, y }; }
    template<typename T>
    static VZTransform translation(VZPoint<T> const offset) { return translation(static_cast<float>(offset.x), static_cast<float>(offset.y)); }
    static VZTransform scale(float const x, float const y, float const pivotX = 0.0f, float const pivotY = 0.0f) { return { x, 0.0f, pivotX * (1.0f - x), 0.0f, y, pivotY * (1.0f - y) }; }
    static VZTransform scale(float const factor) { return scale(factor, factor); }
    static VZTransform rotation(float const radians, float const pivotX = 0.0f, float const pivotY = 0.0f)
    {
        auto const c = std::cos(radians), s = std::sin(radians);
        return { c, -s, pivotX - c * pivotX + s * pivotY, s, c, pivotY - s * pivotX - c * pivotY };
    }

    VZTransform followedBy(VZTransform const& other) const
    {
        return { other.mat00 * mat00 + other.mat01 * mat10, other.mat00 * mat01 + other.mat01 * mat11, other.mat00 * mat02 + other.mat01 * mat12 + other.mat02,
            other.mat10 * mat00 + other.mat11 * mat10, other.mat10 * mat01 + other.mat11 * mat11, other.mat10 * mat02 + other.mat11 * mat12 + other.mat12 };
    }

    VZTransform translated(float const x, float const y) const { return { mat00, mat01, mat02 + x, mat10, mat11, mat12 + y }; }
    template<typename T>
    VZTransform translated(VZPoint<T> const offset) const { return translated(static_cast<float>(offset.x), static_cast<float>(offset.y)); }
    VZTransform scaled(float const x, float const y) const { return followedBy(scale(x, y)); }
    VZTransform scaled(float const factor) const { return scaled(factor, factor); }
    VZTransform withAbsoluteTranslation(float const x, float const y) const { return { mat00, mat01, x, mat10, mat11, y }; }

    VZTransform inverted() const
    {
        if (isSingularity())
            return *this;

        auto const factor = 1.0 / (static_cast<double>(mat00) * mat11 - static_cast<double>(mat01) * mat10);
        auto const m00 = static_cast<float>(mat11 * factor), m01 = static_cast<float>(-mat01 * factor);
        auto const m10 = static_cast<float>(-mat10 * factor), m11 = static_cast<float>(mat00 * factor);
        return { m00, m01, -mat02 * m00 - mat12 * m01, m10, m11, -mat02 * m10 - mat12 * m11 };
    }

    float getTranslationX() const { return mat02; }
    float getTranslationY() const { return mat12; }
    float getDeterminant() const { return mat00 * mat11 - mat01 * mat10; }
    bool isSingularity() const { return getDeterminant() == 0.0f; }
    bool isIdentity() const { return *this == VZTransform(); }
    bool isOnlyTranslation() const { return mat00 == 1.0f && mat01 == 0.0f && mat10 == 0.0f && mat11 == 1.0f; }
};

template<typename T>
VZPoint<T> VZPoint<T>::transformedBy(VZTransform const& t) const
{
    return { static_cast<T>(t.mat00 * x + t.mat01 * y + t.mat02), static_cast<T>(t.mat10 * x + t.mat11 * y + t.mat12) };
}

template<typename T>
class VZRectangle {
public:
    VZRectangle() = default;
    VZRectangle(T const width, T const height)
        : w(width)
        , h(height)
    {
    }
    VZRectangle(T const initialX, T const initialY, T const width, T const height)
        : x(initialX)
        , y(initialY)
        , w(width)
        , h(height)
    {
    }
    VZRectangle(VZPoint<T> const a, VZPoint<T> const b)
        : VZRectangle(leftTopRightBottom(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)))
    {
    }

    static VZRectangle leftTopRightBottom(T const left, T const top, T const right, T const bottom) { return { left, top, right - left, bottom - top }; }

    static VZRectangle findAreaContainingPoints(VZPoint<T> const* points, int const num)
    {
        if (num <= 0)
            return {};
        auto low = points[0], high = points[0];
        for (int i = 1; i < num; i++) {
            low = { std::min(low.x, points[i].x), std::min(low.y, points[i].y) };
            high = { std::max(high.x, points[i].x), std::max(high.y, points[i].y) };
        }
        return { low, high };
    }

    bool operator==(VZRectangle const&) const = default;

    T getX() const { return x; }
    T getY() const { return y; }
    T getWidth() const { return w; }
    T getHeight() const { return h; }
    T getRight() const { return x + w; }
    T getBottom() const { return y + h; }
    T getCentreX() const { return x + w / 2; }
    T getCentreY() const { return y + h / 2; }
    VZPoint<T> getPosition() const { return { x, y }; }
    VZPoint<T> getTopLeft() const { return { x, y }; }
    VZPoint<T> getTopRight() const { return { getRight(), y }; }
    VZPoint<T> getBottomLeft() const { return { x, getBottom() }; }
    VZPoint<T> getBottomRight() const { return { getRight(), getBottom() }; }
    VZPoint<T> getCentre() const { return { getCentreX(), getCentreY() }; }
    bool isEmpty() const { return w <= T() || h <= T(); }
    bool isFinite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(w) && std::isfinite(h); }

    VZRectangle translated(T const dx, T const dy) const { return { x + dx, y + dy, w, h }; }
    VZRectangle operator+(VZPoint<T> const offset) const { return { x + offset.x, y + offset.y, w, h }; }
    VZRectangle operator-(VZPoint<T> const offset) const { return { x - offset.x, y - offset.y, w, h }; }
    VZRectangle operator*(float const factor) const { return { static_cast<T>(x * factor), static_cast<T>(y * factor), static_cast<T>(w * factor), static_cast<T>(h * factor) }; }
    VZRectangle operator/(float const factor) const { return { static_cast<T>(x / factor), static_cast<T>(y / factor), static_cast<T>(w / factor), static_cast<T>(h / factor) }; }
    VZRectangle withPosition(VZPoint<T> const position) const { return { position.x, position.y, w, h }; }
    void setPosition(T const newX, T const newY) { x = newX, y = newY; }
    VZRectangle withZeroOrigin() const { return { w, h }; }
    VZRectangle withHeight(T const height) const { return { x, y, w, height }; }
    VZRectangle withTrimmedTop(T const amount) const { return { x, y + amount, w, h - amount }; }
    VZRectangle withTrimmedRight(T const amount) const { return { x, y, w - amount, h }; }
    VZRectangle withTrimmedBottom(T const amount) const { return { x, y, w, h - amount }; }
    VZRectangle expanded(T const dx, T const dy) const { return { x - dx, y - dy, std::max(T(), w + dx * 2), std::max(T(), h + dy * 2) }; }
    VZRectangle expanded(T const distance) const { return expanded(distance, distance); }
    VZRectangle reduced(T const dx, T const dy) const { return expanded(-dx, -dy); }
    VZRectangle reduced(T const distance) const { return expanded(-distance, -distance); }

    // These cut off a part and return it
    VZRectangle removeFromTop(T amount)
    {
        amount = std::min(amount, h);
        VZRectangle const part(x, y, w, amount);
        *this = withTrimmedTop(amount);
        return part;
    }

    VZRectangle removeFromBottom(T amount)
    {
        amount = std::min(amount, h);
        *this = withTrimmedBottom(amount);
        return { x, getBottom(), w, amount };
    }

    VZRectangle removeFromLeft(T amount)
    {
        amount = std::min(amount, w);
        VZRectangle const part(x, y, amount, h);
        *this = { x + amount, y, w - amount, h };
        return part;
    }

    VZRectangle removeFromRight(T amount)
    {
        amount = std::min(amount, w);
        *this = withTrimmedRight(amount);
        return { getRight(), y, amount, h };
    }

    bool contains(VZPoint<T> const point) const { return point.x >= x && point.y >= y && point.x < getRight() && point.y < getBottom(); }
    bool contains(VZRectangle const& other) const { return x <= other.x && y <= other.y && getRight() >= other.getRight() && getBottom() >= other.getBottom(); }
    bool intersects(VZRectangle const& other) const { return getRight() > other.x && getBottom() > other.y && x < other.getRight() && y < other.getBottom() && !isEmpty() && !other.isEmpty(); }

    VZRectangle getIntersection(VZRectangle const& other) const
    {
        auto const result = leftTopRightBottom(std::max(x, other.x), std::max(y, other.y), std::min(getRight(), other.getRight()), std::min(getBottom(), other.getBottom()));
        return result.w >= T() && result.h >= T() ? result : VZRectangle();
    }

    VZRectangle getUnion(VZRectangle const& other) const
    {
        if (other.isEmpty())
            return *this;
        if (isEmpty())
            return other;
        return leftTopRightBottom(std::min(x, other.x), std::min(y, other.y), std::max(getRight(), other.getRight()), std::max(getBottom(), other.getBottom()));
    }

    VZRectangle transformedBy(VZTransform const& transform) const
    {
        std::array const corners { getTopLeft().transformedBy(transform), getTopRight().transformedBy(transform), getBottomLeft().transformedBy(transform), getBottomRight().transformedBy(transform) };
        return findAreaContainingPoints(corners.data(), 4);
    }

    VZRectangle<float> toFloat() const { return { static_cast<float>(x), static_cast<float>(y), static_cast<float>(w), static_cast<float>(h) }; }
    VZRectangle<int> toNearestInt() const { return { round(x), round(y), round(w), round(h) }; }
    VZRectangle<int> toNearestIntEdges() const { return VZRectangle<int>::leftTopRightBottom(round(x), round(y), round(getRight()), round(getBottom())); }
    VZRectangle<int> getSmallestIntegerContainer() const { return VZRectangle<int>::leftTopRightBottom(floor(x), floor(y), ceil(getRight()), ceil(getBottom())); }
    VZRectangle<int> getLargestIntegerWithin() const
    {
        auto const left = ceil(x), top = ceil(y);
        return { left, top, std::max(0, floor(getRight()) - left), std::max(0, floor(getBottom()) - top) };
    }

private:
    static int toInt(double const value) { return static_cast<int>(std::clamp(value, -1.0e9, 1.0e9)); } // so the width fits in an int too
    static int round(T const value) { return static_cast<int>(std::lrint(value)); }
    static int floor(T const value) { return toInt(std::floor(value)); }
    static int ceil(T const value) { return toInt(std::ceil(value)); }

    T x {}, y {}, w {}, h {};
};

class VZPath {
    struct Element;

public:
    class Iterator {
    public:
        enum PathElementType {
            startNewSubPath,
            lineTo,
            quadraticTo,
            cubicTo,
            closePath
        };

        explicit Iterator(VZPath const& pathToUse)
            : path(pathToUse)
        {
        }

        bool next();

        PathElementType elementType = startNewSubPath;
        float x1 = 0.0f, y1 = 0.0f, x2 = 0.0f, y2 = 0.0f, x3 = 0.0f, y3 = 0.0f;

    private:
        VZPath const& path;
        size_t index = 0;
    };

    bool operator==(VZPath const& other) const { return nonZeroWinding == other.nonZeroWinding && elements == other.elements; }

    void startNewSubPath(VZPoint<float> const start) { add(Iterator::startNewSubPath, { start }); }
    void startNewSubPath(float const x, float const y) { startNewSubPath({ x, y }); }
    void lineTo(VZPoint<float> const end) { add(Iterator::lineTo, { end }); }
    void lineTo(float const x, float const y) { lineTo({ x, y }); }
    void quadraticTo(VZPoint<float> const control, VZPoint<float> const end) { add(Iterator::quadraticTo, { control, end }); }
    void quadraticTo(float const x1, float const y1, float const x2, float const y2) { quadraticTo({ x1, y1 }, { x2, y2 }); }
    void cubicTo(VZPoint<float> const control1, VZPoint<float> const control2, VZPoint<float> const end) { add(Iterator::cubicTo, { control1, control2, end }); }
    void cubicTo(float const x1, float const y1, float const x2, float const y2, float const x3, float const y3) { cubicTo({ x1, y1 }, { x2, y2 }, { x3, y3 }); }
    void closeSubPath()
    {
        if (!elements.empty() && elements.back().type != Iterator::closePath)
            elements.push_back({ Iterator::closePath, {} });
    }

    template<typename T>
    void addRectangle(VZRectangle<T> const& area)
    {
        auto const r = area.toFloat();
        startNewSubPath(r.getBottomLeft());
        lineTo(r.getTopLeft());
        lineTo(r.getTopRight());
        lineTo(r.getBottomRight());
        closeSubPath();
    }

    void addRoundedRectangle(VZRectangle<float> const& area, float cornerSize);
    void addRoundedRectangle(float const x, float const y, float const width, float const height, float const cornerSize) { addRoundedRectangle({ x, y, width, height }, cornerSize); }
    void addEllipse(VZRectangle<float> const& area);
    void addPath(VZPath const& other, VZTransform const& transform = {});
    void applyTransform(VZTransform const& transform);

    bool isEmpty() const
    {
        return std::ranges::all_of(elements, [](Element const& e) { return e.type == Iterator::startNewSubPath || e.type == Iterator::closePath; });
    }

    VZRectangle<float> getBounds() const { return bounds; }
    VZRectangle<float> getBoundsTransformed(VZTransform const& transform) const { return bounds.transformedBy(transform); }
    bool isUsingNonZeroWinding() const { return nonZeroWinding; }
    void setUsingNonZeroWinding(bool const shouldBeNonZero) { nonZeroWinding = shouldBeNonZero; }

private:
    struct Element {
        Iterator::PathElementType type;
        std::array<VZPoint<float>, 3> points;
        bool operator==(Element const&) const = default;
    };

    static size_t getNumPoints(Iterator::PathElementType const type) { return type == Iterator::closePath ? 0 : type == Iterator::cubicTo ? 3 : type == Iterator::quadraticTo ? 2 : 1; }

    void add(Iterator::PathElementType const type, std::array<VZPoint<float>, 3> const& points)
    {
        if (elements.empty() && type != Iterator::startNewSubPath)
            startNewSubPath({});
        elements.push_back({ type, points });
        include(elements.back(), elements.size() == 1);
    }

    void include(Element const& element, bool const isFirst)
    {
        for (size_t i = 0; i < getNumPoints(element.type); i++) {
            auto const point = element.points[i];
            auto const low = isFirst && i == 0 ? point : bounds.getTopLeft(), high = isFirst && i == 0 ? point : bounds.getBottomRight();
            bounds = { VZPoint<float>(std::min(low.x, point.x), std::min(low.y, point.y)), VZPoint<float>(std::max(high.x, point.x), std::max(high.y, point.y)) };
        }
    }

    std::vector<Element> elements;
    VZRectangle<float> bounds; // of all points, also the control points
    bool nonZeroWinding = true;
};

inline bool VZPath::Iterator::next()
{
    if (index == path.elements.size())
        return false;
    auto const& [type, points] = path.elements[index++];
    elementType = type;
    x1 = points[0].x, y1 = points[0].y, x2 = points[1].x, y2 = points[1].y, x3 = points[2].x, y3 = points[2].y;
    return true;
}

// Not premultiplied
class VZColour {
public:
    struct Premultiplied {
        uint8_t blue = 0, green = 0, red = 0, alpha = 0;
    };

    constexpr VZColour() = default;
    constexpr explicit VZColour(uint32_t const colour)
        : argb(colour)
    {
    }
    constexpr VZColour(uint8_t const red, uint8_t const green, uint8_t const blue, uint8_t const alpha = 255)
        : argb(static_cast<uint32_t>(alpha) << 24 | static_cast<uint32_t>(red) << 16 | static_cast<uint32_t>(green) << 8 | blue)
    {
    }

    bool operator==(VZColour const&) const = default;

    uint32_t getARGB() const { return argb; }
    uint8_t getAlpha() const { return static_cast<uint8_t>(argb >> 24); }
    uint8_t getRed() const { return static_cast<uint8_t>(argb >> 16); }
    uint8_t getGreen() const { return static_cast<uint8_t>(argb >> 8); }
    uint8_t getBlue() const { return static_cast<uint8_t>(argb); }
    float getFloatAlpha() const { return getAlpha() / 255.0f; }
    float getFloatRed() const { return getRed() / 255.0f; }
    float getFloatGreen() const { return getGreen() / 255.0f; }
    float getFloatBlue() const { return getBlue() / 255.0f; }
    bool isOpaque() const { return getAlpha() == 255; }
    bool isTransparent() const { return getAlpha() == 0; }
    VZColour withAlpha(float const alpha) const { return VZColour((argb & 0xffffff) | static_cast<uint32_t>(std::lrint(std::clamp(alpha, 0.0f, 1.0f) * 255.0f)) << 24); }
    VZColour withMultipliedAlpha(float const factor) const { return withAlpha(getFloatAlpha() * factor); }

    Premultiplied getPixelARGB() const
    {
        auto const multiply = [this](uint8_t const value) { return static_cast<uint8_t>((value * getAlpha() + 127) / 255); };
        return { multiply(getBlue()), multiply(getGreen()), multiply(getRed()), getAlpha() };
    }

private:
    uint32_t argb = 0;
};

class VZGradient {
public:
    VZGradient() = default;
    VZGradient(VZColour const colour1, VZPoint<float> const start, VZColour const colour2, VZPoint<float> const end, bool const shouldBeRadial)
        : point1(start)
        , point2(end)
        , isRadial(shouldBeRadial)
        , stops { { 0.0, colour1 }, { 1.0, colour2 } }
    {
    }

    // At 0, this replaces the first colour
    void addColour(double const proportion, VZColour const colour)
    {
        if (proportion <= 0.0 && !stops.empty())
            stops.front() = { 0.0, colour };
        else
            stops.insert(std::ranges::upper_bound(stops, proportion, {}, &Stop::first), { proportion, colour });
    }

    int getNumColours() const { return static_cast<int>(stops.size()); }
    VZColour getColour(int const index) const { return stops[static_cast<size_t>(index)].second; }
    double getColourPosition(int const index) const { return stops[static_cast<size_t>(index)].first; }
    bool isInvisible() const { return std::ranges::all_of(stops, [](Stop const& stop) { return stop.second.isTransparent(); }); }

    void createLookupTable(VZColour::Premultiplied* table, int numEntries) const;

    // If the radius of the end isn't negative, a radial gradient goes from a circle around the first point to one around the second point.
    // Otherwise it starts in the first point, and the second point is on the edge
    VZPoint<float> point1, point2;
    float startRadius = 0.0f, endRadius = -1.0f;
    bool isRadial = false;

    enum class SpreadMethod {
        pad,
        reflect,
        repeat
    } spreadMethod = SpreadMethod::pad; // what it does after the last colour

private:
    using Stop = std::pair<double, VZColour>;
    std::vector<Stop> stops;
};

// Copies share their pixels
class VZImage {
public:
    class BitmapData {
    public:
        enum ReadWriteMode {
            readOnly,
            writeOnly,
            readWrite
        };

        BitmapData(VZImage const& image, VZRectangle<int> area, ReadWriteMode mode);
        BitmapData(VZImage const& image, ReadWriteMode const mode)
            : BitmapData(image, image.getBounds(), mode)
        {
        }

        uint8_t* getLinePointer(int const y) const { return data + static_cast<ptrdiff_t>(y) * lineStride; }
        uint8_t* getPixelPointer(int const x, int const y) const { return getLinePointer(y) + static_cast<ptrdiff_t>(x) * pixelStride; }

        uint8_t* const data;
        VZPixelFormat const pixelFormat;
        int const lineStride, pixelStride, width, height;
    };

    VZImage() = default;
    VZImage(VZPixelFormat const pixelFormat, int const width, int const height, [[maybe_unused]] bool const clearImage)
        : format(pixelFormat)
        , pixels(std::make_shared<Pixels>(width, height, pixelFormat == VZPixelFormat::ARGB ? 4 : 1))
    {
    }

    // From RGBA pixels that aren't premultiplied, like the ones from most image files
    static VZImage fromRGBA(int width, int height, uint8_t const* pixels);

    bool operator==(VZImage const&) const = default;

    bool isValid() const { return pixels != nullptr; }
    bool isNull() const { return !isValid(); }
    bool isARGB() const { return isValid() && format == VZPixelFormat::ARGB; }
    bool isSingleChannel() const { return isValid() && format == VZPixelFormat::SingleChannel; }
    int getWidth() const { return pixels ? pixels->width : 0; }
    int getHeight() const { return pixels ? pixels->height : 0; }
    VZRectangle<int> getBounds() const { return { getWidth(), getHeight() }; }

    VZImage convertedToFormat(VZPixelFormat newFormat) const; // always a copy
    VZImage createCopy() const { return convertedToFormat(format); }

private:
    friend class VZGraphicsContext;

    struct Pixels {
        Pixels(int const imageWidth, int const imageHeight, int const bytesPerPixel)
            : width(imageWidth)
            , height(imageHeight)
            , pixelStride(bytesPerPixel)
            , lineStride((imageWidth * bytesPerPixel + 3) & ~3)
            , data(static_cast<size_t>(lineStride) * static_cast<size_t>(imageHeight))
        {
        }

        int const width, height, pixelStride, lineStride;
        std::vector<uint8_t> data;
        std::vector<std::pair<std::shared_ptr<class VZTexture const>, int>> textures; // with their flags, until the pixels change
    };

    VZPixelFormat format = VZPixelFormat::ARGB;
    std::shared_ptr<Pixels> pixels;
};

// Every font with another size can use the same one. To use your own library for text, derive from this. All sizes are in ems
class VZTypeface {
public:
    using Ptr = std::shared_ptr<VZTypeface>;

    struct Glyph {
        size_t character; // the first one in the text that it belongs to
        int index; // 0 if the font doesn't have this character
        float x, y, advance; // y goes up
        Ptr fallback {}; // if it comes from another typeface
    };

#    if VEZEL_FREETYPE
    // These return nullptr if it isn't a font
    static Ptr createFromFile(std::string const& path, int faceIndex = 0);
    static Ptr createFromData(void const* data, size_t size, int faceIndex = 0); // keeps a copy
#    endif

    VZTypeface(float ascentToUse, float descentToUse);
    VZTypeface(VZTypeface const&) = delete;
    virtual ~VZTypeface() = default;

    // Characters that this one doesn't have come from the first fallback that has them. Only works with your own typeface if you override it
    virtual void addFallback(Ptr const&) { jassertfalse; }

    virtual VZPath getOutline(int glyph) const = 0; // from the left of the baseline, y goes down
    virtual VZImage getImage(int, VZRectangle<float>&) const { return {}; } // for emoji, also sets the area of the image

    // Remembers the result of layOut()
    std::vector<Glyph> const& getGlyphs(std::u32string const& text);

    float const ascent, descent;
    uint32_t const id;

protected:
    // One line of text, with the glyphs from left to right
    virtual std::vector<Glyph> layOut(std::u32string const& text) const = 0;

    std::unordered_map<std::u32string, std::vector<Glyph>> lines;
};

// The height is that of a line: from the top of the letters to the bottom
class VZFont {
public:
    class Justification {
    public:
        enum Flags {
            left = 1,
            right = 2,
            horizontallyCentred = 4,
            top = 8,
            bottom = 16,
            verticallyCentred = 32,
            centred = horizontallyCentred | verticallyCentred,
            centredLeft = left | verticallyCentred,
            centredRight = right | verticallyCentred,
            centredTop = horizontallyCentred | top,
            centredBottom = horizontallyCentred | bottom,
            topLeft = left | top,
            topRight = right | top,
            bottomLeft = left | bottom,
            bottomRight = right | bottom
        };

        Justification(int const justificationFlags)
            : flags(justificationFlags)
        {
        }

        bool operator==(Justification const&) const = default;

        VZRectangle<float> appliedToRectangle(VZRectangle<float> const& area, VZRectangle<float> const& space) const
        {
            auto const offsetX = flags & right ? 1.0f : flags & horizontallyCentred ? 0.5f : 0.0f;
            auto const offsetY = flags & bottom ? 1.0f : flags & verticallyCentred ? 0.5f : 0.0f;
            return area.withPosition({ space.getX() + (space.getWidth() - area.getWidth()) * offsetX, space.getY() + (space.getHeight() - area.getHeight()) * offsetY });
        }

    private:
        int flags;
    };

    VZFont() = default;
    VZFont(VZTypeface::Ptr typefaceToUse, float const fontHeight)
        : typeface(std::move(typefaceToUse))
        , height(fontHeight)
    {
    }

    bool operator==(VZFont const&) const = default;

    VZTypeface::Ptr const& getTypefacePtr() const { return typeface; }
    float getHeight() const { return height; }
    VZFont withHeight(float newHeight) const;
    float getHorizontalScale() const { return horizontalScale; }
    void setHorizontalScale(float const newScale) { horizontalScale = newScale; }
    bool isUnderlined() const { return underlined; }
    void setUnderline(bool const shouldBeUnderlined) { underlined = shouldBeUnderlined; }

    float getHeightInPoints() const;
    float getAscent() const;
    float getDescent() const { return height - getAscent(); }
    float getStringWidthFloat(VZString const& text) const;

private:
    VZTypeface::Ptr typeface;
    float height = 14.0f, horizontalScale = 1.0f;
    bool underlined = false;
};

using VZJustification = VZFont::Justification;

#endif

namespace VZColours {
inline VZColour const black { 0xff000000 }, white { 0xffffffff }, transparentBlack { 0u };
}
