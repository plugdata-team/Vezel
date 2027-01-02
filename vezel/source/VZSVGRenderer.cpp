/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <iomanip>
#include <locale>
#include <sstream>
#include <unordered_map>

static std::string encodePNG(VZImage const& image);

// Plugin hosts can have a locale with a comma. Without decimals, this has up to 6 digits
static std::string toText(float const value, int const decimals = 0)
{
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    if (decimals > 0)
        stream << std::fixed << std::setprecision(decimals);
    stream << value;
    return stream.str();
}

// For renderers that draw with paths. The sizes come from the fragment shader. The dashes are in the middle of every period, including their round ends
template<typename Renderer>
static void drawDashes(Renderer& renderer, VZPoint<float> const start, VZPoint<float> const end, float const thickness, float const dashLength)
{
    VZPath path;
    path.startNewSubPath(start);
    path.lineTo(end);

    auto const width = thickness * 0.9f;
    auto const dash = std::max(0.01f, dashLength - width);
    renderer.strokeDashes(path, width, dash, 2.0f * dashLength - dash);
}

// Names that the SVG reader and writer share, in the order of the public types.
namespace VZSVGNames {
inline constexpr std::array<std::string_view, 16> blendModes { "normal", "multiply", "screen", "overlay", "darken", "lighten", "color-dodge", "color-burn",
    "hard-light", "soft-light", "difference", "exclusion", "hue", "saturation", "color", "luminosity" };
inline constexpr std::array<std::string_view, 7> operators { "over", "in", "out", "atop", "xor", "lighter", "arithmetic" };
inline constexpr std::array<std::string_view, 4> matrixTypes { "matrix", "saturate", "hueRotate", "luminanceToAlpha" };
inline constexpr std::array<std::string_view, 5> transferTypes { "identity", "table", "discrete", "linear", "gamma" };
}

// Turns everything into SVG code
class VZSVGRenderer final {
public:
    // The image shows this area
    explicit VZSVGRenderer(VZRectangle<int> const area)
        : documentArea(area)
    {
        states.push_back({ .clip = area.toFloat() });
    }

    VZSVGRenderer(VZSVGRenderer const&) = delete;

    std::string toString() const
    {
        std::string endings;
        for (size_t i = 0; i < numOpenGroups; i++)
            endings += "</g>\n";
        auto const viewBox = std::to_string(documentArea.getX()) + " " + std::to_string(documentArea.getY()) + " " + std::to_string(documentArea.getWidth()) + " " + std::to_string(documentArea.getHeight());
        return "<svg xmlns=\"http://www.w3.org/2000/svg\"" + attribute("width", std::to_string(documentArea.getWidth())) + attribute("height", std::to_string(documentArea.getHeight())) + attribute("viewBox", viewBox) + ">\n"
            + "<defs>\n" + glyphs + "</defs>\n" + elements + endings + "</svg>\n";
    }

    void draw(VZGraphics const& graphics)
    {
        graphics.replay(*this);
    }

    void save()
    {
        states.push_back(state());
    }

    void restore()
    {
        states.pop_back();
        while (groups.size() > state().numGroups) {
            // Groups without anything in them were never opened
            if (numOpenGroups == groups.size()) {
                elements += "</g>\n";
                numOpenGroups--;
            }
            groups.pop_back();
        }
    }

    void addTransform(VZTransform const& transform)
    {
        if (transform.isIdentity())
            return;

        state().transform = transform.followedBy(state().transform);
        addGroup("<g" + getTransform(transform) + ">");
    }

    void beginLayer(float const opacity, bool, VZRectangle<float> const&)
    {
        states.push_back(state());
        addGroup("<g" + attribute("opacity", number(opacity, 3)) + ">");
    }

    void endLayer()
    {
        restore();
    }

    void drawEffects(std::shared_ptr<VZEffectDrawing const> const& effects)
    {
        auto const drawSource = [&](int const index) {
            save();
            state().clip = { -1.0e9f, -1.0e9f, 2.0e9f, 2.0e9f };
            effects->drawing(index)->replay(*this);
            restore();
        };

        auto const& output = effects->nodes[effects->output];
        switch (effects->kind) {
        case VZEffectDrawing::Kind::Filter: {
            if (auto const& css = effects->css; !css.filter.empty()) {
                add("<g" + attribute("filter", escape(css.filter)) + attribute("color", escape(css.colour)) + attribute("font-size", escape(css.fontSize)) + ">");
                break;
            }
            auto const id = getId("filter");
            addFilter(*effects, id);
            add("<g" + attribute("filter", "url(#" + id + ")") + ">");
            break;
        }
        case VZEffectDrawing::Kind::Mask: {
            auto const id = getId("mask");
            add("<mask" + attribute("id", id) + getArea(effects->area) + (std::get<Effect::Mask>(output.op).luminance ? "" : " style=\"mask-type:alpha\"") + " maskUnits=\"userSpaceOnUse\">");
            drawSource(1);
            add("</mask>");
            add("<g" + attribute("mask", "url(#" + id + ")") + ">");
            break;
        }
        case VZEffectDrawing::Kind::Blend:
            add("<g style=\"isolation:isolate\">");
            drawSource(1);
            add("<g style=\"mix-blend-mode:" + getName(VZSVGNames::blendModes, std::get<VZEffects::BlendMode>(output.op)) + "\">");
            break;
        }
        drawSource(0);
        if (effects->kind == VZEffectDrawing::Kind::Blend)
            add("</g>");
        add("</g>");
    }

