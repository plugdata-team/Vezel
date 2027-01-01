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

    void drawEffects(std::shared_ptr<VZEffects const> const& effects)
    {
        auto const drawSource = [&](size_t const index) {
            save();
            state().clip = { -1.0e9f, -1.0e9f, 2.0e9f, 2.0e9f };
            effects->nodes[index].source->replay(*this);
            restore();
        };

        auto const& output = effects->nodes[effects->output];
        switch (effects->kind) {
        case VZEffects::Kind::Filter: {
            if (auto const& css = effects->css; !css.filter.empty()) {
                add("<g" + attribute("filter", escape(css.filter)) + attribute("color", escape(css.colour)) + attribute("font-size", escape(css.fontSize)) + ">");
                break;
            }
            auto const id = getId("filter");
            addFilter(*effects, id);
            add("<g" + attribute("filter", "url(#" + id + ")") + ">");
            break;
        }
        case VZEffects::Kind::Mask: {
            auto const id = getId("mask");
            add("<mask" + attribute("id", id) + getArea(effects->area) + (output.values[0].w != 0.0f ? " style=\"mask-type:alpha\"" : "") + " maskUnits=\"userSpaceOnUse\">");
            drawSource(1);
            add("</mask>");
            add("<g" + attribute("mask", "url(#" + id + ")") + ">");
            break;
        }
        case VZEffects::Kind::Blend:
            add("<g style=\"isolation:isolate\">");
            drawSource(1);
            add("<g style=\"mix-blend-mode:" + std::string(VZEffects::blendModes[static_cast<size_t>(output.values[0].x)]) + "\">");
            break;
        }
        drawSource(0);
        if (effects->kind == VZEffects::Kind::Blend)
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
    void fillWithShader(size_t, VZRectangle<float>, VZRectangle<float>, VZShader::Parameters const&) { }
    void strokeWithShader(size_t, std::shared_ptr<VZPath const> const&, float, VZShader::Parameters const&) { }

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

    // SVG uses the colour space of each primitive instead of separate conversion nodes.
    void addFilter(VZEffects const& graph, std::string const& id)
    {
        using enum VZEffects::Type;
        auto const& nodes = graph.nodes;
        auto const original = [&](int index) {
            while (index >= 0 && (nodes[index].type == TO_LINEAR || nodes[index].type == TO_SRGB))
                index = nodes[index].inputs[0];
            return index;
        };
        bool hasTransparent = false;
        auto const inputName = [&](int index) {
            index = original(index);
            if (index < 0 && !hasTransparent) {
                add("<feFlood flood-opacity=\"0\" result=\"r-1\"/>");
                hasTransparent = true;
            }
            if (index >= 0 && index == graph.sourceAlpha) return std::string("SourceAlpha");
            return index == 0 ? std::string("SourceGraphic") : "r" + std::to_string(index);
        };

        auto const areaOf = [&](int const index) { return index < 0 ? graph.area : nodes[index].area; };
        add("<filter" + attribute("id", id) + getArea(graph.area, true) + " filterUnits=\"userSpaceOnUse\">");
        auto const output = original(graph.output);
        // Stop at the selected result, even if later primitives were recorded.
        for (int i = 1; i <= output; ++i) {
            auto const& node = nodes[i];
            if (original(i) != i || i == graph.sourceAlpha) continue;
            auto attributes = attribute("result", "r" + std::to_string(i));
            if (!node.linear)
                attributes += attribute("color-interpolation-filters", "sRGB");
            // A primitive normally covers the union of its inputs. Tiles cover the full filter.
            auto inherited = graph.area;
            if (node.type != SOURCE && node.type != FLOOD && node.type != TURBULENCE) {
                attributes += attribute("in", inputName(node.inputs[0]));
                if (node.type != TILE) inherited = areaOf(node.inputs[0]);
            }
            if (node.type == BLEND || node.type == COMPOSITE || node.type == DISPLACEMENT) {
                attributes += attribute("in2", inputName(node.inputs[1]));
                inherited = inherited.getUnion(areaOf(node.inputs[1]));
            }
            if (node.area != inherited)
                attributes += getArea(node.area, true);
            add(getPrimitive(node, attributes));
        }
        if (output == 0 || output == graph.sourceAlpha)
            add("<feOffset" + attribute("in", inputName(output)) + "/>");
        add("</filter>");
    }

    static std::string getPrimitive(VZEffects::Effect const& node, std::string const& attributes)
    {
        using enum VZEffects::Type;
        using vec4 = VZEffects::vec4;
        auto const& v = node.values; // packed shader parameters
        auto const p = v.empty() ? vec4() : v.front();
        auto const pair = [&] { return toText(p.x) + " " + toText(p.y); };
        auto const colour = [&](vec4 const& c) { return getHex(node.linear ? VZEffectMath::fromLinear(c) : VZEffectMath::toColour(c)); };
        auto const toDegrees = [](float const radians) { return radians * (180.0f / std::numbers::pi_v<float>); };
        auto const numbers = [](int const count, auto const& get) {
            std::string result;
            for (int i = 0; i < count; ++i)
                result += (i ? " " : "") + toText(get(i));
            return result;
        };
        auto const primitive = [&](std::string const& tag, std::string const& parameters = {}, std::string const& children = {}) {
            auto const start = "<fe" + tag + attributes + parameters;
            return children.empty() ? start + "/>" : start + ">" + children + "</fe" + tag + ">";
        };

        switch (node.type) {
        case SOURCE: {
            if (!node.image)
                return primitive("Image", attribute("href", getImage(*node.source, node.area)));
            auto image = attribute("href", escape(node.image->href));
            if (!node.image->aspectRatio.empty())
                image += attribute("preserveAspectRatio", escape(node.image->aspectRatio));
            if (!node.image->rendering.empty())
                image += attribute("image-rendering", escape(node.image->rendering));
            return primitive("Image", image);
        }
        case TILE: return primitive("Tile");
        case COPY: return primitive("Offset", attribute("dx", p.x) + attribute("dy", p.y));
        case BLUR: return primitive("GaussianBlur", attribute("stdDeviation", pair()));
        case BLEND: return primitive("Blend", attribute("mode", std::string(VZEffects::blendModes[static_cast<size_t>(p.x)])));
        case FLOOD:
            return primitive("Flood", attribute("flood-color", colour(VZEffectMath::EffectShader().unpremultiply(p))) + attribute("flood-opacity", p.w));
        case COLOUR_MATRIX:
            // Four rows and a separate bias vector in the shader, four rows of five in SVG.
            return primitive("ColorMatrix", attribute("values", numbers(20, [&](int const i) { return i % 5 == 4 ? v[4][i / 5] : v[i / 5][i % 5]; })));
        case COMPOSITE:
            for (auto const& [op, weights] : VZEffects::composites)
                if (p == weights && v[1] == vec4())
                    return primitive("Composite", attribute("operator", op));
            return primitive("Composite", attribute("operator", "arithmetic") + attribute("k1", v[1].x) + attribute("k2", p.x) + attribute("k3", p.z) + attribute("k4", v[1].y));
        case MORPHOLOGY:
            return primitive("Morphology", attribute("operator", p.z > 0.0f ? "dilate" : "erode") + attribute("radius", pair()));
        case DISPLACEMENT: {
            auto const channel = [](vec4 const& c) { return c.x != 0.0f ? "R" : c.y != 0.0f ? "G" : c.z != 0.0f ? "B" : "A"; };
            return primitive("DisplacementMap", attribute("scale", p.x) + attribute("xChannelSelector", channel(v[1])) + attribute("yChannelSelector", channel(v[2])));
        }
        case TURBULENCE:
            return primitive("Turbulence", attribute("baseFrequency", pair()) + attribute("numOctaves", p.z) + attribute("seed", std::to_string(node.seed))
                + attribute("type", p.w != 0.0f ? "fractalNoise" : "turbulence") + attribute("stitchTiles", v[1].x != 0.0f || v[1].y != 0.0f ? "stitch" : "noStitch"));
        case TRANSFER: {
            std::string children;
            for (int i = 0; i < 4; ++i) {
                auto const f = v[i];
                if (f.x == 0.0f) continue;
                children += std::string("<feFunc") + "RGBA"[i];
                if (f.x <= 2.0f)
                    children += attribute("type", f.x == 1.0f ? "table" : "discrete") + attribute("tableValues", numbers(static_cast<int>(f.y), [&](int const j) { return v[4 + i * 12 + j / 4][j % 4]; }));
                else if (f.x == 3.0f)
                    children += attribute("type", "linear") + attribute("slope", f.y) + attribute("intercept", f.z);
                else
                    children += attribute("type", "gamma") + attribute("amplitude", f.y) + attribute("exponent", f.z) + attribute("offset", f.w);
                children += "/>";
            }
            return primitive("ComponentTransfer", {}, children);
        }
        case CONVOLUTION: {
            // The kernel is already divided by its divisor and packed in reverse order.
            auto const count = static_cast<int>(p.x * p.y);
            auto const kernel = numbers(count, [&](int const i) { return v[4 + (count - i - 1) / 4][(count - i - 1) % 4]; });
            return primitive("ConvolveMatrix", attribute("order", pair()) + attribute("targetX", p.z) + attribute("targetY", p.w) + attribute("kernelMatrix", kernel) + attribute("divisor", "1") + attribute("bias", v[1].x)
                + attribute("edgeMode", v[2].x == 0.0f ? "none" : v[2].x == 1.0f ? "duplicate" : "wrap") + attribute("preserveAlpha", v[2].y != 0.0f ? "true" : "false"));
        }
        case LIGHTING: {
            auto const light = v[1];
            std::string source;
            if (light.w == 0.0f) {
                source = "<feDistantLight" + attribute("azimuth", toDegrees(std::atan2(light.y, light.x))) + attribute("elevation", toDegrees(std::atan2(light.z, std::hypot(light.x, light.y))));
            } else {
                source = (light.w == 1.0f ? "<fePointLight" : "<feSpotLight") + attribute("x", light.x) + attribute("y", light.y) + attribute("z", light.z);
                if (light.w == 2.0f)
                    source += attribute("pointsAtX", v[2].x) + attribute("pointsAtY", v[2].y) + attribute("pointsAtZ", v[2].z)
                        + attribute("specularExponent", v[3].w) + attribute("limitingConeAngle", toDegrees(std::acos(v[2].w)));
            }
            auto const params = attribute("lighting-color", colour(v[3])) + attribute("surfaceScale", p.x);
            if (p.w != 0.0f)
                return primitive("SpecularLighting", params + attribute("specularConstant", p.y) + attribute("specularExponent", p.z), source + "/>");
            return primitive("DiffuseLighting", params + attribute("diffuseConstant", p.y), source + "/>");
        }
        default: return {};
        }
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
