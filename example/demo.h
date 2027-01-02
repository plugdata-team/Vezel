#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>

// The demo that all examples draw. It only uses what the types of Vezel have both with and without JUCE, so include vezel_juce.h or
// vezel.h before this. Parts of it come from the demo of NanoVG

inline VZRectangle<float> getArea(VZPoint<float> const centre, float const width, float const height)
{
    return { centre.x - width * 0.5f, centre.y - height * 0.5f, width, height };
}

inline VZRectangle<float> getCircle(VZPoint<float> const centre, float const radius)
{
    return getArea(centre, radius * 2.0f, radius * 2.0f);
}

// Clockwise from the top
inline VZPoint<float> getPointOnCircle(VZPoint<float> const centre, float const radius, float const angle)
{
    return { centre.x + radius * std::sin(angle), centre.y - radius * std::cos(angle) };
}

inline VZColour mix(VZColour const a, VZColour const b, float const amount)
{
    auto const get = [amount](float const from, float const to) { return static_cast<uint8_t>(std::lrint((from + (to - from) * amount) * 255.0f)); };
    return { get(a.getFloatRed(), b.getFloatRed()), get(a.getFloatGreen(), b.getFloatGreen()), get(a.getFloatBlue(), b.getFloatBlue()), get(a.getFloatAlpha(), b.getFloatAlpha()) };
}

inline VZColour getHue(float const hue, float const saturation = 1.0f, float const brightness = 1.0f)
{
    auto const get = [=](float const offset) {
        auto const channel = std::clamp(std::abs(std::fmod(hue + offset, 1.0f) * 6.0f - 3.0f) - 1.0f, 0.0f, 1.0f);
        return static_cast<uint8_t>(std::lrint(brightness * (1.0f - saturation + saturation * channel) * 255.0f));
    };
    return { get(1.0f), get(2.0f / 3.0f), get(1.0f / 3.0f) };
}

// GLSL and Metal are similar enough that one source works for both. The functions after it draw something similar without the GPU
namespace DemoShaders {
using Shape = VZShader::Shape;
using Parameters = VZShader::Parameters;

// Both the northern lights and the planet use these
inline constexpr auto cloudsSource = R"(
// Goes smoothly from one random number to the next, between 0 and 1
float getNoise(vec2 pos)
{
    vec2 cell = floor(pos), f = fract(pos);
    f *= f * (3.0f - 2.0f * f);
    vec4 corners = fract(sin(vec4(0.0f, 1.0f, 57.0f, 58.0f) + dot(cell, vec2(1.0f, 57.0f))) * 43758.5453f);
    return mix(mix(corners.x, corners.y, f.x), mix(corners.z, corners.w, f.x), f.y);
}

float getClouds(vec2 pos)
{
    float result = 0.0f, amount = 0.5f;
    for (int i = 0; i < 4; i++) {
        result += getNoise(pos) * amount;
        pos = vec2(pos.x * 1.6f - pos.y * 1.2f, pos.x * 1.2f + pos.y * 1.6f) + 7.0f;
        amount *= 0.5f;
    }
    return result;
}
)";

// Northern lights. Colour 0 is the sky and the others are the light, value 0 is the time
inline VZString const auroraSource = VZString(cloudsSource) + R"(
vec4 aurora()
{
    vec2 pos = getPosition() / getExtent().y;
    float time = getValue(0);
    vec2 wind = vec2(getClouds(pos * 0.9f + time * 0.12f), getClouds(pos * 0.9f + 5.2f - time * 0.1f));
    float light = getClouds(pos * vec2(1.1f, 0.5f) + wind * 2.6f), curtain = 1.0f - abs(light * 2.2f - 1.0f);
    vec4 colour = mix(getColour(1), getColour(2), smoothstep(0.3f, 0.65f, wind.x));
    colour = mix(colour, getColour(3), smoothstep(0.45f, 0.75f, wind.y));
    return mix(getColour(0), colour, clamp(curtain * curtain * curtain * 1.15f, 0.0f, 1.0f));
}
)";

inline VZShader const aurora("aurora", auroraSource, auroraSource, [](VZGraphics& g, Shape const& shape, Parameters const& parameters) {
    auto const& [sky, colour1, colour2, colour3] = parameters.colours;
    g.setGradientFill({ mix(sky, colour1, 0.6f), shape.area.getTopLeft(), mix(sky, colour3, 0.6f), shape.area.getBottomRight(), false });
    g.fillRect(shape.area);
});