    void setBlendMode(VZBlendMode)
    {
    }

    void reduceClip(VZRectangle<float> const area, float const radius)
    {
        state().clip = state().clip.getIntersection(area.transformedBy(state().transform));
        addClip("<rect" + getRoundedArea(area, radius) + "/>");
    }

    void clipToPath(VZPath const& path)
    {
        state().clip = state().clip.getIntersection(path.getBounds().transformedBy(state().transform));
        addClip("<path" + getPathData(path) + (path.isUsingNonZeroWinding() ? "" : " clip-rule=\"evenodd\"") + "/>");
    }

    void clipToRectangles(std::span<VZRectangle<int> const> const areas)
    {
        VZPath path;
        for (auto const& area : areas)
            path.addRectangle(area);
        clipToPath(path);
    }

    void excludeClip(VZRectangle<float> const& area, VZRectangle<float> const& clipBounds)
    {
        auto const bounds = clipBounds.toNearestInt();
        clipToRectangles(subtract({ &bounds, 1 }, area.toNearestInt()));
    }

    void clipToImage(VZTexture::Ptr const& texture, VZTransform const& transform)
    {
        auto const id = getId("mask");
        auto const area = texture->getImage().getBounds().toFloat().transformedBy(transform);
        addGroup("<mask" + attribute("id", id) + getArea(area) + " maskUnits=\"userSpaceOnUse\">" + getImage(getColoured(texture->getImage(), VZColours::white), transform, 1.0f)
            + "</mask><g" + attribute("mask", "url(#" + id + ")") + ">");
    }

    void setColour(VZColour const colour)
    {
        state().fill = { .colour = colour };
    }

    void setGradient(VZGradient const& gradient, VZTransform const& transform, float const opacity)
    {
        state().fill = { .colour = VZColours::black.withAlpha(opacity), .gradient = gradient, .transform = transform };
    }

    void setTiledImage(VZTexture::Ptr const& texture, VZTransform const& transform, float const opacity)
    {
        state().fill = { .colour = VZColours::black.withAlpha(opacity), .image = texture->getImage(), .transform = transform };
    }

    void fillPath(VZPath const& path, VZTransform const& transform)
    {
        if (!path.isEmpty())
            fill("<path" + getPathData(path, transform) + (path.isUsingNonZeroWinding() ? "" : " fill-rule=\"evenodd\""));
    }

    void strokePath(VZPath const& path, VZStroke const& type, VZTransform const& transform)
    {
        stroke("<path" + getPathData(path, transform), type);
    }

    void drawLine(VZPoint<float> const start, VZPoint<float> const end, float const thickness)
    {
        VZPath path;
        path.startNewSubPath(start);
        path.lineTo(end);
        strokePath(path, VZStroke(thickness), {});
    }

    void drawDashedLine(VZPoint<float> const start, VZPoint<float> const end, float const thickness, float const dashLength)
    {
        drawDashes(*this, start, end, thickness, dashLength);
    }

    void fillRect(VZRectangle<float> const area)
    {
        fill("<rect" + getArea(area));
    }

    void strokeRect(VZRectangle<float> const area, float const thickness)
    {
        // A line that's as thick as the area leaves no rectangle to stroke
        if (thickness > 0.0f && std::min(area.getWidth(), area.getHeight()) <= thickness * 2.0f)
            fillRect(area);
        else
            stroke("<rect" + getArea(area.reduced(thickness * 0.5f)), VZStroke(thickness));
    }

    void fillRoundedRect(VZRectangle<float> const area, float const radius)
    {
        fill("<rect" + getRoundedArea(area, radius));
    }

    void strokeRoundedRect(VZRectangle<float> const area, float const radius, float const thickness)
    {
        stroke("<rect" + getRoundedArea(area, radius), VZStroke(thickness));
    }

    void fillEllipse(VZRectangle<float> const area)
    {
        fill("<ellipse" + getEllipse(area));
    }

    void strokeEllipse(VZRectangle<float> const area, float const thickness)
    {
        stroke("<ellipse" + getEllipse(area), VZStroke(thickness));
    }

    void drawRoundedRect(VZRectangle<float> const area, float const radius, VZColour const fillColour, VZColour const outline)
    {
        auto const addRect = [&](float const inset, std::string const& colours) {
            add("<rect" + getRoundedArea(area.reduced(inset), radius - inset) + colours + "/>");
        };

        // The outline is on the inside, and has a thickness of 1. If it's transparent, you don't see the fill behind it
        if (fillColour == outline) {
            addRect(0.0f, getColour("fill", fillColour));
        } else if (outline.isOpaque() || fillColour.isTransparent()) {
            addRect(0.5f, getColour("fill", fillColour) + getColour("stroke", outline));
        } else {
            addRect(1.0f, getColour("fill", fillColour));
            if (!outline.isTransparent())
                addRect(0.5f, " fill=\"none\"" + getColour("stroke", outline));
        }
    }

    void drawShadow(VZRectangle<float> const area, float const cornerSize, std::span<VZGraphics::ShadowLayer const> const layers, VZColour const colour)
    {
        for (auto const& layer : layers) {
            // Like in VZShadowMask, the edges are as dark as they are next to the corners
            auto const corners = std::max(0.0f, cornerSize + layer.spread);
            auto const missing = layer.radius > 0.0f ? std::max(0.0f, 1.0f - corners / (layer.radius + 0.5f)) : 0.0f;
            addShadow("<rect" + getRoundedArea(area.expanded(layer.spread) + layer.offset, corners), area, layer, colour.withMultipliedAlpha(1.0f - missing * missing * 0.5f));
        }
    }

    void drawPathShadow(VZPath const& path, std::span<VZGraphics::ShadowLayer const> const layers, VZColour const colour, VZTransform const& transform)
    {
        save();
        addTransform(transform);
        auto const area = path.getBounds();
        for (auto const& layer : layers) {
            auto const target = area.expanded(layer.spread) + layer.offset;
            addShadow("<path" + getPathData(path, area.isEmpty() ? VZTransform() : getTransformToFit(area, target)) + (path.isUsingNonZeroWinding() ? "" : " fill-rule=\"evenodd\""), area, layer, colour);
        }
        restore();
    }

    void drawDotGrid(VZRectangle<float> const area, float const spacing, float const majorInterval, float const radius, VZColour const background, VZColour const dots, VZColour const majorDots)
    {
        // The dots are in the middle of every cell, because a pattern cuts off what's outside of it
        auto const id = getId("dots");
        auto const size = spacing * majorInterval;
        auto pattern = "<pattern" + attribute("id", id) + getArea({ spacing * -0.5f, spacing * -0.5f, size, size }) + " patternUnits=\"userSpaceOnUse\">";
        auto const addDot = [&](int const x, int const y, VZColour const colour) {
            pattern += "<circle" + attribute("cx", number((x + 0.5f) * spacing)) + attribute("cy", number((y + 0.5f) * spacing)) + attribute("r", number(radius)) + getColour("fill", colour) + "/>";
        };
        addDot(0, 0, majorDots);
        for (int i = 1; i < majorInterval; i++) {
            addDot(i, 0, dots);
            addDot(0, i, dots);
        }
        add("<rect" + getArea(area) + getColour("fill", background) + "/>");
        add(pattern + "</pattern>");
        add("<rect" + getArea(area) + attribute("fill", "url(#" + id + ")") + "/>");
    }

    // The fallback already drew these while recording
    void fillWithShader(std::shared_ptr<VZShader::Source const> const&, VZRectangle<float>, VZRectangle<float>, VZShader::Parameters const&) { }
    void strokeWithShader(std::shared_ptr<VZShader::Source const> const&, std::shared_ptr<VZPath const> const&, float, VZShader::Parameters const&) { }

    void drawTexture(VZTexture::Ptr const& texture, VZTransform const& transform, VZColour const colour, VZImageQuality const quality)
    {
        auto image = texture->getImage();
        auto const isAlphaOnly = texture->isAlphaOnly();
        if (isAlphaOnly)
            image = getColoured(image, colour);
        add(getImage(image, transform, isAlphaOnly ? 1.0f : colour.getFloatAlpha(), quality == VZImageQuality::pixelated));
    }

    // Text turns into outlines, so it looks the same without the font
    void drawString(VZGraphics::Text const& text)
    {
        drawGlyphs(text, {});
    }

    void drawGlyphRun(VZGraphics::GlyphRun const& run, VZTransform const& transform)
    {
        drawGlyphs(run, transform);
    }

    void strokeDashes(VZPath const& path, float const width, float const dashLength, float const gapLength)
    {
        stroke("<path" + getPathData(path), VZStroke(width, VZStroke::curved, VZStroke::rounded),
            attribute("stroke-dasharray", number(dashLength) + " " + number(gapLength)) + attribute("stroke-dashoffset", number(dashLength + gapLength * 0.5f)));
    }

private:
    struct Fill {
        bool isInvisible() const { return colour.isTransparent() || (gradient && gradient->isInvisible()); }

        VZColour colour = VZColours::black; // gradients and images only use the opacity
        std::optional<VZGradient> gradient {};
        VZImage image {};
        VZTransform transform {};
    };

    struct State {
        VZRectangle<float> clip; // in the coordinates of the image
        VZTransform transform {};
        Fill fill {};
        size_t numGroups = 0;
    };