// A planet with a ring. Colours 0 to 2 are its clouds and colour 3 is the ring, value 0 is the time
inline VZString const planetSource = VZString(cloudsSource) + R"(
vec4 planet()
{
    vec2 pos = getPosition() / getExtent().y * 2.1f; // so the radius is 1
    pos = vec2(pos.x * 0.94f + pos.y * 0.34f, pos.y * 0.94f - pos.x * 0.34f);
    float d = length(pos), disc = getCoverage(d - 1.0f);

    vec3 normal = vec3(pos, sqrt(max(1.0f - d * d, 0.0f)));
    vec2 place = vec2(atan(normal.x, normal.z) + getValue(0) * 0.15f, asin(clamp(normal.y, -1.0f, 1.0f)));
    float storm = getClouds(place * vec2(1.5f, 4.0f));
    vec4 surface = mix(getColour(0), getColour(1), 0.5f + 0.5f * sin(place.y * 11.0f + storm * 7.0f));
    surface = mix(surface, getColour(2), smoothstep(0.45f, 0.75f, getClouds(place * vec2(3.0f, 10.0f) + storm)) * 0.8f);

    // The light comes from the top left, and the edge of the atmosphere catches more of it
    float light = dot(normal, vec3(-0.55f, -0.45f, 0.7f)), edge = 1.0f - normal.z;
    surface = vec4(surface.rgb * (0.04f + max(light, 0.0f)) + getColour(2).rgb * edge * edge * edge * clamp(light + 0.5f, 0.0f, 1.0f), 1.0f) * disc;
    float glow = exp(-max(d - 1.0f, 0.0f) * 9.0f) * clamp(0.3f - dot(pos, vec2(0.55f, 0.45f)), 0.0f, 1.0f) * 0.5f;
    surface += vec4(getColour(2).rgb * glow, 0.0f) * (1.0f - disc);

    // The top half of the ring is behind the planet, which also has a shadow on it
    float radius = length(vec2(pos.x, pos.y * 3.6f));
    float gaps = (0.3f + 0.7f * getNoise(vec2(radius * 16.0f, 0.0f))) * smoothstep(0.0f, 0.03f, abs(radius - 1.78f));
    float shadow = pos.y < 0.0f && pos.x > 0.0f ? smoothstep(0.85f, 1.3f, pos.x) : 1.0f;
    vec4 ring = getColour(3) * getCoverage(abs(radius - 1.68f) - 0.36f) * gaps * (pos.y > 0.0f ? 1.0f : 1.0f - disc);
    return vec4(ring.rgb * shadow, ring.a) + surface * (1.0f - ring.a);
}
)";

inline VZShader const planet("planet", planetSource, planetSource, [](VZGraphics& g, Shape const& shape, Parameters const& parameters) {
    auto const centre = shape.area.getCentre();
    auto const radius = shape.area.getHeight() * 0.5f / 2.1f;
    g.addTransform(VZTransform::rotation(0.35f, centre.x, centre.y));
    auto const drawRing = [&] {
        g.setColour(parameters.colours[3]);
        g.drawEllipse(getArea(centre, radius * 3.4f, radius * 0.94f), radius * 0.15f);
    };
    drawRing();
    g.setGradientFill({ parameters.colours[1], centre - VZPoint<float>(radius, radius) * 0.5f, mix(parameters.colours[0], VZColours::black, 0.8f), centre + VZPoint<float>(radius, radius) * 0.7f, true });
    g.fillEllipse(getCircle(centre, radius));
    g.reduceClipRegion(getArea(centre + VZPoint<float>(0.0f, radius), radius * 4.0f, radius * 2.0f));
    drawRing();
});

// A neon tube around a knob, from colour 0 to colour 1. Colour 2 is the part that is off, value 0 goes from 0 to 1
inline constexpr auto ringSource = R"(
float getArcDistance(vec2 pos, float angle)
{
    return length(pos - 0.72f * vec2(sin(angle), -cos(angle))) - 0.07f;
}

vec4 neonRing()
{
    vec2 pos = getPosition() / getExtent().x;
    float angle = clamp(atan(pos.x, -pos.y), -2.4f, 2.4f), end = getValue(0) * 4.8f - 2.4f;
    float d = min(getArcDistance(pos, min(angle, end)), getArcDistance(pos, -2.4f));
    vec4 colour = mix(getColour(0), getColour(1), angle / 4.8f + 0.5f);

    // The gas in the middle is almost white, and the light falls on everything around it
    float middle = 1.0f - smoothstep(-0.07f, 0.02f, d), glow = exp(-max(d, 0.0f) * 11.0f) * 0.55f * (1.0f - smoothstep(0.85f, 1.0f, length(pos)));
    vec4 tube = mix(colour, vec4(1.0f), middle * 0.75f) * getCoverage(d);
    vec4 off = getColour(2) * getCoverage(getArcDistance(pos, angle));
    return tube + (off + vec4(colour.rgb * glow, 0.0f)) * (1.0f - tube.a);
}
)";