    State& state()
    {
        return states.back();
    }

    std::string getId(char const* type)
    {
        return type + std::to_string(++lastId);
    }

    // A document in a data URI, which shows exactly this area
    static std::string getImage(VZGraphics const& commands, VZRectangle<float> const& area)
    {
        auto const wholeArea = area.getSmallestIntegerContainer();
        VZSVGRenderer renderer(wholeArea);
        commands.replay(renderer);
        auto const visible = area - wholeArea.getPosition().toFloat();
        auto const viewBox = number(visible.getX()) + " " + number(visible.getY()) + " " + number(visible.getWidth()) + " " + number(visible.getHeight());
        return "data:image/svg+xml;base64," + toBase64("<svg xmlns=\"http://www.w3.org/2000/svg\"" + attribute("width", number(area.getWidth())) + attribute("height", number(area.getHeight())) + attribute("viewBox", viewBox) + ">" + renderer.toString() + "</svg>");
    }

    using Effect = VZEffectDrawing::Node;

    static std::string getName(auto const& names, auto const value) { return std::string(names[static_cast<size_t>(value)]); }

    void addFilter(VZEffectDrawing const& graph, std::string const& id)
    {
        bool hasTransparent = false;
        auto const inputName = [&](int const index) {
            if (index == 0 && graph.areaOf(0) == graph.area)
                return std::string("SourceGraphic");
            if (index > 0 && graph.nodes[index].is<Effect::Alpha>() && graph.areaOf(index) == graph.area)
                return std::string("SourceAlpha");
            if (index < 0 && !hasTransparent) {
                add("<feFlood flood-opacity=\"0\" result=\"r-1\"/>");
                hasTransparent = true;
            }
            return "r" + std::to_string(index);
        };

        add("<filter" + attribute("id", id) + getArea(graph.area, true) + " filterUnits=\"userSpaceOnUse\">");
        for (int i = 0; i <= graph.output; ++i) {
            auto const& node = graph.nodes[i];
            auto attributes = attribute("result", "r" + std::to_string(i));
            // SVG gives both sources the whole filter region. A native tile can repeat a smaller drawing.
            if (i == 0 || node.is<Effect::Alpha>()) {
                if (node.area != graph.area || i == graph.output)
                    add("<feOffset" + attribute("in", i == 0 ? "SourceGraphic" : "SourceAlpha") + attributes + getArea(node.area, true) + "/>");
                continue;
            }

            if (!node.linear)
                attributes += attribute("color-interpolation-filters", "sRGB");
            auto inherited = graph.area;
            if (!node.is<Effect::Source>() && !node.is<Effect::Flood>() && !node.is<VZEffects::Turbulence>()) {
                attributes += attribute("in", inputName(node.input));
                if (!node.is<Effect::Tile>())
                    inherited = graph.areaOf(node.input);
            }
            if (node.is<VZEffects::BlendMode>() || node.is<VZEffects::Composite>() || node.is<Effect::Displacement>()) {
                attributes += attribute("in2", inputName(node.second));
                inherited = inherited.getUnion(graph.areaOf(node.second));
            }
            if (node.area != inherited)
                attributes += getArea(node.area, true);
            add(getPrimitive(node, attributes));
        }
        add("</filter>");
    }