inline VZShader const neonRing("neonRing", ringSource, ringSource, [](VZGraphics& g, Shape const& shape, Parameters const& parameters) {
    auto const size = shape.area.getWidth() * 0.5f;
    for (int i = 0; i <= 24; i++) {
        auto const position = static_cast<float>(i) / 24.0f;
        g.setColour(position <= parameters.values[0] ? mix(parameters.colours[0], parameters.colours[1], position) : parameters.colours[2]);
        g.fillEllipse(getCircle(getPointOnCircle(shape.area.getCentre(), size * 0.72f, position * 4.8f - 2.4f), size * 0.07f));
    }
});

// Three fibres of light that are twisted around each other, with a colour for each. Value 0 is the time
inline constexpr auto fibresSource = R"(
vec4 fibres()
{
    vec2 pos = getLinePosition();
    float time = getValue(0), end = min(pos.y, getLineLength() - pos.y), twist = smoothstep(-0.2f, 1.5f, end) * 0.24f;
    vec4 result = vec4(0.0f);
    for (int i = 0; i < 3; i++) {
        float angle = pos.y * 1.5f - time * 1.5f + float(i) * 2.0943951f, depth = 0.65f + 0.35f * cos(angle);
        float d = abs(pos.x - sin(angle) * twist), pulse = pow(0.5f + 0.5f * sin(pos.y * 0.45f - time * 5.0f + float(i) * 2.1f), 16.0f);
        vec4 light = mix(getColour(i), vec4(1.0f), 0.25f + 0.6f * pulse) * getCoverage(d - 0.035f - 0.02f * pulse);
        light += vec4(getColour(i).rgb * exp(-d * 13.0f) * (0.45f + pulse), 0.0f);
        result = result * (1.0f - light.a * depth) + light * depth;
    }
    return result * (1.0f - smoothstep(0.3f, 0.5f, abs(pos.x))) * smoothstep(-0.5f, 0.0f, end);
}
)";

inline VZShader const fibres("fibres", fibresSource, fibresSource, [](VZGraphics& g, Shape const& shape, Parameters const& parameters) {
    g.setColour(parameters.colours[0].withMultipliedAlpha(0.2f));
    g.strokePath(*shape.path, VZStroke(shape.thickness * 0.6f, VZStroke::curved, VZStroke::rounded));
    g.setColour(parameters.colours[0]);
    g.strokePath(*shape.path, VZStroke(shape.thickness * 0.2f, VZStroke::curved, VZStroke::rounded));
    g.setColour(parameters.colours[1]);
    g.strokePath(*shape.path, VZStroke(shape.thickness * 0.07f, VZStroke::curved, VZStroke::rounded));
});

// A ring with every hue, value 0 is its thickness
inline constexpr auto wheelSource = R"(
vec4 hueWheel()
{
    vec2 pos = getPosition();
    float halfThickness = getValue(0) * 0.5f, hue = atan(pos.x, -pos.y) / 6.2831853f;
    vec3 colour = clamp(abs(fract(vec3(hue, hue + 0.6666667f, hue + 0.3333333f)) * 6.0f - 3.0f) - 1.0f, 0.0f, 1.0f);
    return vec4(colour, 1.0f) * getCoverage(abs(length(pos) - getExtent().x + 1.0f + halfThickness) - halfThickness);
}
)";

inline VZShader const hueWheel("hueWheel", wheelSource, wheelSource, [](VZGraphics& g, Shape const& shape, Parameters const& parameters) {
    auto const centre = shape.area.getCentre();
    auto const radius = shape.area.getWidth() * 0.5f - 1.0f;
    for (int i = 0; i < 180; i++) {
        auto const hue = static_cast<float>(i) / 180.0f, angle = hue * 6.2831853f;
        g.setColour(getHue(hue));
        g.drawLine(getPointOnCircle(centre, radius, angle), getPointOnCircle(centre, radius - parameters.values[0], angle), radius * 0.045f);
    }
});
}

class Demo final {
public:
    Demo(VZFont const& regular, VZFont const& bold)
        : regularFont(regular)
        , boldFont(bold)
    {
        for (size_t i = 0; i < photos.size(); i++)
            photos[i] = createPhoto(static_cast<float>(i));
    }

    // The time is in seconds
    void draw(VZGraphics& g, VZRectangle<float> const bounds, VZPoint<float> const mousePosition, float const currentTime)
    {
        mouse = mousePosition;
        time = currentTime;
        g.drawDotGrid(bounds, 20.0f, 4, 1.0f, VZColour(0xff14161c), VZColour(0xff262b36), VZColour(0xff434b5c));

        auto centre = bounds.reduced(gap);
        auto left = centre.removeFromLeft(300.0f), right = centre.removeFromRight(284.0f);
        centre = centre.reduced(gap, 0.0f);
        auto const take = [](Area& column, float const height) {
            auto const result = column.removeFromTop(height);
            column.removeFromTop(gap);
            return result;
        };
        drawWidgets(g, drawCard(g, take(left, 292.0f), "Sign in"));
        drawKnobs(g, drawCard(g, take(left, 138.0f), "Knobs"));
        drawCables(g, drawCard(g, left, "Cables"));

        drawGraph(g, drawCard(g, take(centre, centre.getHeight() * 0.36f), "Graph"));
        auto row = take(centre, 196.0f);
        auto const width = (row.getWidth() - gap * 2.0f) / 3.0f;
        auto const wheel = row.removeFromLeft(width), planet = row.removeFromRight(width);
        drawWheel(g, drawCard(g, wheel, "Colour"));
        drawEyes(g, drawCard(g, row.reduced(gap, 0.0f), "Eyes"));
        drawCard(g, planet, "Planet");
        drawPlanet(g, planet.reduced(1.0f));
        drawLines(g, drawCard(g, centre, "Lines"));

        drawTitle(g, take(right, 156.0f));
        drawPhotos(g, drawCard(g, take(right, 240.0f), "Photos"));
        drawSpectrum(g, drawCard(g, right, "Spectrum"));
    }

private:
    using Area = VZRectangle<float>;
    using Point = VZPoint<float>;

    static constexpr float gap = 16.0f, padding = 14.0f, cornerSize = 12.0f, twoPi = 6.2831853f;
    static inline VZColour const white { 0xffffffff }, black { 0xff000000 }, bright { 0xffe8ebf2 }, dim { 0xff929bad }, card { 0xff20242e }, outline { 0xff323846 }, field { 0xff171a21 };
    static inline VZColour const blue { 0xff4f8cff }, teal { 0xff35d0ba }, orange { 0xffffb454 }, pink { 0xffff6b9a }, purple { 0xffa97bff };

    // Goes up and down between 0 and 1
    float wave(float const speed, float const phase = 0.0f) const
    {
        return 0.5f + 0.5f * std::sin(time * speed + phase);
    }

    void drawLabel(VZGraphics& g, VZString const& label, Area const area, VZColour const colour, VZJustification const justification = VZJustification::centredLeft, float const height = 13.0f, bool const isBold = false) const
    {
        g.setColour(colour);
        g.setFont((isBold ? boldFont : regularFont).withHeight(height));
        g.drawText(label, area, justification);
    }

    static void drawCardShadow(VZGraphics& g, Area const area)
    {
        static constexpr VZGraphics::ShadowLayer layers[] = { { .radius = 3.0f, .opacity = 0.3f, .offset = { 0.0f, 1.0f } }, { .radius = 18.0f, .opacity = 0.4f, .offset = { 0.0f, 8.0f }, .spread = -2.0f } };
        g.drawShadow(area, cornerSize, layers);
    }

    // Returns the space below the title
    Area drawCard(VZGraphics& g, Area const area, VZString const& title) const
    {
        drawCardShadow(g, area);
        g.fillRoundedRectangle(area, cornerSize, card, outline);
        auto content = area.reduced(padding);
        drawLabel(g, title, content.removeFromTop(18.0f), bright, VZJustification::centredLeft, 14.0f, true);
        return content.withTrimmedTop(10.0f);
    }

    static void drawHandle(VZGraphics& g, Point const centre, float const radius, VZColour const colour)
    {
        g.drawShadow(getCircle(centre + Point(0.0f, 1.0f), radius), radius, 4.0f, black.withAlpha(0.6f));
        g.setColour(white);
        g.fillEllipse(getCircle(centre, radius));
        g.setColour(colour);
        g.fillEllipse(getCircle(centre, radius * 0.6f));
    }