    static std::string getPrimitive(Effect const& node, std::string const& attributes)
    {
        using FX = VZEffects;
        auto const& op = node.op;
        auto const pair = [](VZPoint<float> const p) { return toText(p.x) + " " + toText(p.y); };
        auto const numbers = [](std::vector<float> const& values) {
            std::string result;
            for (auto const value : values)
                result += (result.empty() ? "" : " ") + toText(value);
            return result;
        };
        auto const primitive = [&](std::string const& tag, std::string const& parameters = {}, std::string const& children = {}) {
            auto const start = "<fe" + tag + attributes + parameters;
            return children.empty() ? start + "/>" : start + ">" + children + "</fe" + tag + ">";
        };
        auto const flood = [](VZColour const c) { return attribute("flood-color", getHex(c)) + attribute("flood-opacity", c.getFloatAlpha()); };
        auto const offset = [](VZPoint<float> const p) { return attribute("dx", p.x) + attribute("dy", p.y); };
        auto const blur = [&](VZPoint<float> const p) { return attribute("stdDeviation", pair(p)); };

        if (auto const* image = std::get_if<Effect::Source>(&op)) {
            if (image->href.empty())
                return primitive("Image", attribute("href", getImage(*image->drawing, node.area)));
            return primitive("Image", attribute("href", escape(image->href)) + (image->aspectRatio.empty() ? std::string() : attribute("preserveAspectRatio", escape(image->aspectRatio)))
                + (image->rendering.empty() ? std::string() : attribute("image-rendering", escape(image->rendering))));
        }
        if (node.is<Effect::Tile>())
            return primitive("Tile");
        if (auto const* move = std::get_if<Effect::Offset>(&op))
            return primitive("Offset", offset(move->distance));
        if (auto const* b = std::get_if<Effect::Blur>(&op))
            return primitive("GaussianBlur", blur(b->sigma));
        if (auto const* shadow = std::get_if<FX::DropShadow>(&op))
            return primitive("DropShadow", offset(shadow->offset) + blur(shadow->sigma) + flood(shadow->colour));
        if (auto const* mode = std::get_if<FX::BlendMode>(&op))
            return primitive("Blend", attribute("mode", getName(VZSVGNames::blendModes, *mode)));
        if (auto const* colour = std::get_if<Effect::Flood>(&op))
            return primitive("Flood", flood(colour->colour));
        if (auto const* matrix = std::get_if<Effect::Matrix>(&op))
            return primitive("ColorMatrix", attribute("type", getName(VZSVGNames::matrixTypes, matrix->type)) + attribute("values", numbers(matrix->values)));
        if (auto const* c = std::get_if<FX::Composite>(&op)) {
            auto parameters = attribute("operator", getName(VZSVGNames::operators, c->op));
            if (c->op == FX::Operator::arithmetic)
                parameters += attribute("k1", c->k1) + attribute("k2", c->k2) + attribute("k3", c->k3) + attribute("k4", c->k4);
            return primitive("Composite", parameters);
        }
        if (auto const* m = std::get_if<Effect::Morphology>(&op))
            return primitive("Morphology", attribute("operator", m->dilate ? "dilate" : "erode") + attribute("radius", pair(m->radius)));
        if (auto const* d = std::get_if<Effect::Displacement>(&op)) {
            auto const channel = [](FX::Channel const c) { return std::string(1, "RGBA"[static_cast<size_t>(c)]); };
            return primitive("DisplacementMap", attribute("scale", d->scale) + attribute("xChannelSelector", channel(d->x)) + attribute("yChannelSelector", channel(d->y)));
        }
        if (auto const* noise = std::get_if<FX::Turbulence>(&op))
            return primitive("Turbulence", attribute("baseFrequency", pair(noise->frequency)) + attribute("numOctaves", std::to_string(noise->octaves)) + attribute("seed", std::to_string(noise->seed))
                + attribute("type", noise->fractalNoise ? "fractalNoise" : "turbulence") + attribute("stitchTiles", noise->stitch ? "stitch" : "noStitch"));
        if (auto const* functions = std::get_if<Effect::Functions>(&op)) {
            std::string children;
            for (size_t i = 0; i < 4; ++i) {
                using enum FX::Transfer::Type;
                auto const& f = (**functions)[i];
                if (f.type == identity)
                    continue;
                children += std::string("<feFunc") + "RGBA"[i] + attribute("type", getName(VZSVGNames::transferTypes, f.type));
                if (f.type == table || f.type == discrete)
                    children += attribute("tableValues", numbers(f.table));
                else if (f.type == linear)
                    children += attribute("slope", f.slope) + attribute("intercept", f.intercept);
                else
                    children += attribute("amplitude", f.amplitude) + attribute("exponent", f.exponent) + attribute("offset", f.offset);
                children += "/>";
            }
            return primitive("ComponentTransfer", {}, children);
        }
        if (auto const* c = std::get_if<FX::Convolution>(&op)) {
            using enum FX::EdgeMode;
            return primitive("ConvolveMatrix", attribute("order", std::to_string(c->width) + " " + std::to_string(c->height)) + attribute("kernelMatrix", numbers(c->kernel))
                + (c->divisor != 0.0f ? attribute("divisor", c->divisor) : std::string()) + attribute("targetX", std::to_string(c->targetX)) + attribute("targetY", std::to_string(c->targetY))
                + attribute("bias", c->bias) + attribute("edgeMode", c->edges == none ? "none" : c->edges == wrap ? "wrap" : "duplicate") + attribute("preserveAlpha", c->preserveAlpha ? "true" : "false"));
        }

        using enum FX::Lighting::Light;
        auto const& light = std::get<FX::Lighting>(op);
        std::string source;
        if (light.light == distant) {
            source = "<feDistantLight" + attribute("azimuth", light.azimuth) + attribute("elevation", light.elevation);
        } else {
            auto const& p = light.position;
            source = (light.light == point ? "<fePointLight" : "<feSpotLight") + attribute("x", p[0]) + attribute("y", p[1]) + attribute("z", p[2]);
            if (light.light == spot) {
                auto const& target = light.pointsAt;
                source += attribute("pointsAtX", target[0]) + attribute("pointsAtY", target[1]) + attribute("pointsAtZ", target[2])
                    + attribute("specularExponent", light.focus) + attribute("limitingConeAngle", light.coneAngle);
            }
        }
        auto const parameters = attribute("lighting-color", getHex(light.colour)) + attribute("surfaceScale", light.surfaceScale);
        if (light.specular)
            return primitive("SpecularLighting", parameters + attribute("specularConstant", light.constant) + attribute("specularExponent", light.specularExponent), source + "/>");
        return primitive("DiffuseLighting", parameters + attribute("diffuseConstant", light.constant), source + "/>");
    }