    void drawWidgets(VZGraphics& g, Area area) const
    {
        auto const drawField = [&](float const corners) {
            auto const result = area.removeFromTop(28.0f);
            area.removeFromTop(8.0f);
            g.fillRoundedRectangle(result, corners, field, outline);
            return result.reduced(10.0f, 0.0f);
        };

        auto search = drawField(14.0f);
        auto const lens = getCircle(search.removeFromLeft(18.0f).getCentre() - Point(4.0f, 1.0f), 4.5f);
        g.setColour(dim);
        g.drawEllipse(lens, 1.5f);
        g.drawLine(lens.getBottomRight() - Point(1.0f, 1.0f), lens.getBottomRight() + Point(3.0f, 3.0f), 1.5f);
        drawLabel(g, "Search", search, dim);

        auto menu = drawField(6.0f);
        auto const arrow = menu.removeFromRight(10.0f).getCentre();
        VZPath chevron;
        chevron.startNewSubPath(arrow + Point(-4.0f, -2.0f));
        chevron.lineTo(arrow + Point(0.0f, 2.0f));
        chevron.lineTo(arrow + Point(4.0f, -2.0f));
        g.strokePath(chevron, VZStroke(1.5f, VZStroke::curved, VZStroke::rounded));
        drawLabel(g, "Synthesizers", menu, bright);

        drawLabel(g, "Account", area.removeFromTop(16.0f), dim, VZJustification::centredLeft, 12.0f);
        area.removeFromTop(4.0f);
        drawLabel(g, "you@example.com", drawField(6.0f), bright);

        // The focused field has a glow
        g.drawShadow(area.withHeight(28.0f), 6.0f, 5.0f, blue.withAlpha(0.8f));
        auto const password = drawField(6.0f);
        g.setColour(blue);
        g.drawRoundedRectangle(password.expanded(9.5f, -0.5f), 6.0f, 1.0f);
        g.setColour(bright);
        for (int i = 0; i < 8; i++)
            g.fillEllipse(getCircle({ password.getX() + 4.0f + static_cast<float>(i) * 10.0f, password.getCentreY() }, 3.0f));
        if (std::fmod(time, 1.0f) < 0.5f)
            g.fillRect(getArea({ password.getX() + 85.0f, password.getCentreY() }, 1.0f, 16.0f));

        auto const slider = area.removeFromTop(24.0f).reduced(8.0f, 10.0f);
        auto const length = slider.getWidth() * (0.2f + 0.6f * wave(0.8f));
        g.setColour(field);
        g.fillRoundedRectangle(slider, 2.0f);
        g.setGradientFill({ blue, slider.getTopLeft(), teal, slider.getTopRight(), false });
        g.fillRoundedRectangle(slider.withTrimmedRight(slider.getWidth() - length), 2.0f);
        drawHandle(g, { slider.getX() + length, slider.getCentreY() }, 8.0f, blue);

        auto row = area.removeFromBottom(30.0f);
        auto const drawButton = [&](char const* label, Area const button, VZColour const colour) {
            g.drawShadow(button + Point(0.0f, 1.0f), 7.0f, 3.0f, black.withAlpha(0.4f));
            g.setGradientFill({ mix(colour, white, 0.12f), button.getTopLeft(), mix(colour, black, 0.12f), button.getBottomLeft(), false });
            g.fillRoundedRectangle(button, 7.0f);
            g.setColour(white.withAlpha(0.15f));
            g.drawRoundedRectangle(button.reduced(0.5f), 7.0f, 1.0f);
            drawLabel(g, label, button, white, VZJustification::centred, 13.0f, true);
        };
        drawButton("Delete", row.removeFromLeft(76.0f), VZColour(0xffc83c4e));
        drawButton("Sign in", row.removeFromRight(88.0f), blue);
        row.removeFromRight(8.0f);
        drawButton("Cancel", row.removeFromRight(76.0f), VZColour(0xff3c4352));
    }

    void drawKnobs(VZGraphics& g, Area area) const
    {
        static constexpr char const* names[] = { "Attack", "Decay", "Sustain", "Release" };
        VZColour const colours[][2] = { { teal, blue }, { blue, purple }, { purple, pink }, { pink, orange } };
        auto const width = area.getWidth() * 0.25f;
        for (int i = 0; i < 4; i++) {
            auto column = area.removeFromLeft(width);
            auto const centre = column.removeFromTop(62.0f).getCentre();
            auto const value = 0.1f + 0.85f * wave(0.5f + 0.17f * static_cast<float>(i), static_cast<float>(i) * 1.7f);
            g.fillWithShader(DemoShaders::neonRing, getCircle(centre, 35.0f), { { colours[i][0], colours[i][1], outline }, { value } });
            drawLabel(g, std::to_string(std::lrint(value * 100.0f)), getCircle(centre, 20.0f), bright, VZJustification::centred, 13.0f, true);
            drawLabel(g, names[i], column, dim, VZJustification::centred, 12.0f);
        }
    }

    void drawCables(VZGraphics& g, Area const area) const
    {
        static constexpr int targets[] = { 2, 0, 3, 1 };
        VZColour const colours[] = { blue, pink, teal, orange, purple };
        auto const getY = [&](int const index) { return area.getY() + area.getHeight() * (static_cast<float>(index) + 0.5f) * 0.25f; };
        for (int i = 0; i < 4; i++) {
            Point const start(area.getX() + 7.0f, getY(i)), end(area.getRight() - 7.0f, getY(targets[i]));
            auto const hang = 14.0f + 16.0f * wave(0.9f, static_cast<float>(i) * 1.9f), bend = area.getWidth() * 0.45f;
            auto const cable = std::make_shared<VZPath>();
            cable->startNewSubPath(start);
            cable->cubicTo(start + Point(bend, hang), end + Point(-bend, hang), end);
            g.strokeWithShader(DemoShaders::fibres, cable, 26.0f, { { colours[i], mix(colours[i], white, 0.5f), colours[i + 1] }, { time + static_cast<float>(i) } });
            drawHandle(g, start, 6.0f, colours[i]);
            drawHandle(g, end, 6.0f, colours[i]);
        }
    }

    void drawGraph(VZGraphics& g, Area const area) const
    {
        g.setColour(outline.withAlpha(0.6f));
        for (int i = 0; i < 5; i++) {
            auto const y = area.getY() + static_cast<float>(i) * area.getHeight() * 0.25f;
            g.drawDashedLine({ area.getX(), y }, { area.getRight(), y }, 1.0f, 3.0f);
        }

        auto const drawSeries = [&](VZColour const colour, VZColour const endColour, float const phase, bool const hasPoints) {
            std::array<Point, 7> points;
            for (size_t i = 0; i < points.size(); i++) {
                auto const x = static_cast<float>(i);
                auto const value = 0.5f + 0.24f * (wave(0.7f + 0.13f * x, x * 1.9f + phase) * 2.0f - 1.0f) + 0.16f * std::sin(x * 1.3f + phase);
                points[i] = { area.getX() + area.getWidth() * x / static_cast<float>(points.size() - 1), area.getBottom() - value * area.getHeight() };
            }

            VZPath line;
            line.startNewSubPath(points[0]);
            for (size_t i = 1; i < points.size(); i++) {
                Point const half((points[i].x - points[i - 1].x) * 0.5f, 0.0f);
                line.cubicTo(points[i - 1] + half, points[i] - half, points[i]);
            }

            auto fill = line;
            fill.lineTo(area.getBottomRight());
            fill.lineTo(area.getBottomLeft());
            fill.closeSubPath();
            g.setGradientFill({ colour.withAlpha(0.35f), area.getTopLeft(), colour.withAlpha(0.0f), area.getBottomLeft(), false });
            g.fillPath(fill);

            VZStroke const stroke(3.0f, VZStroke::curved, VZStroke::rounded);
            g.setColour(black.withAlpha(0.3f));
            g.strokePath(line, stroke, VZTransform::translation(0.0f, 2.0f));
            g.setGradientFill({ colour, area.getTopLeft(), endColour, area.getTopRight(), false });
            g.strokePath(line, stroke);

            if (hasPoints)
                for (size_t i = 0; i < points.size(); i++)
                    drawHandle(g, points[i], 5.5f, mix(colour, endColour, static_cast<float>(i) / static_cast<float>(points.size() - 1)));
        };
        drawSeries(purple, pink, 2.4f, false);
        drawSeries(teal, blue, 0.0f, true);
    }

    void drawWheel(VZGraphics& g, Area const area) const
    {
        auto const centre = area.getCentre();
        auto const size = std::min(area.getWidth(), area.getHeight()), thickness = size * 0.13f, radius = size * 0.5f - thickness - 5.0f;
        g.fillWithShader(DemoShaders::hueWheel, getCircle(centre, size * 0.5f), { {}, { thickness } });

        auto const hue = std::fmod(time * 0.05f + 0.58f, 1.0f);
        VZGraphics::ScopedSaveState const state(g);
        g.addTransform(VZTransform::rotation(hue * twoPi, centre.x, centre.y));

        // The top of the triangle is the colour, the other corners are white and black
        auto const top = centre - Point(0.0f, radius), right = getPointOnCircle(centre, radius, twoPi / 3.0f), left = getPointOnCircle(centre, radius, twoPi * 2.0f / 3.0f);
        VZPath triangle;
        triangle.startNewSubPath(top);
        triangle.lineTo(right);
        triangle.lineTo(left);
        triangle.closeSubPath();
        g.setGradientFill({ getHue(hue), top, white, right, false });
        g.fillPath(triangle);
        g.setGradientFill({ black, left, black.withAlpha(0.0f), (top + right) * 0.5f, false });
        g.fillPath(triangle);

        g.setColour(white);
        g.drawEllipse(getCircle(centre + Point(radius * 0.18f, -radius * 0.2f), 4.5f), 2.0f);
        g.drawRoundedRectangle(getArea({ centre.x, centre.y - size * 0.5f + 1.0f + thickness * 0.5f }, 8.0f, thickness + 4.0f), 2.5f, 2.0f);
    }