    void addShadow(std::string const& shape, VZRectangle<float> const area, VZGraphics::ShadowLayer const& layer, VZColour const colour)
    {
        // This deviation blurs as much as the weights in VZShadowMask, at two pixels per point
        auto const id = getId("blur");
        auto const deviation = std::sqrt(layer.radius * (layer.radius + 1.0f) / 6.0f);
        add("<filter" + attribute("id", id) + getArea((area.expanded(layer.spread + layer.radius * 1.5f + 1.0f)) + layer.offset) + " filterUnits=\"userSpaceOnUse\" color-interpolation-filters=\"sRGB\"><feGaussianBlur" + attribute("stdDeviation", number(deviation)) + "/></filter>");
        add(shape + getColour("fill", colour.withMultipliedAlpha(layer.opacity)) + attribute("filter", "url(#" + id + ")") + "/>");
    }

    static VZImage getColoured(VZImage const& alphaImage, VZColour const colour)
    {
        VZImage filled(VZPixelFormat::ARGB, alphaImage.getWidth(), alphaImage.getHeight(), true);
        VZImage::BitmapData const source(alphaImage, VZImage::BitmapData::readOnly), target(filled, VZImage::BitmapData::writeOnly);
        for (int y = 0; y < source.height; y++)
            for (int x = 0; x < source.width; x++) {
                auto const alpha = source.getPixelPointer(x, y)[source.pixelStride - 1];
                auto const pixel = colour.withMultipliedAlpha(static_cast<float>(alpha) / 255.0f).getPixelARGB();
                std::memcpy(target.getPixelPointer(x, y), &pixel, sizeof(pixel));
            }
        return filled;
    }

    static VZTransform getTransformToFit(VZRectangle<float> const& source, VZRectangle<float> const& target)
    {
        return VZTransform::translation(-source.getX(), -source.getY()).scaled(target.getWidth() / source.getWidth(), target.getHeight() / source.getHeight()).translated(target.getPosition());
    }

    static std::string getStartRadius([[maybe_unused]] VZGradient const& gradient)
    {
#if JUCE_MAJOR_VERSION != 8
        if (hasStartCircle(gradient) && gradient.startRadius > 0.0f)
            return attribute("fr", number(gradient.startRadius, 5));
#endif
        return {};
    }

    std::string getFill(char const* property)
    {
        auto const& fill = state().fill;
        if (!fill.gradient && !fill.image.isValid())
            return getColour(property, fill.colour);

        auto const id = getId("fill");
        if (fill.gradient) {
            auto const& gradient = *fill.gradient;
            auto const start = gradient.point1, end = gradient.point2; // often between 0 and 1, so these need more decimals
            auto const type = std::string(gradient.isRadial ? "radialGradient" : "linearGradient");
            auto definition = "<" + type + attribute("id", id) + " gradientUnits=\"userSpaceOnUse\"";
            if (auto const [centre, radius] = getGradientCircle(gradient); gradient.isRadial)
                definition += attribute("cx", number(centre.x, 5)) + attribute("cy", number(centre.y, 5)) + attribute("r", number(radius, 5)) + attribute("fx", number(start.x, 5)) + attribute("fy", number(start.y, 5)) + getStartRadius(gradient);
            else
                definition += attribute("x1", number(start.x, 5)) + attribute("y1", number(start.y, 5)) + attribute("x2", number(end.x, 5)) + attribute("y2", number(end.y, 5));
#if JUCE_MAJOR_VERSION != 8
            if (gradient.spreadMethod != VZGradient::SpreadMethod::pad)
                definition += attribute("spreadMethod", gradient.spreadMethod == VZGradient::SpreadMethod::reflect ? "reflect" : "repeat");
#endif
            definition += (fill.transform.isIdentity() ? "" : getTransform(fill.transform, "gradientTransform")) + ">";
            for (int i = 0; i < gradient.getNumColours(); i++) {
                auto const colour = gradient.getColour(i).withMultipliedAlpha(fill.colour.getFloatAlpha());
                definition += "<stop" + attribute("offset", number(static_cast<float>(gradient.getColourPosition(i)), 3)) + attribute("stop-color", getHex(colour)) + attribute("stop-opacity", number(colour.getFloatAlpha(), 3)) + "/>";
            }
            add(definition + "</" + type + ">");
        } else {
            add("<pattern" + attribute("id", id) + getArea(fill.image.getBounds().toFloat()) + getTransform(fill.transform, "patternTransform") + " patternUnits=\"userSpaceOnUse\">" + getImage(fill.image, {}, fill.colour.getFloatAlpha()) + "</pattern>");
        }
        return attribute(property, "url(#" + id + ")");
    }

    void add(std::string const& element)
    {
        if (state().clip.isEmpty())
            return;

        for (; numOpenGroups < groups.size(); numOpenGroups++)
            elements += groups[numOpenGroups] + "\n";
        elements += element + "\n";
    }