    void drawEyes(VZGraphics& g, Area const area) const
    {
        auto const blink = 1.0f - std::pow(std::abs(std::sin(time * 0.5f + 0.6f)), 200.0f) * 0.92f;
        for (float const side : { -1.0f, 1.0f }) {
            auto const centre = area.getCentre() + Point(side * area.getWidth() * 0.23f, 0.0f);
            auto const eye = getArea(centre, area.getWidth() * 0.4f, std::min(area.getHeight(), area.getWidth() * 0.75f) * blink);
            VZPath shape;
            shape.addEllipse(eye);
            static constexpr VZGraphics::ShadowLayer shadow { .radius = 10.0f, .opacity = 0.6f, .offset = { 0.0f, 5.0f } };
            g.drawShadow(shape, { &shadow, 1 });
            g.setGradientFill({ white, eye.getTopLeft(), VZColour(0xffa9b4c8), eye.getBottomLeft(), false });
            g.fillEllipse(eye);

            auto offset = (mouse - centre) / 120.0f;
            offset /= std::max(1.0f, offset.getDistanceFromOrigin());
            auto const size = area.getWidth() * 0.17f;
            auto const pupil = centre + Point(offset.x * eye.getWidth() * 0.26f, offset.y * eye.getHeight() * 0.3f);
            g.setColour(VZColour(0xff1c2029));
            g.fillEllipse(getArea(pupil, size, size * blink));
            g.setColour(white.withAlpha(0.85f * blink));
            g.fillEllipse(getArea(pupil - Point(size * 0.17f, size * 0.2f * blink), size * 0.3f, size * 0.3f * blink));
            g.setGradientFill({ white.withAlpha(0.6f), eye.getTopLeft() + Point(eye.getWidth() * 0.3f, eye.getHeight() * 0.2f), white.withAlpha(0.0f), centre, true });
            g.fillEllipse(eye);
        }
    }

    void drawPlanet(VZGraphics& g, Area const area) const
    {
        VZGraphics::ScopedSaveState const state(g);
        g.reduceClipRegion(area, cornerSize);
        g.setColour(white.withAlpha(0.5f));
        for (int i = 0; i < 40; i++) { // stars
            auto const x = std::fmod(static_cast<float>(i) * 0.618f, 1.0f), y = std::fmod(static_cast<float>(i) * 0.367f, 1.0f);
            g.fillEllipse(getCircle({ area.getX() + x * area.getWidth(), area.getY() + y * area.getHeight() }, 0.4f + 0.5f * wave(2.0f, static_cast<float>(i))));
        }
        g.fillWithShader(DemoShaders::planet, getCircle(area.getCentre() + Point(0.0f, 12.0f), area.getWidth() * 0.72f), { { VZColour(0xffb0476f), orange, VZColour(0xff8fb8ff), VZColour(0xffe8c9a0) }, { time } });
    }

    void drawLines(VZGraphics& g, Area area) const
    {
        // Everything also works with a transform, a clip region and opacity
        auto const box = getCircle(area.removeFromRight(area.getHeight()).getCentre(), area.getHeight() * 0.36f);
        {
            VZGraphics::ScopedSaveState const state(g);
            g.addTransform(VZTransform::rotation(time * 0.4f, box.getCentreX(), box.getCentreY()));
            g.reduceClipRegion(box, 18.0f);
            g.beginTransparencyLayer(0.85f);
            g.fillWithShader(DemoShaders::aurora, box, { { VZColour(0xff40204a), pink, orange, purple }, { time * 1.5f } });
            drawLabel(g, "GPU", box, white, VZJustification::centred, box.getHeight() * 0.4f, true);
            g.endTransparencyLayer();
        }

        static constexpr VZStroke::Joint joints[] = { VZStroke::mitered, VZStroke::curved, VZStroke::beveled };
        static constexpr VZStroke::Cap caps[] = { VZStroke::butt, VZStroke::rounded, VZStroke::square };
        VZColour const colours[] = { teal, purple, orange };
        auto const width = area.getWidth() / 3.0f, height = area.getHeight() / 3.0f;
        for (int row = 0; row < 3; row++) {
            for (int column = 0; column < 3; column++) {
                auto const cell = Area(area.getX() + static_cast<float>(column) * width, area.getY() + static_cast<float>(row) * height, width, height).reduced(12.0f, 11.0f);
                auto const move = time * 0.6f + static_cast<float>(row * 3 + column) * 0.4f, y = std::sin(move), nextY = std::cos(move);
                VZPath path;
                path.startNewSubPath(cell.getX(), cell.getCentreY() + y * cell.getHeight() * 0.5f);
                path.lineTo(cell.getX() + cell.getWidth() * 0.33f, cell.getCentreY() + nextY * cell.getHeight() * 0.5f);
                path.lineTo(cell.getX() + cell.getWidth() * 0.66f, cell.getCentreY() - nextY * cell.getHeight() * 0.5f);
                path.lineTo(cell.getRight(), cell.getCentreY() - y * cell.getHeight() * 0.5f);
                g.setColour(colours[row].withAlpha(0.35f));
                g.strokePath(path, VZStroke(12.0f, joints[row], caps[column]));
                g.setColour(colours[row]);
                g.strokePath(path, VZStroke(1.5f));
            }
        }
    }