    void addGroup(std::string const& group)
    {
        groups.push_back(group);
        state().numGroups++;
    }

    void addClip(std::string const& shape)
    {
        auto const id = getId("clip");
        addGroup("<clipPath" + attribute("id", id) + ">" + shape + "</clipPath><g" + attribute("clip-path", "url(#" + id + ")") + ">");
    }

    int getGlyphIndex(VZFont const& font, uint32_t const fontId, int const glyph)
    {
        auto const [it, isNew] = glyphIndices.try_emplace(static_cast<uint64_t>(fontId) << 32 | static_cast<uint32_t>(glyph), -1);
        if (isNew) {
            auto const [outline, image, imageArea] = VZGraphics::getGlyphShape(font, glyph);
            if (image.isValid()) {
                it->second = numGlyphs++;
                auto const transform = getTransformToFit(image.getBounds().toFloat(), imageArea * glyphSize);
                glyphs += "<g" + attribute("id", "g" + std::to_string(it->second)) + ">" + getImage(image, transform, 1.0f) + "</g>\n";
            } else if (!outline.isEmpty()) {
                it->second = numGlyphs++;
                glyphs += "<path" + attribute("id", "g" + std::to_string(it->second)) + getPathData(outline, VZTransform::scale(glyphSize), 0) + "/>\n";
            }
        }
        return it->second;
    }

    template<typename Text>
    void drawGlyphs(Text const& text, VZTransform const& transform)
    {
        if (state().fill.isInvisible() || state().clip.isEmpty())
            return;

        // Every glyph moves the fill as well, so this only works with a colour
        if (state().fill.gradient || state().fill.image.isValid()) {
            std::vector<VZPath> outlines;
            auto const glyphsInText = text.layout([&](VZFont const& font, uint32_t, int const glyph) {
                outlines.push_back(VZGraphics::getGlyphShape(font, glyph).outline);
                return static_cast<int>(outlines.size() - 1);
            });
            VZPath path;
            for (auto const& [index, x, y, scaleX, scaleY] : glyphsInText)
                path.addPath(outlines[static_cast<size_t>(index)], VZTransform(scaleX, 0.0f, x, 0.0f, scaleY, y));
            fillPath(path, transform);
            return;
        }

        auto const line = text.layout([this](VZFont const& font, uint32_t const fontId, int const glyph) { return getGlyphIndex(font, fontId, glyph); });
        size_t i = 0;
        while (i < line.size()) {
            // Glyphs of the same size go into one group. The size can change if a character comes from another font
            auto const& first = line[i];
            auto const scale = VZTransform::scale(first.scaleX / glyphSize, first.scaleY / glyphSize);
            std::string uses;
            for (; i < line.size() && line[i].scaleX == first.scaleX && line[i].scaleY == first.scaleY; i++) {
                auto const& glyph = line[i];
                if (glyph.index < 0)
                    continue;

                auto const position = VZPoint<float>(glyph.x, glyph.y).transformedBy(scale.inverted());
                uses += "<use" + attribute("href", "#g" + std::to_string(glyph.index)) + attribute("x", number(position.x, 0)) + attribute("y", number(position.y, 0)) + "/>";
            }
            if (!uses.empty())
                add("<g" + getFill("fill") + getTransform(scale.followedBy(transform)) + ">" + uses + "</g>");
        }
    }

    void fill(std::string const& element)
    {
        if (!state().fill.isInvisible())
            add(element + getFill("fill") + "/>");
    }

    void stroke(std::string const& element, VZStroke const& type, std::string const& dashes = {})
    {
        if (state().fill.isInvisible())
            return;

        add(element + " fill=\"none\"" + getFill("stroke") + attribute("stroke-width", number(type.thickness))
            + (type.joint == VZStroke::curved ? " stroke-linejoin=\"round\"" : type.joint == VZStroke::beveled ? " stroke-linejoin=\"bevel\"" : attribute("stroke-miterlimit", number(type.miterLimit)))
            + (type.cap == VZStroke::rounded ? " stroke-linecap=\"round\"" : type.cap == VZStroke::square ? " stroke-linecap=\"square\"" : "") + dashes + "/>");
    }

    static std::string number(float const value, int const decimals = 2)
    {
        if (decimals == 0)
            return std::to_string(std::lrint(value));

        auto text = toText(value, decimals);
        text.erase(text.find_last_not_of('0') + 1);
        if (text.ends_with('.'))
            text.pop_back();
        return text;
    }

    static std::string attribute(std::string const& name, std::string const& value)
    {
        return " " + name + "=\"" + value + "\"";
    }

    static std::string attribute(std::string const& name, float const value) { return attribute(name, toText(value)); }

    static std::string escape(std::string_view const text)
    {
        std::string result;
        for (auto const c : text) {
            if (c == '&') result += "&amp;";
            else if (c == '<') result += "&lt;";
            else if (c == '>') result += "&gt;";
            else if (c == '"') result += "&quot;";
            else result += c;
        }
        return result;
    }

    static std::string getTransform(VZTransform const& t, std::string const& name = "transform")
    {
        if (t.isOnlyTranslation())
            return attribute(name, "translate(" + number(t.mat02) + " " + number(t.mat12) + ")");

        // The origin of a canvas is far away, so rounding the scale would move everything
        std::string values;
        for (auto const value : { t.mat00, t.mat10, t.mat01, t.mat11, t.mat02, t.mat12 })
            values += (values.empty() ? "" : " ") + number(value, 7);
        return attribute(name, "matrix(" + values + ")");
    }

    static std::string getArea(VZRectangle<float> const area, bool const precise = false)
    {
        auto const format = [precise](float const value) { return precise ? toText(value) : number(value); };
        return attribute("x", format(area.getX())) + attribute("y", format(area.getY())) + attribute("width", format(area.getWidth())) + attribute("height", format(area.getHeight()));
    }

    static std::string getRoundedArea(VZRectangle<float> const area, float const cornerSize)
    {
        return getArea(area) + (cornerSize > 0.0f ? attribute("rx", number(std::min({ cornerSize, area.getWidth() * 0.5f, area.getHeight() * 0.5f }))) : std::string());
    }

    static std::string getEllipse(VZRectangle<float> const area)
    {
        return attribute("cx", number(area.getCentreX())) + attribute("cy", number(area.getCentreY())) + attribute("rx", number(area.getWidth() * 0.5f)) + attribute("ry", number(area.getHeight() * 0.5f));
    }

    static std::string getHex(VZColour const colour)
    {
        char text[8];
        std::snprintf(text, sizeof(text), "#%06x", static_cast<unsigned>(colour.getARGB() & 0xffffff));
        return text;
    }

    static std::string getColour(std::string const& property, VZColour const colour)
    {
        if (colour.isTransparent())
            return attribute(property, "none");

        return attribute(property, getHex(colour)) + (colour.isOpaque() ? std::string() : attribute(property + "-opacity", number(colour.getFloatAlpha(), 3)));
    }

    static std::string getPathData(VZPath const& path, VZTransform const& transform = {}, int const decimals = 2)
    {
        std::string data;
        auto const add = [&](char const* command, std::initializer_list<VZPoint<float>> const points) {
            if (!std::ranges::all_of(points, [](auto const& point) { return point.isFinite(); }))
                return;

            data += command;
            for (auto const& point : points) {
                auto const position = point.transformedBy(transform);
                data += (&point == points.begin() ? "" : " ") + number(position.x, decimals) + " " + number(position.y, decimals);
            }
        };
        for (VZPath::Iterator i(path); i.next();) {
            VZPoint<float> const p1(i.x1, i.y1), p2(i.x2, i.y2), p3(i.x3, i.y3);
            switch (i.elementType) {
            case VZPath::Iterator::startNewSubPath: add("M", { p1 }); break;
            case VZPath::Iterator::lineTo: add("L", { p1 }); break;
            case VZPath::Iterator::quadraticTo: add("Q", { p1, p2 }); break;
            case VZPath::Iterator::cubicTo: add("C", { p1, p2, p3 }); break;
            case VZPath::Iterator::closePath: data += "Z"; break;
            }
        }
        return attribute("d", data);
    }

    static std::string toBase64(std::string const& data)
    {
        static constexpr char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string result;
        for (size_t i = 0; i < data.size(); i += 3) {
            auto const getByte = [&](size_t const index) { return index < data.size() ? static_cast<uint8_t>(data[index]) : 0u; };
            auto const bits = getByte(i) << 16 | getByte(i + 1) << 8 | getByte(i + 2);
            for (size_t digit = 0; digit < 4; digit++)
                result += i + digit <= data.size() ? digits[(bits >> (18 - digit * 6)) & 63] : '=';
        }
        return result;
    }

    static std::string getImage(VZImage const& image, VZTransform const& transform, float const opacity, bool const isPixelated = false)
    {
        return "<image" + attribute("width", std::to_string(image.getWidth())) + attribute("height", std::to_string(image.getHeight())) + getTransform(transform) + (isPixelated ? " image-rendering=\"pixelated\"" : "")
            + (opacity < 1.0f ? attribute("opacity", number(opacity, 3)) : std::string()) + attribute("href", "data:image/png;base64," + toBase64(encodePNG(image))) + "/>";
    }

    static constexpr float glyphSize = 1000.0f; // the font size of the outlines, so that text of any size can use them

    VZRectangle<int> const documentArea;
    std::string elements, glyphs;
    std::unordered_map<uint64_t, int> glyphIndices; // -1 if there is nothing to draw
    int numGlyphs = 0;
    std::vector<std::string> groups; // around everything that gets added next, they open when that happens
    size_t numOpenGroups = 0;
    int lastId = 0;
    std::vector<State> states;
};