    void drawTitle(VZGraphics& g, Area const area) const
    {
        drawCardShadow(g, area);
        {
            VZGraphics::ScopedSaveState const state(g);
            g.reduceClipRegion(area, cornerSize);
            g.fillWithShader(DemoShaders::aurora, area, { { VZColour(0xff10132a), teal, blue, purple }, { time } });
        }
        g.setColour(white.withAlpha(0.15f));
        g.drawRoundedRectangle(area.reduced(0.5f), cornerSize, 1.0f);

        auto text = area.reduced(0.0f, 30.0f);
        auto const title = text.removeFromTop(68.0f);
        drawLabel(g, "Vezel", title + Point(0.0f, 2.0f), black.withAlpha(0.35f), VZJustification::centred, 68.0f, true);
        drawLabel(g, "Vezel", title, white, VZJustification::centred, 68.0f, true);
        drawLabel(g, "2D graphics on the GPU", text, white.withAlpha(0.85f), VZJustification::centred, 15.0f);
    }

    void drawPhotos(VZGraphics& g, Area const area) const
    {
        static constexpr float space = 8.0f;
        auto const width = (area.getWidth() - space * 2.0f) / 3.0f, height = (area.getHeight() - space * 2.0f) / 3.0f;
        auto const selected = static_cast<size_t>(time * 0.5f + 2.0f) % photos.size();
        for (size_t i = 0; i < photos.size(); i++) {
            Area const photo(area.getX() + static_cast<float>(i % 3) * (width + space), area.getY() + static_cast<float>(i / 3) * (height + space), width, height);
            g.drawShadow(photo, 6.0f, 6.0f, i == selected ? blue : black.withAlpha(0.5f));
            {
                VZGraphics::ScopedSaveState const state(g);
                g.reduceClipRegion(photo, 6.0f);
                g.setColour(white); // images have the opacity of the colour
                g.drawImage(photos[i], photo);
            }
            g.setColour(i == selected ? blue : white.withAlpha(0.12f));
            g.drawRoundedRectangle(photo.reduced(0.5f), 6.0f, i == selected ? 2.0f : 1.0f);
        }
    }

    void drawSpectrum(VZGraphics& g, Area const area) const
    {
        static constexpr int numBands = 16, numSegments = 28;
        auto const width = (area.getWidth() + 4.0f) / static_cast<float>(numBands), height = (area.getHeight() + 2.0f) / static_cast<float>(numSegments);
        for (int band = 0; band < numBands; band++) {
            auto const x = static_cast<float>(band);
            auto const level = (0.3f + 0.35f * wave(2.1f, x * 0.55f) + 0.35f * wave(5.3f, x * 1.3f) * wave(1.7f, x)) * (1.0f - x * 0.025f);
            for (int i = 0; i < numSegments; i++) {
                auto const position = static_cast<float>(i) / static_cast<float>(numSegments);
                auto const colour = position > 0.5f ? mix(purple, pink, position * 2.0f - 1.0f) : mix(teal, purple, position * 2.0f);
                g.setColour(position < level ? colour : field);
                g.fillRoundedRectangle({ area.getX() + x * width, area.getBottom() - static_cast<float>(i + 1) * height + 2.0f, width - 4.0f, height - 2.0f }, 1.5f);
            }
        }
    }

    // Hills in front of a sky with a sun
    static VZImage createPhoto(float const index)
    {
        static constexpr int width = 240, height = 180;
        VZImage photo(VZPixelFormat::ARGB, width, height, false);
        VZImage::BitmapData const pixels(photo, VZImage::BitmapData::writeOnly);
        auto const hue = 0.55f + index * 0.11f;
        auto const top = getHue(hue, 0.65f, 0.55f), horizon = getHue(hue + 0.12f, 0.45f);
        Point const sun(40.0f + std::fmod(index * 97.0f, 160.0f), 40.0f + std::fmod(index * 31.0f, 40.0f));
        for (int row = 0; row < height; row++) {
            for (int column = 0; column < width; column++) {
                auto const x = static_cast<float>(column), y = static_cast<float>(row);
                auto const cover = [](float const distance) { return std::clamp(distance + 0.5f, 0.0f, 1.0f); };
                auto colour = mix(top, horizon, std::min(1.0f, y / 130.0f));
                colour = mix(colour, white, 0.9f * cover(17.0f - (Point(x, y) - sun).getDistanceFromOrigin()));
                for (float hill = 0.0f; hill < 4.0f; hill++) {
                    auto const phase = index * 2.3f + hill * 1.7f, frequency = 0.014f + 0.006f * std::sin(phase * 3.0f);
                    auto const edge = 90.0f + hill * 22.0f + 16.0f * std::sin(x * frequency + phase) + 5.0f * std::sin(x * frequency * 2.7f);
                    colour = mix(colour, getHue(hue, 0.6f, 0.55f - hill * 0.12f), cover(y - edge));
                }
                auto const pixel = colour.getPixelARGB();
                std::memcpy(pixels.getPixelPointer(column, row), &pixel, sizeof(pixel));
            }
        }
        return photo;
    }

    VZFont const regularFont, boldFont;
    std::array<VZImage, 9> photos;
    Point mouse;
    float time = 0.0f;
};
