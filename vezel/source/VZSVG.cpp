/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <charconv>
#include <deque>
#include <numbers>
#include <numeric>
#include <optional>
#include <queue>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>

// Draws an SVG document. What depends on fonts and files is in VZGraphicsContext.cpp, or without JUCE in VZFonts.cpp and VZTypes.cpp
class VZSVGPainter final {
    using Point = VZPoint<float>;
    using Rect = VZRectangle<float>;
    using Transform = VZTransform;
    using View = std::string_view; // part of the document, or of something in `strings`
    using vec4 = VZEffects::vec4;
    using Parameters = std::vector<vec4>;
    using DrawFunction = VZGraphics::DrawFunction;
    using BoundsFunction = std::function<Rect()>;
    using Properties = std::vector<std::pair<View, View>>;

    static constexpr auto pi = std::numbers::pi_v<float>;

public:
    // This doesn't copy the document. Without a size, it uses the one that the image has itself
    VZSVGPainter(View const document, VZGraphics::SVGOptions const& svgOptions, VZFont const& font, std::optional<Point> const size = {})
        : options(svgOptions)
        , defaultFont(font)
        , hasBlendModes(contains(document, "mix-blend-mode"))
    {
        readSVG(document);
        if (root.tag != "svg") return;

        auto const viewBox = getViewBox(root);
        auto const defaultSize = viewBox ? Point(viewBox->getWidth(), viewBox->getHeight()) : Point(300.0f, 150.0f);
        auto const getSize = [&](View const name, float const defaultLength) {
            auto const text = root.get(name);
            return text.empty() || contains(text, '%') ? defaultLength : getLength(text, 16.0f, defaultLength);
        };
        viewport = size.value_or(Point(getSize("width", defaultSize.x), getSize("height", defaultSize.y)));
        hasSize = size || viewBox || (root.has("width") && root.has("height"));

        addToIndex(root);
        std::ranges::stable_sort(rules, {}, &Rule::priority);
        if (options.time)
            applyAnimations(*options.time);
    }

    void draw(VZGraphics& g)
    {
        if (root.tag != "svg") return;

        VZGraphics::ScopedSaveState const state(g);
        if (hasSize)
            g.reduceClipRegion(Rect(viewport.x, viewport.y));
        drawElement(g, root, getStyle(root));
    }

private:
    // Styles, animations and references can depend on elements that come later.
    // Keep the children in document order, including text between tags.
    struct Element {
        using Attribute = std::pair<View, View>;
        View tag;
        std::vector<Attribute> attributes {};
        std::vector<Element> children {};
        std::string text {};
        Element* parent = nullptr;
        mutable bool active = false; // on the current chain of references

        bool isText() const { return tag.empty(); }

        View const* find(View const name) const
        {
            auto const it = std::ranges::find(attributes, name, &Attribute::first);
            return it == attributes.end() ? nullptr : &it->second;
        }

        bool has(View const name) const { return find(name) != nullptr; }
        View get(View const name, View const fallback = {}) const
        {
            auto const* value = find(name);
            return value ? *value : fallback;
        }

        float number(View const name, float const fallback = 0.0f) const
        {
            auto const* value = find(name);
            return value ? getNumber(*value) : fallback;
        }

        void set(View const name, View const value)
        {
            if (auto const it = std::ranges::find(attributes, name, &Attribute::first); it != attributes.end())
                it->second = value;
            else
                attributes.emplace_back(name, value);
        }
    };

    template<typename T>
    struct ScopedValue {
        ScopedValue(T& target, T const newValue) : value(target), previous(std::exchange(target, newValue)) { }
        ScopedValue(ScopedValue const&) = delete;
        ~ScopedValue() { value = previous; }

        T& value;
        T const previous;
    };

    // Keeps a text until the image is done
    View keep(std::string text) { return strings.emplace_back(std::move(text)); }

    static std::string join(std::initializer_list<View> const parts)
    {
        std::string result;
        for (auto const& part : parts)
            result += part;
        return result;
    }

    static std::string replace(View const text, char const from, char const to)
    {
        std::string result(text);
        std::ranges::replace(result, from, to);
        return result;
    }

    static std::string toLower(View const text)
    {
        std::string result(text);
        for (auto& c : result)
            if (c >= 'A' && c <= 'Z')
                c += 'a' - 'A';
        return result;
    }

    static bool isSpace(char const c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
    static bool isLetter(char const c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
    static bool contains(View const text, auto const& part) { return text.find(part) != View::npos; }
    static bool startsWithNumber(View const text) { return !text.empty() && contains("0123456789.+-", text.front()); }

    static View trim(View text)
    {
        while (!text.empty() && isSpace(text.front()))
            text.remove_prefix(1);
        while (!text.empty() && isSpace(text.back()))
            text.remove_suffix(1);
        return text;
    }

    static View unquote(View text)
    {
        auto const isQuote = [](char const c) { return c == '"' || c == '\''; };
        if (text.empty() || !isQuote(text.front())) return text;
        text.remove_prefix(1);
        if (!text.empty() && isQuote(text.back()))
            text.remove_suffix(1);
        return text;
    }

    // What comes after the first separator, or nothing
    static View after(View const text, char const separator)
    {
        auto const i = text.find(separator);
        return i == text.npos ? View() : text.substr(i + 1);
    }

    // A missing delimiter (npos) takes the rest of the text.
    static View take(View& text, size_t const count)
    {
        auto const part = text.substr(0, count);
        text.remove_prefix(part.size());
        return part;
    }

    static bool consume(View& text, View const prefix)
    {
        if (!text.starts_with(prefix)) return false;
        text.remove_prefix(prefix.size());
        return true;
    }

    static void addCharacter(std::string& text, unsigned int const c)
    {
        if (c < 0x80) {
            text += static_cast<char>(c);
            return;
        }
        auto more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
        text += static_cast<char>(0xff00 >> (more + 1) | c >> (6 * more));
        while (more-- > 0)
            text += static_cast<char>(0x80 | (c >> (6 * more) & 0x3f));
    }

    // Consume a prefix of the UTF-8 input at a time. Stop at the first error,
    // leaving the complete tags before it available for drawing.
    void readSVG(View xml)
    {
        std::unordered_map<View, View> entities;
        size_t remaining = 10'000'000; // limit expansion, including entities inside other entities
        auto const decode = [&](View value) {
            if (!contains(value, '&')) return value;

            std::string result;
            for (auto amp = value.find('&'); amp != value.npos; amp = value.find('&')) {
                auto const end = value.find(';', amp + 1);
                if (end == value.npos) break;
                result.append(value.substr(0, amp));
                auto const name = value.substr(amp + 1, end - amp - 1);
                if (name.starts_with('#')) {
                    auto const hex = name.starts_with("#x") || name.starts_with("#X");
                    auto const digits = name.substr(hex ? 2 : 1);
                    unsigned int c = 0;
                    auto const [last, error] = std::from_chars(digits.data(), digits.data() + digits.size(), c, hex ? 16 : 10);
                    if (error == std::errc() && last == digits.data() + digits.size() && c > 0 && c <= 0x10ffff && !(c >= 0xd800 && c <= 0xdfff))
                        addCharacter(result, c);
                } else {
                    static std::unordered_map<View, char> const predefined { { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' } };
                    if (auto const it = predefined.find(name); it != predefined.end())
                        result += it->second;
                    else if (auto const entity = entities.find(name); entity != entities.end() && entity->second.size() <= remaining) {
                        remaining -= entity->second.size();
                        result += entity->second;
                    } else
                        result.append(value.substr(amp, end - amp + 1));
                }
                value.remove_prefix(end + 1);
            }
            return keep(std::move(result.append(value)));
        };

        auto const skipPast = [&](View const end) {
            take(xml, xml.find(end));
            return consume(xml, end);
        };
        auto const skipSpace = [&] { take(xml, xml.find_first_not_of(" \t\r\n")); };
        auto const name = [&] { return take(xml, xml.find_first_of(" \t\r\n=/<>\"'")); };
        auto const quoted = [&]() -> std::optional<View> {
            skipSpace();
            auto const quote = take(xml, 1);
            if (quote != "\"" && quote != "'") return {};
            auto const value = take(xml, xml.find(quote.front()));
            return consume(xml, quote) ? std::optional(decode(value)) : std::nullopt;
        };

        // A parent cannot move while its tag is open. Only its children grow.
        std::array<Element*, maxDepth> open;
        int level = 0;
        while (!xml.empty()) {
            auto* parent = level > 0 && level <= maxDepth ? open[level - 1] : nullptr;
            auto const raw = consume(xml, "<![CDATA[");
            if (raw || !xml.starts_with('<')) {
                auto const part = take(xml, raw ? xml.find("]]>") : xml.find('<'));
                if (raw && !consume(xml, "]]>")) return;
                if (parent) {
                    auto& children = parent->children;
                    auto& child = children.empty() || !children.back().isText() ? children.emplace_back() : children.back();
                    child.text += raw ? part : decode(part);
                }
            } else if (consume(xml, "<!--")) {
                skipPast("-->");
            } else if (consume(xml, "<?")) {
                skipPast("?>");
            } else if (consume(xml, "<!ENTITY")) {
                skipSpace();
                auto const key = name();
                if (auto const value = quoted())
                    entities.try_emplace(key, *value);
                skipPast(">");
            } else if (consume(xml, "<!")) {
                // Leave the internal subset of a doctype for the following iterations.
                take(xml, xml.find_first_of("[>"));
                take(xml, 1);
            } else if (consume(xml, "</")) {
                if (!skipPast(">") || --level <= 0) return;
            } else {
                xml.remove_prefix(1);
                auto const tag = name();
                Element element { tag.substr(tag.rfind(':') + 1) };
                if (element.tag.empty()) return;
                for (skipSpace(); !xml.empty() && xml.front() != '/' && xml.front() != '>'; skipSpace()) {
                    auto const key = name();
                    skipSpace();
                    auto const value = !key.empty() && consume(xml, "=") ? quoted() : std::nullopt;
                    if (!value) return;
                    if (element.attributes.empty())
                        element.attributes.reserve(6);
                    element.attributes.emplace_back(key, *value);
                }
                auto const empty = consume(xml, "/");
                if (!consume(xml, ">")) return;
                if (level < maxDepth) {
                    open[level] = parent ? &parent->children.emplace_back() : &root;
                    *open[level] = std::move(element);
                }
                if (!empty)
                    ++level;
                else if (level == 0)
                    return;
            }
        }
    }

    struct InheritedStyle {
        View colour = "black", fill = "black", fillOpacity = "1", fillRule, stroke = "none", strokeOpacity = "1", strokeWidth = "1", strokeCap, strokeJoin, strokeMiterLimit = "4", strokeDashes, strokeDashOffset;
        View clipRule, colourInterpolation, imageRendering, markerStart, markerMid, markerEnd, paintOrder, visibility;
        View fontFamily, fontSize = "16", fontStyle, fontWeight, letterSpacing, wordSpacing, textAnchor, textDecoration, baseline, space;
        Properties variables; // the last one with a name counts
    };

    struct Style : InheritedStyle {
        Style() = default;
        explicit Style(InheritedStyle const& parent) : InheritedStyle(parent) { }

        View blendMode, clipPath, display, filter, floodColour = "black", floodOpacity = "1", isolation, lightingColour = "white", mask, maskType, opacity = "1", overflow;
        View stopColour = "black", stopOpacity = "1", font, transform, transformBox, transformOrigin, vectorEffect, baselineShift, marker;
        View x, y, width = "auto", height = "auto", cx, cy, r, rx = "auto", ry = "auto", d; // only for elements that can get these from CSS
        View animation, animationName, animationDuration, animationDelay, animationTiming, animationCount, animationDirection, animationFill;

        bool isHidden() const { return visibility == "hidden" || visibility == "collapse"; }
        bool clipsOverflow() const { return overflow != "visible" && overflow != "auto"; }
        bool hasFilter() const { return !filter.empty() && filter != "none"; }
        float getFontSize() const { return getNumber(fontSize); }
    };

    using Property = View Style::*;

    static Property findProperty(View const name)
    {
        static std::unordered_map<View, Property> const properties {
            { "color", &Style::colour }, { "fill", &Style::fill }, { "fill-opacity", &Style::fillOpacity }, { "fill-rule", &Style::fillRule }, { "stroke", &Style::stroke }, { "stroke-opacity", &Style::strokeOpacity },
            { "stroke-width", &Style::strokeWidth }, { "stroke-linecap", &Style::strokeCap }, { "stroke-linejoin", &Style::strokeJoin }, { "stroke-miterlimit", &Style::strokeMiterLimit }, { "stroke-dasharray", &Style::strokeDashes },
            { "stroke-dashoffset", &Style::strokeDashOffset }, { "clip-rule", &Style::clipRule }, { "color-interpolation-filters", &Style::colourInterpolation }, { "image-rendering", &Style::imageRendering },
            { "marker-start", &Style::markerStart }, { "marker-mid", &Style::markerMid }, { "marker-end", &Style::markerEnd }, { "marker", &Style::marker }, { "paint-order", &Style::paintOrder }, { "visibility", &Style::visibility },
            { "font", &Style::font }, { "font-family", &Style::fontFamily }, { "font-size", &Style::fontSize }, { "font-style", &Style::fontStyle }, { "font-weight", &Style::fontWeight }, { "letter-spacing", &Style::letterSpacing },
            { "word-spacing", &Style::wordSpacing }, { "text-anchor", &Style::textAnchor }, { "dominant-baseline", &Style::baseline }, { "alignment-baseline", &Style::baseline }, { "xml:space", &Style::space },
            { "mix-blend-mode", &Style::blendMode }, { "clip-path", &Style::clipPath }, { "display", &Style::display }, { "filter", &Style::filter }, { "flood-color", &Style::floodColour }, { "flood-opacity", &Style::floodOpacity },
            { "isolation", &Style::isolation }, { "lighting-color", &Style::lightingColour }, { "mask", &Style::mask }, { "mask-type", &Style::maskType }, { "opacity", &Style::opacity }, { "overflow", &Style::overflow },
            { "stop-color", &Style::stopColour }, { "stop-opacity", &Style::stopOpacity }, { "text-decoration", &Style::textDecoration }, { "transform", &Style::transform }, { "vector-effect", &Style::vectorEffect },
            { "baseline-shift", &Style::baselineShift }, { "transform-box", &Style::transformBox }, { "transform-origin", &Style::transformOrigin },
            { "x", &Style::x }, { "y", &Style::y }, { "width", &Style::width }, { "height", &Style::height }, { "cx", &Style::cx }, { "cy", &Style::cy }, { "r", &Style::r }, { "rx", &Style::rx }, { "ry", &Style::ry }, { "d", &Style::d }, { "animation", &Style::animation }, { "animation-name", &Style::animationName },
            { "animation-duration", &Style::animationDuration }, { "animation-delay", &Style::animationDelay }, { "animation-timing-function", &Style::animationTiming }, { "animation-iteration-count", &Style::animationCount },
            { "animation-direction", &Style::animationDirection }, { "animation-fill-mode", &Style::animationFill }
        };
        auto const property = properties.find(name);
        return property == properties.end() ? nullptr : property->second;
    }

    // Part of a CSS selector, that is about one element
    struct Selector {
        std::vector<std::function<bool(Element const&)>> conditions;
        char relation = ' '; // the next part is about something inside of this element, or with '>' a child, '+' the next element and '~' any element after it
    };

    struct Rule {
        std::vector<Selector> selectors; // the last one is about the element itself
        int priority = 0;
        Properties properties;
    };

    struct Keyframe {
        float position;
        View value, easing;
    };

    struct EmbeddedFont {
        View family {};
        bool isBold = false, isItalic = false;
        size_t hash = 0;
        std::decay_t<decltype(std::declval<VZFont const&>().getTypefacePtr())> typeface {};
    };

    // Finds everything that other elements can refer to
    void addToIndex(Element& e)
    {
        if (auto const link = std::ranges::find(e.attributes, "xlink:href", &Element::Attribute::first); link != e.attributes.end()) {
            if (e.has("href"))
                e.attributes.erase(link);
            else
                link->first = "href";
        }
        if (auto const id = e.get("id"); !id.empty())
            ids.try_emplace(id, &e);
        if (e.tag == "style" && matchesMedia(e.get("media"))) {
            std::string css;
            for (auto const& child : e.children)
                css += child.text;
            addRules(keep(std::move(css)));
        }
        if (options.time && (e.tag == "set" || e.tag.starts_with("animate")))
            animations.push_back(&e);

        // Only take addresses once the child vectors have finished growing.
        for (auto& child : e.children) {
            child.parent = &e;
            if (!child.isText())
                addToIndex(child);
        }
    }

    static bool isOneOf(View const text, std::initializer_list<View> const words) { return std::ranges::find(words, text) != words.end(); }

    // Stop before the first separator outside quotes and nested brackets.
    static View takeUntil(View& text, View const separators)
    {
        int nesting = 0;
        char quote = 0;
        for (size_t i = 0; i < text.size(); i++) {
            auto const c = text[i];
            if (c == '\\')
                i++;
            else if (quote)
                quote = c == quote ? 0 : quote;
            else if (c == '"' || c == '\'')
                quote = c;
            else if (nesting == 0 && separators.find(c) != separators.npos)
                return take(text, i);
            else if (c == '(' || c == '[' || c == '{')
                nesting++;
            else if (nesting && (c == ')' || c == ']' || c == '}'))
                nesting--;
        }
        return take(text, text.size());
    }

    static std::vector<View> split(View text, View const separators)
    {
        std::vector<View> result;
        for (; !text.empty(); take(text, 1))
            if (auto const part = trim(takeUntil(text, separators)); !part.empty())
                result.push_back(part);
        return result;
    }

    static Properties getDeclarations(View text)
    {
        Properties result;
        for (; !text.empty(); take(text, 1)) {
            auto declaration = takeUntil(text, ";");
            auto const key = take(declaration, declaration.find(':'));
            if (!declaration.empty())
                result.emplace_back(trim(key), trim(declaration.substr(1)));
        }
        return result;
    }

    static void forEachBlock(View css, auto const& function)
    {
        for (; !css.empty(); take(css, 1)) {
            auto const header = takeUntil(css, ";{");
            if (consume(css, "{"))
                function(trim(header), takeUntil(css, "}"));
        }
    }

    void addRules(View css)
    {
        if (depth >= maxDepth) return;
        ScopedValue const scopedDepth(depth, depth + 1);

        if (contains(css, "/*")) {
            std::string cleaned;
            while (!css.empty()) {
                cleaned.append(take(css, css.find("/*")));
                take(css, css.find("*/"));
                take(css, 2);
            }
            css = keep(std::move(cleaned));
        }

        forEachBlock(css, [&](View const header, View const body) {
            auto rest = header;
            auto const name = take(rest, rest.find_first_of(" \t\r\n("));
            rest = trim(rest);
            if (!header.starts_with('@')) {
                auto const properties = getDeclarations(body);
                for (auto const selector : split(header, ","))
                    if (auto rule = getRule(selector)) {
                        rule->properties = properties;
                        rules.push_back(std::move(*rule));
                    }
            } else if (name == "@layer" || (name == "@media" && matchesMedia(rest)) || (name == "@supports" && !rest.starts_with("not"))) {
                addRules(body);
            } else if (name == "@font-face") {
                addFont(getDeclarations(body));
            } else if (name.ends_with("keyframes")) {
                auto& frames = keyframes[unquote(rest)];
                frames.clear();
                forEachBlock(body, [&](View const positions, View const contents) {
                    auto const declarations = getDeclarations(contents);
                    View easing;
                    for (auto const& [property, value] : declarations)
                        if (property == "animation-timing-function")
                            easing = value;
                    for (auto const position : split(positions, ",")) {
                        auto const time = position == "to" ? 1.0f : getNumber(position);
                        for (auto const& [property, value] : declarations)
                            frames[property].push_back({ time, value, easing });
                    }
                });
                for (auto& [property, track] : frames)
                    std::ranges::stable_sort(track, {}, &Keyframe::position);
            }
        });
    }

    // Everything is on a light screen
    bool matchesMedia(View const query) const
    {
        auto const queries = split(query, ",");
        return queries.empty() || std::ranges::any_of(queries, [&](View const part) {
            auto const conditions = split(part, " \t\r\n");
            auto const isTrue = std::ranges::all_of(conditions, [&](View condition) {
                while (consume(condition, "(")) { }
                while (condition.ends_with(')'))
                    condition.remove_suffix(1);
                auto const parts = split(condition, ":");
                auto const name = parts.empty() ? View() : parts[0], value = parts.size() < 2 ? View() : parts[1];
                auto const length = getLength(value, 16.0f, 0.0f);
                return isOneOf(name, { "all", "screen", "only", "not", "and" }) || (name == "min-width" && viewport.x >= length) || (name == "max-width" && viewport.x <= length)
                    || (name == "min-height" && viewport.y >= length) || (name == "max-height" && viewport.y <= length) || (name == "orientation" && value == (viewport.x > viewport.y ? "landscape" : "portrait"))
                    || (name == "prefers-color-scheme" && value == "light");
            });
            return isTrue != (conditions.front() == "not");
        });
    }

    static bool hasWord(View const text, View const word)
    {
        for (auto i = text.find(word); i != text.npos && !word.empty(); i = text.find(word, i + 1)) {
            auto const end = i + word.size();
            if ((i == 0 || isSpace(text[i - 1])) && (end == text.size() || isSpace(text[end])))
                return true;
        }
        return false;
    }

    // A child's address gives its position, but CSS doesn't count text nodes.
    static std::span<Element const> siblings(Element const& e, bool const after)
    {
        if (!e.parent) return {};
        std::span<Element const> const all(e.parent->children);
        auto const index = static_cast<size_t>(&e - all.data());
        return after ? all.subspan(index + 1) : all.first(index);
    }

    static int getPosition(Element const& e, bool const fromEnd, bool const sameTag)
    {
        return 1 + static_cast<int>(std::ranges::count_if(siblings(e, fromEnd), [&](Element const& child) { return sameTag ? child.tag == e.tag : !child.isText(); }));
    }

    // Returns nothing if it can't match, for example because it's about the mouse
    std::optional<Rule> getRule(View rest, int const nesting = 0) const
    {
        if (nesting > 10) return std::nullopt;

        Rule rule;
        rule.selectors.emplace_back();
        auto const add = [&](int const priority, auto condition) {
            rule.selectors.back().conditions.emplace_back(std::move(condition));
            rule.priority += priority;
        };

        auto const readName = [&] {
            std::string name;
            while (!rest.empty()) {
                auto const c = rest.front();
                if (c == '\\' && rest.size() > 1)
                    rest.remove_prefix(1);
                else if (static_cast<uint8_t>(c) < 0x80 && !isLetter(c) && !(c >= '0' && c <= '9') && c != '-' && c != '_')
                    break;
                name += take(rest, 1);
            }
            return name;
        };
        auto const readArgument = [&](View const close) {
            auto const value = takeUntil(rest, close);
            consume(rest, close);
            return trim(value);
        };

        while (!rest.empty()) {
            if (auto const relations = take(rest, rest.find_first_not_of(" \t\r\n>+~")); !relations.empty()) {
                if (rule.selectors.back().conditions.empty()) return std::nullopt;
                for (auto const c : relations)
                    if (c == '>' || c == '+' || c == '~')
                        rule.selectors.back().relation = c;
                rule.selectors.emplace_back();
            } else if (consume(rest, "*")) {
                add(0, [](Element const&) { return true; });
            } else if (consume(rest, "#")) {
                add(10000, [id = readName()](Element const& e) { return e.get("id") == id; });
            } else if (consume(rest, ".")) {
                add(100, [name = readName()](Element const& e) { return hasWord(e.get("class"), name); });
            } else if (consume(rest, "[")) {
                auto contents = readArgument("]");
                auto const name = take(contents, contents.find_first_of(" ~|^$*="));
                contents = trim(contents);
                auto const type = contents.empty() ? '\0' : contents.front();
                add(100, [name, type, value = unquote(trim(after(contents, '=')))](Element const& e) {
                    auto const* attribute = e.find(name);
                    if (type == 0 || !attribute) return attribute != nullptr;
                    auto const actual = *attribute;
                    return type == '=' ? actual == value : type == '~' ? hasWord(actual, value) : type == '|' ? actual == value || (actual.starts_with(value) && actual.substr(value.size()).starts_with('-'))
                        : !value.empty() && (type == '^' ? actual.starts_with(value) : type == '$' ? actual.ends_with(value) : contains(actual, value));
                });
            } else if (consume(rest, ":")) {
                auto const name = readName();
                auto const argument = consume(rest, "(") ? readArgument(")") : View();
                auto const isLast = contains(name, "last"), sameTag = name.ends_with("of-type");
                if (name == "not" || name == "is" || name == "where") {
                    std::vector<Rule> others;
                    for (auto const other : split(argument, ","))
                        if (auto otherRule = getRule(other, nesting + 1))
                            others.push_back(std::move(*otherRule));
                    auto const priority = name == "where" || others.empty() ? 0 : std::ranges::max_element(others, {}, &Rule::priority)->priority;
                    add(priority, [this, others = std::move(others), isNot = name == "not"](Element const& e) { return isNot != std::ranges::any_of(others, [&](Rule const& other) { return matches(e, other.selectors); }); });
                } else if (name.starts_with("nth-")) {
                    // Every step'th one, after the first few
                    std::string formula(argument == "odd" ? "2n+1" : argument == "even" ? "2n" : argument);
                    std::erase(formula, ' ');
                    auto last = View(formula);
                    auto const start = contains(formula, 'n') ? take(last, formula.find('n')) : View();
                    auto const step = !consume(last, "n") ? 0 : start.find_first_of("0123456789") != start.npos ? getInteger(start) : start == "-" ? -1 : 1;
                    add(100, [step, first = getInteger(last), isLast, sameTag](Element const& e) {
                        auto const distance = static_cast<int64_t>(getPosition(e, isLast, sameTag)) - first;
                        return step == 0 ? distance == 0 : distance % step == 0 && distance / step >= 0;
                    });
                } else if (name.starts_with("first-") || name.starts_with("last-") || name.starts_with("only-")) {
                    add(100, [isLast, sameTag, isOnly = name.starts_with("only-")](Element const& e) { return getPosition(e, isLast, sameTag) == 1 && (!isOnly || getPosition(e, true, sameTag) == 1); });
                } else if (name == "root") {
                    add(100, [this](Element const& e) { return &e == &root; });
                } else if (name == "empty") {
                    add(100, [](Element const& e) { return e.children.empty(); });
                } else if (name == "link" || name == "any-link") {
                    add(100, [](Element const& e) { return e.has("href"); });
                } else {
                    return std::nullopt;
                }
            } else {
                auto tag = readName();
                if (tag.empty()) return std::nullopt;
                add(1, [tag = std::move(tag)](Element const& e) { return e.tag == tag; });
            }
        }
        if (rule.selectors.back().conditions.empty()) return std::nullopt;
        return rule;
    }

    bool matches(Element const& e, std::span<Selector const> const selectors) const
    {
        if (!std::ranges::all_of(selectors.back().conditions, [&](auto const& condition) { return condition(e); }))
            return false;

        auto const others = selectors.first(selectors.size() - 1);
        if (others.empty()) return true;

        auto const relation = others.back().relation;
        if (relation == '+' || relation == '~') {
            auto elements = std::views::reverse(siblings(e, false)) | std::views::filter(std::not_fn(&Element::isText));
            for (auto const& sibling : elements) {
                if (matches(sibling, others)) return true;
                if (relation == '+') break;
            }
        } else {
            for (auto const* parent = e.parent; parent; parent = parent->parent) {
                if (matches(*parent, others)) return true;
                if (relation == '>') break;
            }
        }
        return false;
    }

    // Also chooses the colours for a light screen
    View getWithVariables(View const value, Properties const& variables)
    {
        if (!contains(value, "var(") && !contains(value, "light-dark("))
            return value;
        std::string text(value);
        for (int i = 0; i < 20; i++) {
            auto const variable = text.rfind("var(");
            auto const start = variable != text.npos ? variable : text.rfind("light-dark(");
            if (start == text.npos) break;

            auto rest = View(text).substr(text.find('(', start) + 1);
            auto contents = takeUntil(rest, ")");
            auto const end = text.size() - rest.size();
            auto result = trim(takeUntil(contents, ","));
            take(contents, 1);
            if (variable != text.npos) {
                auto const values = std::views::reverse(variables);
                auto const it = std::ranges::find(values, result, &Properties::value_type::first);
                result = it == values.end() ? contents : it->second;
            }
            text.replace(start, end + 1 - start, std::string(trim(result)));
        }
        return keep(std::move(text));
    }

    Style getStyle(Element const& e, Style const& parent)
    {
        Style style { static_cast<InheritedStyle const&>(parent) };

        auto const set = [&](View const name, View const value) {
            auto const property = findProperty(name);
            if (!property) return;
            if (value == "inherit") {
                style.*property = parent.*property;
                return;
            }

            style.*property = getWithVariables(value, style.variables);
            if (property == &Style::marker)
                style.markerStart = style.markerMid = style.markerEnd = style.marker;
            else if (property == &Style::animation)
                style.animationName = style.animationDuration = style.animationDelay = style.animationTiming = style.animationCount = style.animationDirection = style.animationFill = {};
            else if (property == &Style::font)
                setFont(style, style.font);
        };

        // Variables are in scope even when declared after their use.
        std::vector<Properties const*> declarations;
        auto const collect = [&](Properties const& properties) {
            declarations.push_back(&properties);
            for (auto const& [name, value] : properties)
                if (name.starts_with("--"))
                    style.variables.emplace_back(name, value);
        };
        for (auto const& rule : rules)
            if (matches(e, rule.selectors))
                collect(rule.properties);
        auto const local = getDeclarations(e.get("style"));
        if (!local.empty())
            collect(local);

        for (auto const& [name, value] : e.attributes)
            set(name, trim(value));
        Properties important;
        for (auto const* block : declarations)
            for (auto const& [name, value] : *block)
                if (value.ends_with("!important"))
                    important.emplace_back(name, trim(value.substr(0, value.size() - 10)));
                else
                    set(name, value);

        if (options.time && !keyframes.empty() && (!style.animation.empty() || !style.animationName.empty()))
            for (auto const& [name, value] : getAnimatedProperties(style))
                set(name, value);
        for (auto const& [name, value] : important)
            set(name, value);

        if (style.colour == "currentColor")
            style.colour = parent.colour;
        if (style.fontSize != parent.fontSize)
            style.fontSize = keep(toText(getFontSize(style.fontSize, parent.getFontSize())));
        return style;
    }

    // For elements that others refer to, they inherit from where they are in the document
    Style getStyle(Element const& e)
    {
        static Style const defaults;
        return e.parent ? getStyle(e, getStyle(*e.parent)) : getStyle(e, defaults);
    }

    static void setFont(Style& style, View font)
    {
        for (font = trim(font); !font.empty(); font = trim(font)) {
            auto const part = takeUntil(font, " \t\r\n");
            if (part.find_first_of("0123456789") != part.npos && (part.size() != 3 || part.find_first_not_of("0123456789") != part.npos)) {
                style.fontSize = part.substr(0, part.find('/'));
                style.fontFamily = trim(font);
                return;
            }
            if (part == "italic" || part == "oblique")
                style.fontStyle = part;
            else if (part != "normal")
                style.fontWeight = part;
        }
    }

    static float getFontSize(View const text, float const parentSize)
    {
        static std::unordered_map<View, float> const names { { "xx-small", 9.0f }, { "x-small", 10.0f }, { "small", 13.0f }, { "medium", 16.0f }, { "large", 18.0f }, { "x-large", 24.0f }, { "xx-large", 32.0f } };
        if (auto const name = names.find(text); name != names.end())
            return name->second;
        return text == "larger" ? parentSize * 1.2f : text == "smaller" ? parentSize / 1.2f : getLength(text, parentSize, parentSize);
    }

    static double getSeconds(View const text)
    {
        auto seconds = 0.0;
        for (auto rest = text; !rest.empty(); take(rest, 1)) {
            auto part = trim(take(rest, rest.find(':')));
            seconds = seconds * 60.0 + readDouble(part).value_or(0.0);
        }
        seconds *= contains(text, "ms") ? 0.001 : contains(text, "min") ? 60.0 : contains(text, 'h') ? 3600.0 : 1.0;
        return std::isfinite(seconds) ? std::clamp(seconds, -1.0e9, 1.0e9) : 0.0;
    }

    // Combine matching numeric tokens. Only zero can omit its unit.
    static std::optional<std::string> combine(View a, View b, auto const& function)
    {
        std::string result;
        while (true) {
            auto const readUnit = [](View& text) {
                auto const end = std::ranges::find_if_not(text, [](char const c) { return isLetter(c) || c == '%'; });
                return take(text, static_cast<size_t>(end - text.begin()));
            };
            auto const first = readNumber(a), second = readNumber(b);
            if (first && second) {
                auto const unit = readUnit(a), otherUnit = readUnit(b);
                if (unit != otherUnit && !(unit.empty() && *first == 0.0f) && !(otherUnit.empty() && *second == 0.0f))
                    return std::nullopt;
                result += ' ';
                result += toText(function(*first, *second));
                result += unit.empty() ? otherUnit : unit;
            } else if (first || second || a.substr(0, 1) != b.substr(0, 1)) {
                return std::nullopt;
            } else if (a.empty()) {
                return std::string(trim(result));
            } else {
                result += take(a, 1);
                take(b, 1);
            }
        }
    }

    static std::string getNeutral(View const value) { return combine(value, value, [isScale = contains(value, "scale")](float, float) { return isScale ? 1.0f : 0.0f; }).value_or(std::string(value)); }

    static std::string getMixed(View const name, View a, View b, float const amount)
    {
        auto const mix = [amount](float x, float y) { return x + (y - x) * amount; };
        auto const solid = [](View const paint) { return paint != "none" && !contains(paint, "url("); };
        if ((contains(name, "color") || name == "fill" || name == "stroke") && solid(a) && solid(b)) {
            auto const first = getColour(a, "black"), second = getColour(b, "black");
            auto const channel = [&](auto get) { return toText(mix((first.*get)(), (second.*get)()), 5) + " "; };
            return "rgb(" + channel(&VZColour::getRed) + channel(&VZColour::getGreen) + channel(&VZColour::getBlue) + channel(&VZColour::getFloatAlpha) + ")";
        }

        if (name == "d") {
            a = getPathData(a);
            b = getPathData(b);
        }
        auto const isEmpty = [](View const value) { return value.empty() || value == "none"; };
        std::string neutral;
        if (isEmpty(a) != isEmpty(b)) {
            neutral = getNeutral(isEmpty(a) ? b : a);
            (isEmpty(a) ? a : b) = neutral;
        }
        if (auto const result = combine(a, b, mix)) return *result;
        if (name != "transform") return std::string(amount < 0.5f ? a : b);

        auto const first = getTransform(a), second = getTransform(b);
        std::string result = "matrix(";
        for (auto const element : { &Transform::mat00, &Transform::mat10, &Transform::mat01, &Transform::mat11, &Transform::mat02, &Transform::mat12 })
            result += toText(mix(first.*element, second.*element), 6) + " ";
        return result + ")";
    }

    // How far an animation is, for a CSS timing function
    static float getEased(View const timing, float const x)
    {
        if (timing.starts_with("step")) {
            auto const steps = std::max(1.0f, std::floor(getNumber(after(timing, '('))));
            return std::min(1.0f, (std::floor(x * steps) + (contains(timing, "start") ? 1.0f : 0.0f)) / steps);
        }

        std::vector<float> points = timing == "ease-in" ? std::vector { 0.42f, 0.0f, 1.0f, 1.0f } : timing == "ease-out" ? std::vector { 0.0f, 0.0f, 0.58f, 1.0f } : timing == "ease-in-out" ? std::vector { 0.42f, 0.0f, 0.58f, 1.0f }
            : timing.starts_with("cubic-bezier") ? getNumbers(after(timing, '(')) : timing.starts_with("linear") ? std::vector<float>() : std::vector { 0.25f, 0.1f, 0.25f, 1.0f };
        if (points.size() != 4) return x;

        auto const getCoordinate = [](float const t, float const first, float const second) { return 3.0f * (1.0f - t) * (1.0f - t) * t * first + 3.0f * (1.0f - t) * t * t * second + t * t * t; };
        auto low = 0.0f, high = 1.0f;
        for (int i = 0; i < 20; i++) {
            auto const middle = (low + high) * 0.5f;
            (getCoordinate(middle, points[0], points[2]) < x ? low : high) = middle;
        }
        return getCoordinate(low, points[1], points[3]);
    }

    Properties getAnimatedProperties(Style const& style)
    {
        Properties result;
        auto const list = split(style.animation, ",");
        std::array const overrides { split(style.animationName, ","), split(style.animationDuration, ","), split(style.animationDelay, ","), split(style.animationTiming, ","),
            split(style.animationCount, ","), split(style.animationDirection, ","), split(style.animationFill, ",") };
        for (size_t i = 0; i < std::max(list.size(), overrides.front().size()); i++) {
            View name, duration, delay, timing = "ease", count = "1", direction, fill;
            for (auto const part : i < list.size() ? split(list[i], " \t\r\n") : std::vector<View>()) {
                auto const isNumber = startsWithNumber(part) && part.find_first_of("0123456789") != part.npos;
                if (isNumber && part.ends_with('s'))
                    (duration.empty() ? duration : delay) = part;
                else if (isNumber || part == "infinite")
                    count = part;
                else if (isOneOf(part, { "normal", "reverse", "alternate", "alternate-reverse" }))
                    direction = part;
                else if (isOneOf(part, { "none", "forwards", "backwards", "both" }))
                    fill = part;
                else if (part.starts_with("ease") || part.starts_with("linear") || part.starts_with("step") || part.starts_with("cubic-bezier"))
                    timing = part;
                else if (!isOneOf(part, { "running", "paused" }))
                    name = part;
            }
            std::array const fields { &name, &duration, &delay, &timing, &count, &direction, &fill };
            for (size_t j = 0; j < fields.size(); ++j)
                if (auto const& values = overrides[j]; !values.empty())
                    *fields[j] = values[i % values.size()];

            auto const frames = keyframes.find(unquote(name));
            auto const length = getSeconds(duration), elapsed = *options.time - getSeconds(delay);
            auto const repetitions = count == "infinite" ? std::numeric_limits<double>::infinity() : std::max(0.0, readDouble(count).value_or(0.0));
            auto const isFinished = length <= 0.0 || elapsed >= length * repetitions;
            if (frames == keyframes.end() || (elapsed < 0.0 && !isOneOf(fill, { "backwards", "both" })) || (elapsed >= 0.0 && isFinished && !isOneOf(fill, { "forwards", "both" })))
                continue;

            auto const position = elapsed < 0.0 ? 0.0 : isFinished ? (repetitions < 1.0e9 ? repetitions : 1.0) : elapsed / length;
            auto const repetition = isFinished && elapsed >= 0.0 ? std::max(0.0, std::ceil(position) - 1.0) : std::floor(position);
            auto const isReversed = direction.starts_with("alternate") ? (std::fmod(repetition, 2.0) != 0.0) != direction.ends_with("reverse") : direction == "reverse";
            auto const progress = static_cast<float>(isReversed ? 1.0 - (position - repetition) : position - repetition);

            // Omitted endpoints use the underlying value of the property.
            for (auto const& [property, track] : frames->second) {
                auto const member = findProperty(property);
                if (!member) continue;
                auto const current = style.*member;
                auto const next = std::ranges::upper_bound(track, progress, {}, &Keyframe::position);
                auto const* from = next == track.begin() ? nullptr : &*std::prev(next);
                auto const start = from ? from->position : 0.0f, end = next != track.end() ? next->position : 1.0f;
                auto const easing = from && !from->easing.empty() ? from->easing : timing;
                auto const amount = end > start ? getEased(easing, (progress - start) / (end - start)) : 0.0f;
                auto const value = from ? from->value : current;
                auto const target = next != track.end() ? next->value : start >= 1.0f ? value : current;
                result.emplace_back(property, keep(getMixed(property, value, target, amount)));
            }
        }
        return result;
    }

    // Changes the attributes that have an animation element
    void applyAnimations(double const time)
    {
        struct Animation {
            Element const* e;
            double duration, length; // of one repetition, and of all of them
            std::optional<double> start; // the last time that it did
        };
        std::vector<Animation> all;
        std::priority_queue<std::pair<double, size_t>, std::vector<std::pair<double, size_t>>, std::greater<>> starts;
        std::unordered_map<std::string, std::vector<std::pair<size_t, double>>> followers; // the ones that start a while after the begin or end of another
        for (auto* e : animations) {
            auto const infinity = std::numeric_limits<double>::infinity();
            auto const has = [&](View const name) { return e->has(name) && e->get(name) != "indefinite"; };
            auto const duration = has("dur") ? getSeconds(e->get("dur")) : infinity;
            auto count = e->get("repeatCount");
            auto const repeated = e->has("repeatCount") ? has("repeatCount") ? duration * readDouble(count).value_or(0.0) : infinity : e->has("repeatDur") ? infinity : duration;
            all.push_back({ e, duration, has("repeatDur") ? std::min(repeated, getSeconds(e->get("repeatDur"))) : repeated, {} });

            for (auto const part : split(e->get("begin", "0"), ";")) {
                std::string text(part);
                std::erase(text, ' ');
                auto const event = std::min(text.rfind(".begin"), text.rfind(".end"));
                if (event != text.npos && event > 0) {
                    auto offset = View(text);
                    auto const name = take(offset, text.find_first_of("+-", event));
                    followers[std::string(name)].emplace_back(all.size() - 1, getSeconds(offset));
                } else if (startsWithNumber(text)) {
                    starts.emplace(getSeconds(text), all.size() - 1);
                }
            }
        }

        // They can start each other again and again
        for (int i = 0; i < 100000 && !starts.empty() && starts.top().first <= time; i++) {
            auto const [start, index] = starts.top();
            starts.pop();
            all[index].start = start;
            std::string const id(all[index].e->get("id"));
            for (auto const& [event, eventTime] : { std::pair(id + ".begin", start), std::pair(id + ".end", start + all[index].length) })
                if (auto const found = followers.find(event); !id.empty() && eventTime < 1.0e9 && found != followers.end())
                    for (auto const& [follower, offset] : found->second)
                        if (++i < 100000)
                            starts.emplace(eventTime + offset, follower);
        }

        std::erase_if(all, [](Animation const& animation) { return !animation.start; });
        std::ranges::stable_sort(all, {}, [](Animation const& animation) { return *animation.start; });
        for (auto const& [e, duration, length, start] : all) {
            auto const elapsed = std::min(time - *start, length);
            if (elapsed >= length && e->get("fill") != "freeze") continue;
            auto const position = duration > 0.0 && std::isfinite(duration) ? elapsed / duration : 0.0;
            auto const progress = static_cast<float>(elapsed >= length && position > 0.0 ? position - std::ceil(position) + 1.0 : position - std::floor(position));

            auto const target = e->get("href").empty() ? ids.end() : ids.find(e->get("href").substr(1));
            if (auto* element = target != ids.end() ? target->second : e->parent)
                applyAnimation(*e, *element, progress);
        }
    }

    void applyAnimation(Element const& e, Element& target, float const progress)
    {
        auto const mode = e.get("calcMode");
        auto const times = getNumbers(replace(e.get("keyTimes"), ';', ' '));
        auto const splines = split(e.get("keySplines"), ";");
        auto const getValue = [&](View const name, std::vector<View> const& values) {
            auto const count = values.size();
            auto const getTime = [&](size_t const i) { return times.size() == count ? times[i] : static_cast<float>(i) / static_cast<float>(mode == "discrete" ? count : std::max(size_t(1), count - 1)); };
            size_t index = 0;
            while (index + 1 < count && getTime(index + 1) <= progress)
                index++;
            if (index + 1 >= count || mode == "discrete" || e.tag == "set")
                return values[index];

            auto const amount = (progress - getTime(index)) / (getTime(index + 1) - getTime(index));
            return keep(getMixed(name, values[index], values[index + 1], mode == "spline" && index < splines.size() ? getEased(join({ "cubic-bezier(", splines[index] }), amount) : amount));
        };

        auto const from = e.get("from"), to = e.get("to"), by = e.get("by");
        auto values = split(e.get("values"), ";");
        if (e.tag == "animateMotion") {
            VZPath path;
            if (auto const reference = std::ranges::find(e.children, "mpath", &Element::tag); reference != e.children.end()) {
                if (auto const* source = find(reference->get("href"), "path"))
                    addPathData(path, getPathData(getStyle(*source).d));
            } else if (e.has("path"))
                addPathData(path, e.get("path"));
            else if (!values.empty())
                addPathData(path, "M" + replace(e.get("values"), ';', 'L'));
            else
                addPathData(path, join({ "M", from.empty() ? "0 0" : from, "L", to.empty() ? by : to }));

            auto const keyPoints = split(e.get("keyPoints"), ";");
            auto const length = getPathLength(path), distance = length * (keyPoints.empty() ? progress : getNumber(getValue({}, keyPoints)));
            auto const position = getPointOnPath(path, distance);
            auto const direction = getPointOnPath(path, std::min(length, distance + length * 0.001f)) - getPointOnPath(path, std::max(0.0f, distance - length * 0.001f));
            auto const rotate = e.get("rotate");
            auto const angle = rotate.starts_with("auto") ? std::atan2(direction.y, direction.x) * (180.0f / pi) + (rotate == "auto-reverse" ? 180.0f : 0.0f) : getNumber(rotate);
            target.set("transform", keep(join({ "translate(", toText(position.x), " ", toText(position.y), ") rotate(", toText(angle), ") ", target.get("transform") })));
            return;
        }

        auto const isTransform = e.tag == "animateTransform";
        auto const attribute = e.get("attributeName"), name = isTransform ? "transform" : attribute.substr(attribute.rfind(':') + 1);
        auto const property = name == "transform" ? nullptr : findProperty(name);
        auto const current = property ? getStyle(target).*property : target.get(name);
        if (values.empty()) {
            if (!to.empty())
                values = e.tag == "set" ? std::vector { to } : std::vector { !from.empty() || isTransform ? from : current, to };
            else if (!by.empty())
                values = { from.empty() ? keep(getNeutral(by)) : from, from.empty() ? by : keep(combine(from, by, std::plus<float>()).value_or(std::string(by))) };
        }
        if (name.empty() || values.empty()) return;
        auto const type = e.get("type", "translate");
        if (isTransform)
            for (auto& value : values)
                if (value.find_first_of(" ,") == value.npos)
                    value = keep(type == "scale" ? join({ value, " ", value }) : join({ value, type == "rotate" ? " 0 0" : type == "translate" ? " 0" : "" }));

        auto value = getValue(name, values);
        auto const isAdded = e.get("additive") == "sum" || (!by.empty() && from.empty() && to.empty());
        if (isTransform)
            value = keep(join({ isAdded ? current : View(), " ", type, "(", value, ")" }));
        else if (isAdded)
            value = keep(combine(current, value, std::plus<float>()).value_or(std::string(value)));

        // Not every element gets its size from the style
        if (property)
            target.set("style", keep(join({ target.get("style"), ";", name, ":", value })));
        target.set(name, value);
    }

    // Keep coordinates finite through subsequent transforms.
    static float getLimited(double const value) { return std::isfinite(value) ? static_cast<float>(std::clamp(value, -1.0e7, 1.0e7)) : 0.0f; }

    static bool isUsable(Transform const& t)
    {
        return std::abs(t.mat00) < 1.0e6f && std::abs(t.mat01) < 1.0e6f && std::abs(t.mat10) < 1.0e6f && std::abs(t.mat11) < 1.0e6f
            && std::abs(t.mat02) < 1.0e9f && std::abs(t.mat12) < 1.0e9f && std::abs(t.getDeterminant()) > 1.0e-10f;
    }

    static void skipSeparators(View& text)
    {
        while (!text.empty() && (text.front() == ',' || isSpace(text.front())))
            text.remove_prefix(1);
    }

    static std::optional<double> readDouble(View& text)
    {
        auto const get = [&](size_t const i) { return i < text.size() ? text[i] : '\0'; };
        auto const isDigit = [&](size_t const i) { return get(i) >= '0' && get(i) <= '9'; };
        size_t i = get(0) == '-' || get(0) == '+' ? 1 : 0;
        if (!isDigit(i) && !(get(i) == '.' && isDigit(i + 1)))
            return std::nullopt;

        auto const readDigits = [&](double& value) {
            for (; isDigit(i); i++)
                value = value * 10.0 + (get(i) - '0');
        };
        double value = 0.0, exponent = 0.0;
        readDigits(value);
        if (get(i) == '.') {
            auto const fraction = ++i;
            readDigits(value);
            exponent = -static_cast<double>(i - fraction);
        }
        // Leave the 'e' in em and ex for the length parser.
        auto const hasSign = get(i + 1) == '-' || get(i + 1) == '+';
        if ((get(i) == 'e' || get(i) == 'E') && isDigit(i + (hasSign ? 2 : 1))) {
            auto const isNegative = get(i + 1) == '-';
            i += hasSign ? 2 : 1;
            double power = 0.0;
            readDigits(power);
            exponent += isNegative ? -power : power;
        }
        if (text.front() == '-')
            value = -value;
        text.remove_prefix(i);
        return exponent == 0.0 ? value : value * std::pow(10.0, exponent);
    }

    // Advance just past one number. SVG allows adjacent signed numbers.
    static std::optional<float> readNumber(View& text, bool const arcFlag = false)
    {
        skipSeparators(text);
        if (arcFlag) // adjacent arc flags are separate digits
            return text.starts_with('0') || text.starts_with('1') ? std::optional(static_cast<float>(take(text, 1).front() - '0')) : std::nullopt;

        auto const value = readDouble(text);
        return value ? std::optional(getLimited(*value)) : std::nullopt;
    }

    // Also understands units: lengths are in pixels, and angles in degrees. A percentage is relative to the last argument
    static std::optional<float> readLength(View& text, float const fontSize, float const fullLength)
    {
        auto const value = readNumber(text);
        if (!value || text.empty() || (text.front() != '%' && (text.front() < 'a' || text.front() > 'z')))
            return value;

        std::pair<View, float> const units[] {
            { "%", fullLength * 0.01f }, { "px", 1.0f }, { "em", fontSize }, { "rem", 16.0f }, { "ex", fontSize * 0.5f }, { "pt", 96.0f / 72.0f }, { "pc", 16.0f },
            { "mm", 96.0f / 25.4f }, { "cm", 96.0f / 2.54f }, { "in", 96.0f }, { "deg", 1.0f }, { "grad", 0.9f }, { "rad", 180.0f / pi }, { "turn", 360.0f }
        };
        for (auto const& [unit, scale] : units)
            if (consume(text, unit))
                return *value * scale;
        return value;
    }

    static float getLength(View text, float const fontSize, float const fullLength) { return readLength(text, fontSize, fullLength).value_or(0.0f); }

    Point getPoint(Element const& e, Style const& style, View const x, View const y, View const defaultValue = {}) const { return getPoint(style, e.get(x, defaultValue), e.get(y, defaultValue)); }

    Point getPoint(Style const& style, View const x, View const y) const
    {
        auto const fontSize = style.getFontSize();
        return { getLength(x, fontSize, viewport.x), getLength(y, fontSize, viewport.y) };
    }

    float getDiagonal() const { return std::hypot(viewport.x, viewport.y) / std::numbers::sqrt2_v<float>; }

    static float getNumber(View const text) { return getLength(text, 0.0f, 1.0f); }
    static int getInteger(View const text) { return static_cast<int>(getNumber(text)); }
    static float getOpacity(View const text) { return std::clamp(getNumber(text), 0.0f, 1.0f); }
    static float toRadians(float const degrees) { return degrees * (pi / 180.0f); }

    static Point getPair(View text, float const fallback = 0.0f)
    {
        auto const first = readLength(text, 0.0f, 1.0f).value_or(fallback);
        return { first, readLength(text, 0.0f, 1.0f).value_or(first) };
    }

    static std::vector<float> getNumbers(View text, float const fontSize = 0.0f, float const fullLength = 1.0f)
    {
        std::vector<float> result;
        while (auto const number = readLength(text, fontSize, fullLength))
            result.push_back(*number);
        return result;
    }

    static vec4 getOklab(vec4 const& linear)
    {
        auto const l = std::cbrt(0.41222147f * linear.x + 0.53633254f * linear.y + 0.05144599f * linear.z);
        auto const m = std::cbrt(0.21190350f * linear.x + 0.68069955f * linear.y + 0.10739696f * linear.z);
        auto const s = std::cbrt(0.08830246f * linear.x + 0.28171884f * linear.y + 0.62997870f * linear.z);
        return { 0.21045426f * l + 0.79361778f * m - 0.00407205f * s, 1.97799850f * l - 2.42859221f * m + 0.45059371f * s, 0.02590404f * l + 0.78277177f * m - 0.80867577f * s, linear.w };
    }

    static VZColour fromOklab(vec4 const& c)
    {
        auto const cube = [](float const value) { return value * value * value; };
        auto const l = cube(c.x + 0.39633778f * c.y + 0.21580376f * c.z), m = cube(c.x - 0.10556135f * c.y - 0.06385417f * c.z), s = cube(c.x - 0.08948418f * c.y - 1.29148555f * c.z);
        return VZEffectMath::fromLinear({ 4.07674166f * l - 3.30771159f * m + 0.23096993f * s, -1.26843800f * l + 2.60975740f * m - 0.34131940f * s, -0.00419609f * l - 0.70347861f * m + 1.70761470f * s, c.w });
    }

    // From what is inside of color-mix(). Uses Oklab instead of the spaces that aren't here
    static VZColour getColourMix(View const text, View const currentColour, int const depth)
    {
        auto parts = split(text, ",");
        auto space = parts.size() == 3 ? parts.front() : "in oklab";
        if (parts.size() == 3)
            parts.erase(parts.begin());
        if (parts.size() != 2 || depth > 16) return VZColours::black;

        consume(space, "in ");
        space = trim(space);
        auto const isLinear = space.starts_with("srgb-linear") || space.starts_with("xyz"), isRGB = isLinear || space == "srgb";
        auto const isPolar = space.starts_with("oklch") || space.starts_with("lch") || space.starts_with("h");
        std::array<vec4, 2> colours;
        std::array amounts { -1.0f, -1.0f };
        for (size_t i = 0; i < 2; i++) {
            for (auto const word : split(parts[i], " \t\r\n")) {
                if (word.ends_with('%')) {
                    amounts[i] = getOpacity(word);
                    continue;
                }
                auto& c = colours[i] = getLinearColour(getColour(word, currentColour, depth + 1), isLinear || !isRGB);
                if (!isRGB)
                    c = getOklab(c);
                if (isPolar)
                    c = { c.x, std::hypot(c.y, c.z), std::atan2(c.z, c.y), c.w };
            }
        }

        for (size_t i = 0; i < 2; i++)
            if (amounts[i] < 0.0f)
                amounts[i] = amounts[1 - i] < 0.0f ? 0.5f : 1.0f - amounts[1 - i];
        auto const total = amounts[0] + amounts[1];
        auto& [a, b] = colours;
        auto const first = a.w * amounts[0], second = b.w * amounts[1], alpha = first + second;
        if (alpha <= 0.0f) return VZColours::transparentBlack;

        auto result = (a * first + b * second) / alpha;
        result.w = alpha / std::max(1.0f, total);
        if (isPolar) {
            // The shortest way between the two hues, but grey has none
            auto const isGrey = [](vec4 const& c) { return c.y < 0.001f; };
            auto const difference = isGrey(a) || isGrey(b) ? 0.0f : std::remainder(b.z - a.z, pi * 2.0f);
            auto const hue = (isGrey(a) ? b.z : a.z) + difference * amounts[1] / total;
            result = { result.x, result.y * std::cos(hue), result.y * std::sin(hue), result.w };
        }
        return !isRGB ? fromOklab(result) : isLinear ? VZEffectMath::fromLinear(result) : VZEffectMath::toColour(result);
    }

    static int getHexDigit(char const c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

    static VZColour getNamedColour(View const name)
    {
        static std::unordered_map<View, uint32_t> const colours {
            { "aliceblue", 0xf0f8ff }, { "antiquewhite", 0xfaebd7 }, { "aqua", 0x00ffff }, { "aquamarine", 0x7fffd4 }, { "azure", 0xf0ffff }, { "beige", 0xf5f5dc }, { "bisque", 0xffe4c4 }, { "black", 0x000000 },
            { "blanchedalmond", 0xffebcd }, { "blue", 0x0000ff }, { "blueviolet", 0x8a2be2 }, { "brown", 0xa52a2a }, { "burlywood", 0xdeb887 }, { "cadetblue", 0x5f9ea0 }, { "chartreuse", 0x7fff00 }, { "chocolate", 0xd2691e },
            { "coral", 0xff7f50 }, { "cornflowerblue", 0x6495ed }, { "cornsilk", 0xfff8dc }, { "crimson", 0xdc143c }, { "cyan", 0x00ffff }, { "darkblue", 0x00008b }, { "darkcyan", 0x008b8b }, { "darkgoldenrod", 0xb8860b },
            { "darkgray", 0xa9a9a9 }, { "darkgreen", 0x006400 }, { "darkgrey", 0xa9a9a9 }, { "darkkhaki", 0xbdb76b }, { "darkmagenta", 0x8b008b }, { "darkolivegreen", 0x556b2f }, { "darkorange", 0xff8c00 },
            { "darkorchid", 0x9932cc }, { "darkred", 0x8b0000 }, { "darksalmon", 0xe9967a }, { "darkseagreen", 0x8fbc8f }, { "darkslateblue", 0x483d8b }, { "darkslategray", 0x2f4f4f }, { "darkslategrey", 0x2f4f4f },
            { "darkturquoise", 0x00ced1 }, { "darkviolet", 0x9400d3 }, { "deeppink", 0xff1493 }, { "deepskyblue", 0x00bfff }, { "dimgray", 0x696969 }, { "dimgrey", 0x696969 }, { "dodgerblue", 0x1e90ff },
            { "firebrick", 0xb22222 }, { "floralwhite", 0xfffaf0 }, { "forestgreen", 0x228b22 }, { "fuchsia", 0xff00ff }, { "gainsboro", 0xdcdcdc }, { "ghostwhite", 0xf8f8ff }, { "gold", 0xffd700 }, { "goldenrod", 0xdaa520 },
            { "gray", 0x808080 }, { "green", 0x008000 }, { "greenyellow", 0xadff2f }, { "grey", 0x808080 }, { "honeydew", 0xf0fff0 }, { "hotpink", 0xff69b4 }, { "indianred", 0xcd5c5c }, { "indigo", 0x4b0082 },
            { "ivory", 0xfffff0 }, { "khaki", 0xf0e68c }, { "lavender", 0xe6e6fa }, { "lavenderblush", 0xfff0f5 }, { "lawngreen", 0x7cfc00 }, { "lemonchiffon", 0xfffacd }, { "lightblue", 0xadd8e6 }, { "lightcoral", 0xf08080 },
            { "lightcyan", 0xe0ffff }, { "lightgoldenrodyellow", 0xfafad2 }, { "lightgray", 0xd3d3d3 }, { "lightgreen", 0x90ee90 }, { "lightgrey", 0xd3d3d3 }, { "lightpink", 0xffb6c1 }, { "lightsalmon", 0xffa07a },
            { "lightseagreen", 0x20b2aa }, { "lightskyblue", 0x87cefa }, { "lightslategray", 0x778899 }, { "lightslategrey", 0x778899 }, { "lightsteelblue", 0xb0c4de }, { "lightyellow", 0xffffe0 }, { "lime", 0x00ff00 },
            { "limegreen", 0x32cd32 }, { "linen", 0xfaf0e6 }, { "magenta", 0xff00ff }, { "maroon", 0x800000 }, { "mediumaquamarine", 0x66cdaa }, { "mediumblue", 0x0000cd }, { "mediumorchid", 0xba55d3 },
            { "mediumpurple", 0x9370db }, { "mediumseagreen", 0x3cb371 }, { "mediumslateblue", 0x7b68ee }, { "mediumspringgreen", 0x00fa9a }, { "mediumturquoise", 0x48d1cc }, { "mediumvioletred", 0xc71585 },
            { "midnightblue", 0x191970 }, { "mintcream", 0xf5fffa }, { "mistyrose", 0xffe4e1 }, { "moccasin", 0xffe4b5 }, { "navajowhite", 0xffdead }, { "navy", 0x000080 }, { "oldlace", 0xfdf5e6 }, { "olive", 0x808000 },
            { "olivedrab", 0x6b8e23 }, { "orange", 0xffa500 }, { "orangered", 0xff4500 }, { "orchid", 0xda70d6 }, { "palegoldenrod", 0xeee8aa }, { "palegreen", 0x98fb98 }, { "paleturquoise", 0xafeeee },
            { "palevioletred", 0xdb7093 }, { "papayawhip", 0xffefd5 }, { "peachpuff", 0xffdab9 }, { "peru", 0xcd853f }, { "pink", 0xffc0cb }, { "plum", 0xdda0dd }, { "powderblue", 0xb0e0e6 }, { "purple", 0x800080 },
            { "rebeccapurple", 0x663399 }, { "red", 0xff0000 }, { "rosybrown", 0xbc8f8f }, { "royalblue", 0x4169e1 }, { "saddlebrown", 0x8b4513 }, { "salmon", 0xfa8072 }, { "sandybrown", 0xf4a460 }, { "seagreen", 0x2e8b57 },
            { "seashell", 0xfff5ee }, { "sienna", 0xa0522d }, { "silver", 0xc0c0c0 }, { "skyblue", 0x87ceeb }, { "slateblue", 0x6a5acd }, { "slategray", 0x708090 }, { "slategrey", 0x708090 }, { "snow", 0xfffafa },
            { "springgreen", 0x00ff7f }, { "steelblue", 0x4682b4 }, { "tan", 0xd2b48c }, { "teal", 0x008080 }, { "thistle", 0xd8bfd8 }, { "tomato", 0xff6347 }, { "transparent", 0x000000 }, { "turquoise", 0x40e0d0 },
            { "violet", 0xee82ee }, { "wheat", 0xf5deb3 }, { "white", 0xffffff }, { "whitesmoke", 0xf5f5f5 }, { "yellow", 0xffff00 }, { "yellowgreen", 0x9acd32 }
        };
        auto const colour = colours.find(name);
        return VZColour(colour == colours.end() ? 0xff000000 : colour->second | (name == "transparent" ? 0 : 0xff000000));
    }

    static VZColour getColour(View const text, View const currentColour, int const depth = 0)
    {
        auto const name = toLower(text);
        auto rest = View(name);
        if (name == "currentcolor")
            return getColour(currentColour, "black", depth);

        if (consume(rest, "#")) {
            uint32_t value = 0;
            for (auto const c : rest)
                if (auto const digit = getHexDigit(c); digit >= 0)
                    value = rest.size() <= 4 ? (value << 8) | static_cast<uint32_t>(digit * 17) : (value << 4) | static_cast<uint32_t>(digit);
            return VZColour(rest.size() == 4 || rest.size() > 6 ? value >> 8 | value << 24 : value | 0xff000000);
        }

        if (consume(rest, "color-mix("))
            return getColourMix(rest.substr(0, rest.rfind(')')), currentColour, depth);

        auto const space = take(rest, rest.find('('));
        if (!consume(rest, "("))
            return getNamedColour(name);

        auto const parts = split(rest.substr(0, rest.find(')')), " ,/\t\r\n");
        auto const getPart = [&](size_t const i, float const scale, float const full = 1.0f) {
            auto const part = i < parts.size() ? parts[i] : View();
            return part.ends_with('%') ? getLength(part, 0.0f, full) : getNumber(part) * scale;
        };
        auto const alpha = parts.size() > 3 ? getPart(3, 1.0f) : 1.0f;
        if (space.starts_with("hsl")) {
            auto const hue = getPart(0, 1.0f) / 30.0f, saturation = std::clamp(getPart(1, 0.01f), 0.0f, 1.0f), lightness = std::clamp(getPart(2, 0.01f), 0.0f, 1.0f);
            auto const getChannel = [&](float const offset) {
                auto const k = offset + hue - std::floor((offset + hue) / 12.0f) * 12.0f;
                return lightness - saturation * std::min(lightness, 1.0f - lightness) * std::max(-1.0f, std::min({ k - 3.0f, 9.0f - k, 1.0f }));
            };
            return VZEffectMath::toColour({ getChannel(0.0f), getChannel(8.0f), getChannel(4.0f), alpha });
        }
        if (space.starts_with("okl")) {
            auto const lightness = std::clamp(getPart(0, 1.0f), 0.0f, 1.0f), first = getPart(1, 1.0f, 0.4f);
            if (space == "oklab")
                return fromOklab({ lightness, first, getPart(2, 1.0f, 0.4f), alpha });
            auto const chroma = std::max(0.0f, first), hue = toRadians(getPart(2, 1.0f));
            return fromOklab({ lightness, chroma * std::cos(hue), chroma * std::sin(hue), alpha });
        }
        constexpr auto scale = 1.0f / 255.0f;
        return VZEffectMath::toColour({ getPart(0, scale), getPart(1, scale), getPart(2, scale), alpha });
    }

    static Transform getTransform(View text, Point const size = {})
    {
        Transform result;
        while (contains(text, '(')) {
            auto const name = take(text, text.find('('));
            auto const has = [&](View const part) { return contains(name, part); };
            take(text, 1);
            auto const next = [&](float const full = 1.0f, float const fallback = 0.0f) { return readLength(text, 16.0f, full).value_or(fallback); };
            Transform t;
            if (has("matrix")) {
                auto const a = next(), b = next(), c = next(), d = next(), x = next(), y = next();
                t = { a, c, x, b, d, y };
            } else if (has("translate")) {
                auto const x = has("Y") ? 0.0f : next(size.x);
                t = Transform::translation(x, next(size.y));
            } else if (has("scale")) {
                auto const scale = next();
                t = has("Y") ? Transform::scale(1.0f, scale) : Transform::scale(scale, has("X") ? 1.0f : next(1.0f, scale));
            } else if (has("rotate")) {
                auto const angle = toRadians(next()), x = next(), y = next();
                t = Transform::rotation(angle, x, y);
            } else if (has("skew")) {
                auto const slope = std::tan(toRadians(next()));
                t = has("Y") ? Transform(1.0f, 0.0f, 0.0f, slope, 1.0f, 0.0f) : Transform(1.0f, slope, 0.0f, 0.0f, 1.0f, 0.0f);
            }
            result = t.followedBy(result);
        }
        return result;
    }

    // From fractions of an area to that area
    static Transform getFractionTransform(Rect const& area) { return Transform::scale(area.getWidth(), area.getHeight()).translated(area.getPosition()); }

    static std::optional<Rect> getViewBox(Element const& e)
    {
        auto const values = getNumbers(e.get("viewBox"));
        if (values.size() != 4 || values[2] <= 0.0f || values[3] <= 0.0f)
            return std::nullopt;
        return Rect(values[0], values[1], values[2], values[3]);
    }

    // Puts an area in another one, in the way that preserveAspectRatio says
    static Transform getFit(View const aspectRatio, Rect const& source, Rect const& target)
    {
        if (source.isEmpty()) return {};

        auto const width = target.getWidth() / source.getWidth(), height = target.getHeight() / source.getHeight();
        if (contains(aspectRatio, "none"))
            return Transform::translation(-source.getPosition()).scaled(width, height).translated(target.getPosition());

        auto const scale = contains(aspectRatio, "slice") ? std::max(width, height) : std::min(width, height);
        auto const getOffset = [&](View const low, View const high, float const space) { return contains(aspectRatio, low) ? 0.0f : contains(aspectRatio, high) ? space : space * 0.5f; };
        return Transform::translation(-source.getPosition()).scaled(scale).translated(target.getX() + getOffset("xMin", "xMax", target.getWidth() - source.getWidth() * scale),
            target.getY() + getOffset("YMin", "YMax", target.getHeight() - source.getHeight() * scale));
    }

    Element const* find(View const reference, View const tag = {}) const
    {
        auto const id = after(reference, '#');
        auto const it = ids.find(id.substr(0, id.find_first_of("\"')")));
        return it != ids.end() && (tag.empty() || it->second->tag == tag) ? it->second : nullptr;
    }

    static void addArc(VZPath& path, Point const from, Point radius, float const angle, bool const isLarge, bool const isClockwise, Point const to, std::vector<Point>* const arcPoints = nullptr)
    {
        if (std::min({ radius.x, radius.y, from.getDistanceFrom(to) }) < 1.0e-6f) {
            path.lineTo(to);
            return;
        }

        // Relative to the first point, and scaled so that it's a part of a circle with a radius of 1. If it's too small to reach the end, it grows
        auto end = (to - from).transformedBy(Transform::rotation(-angle).scaled(1.0f / radius.x, 1.0f / radius.y));
        auto const size = end.getDistanceFromOrigin() * 0.5f;
        if (size > 1.0f) {
            radius = radius * size;
            end /= size;
        }
        auto const distance = std::sqrt(std::max(0.0f, 1.0f / (size * size) - 1.0f));
        auto const centre = (end + Point(-end.y, end.x) * (isLarge == isClockwise ? -distance : distance)) * 0.5f;
        auto const toPath = Transform::translation(centre).scaled(radius.x, radius.y).followedBy(Transform::rotation(angle)).translated(from);

        auto const start = std::atan2(-centre.y, -centre.x);
        auto length = std::atan2(end.y - centre.y, end.x - centre.x) - start;
        if (isClockwise != (length > 0.0f))
            length += isClockwise ? pi * 2.0f : pi * -2.0f;

        auto const numCurves = std::max(1, static_cast<int>(std::ceil(std::abs(length) / (pi * 0.5f) - 0.01f)));
        auto const step = length / static_cast<float>(numCurves), handle = std::tan(step * 0.25f) * 4.0f / 3.0f;
        for (int i = 1; i <= numCurves; i++) {
            auto const a = start + step * static_cast<float>(i - 1), b = start + step * static_cast<float>(i);
            Point const p1(std::cos(a) - std::sin(a) * handle, std::sin(a) + std::cos(a) * handle), p2(std::cos(b) + std::sin(b) * handle, std::sin(b) - std::cos(b) * handle);
            auto const next = i == numCurves ? to : Point(std::cos(b), std::sin(b)).transformedBy(toPath);
            path.cubicTo(p1.transformedBy(toPath), p2.transformedBy(toPath), next);
            if (arcPoints && i < numCurves)
                arcPoints->push_back(next);
        }
    }

    // Stops at the first mistake, like browsers do
    static void addPathData(VZPath& path, View text, std::vector<Point>* const arcPoints = nullptr)
    {
        Point start, last, control;
        for (char command = 0, previous = 0;;) {
            skipSeparators(text);
            if (text.empty()) return;
            if (isLetter(text.front()))
                command = take(text, 1).front();
            else if (previous == 'Z')
                return;

            auto const type = static_cast<char>(command & ~0x20); // upper case
            size_t const count = type == 'A' ? 7 : type == 'C' ? 6 : type == 'S' || type == 'Q' ? 4
                : type == 'M' || type == 'L' || type == 'T' ? 2 : type == 'H' || type == 'V' ? 1 : 0;
            if ((!previous && type != 'M') || (!count && type != 'Z'))
                return;

            std::array<float, 7> v {};
            for (size_t i = 0; i < count; ++i) {
                auto const flag = type == 'A' && (i == 3 || i == 4);
                auto const value = readNumber(text, flag);
                if (!value) return;
                v[i] = *value;
            }

            auto const origin = command == type ? Point() : last;
            auto const point = [&](size_t i) { return Point(getLimited(origin.x + v[i]), getLimited(origin.y + v[i + 1])); };
            auto const end = type == 'Z' ? start : type == 'H' ? Point(getLimited(origin.x + v[0]), last.y)
                : type == 'V' ? Point(last.x, getLimited(origin.y + v[0])) : point(count - 2);
            if (type != 'M' && (previous == 'M' || (previous == 'Z' && type != 'Z')))
                path.startNewSubPath(last);

            // S and T reflect the previous control point only for a matching curve.
            auto const reflected = [&](char first, char smooth) {
                return previous == first || previous == smooth ? Point(getLimited(2.0f * last.x - control.x), getLimited(2.0f * last.y - control.y)) : last;
            };
            switch (type) {
            case 'M':
                start = end;
                command = command == 'M' ? 'L' : 'l'; // additional pairs are lines
                break;
            case 'Z': path.closeSubPath(); break;
            case 'C':
            case 'S': {
                auto const first = type == 'C' ? point(0) : reflected('C', 'S');
                control = point(count - 4);
                path.cubicTo(first, control, end);
                break;
            }
            case 'Q':
            case 'T':
                control = type == 'Q' ? point(0) : reflected('Q', 'T');
                path.quadraticTo(control, end);
                break;
            case 'A': addArc(path, last, { std::abs(v[0]), std::abs(v[1]) }, toRadians(v[2]), v[3] > 0.0f, v[4] > 0.0f, end, arcPoints); break;
            default: path.lineTo(end); break;
            }
            last = end;
            previous = type;
        }
    }

    // CSS wraps the same path data in path("").
    static View getPathData(View const text) { return text.starts_with("path(") ? unquote(trim(text.substr(5, text.rfind(')') - 5))) : text; }

    // Record intermediate arc points so they don't acquire markers.
    std::optional<VZPath> getShape(Element const& e, Style const& style, std::vector<Point>* const arcPoints = nullptr) const
    {
        VZPath path;
        auto const& tag = e.tag;
        if (tag == "path") {
            addPathData(path, getPathData(style.d), arcPoints);
        } else if (tag == "polyline" || tag == "polygon") {
            addPathData(path, join({ "M", e.get("points") }));
            if (tag == "polygon")
                path.closeSubPath();
        } else if (tag == "line") {
            path.startNewSubPath(getPoint(e, style, "x1", "y1"));
            path.lineTo(getPoint(e, style, "x2", "y2"));
        } else if (tag == "rect" || tag == "circle" || tag == "ellipse") {
            // All of these are rectangles with round corners
            auto const isRectangle = tag == "rect";
            auto radius = getPoint(style, style.rx, style.ry);
            if (tag == "circle")
                radius.x = radius.y = getLength(style.r, style.getFontSize(), getDiagonal());
            else if (style.rx == "auto")
                radius.x = radius.y;
            else if (style.ry == "auto")
                radius.y = radius.x;

            auto const size = isRectangle ? getPoint(style, style.width, style.height) : radius * 2.0f;
            if (size.x <= 0.0f || size.y <= 0.0f) return path;
            auto const topLeft = isRectangle ? getPoint(style, style.x, style.y) : getPoint(style, style.cx, style.cy) - radius, bottomRight = topLeft + size;
            radius = radius.x > 0.0f && radius.y > 0.0f ? Point(std::min(radius.x, size.x * 0.5f), std::min(radius.y, size.y * 0.5f)) : Point();

            auto const left = topLeft.x + radius.x, right = bottomRight.x - radius.x, top = topLeft.y + radius.y, bottom = bottomRight.y - radius.y;
            std::array<Point, 8> const points { { { right, topLeft.y }, { bottomRight.x, top }, { bottomRight.x, bottom }, { right, bottomRight.y }, { left, bottomRight.y }, { topLeft.x, bottom }, { topLeft.x, top }, { left, topLeft.y } } };
            size_t const first = isRectangle ? 0 : 2;
            path.startNewSubPath(points[(first + 7) % 8]);
            for (size_t i = first; i < first + 8; i += 2) {
                auto const start = points[i % 8], end = points[(i + 1) % 8];
                if (isRectangle)
                    path.lineTo(start);
                if (radius.x > 0.0f)
                    addArc(path, start, radius, 0.0f, false, true, end);
            }
            path.closeSubPath();
        } else {
            return std::nullopt;
        }
        return path;
    }

    // VZPath::getBounds() includes the control points of curves
    static Rect getTightBounds(VZPath const& path)
    {
        Point low, high;
        bool empty = true;
        auto const include = [&](Point p) {
            low = empty ? p : Point(std::min(low.x, p.x), std::min(low.y, p.y));
            high = empty ? p : Point(std::max(high.x, p.x), std::max(high.y, p.y));
            empty = false;
        };
        forEachCurve(path, [&](std::array<Point, 4> const& p, bool first, bool) {
            if (first)
                include(p[0]);
            include(p[3]);
            if (p[0] == p[1] && p[2] == p[3]) return;
            for (auto const axis : { &Point::x, &Point::y }) {
                // Solve the quadratic derivative for extrema on this axis.
                auto const d1 = p[1].*axis - p[0].*axis, d2 = p[2].*axis - p[1].*axis, d3 = p[3].*axis - p[2].*axis;
                auto const a = d1 - d2 * 2.0f + d3, b = (d2 - d1) * 2.0f;
                auto const q = (b + std::copysign(std::sqrt(b * b - a * d1 * 4.0f), b)) * -0.5f;
                for (auto const t : { q / a, d1 / q }) {
                    auto const u = 1.0f - t;
                    if (t > 0.0f && t < 1.0f)
                        include(p[0] * (u * u * u) + p[1] * (u * u * t * 3.0f) + p[2] * (u * t * t * 3.0f) + p[3] * (t * t * t));
                }
            }
        });
        return { low, high };
    }

    static bool isGroup(View const tag) { return isOneOf(tag, { "g", "a", "svg", "symbol", "switch" }); }

    void forEachChild(Element const& e, Style const& style, auto const& function)
    {
        if (e.tag == "use") {
            if (auto const* target = find(e.get("href")))
                if (ScopedReference const reference(*this, *target); reference.isValid)
                    function(*target, getStyle(*target, style), &e);
            return;
        }

        for (auto const& child : e.children) {
            auto const& tag = child.tag;
            if (!isOneOf(tag, { "g", "path", "rect", "circle", "ellipse", "line", "polyline", "polygon", "use", "text", "image", "svg", "a", "switch", "foreignObject" }))
                continue;

            // Only draws the first one that we understand
            if (e.tag == "switch" && (child.has("requiredExtensions") || (child.has("systemLanguage") && !child.get("systemLanguage").starts_with("en"))))
                continue;

            function(child, getStyle(child, style), nullptr);
            if (e.tag == "switch") break;
        }
    }

    // The area of an svg or symbol element, which can get its size from the element that uses it
    Rect getArea(Element const& e, Style const& style, Element const* const use = nullptr) const
    {
        auto const fontSize = style.getFontSize();
        auto const getSize = [&](View const name, float const fullLength) {
            auto const text = use && use->has(name) ? use->get(name) : e.get(name, "100%");
            return getLength(text == "auto" ? "100%" : text, fontSize, fullLength);
        };
        auto const position = getPoint(e, style, "x", "y");
        return { position.x, position.y, getSize("width", viewport.x), getSize("height", viewport.y) };
    }

    Rect getArea(Style const& style) const
    {
        auto const position = getPoint(style, style.x, style.y), size = getPoint(style, style.width == "auto" ? "100%" : style.width, style.height == "auto" ? "100%" : style.height);
        return { position.x, position.y, size.x, size.y };
    }

    // Drawing and measuring children need the same transform and percentage lengths.
    struct Content {
        Transform transform;
        Point size;
        std::optional<Rect> area; // only nested viewports can clip their children
    };

    Content getContent(Element const& e, Style const& style, Element const* const use = nullptr) const
    {
        if (e.tag == "use")
            return { Transform::translation(getPoint(style, style.x, style.y)), viewport, {} };
        if (e.tag != "svg" && e.tag != "symbol") return { {}, viewport, {} };

        auto const isRoot = &e == &root;
        auto const area = isRoot ? Rect(viewport.x, viewport.y) : getArea(e, style, use);
        auto const viewBox = getViewBox(e);
        auto const transform = viewBox ? getFit(e.get("preserveAspectRatio"), *viewBox, area) : Transform::translation(area.getPosition());
        auto const size = viewBox.value_or(area);
        return { transform, { size.getWidth(), size.getHeight() }, isRoot ? std::nullopt : std::optional(area) };
    }

    struct Glyph {
        Style const* style;
        VZFont font; // characters that a font doesn't have come from another one
        int number;
        Point position; // on the baseline
        float width, rotation = 0.0f;
        bool isSpace = false;

        void addOutline(VZPath& path) const
        {
            if (font.getTypefacePtr())
                path.addPath(VZGraphics::getGlyphShape(font, number).outline, Transform::scale(font.getHeightInPoints()).followedBy(Transform::rotation(rotation)).translated(position));
        }

        float anchor() const { return style->textAnchor == "middle" ? 0.5f : style->textAnchor == "end" ? 1.0f : 0.0f; }
    };

    struct TextLayout {
        // The root style belongs to drawElement. Keep nested span styles stable while laying out the text.
        std::vector<std::unique_ptr<Style>> spans;
        std::vector<Glyph> glyphs;
        Point position;
        size_t chunkStart = 0; // the anchor is about everything since the last fixed position
        bool wasSpace = true;

        void finishChunk()
        {
            if (chunkStart == glyphs.size()) return;

            auto end = position.x;
            for (auto i = glyphs.size(); i-- > chunkStart && glyphs[i].isSpace;)
                end = glyphs[i].position.x;
            auto const shift = (end - glyphs[chunkStart].position.x) * glyphs[chunkStart].anchor();
            for (auto& glyph : std::span(glyphs).subspan(chunkStart))
                glyph.position.x -= shift;
            chunkStart = glyphs.size();
        }
    };

    struct Geometry {
        std::optional<VZPath> shape;
        std::vector<Point> arcPoints;
        TextLayout text;
    };

    Geometry getGeometry(Element const& e, Style const& style)
    {
        Geometry geometry;
        if (e.tag == "text") {
            addText(geometry.text, e, style);
            geometry.text.finishChunk();
        } else {
            geometry.shape = getShape(e, style, style.markerMid.empty() ? nullptr : &geometry.arcPoints);
        }
        return geometry;
    }

    // Object bounds exclude strokes and effects.
    std::optional<Rect> getBounds(Element const& e, Style const& style, Geometry const& geometry, Element const* use = nullptr)
    {
        if (auto const& shape = geometry.shape)
            return shape->isEmpty() ? std::nullopt : std::optional(getTightBounds(*shape));
        if (e.tag == "image" || e.tag == "foreignObject") return getArea(style);
        if (e.tag == "text") return getTextBounds(geometry.text.glyphs);

        if (!canContinue()) return std::nullopt;
        ScopedValue const scopedDepth(depth, depth + 1);

        std::optional<Rect> result;
        auto const content = getContent(e, style, use);
        ScopedValue const scopedViewport(viewport, content.size);
        forEachChild(e, style, [&](Element const& child, Style const& childStyle, Element const* childUse) {
            if (childStyle.display == "none") return;

            if (auto const bounds = getBounds(child, childStyle, getGeometry(child, childStyle), childUse)) {
                auto const area = bounds->transformedBy(getTransform(childStyle, [&] { return *bounds; }));
                result = result ? Rect(Point(std::min(result->getX(), area.getX()), std::min(result->getY(), area.getY())), Point(std::max(result->getRight(), area.getRight()), std::max(result->getBottom(), area.getBottom()))) : area;
            }
        });
        return result ? std::optional(result->transformedBy(content.transform)) : std::nullopt;
    }

    // From the coordinates of an element to those of its parent
    Transform getTransform(Element const& e, Style const& style)
    {
        return getTransform(style, [&] { return getBounds(e, style, getGeometry(e, style)).value_or(Rect()); });
    }

    Transform getTransform(Style const& style, auto const& bounds) const
    {
        if (style.transform.empty() || (style.transformOrigin.empty() && style.transformBox.empty() && !contains(style.transform, '%')))
            return getTransform(style.transform);

        auto const usesBounds = !style.transformBox.empty() && style.transformBox != "view-box";
        auto const box = usesBounds ? bounds() : Rect(viewport.x, viewport.y);
        auto origin = style.transformOrigin.empty() ? box.getPosition() : box.getCentre();
        auto const fontSize = style.getFontSize();
        auto isVertical = false;
        for (auto const& part : split(style.transformOrigin, " \t\r\n,")) {
            if (part == "top" || part == "bottom") {
                origin.y = part == "top" ? box.getY() : box.getBottom();
                continue;
            }
            auto const text = part == "left" ? "0" : part == "right" ? "100%" : part == "center" ? "50%" : part;
            auto& coordinate = isVertical ? origin.y : origin.x;
            coordinate = (isVertical ? box.getY() : box.getX()) + getLength(text, fontSize, isVertical ? box.getHeight() : box.getWidth());
            isVertical = true;
        }
        return Transform::translation(-origin).followedBy(getTransform(style.transform, { box.getWidth(), box.getHeight() })).translated(origin);
    }

    // Bound expansion as well as nesting depth.
    bool canContinue() { return depth < maxDepth && ++numElements < maxElements; }

    struct ScopedReference {
        ScopedReference(VZSVGPainter& painter, Element const& e)
            : isValid(painter.canContinue() && !e.active), active(e.active, true), depth(painter.depth, painter.depth + 1) { }

        bool const isValid;
        ScopedValue<bool> active;
        ScopedValue<int> depth;
    };

    void drawElement(VZGraphics& g, Element const& e, Style const& style, Element const* const use = nullptr, Transform const& group = {})
    {
        auto const opacity = getOpacity(style.opacity);
        if (!canContinue() || style.display == "none" || opacity <= 0.0f)
            return;

        ScopedValue const scopedDepth(depth, depth + 1);
        VZGraphics::ScopedSaveState const state(g);
        if (!group.isIdentity())
            g.addTransform(group);
        auto const geometry = getGeometry(e, style);
        std::optional<Rect> cachedBounds;
        auto const measure = [&] {
            if (!cachedBounds)
                cachedBounds = getBounds(e, style, geometry, use).value_or(Rect());
            return *cachedBounds;
        };
        BoundsFunction const bounds = std::cref(measure);
        g.addTransform(getTransform(style, bounds));
        if (!isUsable(g.state().transform)) return;

        auto const contents = [&](VZGraphics& target) {
            if (auto const& shape = geometry.shape) {
                if (style.isHidden()) return;
                auto const pathLength = e.number("pathLength");
                drawShape(target, *shape, style, bounds, pathLength > 0.0f ? getPathLength(*shape) / pathLength : 1.0f);
                if (isOneOf(e.tag, { "path", "line", "polyline", "polygon" }))
                    drawMarkers(target, *shape, style, geometry.arcPoints);
            } else if (e.tag == "text") {
                drawText(target, geometry.text.glyphs, bounds);
            } else {
                drawContents(target, e, style, use);
            }
        };
        auto const filtered = [&](VZGraphics& target) {
            if (style.hasFilter())
                drawFiltered(target, std::cref(contents), style, bounds);
            else
                contents(target);
        };

        if (opacity < 1.0f)
            g.beginTransparencyLayer(opacity);
        drawClippedAndMasked(g, std::cref(filtered), style, bounds);
        if (opacity < 1.0f)
            g.endTransparencyLayer();
    }

    void drawContents(VZGraphics& g, Element const& e, Style const& style, Element const* use)
    {
        if (e.tag == "foreignObject") return drawHTML(g, e, style);
        if (e.tag == "image") {
            if (!style.isHidden())
                drawImage(g, e.get("href"), e.get("preserveAspectRatio"), getArea(style), style);
            return;
        }

        VZGraphics::ScopedSaveState const state(g);
        auto const content = getContent(e, style, use);
        if (content.area) {
            if (content.area->isEmpty()) return;
            if (style.clipsOverflow())
                g.reduceClipRegion(*content.area);
        }
        ScopedValue const scopedViewport(viewport, content.size);
        g.addTransform(content.transform);
        drawChildren(g, e, style);
    }

    struct Item {
        Element const& element;
        Style style;
        Transform transform;
    };

    // Flatten groups only when a blend needs the backdrop outside its group.
    void drawChildren(VZGraphics& g, Element const& e, Style const& style, std::vector<Item>* group = nullptr, Transform const& transform = {})
    {
        std::vector<Item> items;
        auto const collect = hasBlendModes && e.tag != "use";
        auto& backdrop = group ? *group : items;
        forEachChild(e, style, [&](Element const& child, Style&& s, Element const* use) {
            if (!collect) return drawElement(g, child, s, use);

            auto const normal = [](View const value) { return value.empty() || value == "none" || value == "normal"; };
            if (child.tag == "g" && depth < maxDepth && s.display != "none" && s.isolation != "isolate" && getOpacity(s.opacity) == 1.0f
                && normal(s.blendMode) && normal(s.filter) && normal(s.clipPath) && normal(s.mask)) {
                ScopedValue const scopedDepth(depth, depth + 1);
                drawChildren(g, child, s, &backdrop, getTransform(child, s).followedBy(transform));
            } else {
                backdrop.push_back({ child, std::move(s), transform });
            }
        });
        if (!items.empty())
            drawItems(g, items);
    }

    static int getBlendMode(View const name)
    {
        auto const mode = std::ranges::find(VZEffects::blendModes, name);
        return mode == VZEffects::blendModes.end() ? 0 : static_cast<int>(mode - VZEffects::blendModes.begin());
    }

    void drawItems(VZGraphics& g, std::span<Item const> const items)
    {
        // The last blended element goes over everything before it.
        auto end = items.size();
        while (end > 0 && getBlendMode(items[end - 1].style.blendMode) == 0)
            end--;

        if (end > 0) {
            auto const& item = items[end - 1];
            auto const blend = vec4(static_cast<float>(getBlendMode(item.style.blendMode)), 0.0f, 0.0f, 0.0f);
            drawComposite(g, VZEffects::BLEND, {}, blend,
                [&](VZGraphics& target) { drawElement(target, item.element, item.style, nullptr, item.transform); },
                [&](VZGraphics& target) { drawItems(target, items.first(end - 1)); });
        }
        for (auto const& item : items.subspan(end))
            drawElement(g, item.element, item.style, nullptr, item.transform);
    }

    // SVG closes each subpath for filling, but leaves strokes open.
    static VZPath getClosedPath(VZPath const& path)
    {
        VZPath result;
        for (VZPath::Iterator i(path); i.next();) {
            switch (i.elementType) {
            case VZPath::Iterator::startNewSubPath:
                result.closeSubPath();
                result.startNewSubPath(i.x1, i.y1);
                break;
            case VZPath::Iterator::lineTo: result.lineTo(i.x1, i.y1); break;
            case VZPath::Iterator::quadraticTo: result.quadraticTo(i.x1, i.y1, i.x2, i.y2); break;
            case VZPath::Iterator::cubicTo: result.cubicTo(i.x1, i.y1, i.x2, i.y2, i.x3, i.y3); break;
            case VZPath::Iterator::closePath: result.closeSubPath(); break;
            }
        }
        result.closeSubPath();
        return result;
    }

    void drawShape(VZGraphics& g, VZPath const& path, Style const& style, BoundsFunction const& bounds, float const dashScale)
    {
        paint(g, style, bounds, [&](VZGraphics& target) {
            auto shape = getClosedPath(path);
            shape.setUsingNonZeroWinding(style.fillRule != "evenodd");
            target.fillPath(shape);
        }, [&](VZGraphics& target, VZStroke const& type) {
            auto const transform = target.state().transform;
            auto const fixed = style.vectorEffect == "non-scaling-stroke" && !transform.isSingularity();
            auto const dashed = !style.strokeDashes.empty() && style.strokeDashes != "none";
            auto const caps = type.cap != VZStroke::butt;
            if (!fixed && !dashed && !caps)
                return target.strokePath(path, type);

            VZPath lines;
            if (fixed)
                lines.addPath(path, transform);
            auto const scale = target.getPhysicalPixelScaleFactor() * (fixed ? 1.0f : std::sqrt(std::abs(transform.getDeterminant())));
            if (dashed)
                lines = getDashes(fixed ? lines : path, style, dashScale, scale);
            else if (!fixed)
                lines = path;
            if (caps)
                addDots(lines, type.thickness * 0.01f);
            if (!fixed) return target.strokePath(lines, type);

            VZLineEncoder encoder(0.1f / scale);
            encoder.flatten(lines, {});
            target.fillPath(encoder.getOutline(type.thickness * 0.5f, type), transform.inverted());
        });
    }

    void paint(VZGraphics& g, Style const& style, BoundsFunction const& bounds, auto const& fill, auto const& stroke)
    {
        auto const strokeFirst = style.paintOrder.find("stroke") < style.paintOrder.find("fill");
        auto const drawStroke = [&] {
            if (style.stroke == "none") return;
            auto const type = getStroke(style);
            if (type.thickness > 0.0f)
                drawWithPaint(g, style.stroke, style.strokeOpacity, style, bounds, [&](VZGraphics& target) { stroke(target, type); });
        };
        if (strokeFirst)
            drawStroke();
        drawWithPaint(g, style.fill, style.fillOpacity, style, bounds, fill);
        if (!strokeFirst)
            drawStroke();
    }

    VZStroke getStroke(Style const& style) const
    {
        auto const joint = style.strokeJoin == "round" ? VZStroke::curved : style.strokeJoin == "bevel" ? VZStroke::beveled : VZStroke::mitered;
        auto const cap = style.strokeCap == "round" ? VZStroke::rounded : style.strokeCap == "square" ? VZStroke::square : VZStroke::butt;
        return VZStroke(getLength(style.strokeWidth, style.getFontSize(), getDiagonal()), joint, cap, getNumber(style.strokeMiterLimit));
    }

    // Lines without a length only have their caps, but strokePath() leaves them out
    static void addDots(VZPath& path, float const length)
    {
        std::vector<Point> dots;
        auto isDot = false;
        forEachCurve(path, [&](std::array<Point, 4> const& p, bool const isFirst, bool) {
            auto const isEmpty = p[1] == p[0] && p[2] == p[0] && p[3] == p[0];
            if (isFirst && isEmpty)
                dots.push_back(p[0]);
            else if (isDot && !isEmpty)
                dots.pop_back();
            isDot = isEmpty && (isFirst || isDot);
        });
        for (auto const& dot : dots) {
            path.startNewSubPath(dot);
            path.lineTo(dot + Point(length, 0.0f));
        }
    }

    // Calls the function with both ends of every line, whether it's the first one of its subpath, and whether it closes that
    static void forEachLine(VZPath const& path, float const tolerance, auto const& function)
    {
#if JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED
        for (juce::PathFlatteningIterator i(path, {}, tolerance); i.next();)
            function(Point(i.x1, i.y1), Point(i.x2, i.y2), i.subPathIndex == 0, i.closesSubPath);
#else
        VZLineEncoder lines(tolerance);
        lines.flatten(path, {});
        lines.forEachLine(function);
#endif
    }

    static constexpr float lengthTolerance = 0.6f;

    static float getPathLength(VZPath const& path)
    {
        float length = 0.0f;
        forEachLine(path, lengthTolerance, [&](Point const start, Point const end, bool, bool) { length += start.getDistanceFrom(end); });
        return length;
    }

    static Point getPointOnPath(VZPath const& path, float distance)
    {
        Point result;
        auto isFound = false;
        forEachLine(path, lengthTolerance, [&](Point const start, Point const end, bool, bool) {
            if (isFound) return;
            auto const length = start.getDistanceFrom(end);
            isFound = distance <= length;
            result = isFound && length > 0.0f ? start + (end - start) * (distance / length) : end;
            distance -= length;
        });
        return result;
    }

    VZPath getDashes(VZPath const& path, Style const& style, float const lengthScale, float const pixelScale) const
    {
        auto const fontSize = style.getFontSize(), diagonal = getDiagonal();
        auto lengths = getNumbers(style.strokeDashes, fontSize, diagonal);
        for (auto& length : lengths)
            length *= lengthScale;
        // Odd lists repeat with strokes and gaps swapped. Sum both halves in order
        // so rounding the period doesn't move the start of the dashes.
        auto const odd = lengths.size() % 2 != 0;
        auto const sum = std::accumulate(lengths.begin(), lengths.end(), 0.0f);
        auto const period = odd ? std::accumulate(lengths.begin(), lengths.end(), sum) : sum;
        auto const count = lengths.size() * (odd ? 2 : 1);
        if (period <= 0.0f || std::ranges::any_of(lengths, [](float length) { return length < 0.0f; }) || getPathLength(path) / period * static_cast<float>(count) > 100000.0f)
            return path;

        auto const lengthAt = [&](size_t i) { return lengths[i % lengths.size()]; };
        size_t firstDash = 0;
        auto offset = getLength(style.strokeDashOffset, fontSize, diagonal) * lengthScale;
        offset -= std::floor(offset / period) * period;
        while (offset > 0.0f && offset >= lengthAt(firstDash))
            offset -= lengthAt(firstDash++);

        VZPath result;
        struct Vertex { Point point; bool startsDash; };
        std::vector<Vertex> vertices;
        auto dash = firstDash;
        auto remaining = lengthAt(dash) - offset;
        auto const flush = [&](bool closed) {
            // Join across the seam by drawing the first dash last.
            if (closed && firstDash % 2 == 0 && dash % 2 == 0 && dash != firstDash && !vertices.empty()) {
                vertices.front().startsDash = false;
                std::ranges::rotate(vertices, std::ranges::find(vertices, true, &Vertex::startsDash));
            }
            for (auto const& [point, startsDash] : vertices) {
                if (startsDash)
                    result.startNewSubPath(point);
                result.lineTo(point);
            }
            vertices.clear();
        };

        bool wasClosed = false;
        forEachLine(path, 0.05f / std::max(0.05f, pixelScale), [&](Point position, Point const end, bool const isFirst, bool const isClosing) {
            if (isFirst) {
                flush(wasClosed);
                dash = firstDash;
                remaining = lengthAt(dash) - offset;
                if (dash % 2 == 0)
                    vertices.push_back({ position, true });
            }
            wasClosed = isClosing;

            for (auto distance = position.getDistanceFrom(end); distance > 0.0f;) {
                auto const length = std::min(distance, remaining);
                position = length == distance ? end : position + (end - position) * (length / distance);
                distance -= length;
                remaining -= length;
                if (dash % 2 == 0)
                    vertices.push_back({ position, false });
                while (remaining <= 0.0f && distance > 0.0f) {
                    remaining = lengthAt(++dash);
                    if (dash % 2 == 0)
                        vertices.push_back({ position, true });
                }
            }
        });
        flush(wasClosed);
        return result;
    }

    void drawMarkers(VZGraphics& g, VZPath const& path, Style const& style, std::span<Point const> const arcPoints)
    {
        std::array const markers { find(style.markerStart, "marker"), find(style.markerMid, "marker"), find(style.markerEnd, "marker") };
        if (!markers[0] && !markers[1] && !markers[2])
            return;

        // Every corner has the direction of the line before and after it
        struct Corner { Point position, before, after; };
        std::vector<Corner> corners;
        size_t first = 0;
        forEachCurve(path, [&](std::array<Point, 4> const& p, bool const isFirst, bool const isClosing) {
            if (isFirst) {
                first = corners.size();
                corners.push_back({ p[0], {}, {} });
            }
            auto const getDirection = [](std::initializer_list<Point> const differences) {
                for (auto const& difference : differences)
                    if (difference.getDistanceFromOrigin() > 1.0e-5f)
                        return difference / difference.getDistanceFromOrigin();
                return Point();
            };
            if (auto const direction = getDirection({ p[1] - p[0], p[2] - p[0], p[3] - p[0] }); !direction.isOrigin()) {
                corners.back().after = direction;
                corners.push_back({ p[3], getDirection({ p[3] - p[2], p[3] - p[1], p[3] - p[0] }), {} });
            }
            if (isClosing && corners.size() > first + 1) {
                corners.back().after = corners[first].after;
                corners[first].before = corners.back().before;
            }
        });

        for (size_t i = 0; i < corners.size(); i++) {
            auto const isFirst = i == 0, isLast = i == corners.size() - 1;
            auto const direction = corners[i].before + corners[i].after;
            auto const angle = std::atan2(direction.y, direction.x);
            if (isFirst)
                drawMarker(g, markers[0], corners[i].position, angle, true, style);
            if (!isFirst && !isLast && std::ranges::find(arcPoints, corners[i].position) == arcPoints.end())
                drawMarker(g, markers[1], corners[i].position, angle, false, style);
            if (isLast)
                drawMarker(g, markers[2], corners[i].position, angle, false, style);
        }
    }

    void drawMarker(VZGraphics& g, Element const* const marker, Point const position, float angle, bool const isStart, Style const& pathStyle)
    {
        if (!marker) return;
        ScopedReference const scopedReference(*this, *marker);
        if (!scopedReference.isValid) return;

        auto const style = getStyle(*marker);
        auto const size = getPoint(*marker, style, "markerWidth", "markerHeight", "3");
        Rect const area(size.x, size.y);
        if (area.isEmpty()) return;

        auto const orientation = marker->get("orient", "0");
        if (orientation == "auto-start-reverse")
            angle += isStart ? pi : 0.0f;
        else if (orientation != "auto")
            angle = toRadians(getNumber(orientation));

        auto const viewBox = getViewBox(*marker);
        auto const content = viewBox ? getFit(marker->get("preserveAspectRatio"), *viewBox, area) : Transform();
        auto const reference = getPoint(*marker, style, "refX", "refY").transformedBy(content);
        auto const markerScale = marker->get("markerUnits") == "userSpaceOnUse" ? 1.0f : getLength(pathStyle.strokeWidth, pathStyle.getFontSize(), getDiagonal());

        VZGraphics::ScopedSaveState const state(g);
        g.addTransform(Transform::translation(-reference).scaled(markerScale).followedBy(Transform::rotation(angle)).translated(position));
        if (style.clipsOverflow())
            g.reduceClipRegion(area);
        g.addTransform(content);
        ScopedValue const scopedFill(contextFill, getWithoutContext(pathStyle.fill)), scopedStroke(contextStroke, getWithoutContext(pathStyle.stroke));
        drawChildren(g, *marker, style);
    }

    // Resolve the enclosing path's paint before entering a nested marker.
    View getWithoutContext(View const paint)
    {
        for (auto const& [name, value] : { std::pair("context-fill", contextFill), std::pair("context-stroke", contextStroke) })
            if (paint.ends_with(name))
                return keep(join({ paint.substr(0, paint.rfind(name)), value }));
        return paint;
    }

    void drawWithPaint(VZGraphics& g, View const paint, View const opacityText, Style const& style, BoundsFunction const& bounds, auto const& draw)
    {
        auto const opacity = getOpacity(opacityText);
        if (paint.empty() || paint == "none" || opacity <= 0.0f) return;
        if (paint == "context-fill" || paint == "context-stroke")
            return drawWithPaint(g, paint == "context-fill" ? contextFill : contextStroke, opacityText, style, bounds, draw);

        if (paint.starts_with("url(")) {
            auto const* server = find(paint);
            if (!server || (server->tag != "pattern" && !server->tag.ends_with("Gradient")))
                return drawWithPaint(g, trim(after(paint, ')')), opacityText, style, bounds, draw);

            // Inherit each attribute from the nearest definition and children as a unit.
            std::array<Element const*, 16> chain;
            size_t count = 0;
            Element const* owner = nullptr;
            for (auto* e = server; e && count < chain.size(); e = find(e->get("href"))) {
                chain[count++] = e;
                if (!owner && !std::ranges::all_of(e->children, &Element::isText))
                    owner = e;
            }
            if (!owner) return;
            auto const attribute = [&](View const name, View const fallback = {}) {
                for (auto* e : std::span(chain).first(count))
                    if (auto const* value = e->find(name))
                        return *value;
                return fallback;
            };
            if (server->tag == "pattern")
                drawPattern(g, *owner, attribute, opacity, bounds(), std::cref(draw));
            else if (setGradient(g, *owner, attribute, server->tag == "radialGradient", opacity, bounds()))
                draw(g);
            return;
        }

        auto const colour = getColour(paint, style.colour).withMultipliedAlpha(opacity);
        g.setColour(colour);
        if (!colour.isTransparent())
            draw(g);
    }

    bool setGradient(VZGraphics& g, Element const& owner, auto const& attribute, bool const radial, float const opacity, Rect const& bounds)
    {
        std::vector<std::pair<float, VZColour>> stops;
        auto const parentStyle = getStyle(owner);
        for (auto const& stop : owner.children) {
            if (stop.tag != "stop") continue;
            auto const style = getStyle(stop, parentStyle);
            auto const offset = std::clamp(stop.number("offset"), stops.empty() ? 0.0f : stops.back().first, 1.0f);
            stops.emplace_back(offset, getColour(style.stopColour, style.colour).withMultipliedAlpha(getOpacity(style.stopOpacity) * opacity));
        }
        if (stops.empty()) return false;

        auto const usesBounds = attribute("gradientUnits") != "userSpaceOnUse";
        if (usesBounds && bounds.isEmpty()) return false;

        auto const fontSize = parentStyle.getFontSize();
        auto const get = [&](View const name, View const fallback, float const length) { return getLength(attribute(name, fallback), fontSize, usesBounds ? 1.0f : length); };
        auto transform = getTransform(attribute("gradientTransform"));
        if (usesBounds)
            transform = transform.followedBy(getFractionTransform(bounds));

        VZGradient gradient;
        gradient.isRadial = radial;
        auto isVisible = true;
        if (gradient.isRadial) {
            Point const centre(get("cx", "50%", viewport.x), get("cy", "50%", viewport.y));
            auto const radius = get("r", "50%", getDiagonal());
            isVisible = radius > 0.0f;
            gradient.point1 = centre;
            gradient.point2 = centre + Point(0.0f, radius);
#if JUCE_MAJOR_VERSION != 8
            Point focus(attribute("fx").empty() ? centre.x : get("fx", {}, viewport.x), attribute("fy").empty() ? centre.y : get("fy", {}, viewport.y));
            auto const startRadius = std::clamp(get("fr", "0", getDiagonal()), 0.0f, std::max(0.0f, radius) * 0.99f);
            if (focus != centre || startRadius > 0.0f) {
                if (auto const distance = focus.getDistanceFrom(centre), limit = radius * 0.99f - startRadius; distance > limit)
                    focus = centre + (focus - centre) * (limit / distance);
                gradient.point1 = focus;
                gradient.point2 = centre;
                gradient.startRadius = startRadius;
                gradient.endRadius = radius;
            }
#endif
        } else {
            gradient.point1 = { get("x1", "0%", viewport.x), get("y1", "0%", viewport.y) };
            gradient.point2 = { get("x2", "100%", viewport.x), get("y2", "0%", viewport.y) };
            isVisible = gradient.point1 != gradient.point2;
        }
        if (stops.size() == 1 || !isVisible || !isUsable(transform)) {
            g.setColour(stops.back().second);
            return true;
        }

        auto const spread = attribute("spreadMethod");
#if JUCE_MAJOR_VERSION != 8
        gradient.spreadMethod = spread == "reflect" ? VZGradient::SpreadMethod::reflect : spread == "repeat" ? VZGradient::SpreadMethod::repeat : VZGradient::SpreadMethod::pad;
#endif
        gradient.addColour(0.0, stops.front().second);
        gradient.addColour(1.0, stops.back().second);
        for (auto const& [offset, colour] : stops)
            if (&offset != &stops.back().first || offset < 1.0f)
                gradient.addColour(std::min(offset, 0.9999f), colour);
#if JUCE_MAJOR_VERSION == 8
        if (spread == "reflect" || spread == "repeat")
            gradient = getRepeated(gradient, bounds.expanded(std::max(bounds.getWidth(), bounds.getHeight()) * 0.5f).getIntersection(g.getClipBounds().toFloat()).transformedBy(transform.inverted()), spread == "reflect");
#endif
        g.setGradientFill(gradient, transform, 1.0f);
        return true;
    }

    void drawPattern(VZGraphics& g, Element const& owner, auto const& attribute, float const opacity, Rect const& bounds, DrawFunction const& draw)
    {
        ScopedReference const reference(*this, owner);
        if (!reference.isValid) return;

        auto const style = getStyle(owner);
        auto const usesBounds = attribute("patternUnits") != "userSpaceOnUse";
        auto const fontSize = style.getFontSize();
        auto const get = [&](View const name, float const length) { return getLength(attribute(name), fontSize, usesBounds ? 1.0f : length); };
        Rect area(get("x", viewport.x), get("y", viewport.y), get("width", viewport.x), get("height", viewport.y));
        if (usesBounds)
            area = area.transformedBy(getFractionTransform(bounds));
        if (area.isEmpty()) return;

        Transform content;
        auto const viewBox = getNumbers(attribute("viewBox"));
        if (viewBox.size() == 4)
            content = getFit(attribute("preserveAspectRatio"), { viewBox[0], viewBox[1], viewBox[2], viewBox[3] }, area.withZeroOrigin());
        else if (attribute("patternContentUnits") == "objectBoundingBox")
            content = Transform::scale(bounds.getWidth(), bounds.getHeight());

        fillWithPattern(g, area, getTransform(attribute("patternTransform")), opacity, [&](VZGraphics& target) {
            target.addTransform(content);
            drawChildren(target, owner, style);
        }, draw);
    }

    // The tile starts at the origin, and repeats with the size of the area
    static void fillWithPattern(VZGraphics& g, Rect const& area, Transform const& transform, float opacity, DrawFunction const& drawTile, DrawFunction const& draw);

    // Recordings track the painted bounds, including strokes, text overhang and nested filters.
    static VZEffects::Effect recordSource(VZGraphics& g, DrawFunction const& draw)
    {
        auto const transform = g.state().transform;
        auto source = g.record(draw, transform);
        auto const area = source->drawnBounds.expanded(1.0f / g.getPhysicalPixelScaleFactor()).transformedBy(transform.inverted());
        return { .type = VZEffects::SOURCE, .area = area, .source = std::move(source) };
    }

    static void drawComposite(VZGraphics& g, VZEffects::Type type, Rect area, vec4 parameters,
        DrawFunction const& draw, DrawFunction const& backdrop)
    {
        EffectList list(recordSource(g, draw));
        list.nodes.push_back(recordSource(g, backdrop));
        auto const a = list.nodes[0].area, b = list.nodes[1].area;
        auto const isMask = type == VZEffects::MASK;
        list.area = isMask ? area.getIntersection(a).getIntersection(b) : a.getUnion(b);
        list.kind = isMask ? VZEffects::Kind::Mask : VZEffects::Kind::Blend;
        list.add(type, { 0, 1 }, list.area, { parameters }, false);
        g.drawEffects(std::move(list));
    }

    static void drawMasked(VZGraphics& g, DrawFunction const& draw, DrawFunction const& drawMask, Rect area, bool usesLuminance)
    {
        auto const weights = usesLuminance ? vec4(0.2126f, 0.7152f, 0.0722f, 0.0f) : vec4(0, 0, 0, 1);
        drawComposite(g, VZEffects::MASK, area, weights, draw, drawMask);
    }

    // The outline of everything that an element draws, in the coordinates of its parent
    VZPath getOutline(Element const& e, Style const& style)
    {
        auto const geometry = getGeometry(e, style);
        VZPath result;
        if (e.tag == "use") {
            auto const* target = find(e.get("href"));
            if (target && target->tag != "use" && !isGroup(target->tag))
                result = getOutline(*target, getStyle(*target, style));
        } else if (e.tag == "text") {
            for (auto const& glyph : geometry.text.glyphs)
                glyph.addOutline(result);
        } else if (geometry.shape) {
            result = getClosedPath(*geometry.shape);
        }
        result.setUsingNonZeroWinding(style.clipRule != "evenodd");
        auto const transform = getTransform(style, [&] { return getBounds(e, style, geometry).value_or(Rect()); });
        result.applyTransform(getContent(e, style).transform.followedBy(transform));
        return result;
    }

    void drawClippedAndMasked(VZGraphics& g, DrawFunction const& draw, Style const& style, BoundsFunction const& bounds)
    {
        auto const clipped = [&](VZGraphics& target) {
            drawClipped(target, draw, find(style.clipPath, "clipPath"), bounds);
        };
        auto const* mask = find(style.mask, "mask");
        if (!mask) return clipped(g);
        ScopedReference const reference(*this, *mask);
        if (!reference.isValid) return clipped(g);

        auto const maskStyle = getStyle(*mask);
        auto const area = getEffectArea(*mask, maskStyle, "maskUnits", bounds);
        if (area.isEmpty()) return;
        drawMasked(g, clipped, [&](VZGraphics& target) {
            drawClippedAndMasked(target, [&](VZGraphics& content) {
                if (mask->get("maskContentUnits") == "objectBoundingBox")
                    content.addTransform(getFractionTransform(bounds()));
                drawChildren(content, *mask, maskStyle);
            }, maskStyle, bounds);
        }, area, maskStyle.maskType != "alpha");
    }

    void drawClipped(VZGraphics& g, DrawFunction const& draw, Element const* clip, BoundsFunction const& bounds)
    {
        if (!clip) return draw(g);
        ScopedReference const reference(*this, *clip);
        if (!reference.isValid) return draw(g);

        auto const style = getStyle(*clip);
        auto transform = getTransform(*clip, style);
        if (clip->get("clipPathUnits") == "objectBoundingBox")
            transform = transform.followedBy(getFractionTransform(bounds()));

        struct Shape { VZPath path; Element const* clip; };
        std::vector<Shape> shapes;
        Rect area;
        forEachChild(*clip, style, [&](Element const& child, Style const& childStyle, Element const*) {
            if (childStyle.display == "none" || childStyle.visibility == "hidden" || isGroup(child.tag))
                return;
            auto& shape = shapes.emplace_back(Shape { getOutline(child, childStyle), find(childStyle.clipPath, "clipPath") });
            shape.path.applyTransform(transform);
            area = area.getUnion(shape.path.getBounds());
        });

        if (shapes.empty()) return;
        drawClipped(g, [&](VZGraphics& target) {
            if (shapes.size() == 1 && !shapes.front().clip) {
                // Children may independently refer to this clip.
                ScopedValue const allowReuse(clip->active, false);
                VZGraphics::ScopedSaveState const state(target);
                target.reduceClipRegion(shapes.front().path);
                return draw(target);
            }
            drawMasked(target, draw, [&](VZGraphics& mask) {
                for (auto const& shape : shapes) {
                    drawClipped(mask, [&](VZGraphics& fill) {
                        fill.setColour(VZColours::white);
                        fill.fillPath(shape.path);
                    }, shape.clip, [&] { return getTightBounds(shape.path); });
                }
            }, area, false);
        }, find(style.clipPath, "clipPath"), bounds);
    }

    Rect getEffectArea(Element const& e, Style const& style, View const unitsAttribute, BoundsFunction const& bounds) const
    {
        auto const usesBounds = e.get(unitsAttribute) != "userSpaceOnUse";
        auto const fontSize = style.getFontSize();
        auto const get = [&](View const name, char const* const defaultValue, float const fullLength) { return getLength(e.get(name, defaultValue), fontSize, usesBounds ? 1.0f : fullLength); };
        Rect const area(get("x", "-10%", viewport.x), get("y", "-10%", viewport.y), get("width", "120%", viewport.x), get("height", "120%", viewport.y));
        return usesBounds ? area.transformedBy(getFractionTransform(bounds())) : area;
    }

    struct EffectList : VZEffects {
        explicit EffectList(Effect source)
        {
            area = source.area;
            nodes.reserve(3);
            nodes.push_back(std::move(source));
        }

        struct Result {
            int index = -1; // in the numbering of VZEffects
            Rect area;
            std::optional<bool> isLinear; // nothing if it's black, then it's the same in every colour space
        };

        Result add(VZEffects::Type const type, std::array<int, 2> const inputs, Rect const& region, Parameters values, std::optional<bool> const isLinear)
        {
            nodes.push_back({ type, inputs, region, std::move(values), 0, isLinear.value_or(false) });
            output = static_cast<int>(nodes.size()) - 1;
            return { output, region, isLinear };
        }

        Result convert(Result const& input, bool const isLinear)
        {
            if (input.index < 0 || input.isLinear.value_or(isLinear) == isLinear)
                return input;

            auto [it, isNew] = converted.try_emplace(input.index);
            if (isNew)
                it->second = add(isLinear ? VZEffects::TO_LINEAR : VZEffects::TO_SRGB, { input.index, -1 }, input.area, {}, isLinear);
            return it->second;
        }

        Result addOver(Result const& top, Result const& bottom, Rect const& region, bool const isLinear)
        {
            return add(VZEffects::COMPOSITE, { top.index, bottom.index }, region, { composites[0].second, {} }, isLinear);
        }

        Result shadow(Result input, Rect region, vec4 colour, vec4 radius, vec4 offset, bool linear)
        {
            auto const tint = add(COLOUR_MATRIX, { input.index, -1 }, input.area.getIntersection(region),
                { {}, {}, {}, vec4(0, 0, 0, colour.w), vec4(rgb(colour), 0.0f) }, linear);
            auto const blur = add(BLUR, { tint.index, -1 }, region, { radius }, linear);
            auto const shadow = add(COPY, { blur.index, -1 }, region, { offset }, linear);
            return addOver(input, shadow, region, linear);
        }

        std::unordered_map<int, Result> converted;
    };

    static vec4 getLinearColour(VZColour const c, bool const isLinear)
    {
        auto const convert = [isLinear](float const value) { return isLinear ? VZEffectMath::EffectShader().toLinear(value) : value; };
        return { convert(c.getFloatRed()), convert(c.getFloatGreen()), convert(c.getFloatBlue()), c.getFloatAlpha() };
    }

    // Each url() has its own SourceGraphic and filter region. Consecutive CSS functions
    // use one recording and one graph, in sRGB.
    void drawFiltered(VZGraphics& g, DrawFunction const& draw, Style const& style, BoundsFunction const& bounds)
    {
        EffectList list(recordSource(g, draw));
        bool previousWasURL = false;
        bool plainCSS = true;
        auto rest = style.filter;
        while (!rest.empty()) {
            auto const name = trim(take(rest, rest.find('(')));
            if (!consume(rest, "(")) {
                plainCSS = false;
                break;
            }
            auto const argument = trim(takeUntil(rest, ")"));
            take(rest, 1);
            auto const* filter = name == "url" ? find(argument, "filter") : nullptr;

            if (list.nodes.size() > 1 && (filter || previousWasURL)) {
                auto const area = list.area;
                auto source = g.record([&](VZGraphics& target) { target.drawEffects(std::move(list)); }, g.state().transform);
                list = EffectList({ .type = VZEffects::SOURCE, .area = area, .source = std::move(source) });
            }
            previousWasURL = filter != nullptr;
            if (filter) {
                plainCSS = false;
                if (!addFilter(g, list, *filter, bounds)) return;
            } else {
                auto const previous = list.output;
                addFunction(list, name, argument, style);
                if (previous == list.output) plainCSS = false;
            }
        }
        // Keep a plain CSS chain compact, including the context for em and currentColor.
        if (plainCSS)
            list.css = { std::string(style.filter), std::string(style.colour), std::string(style.fontSize) };
        if (list.nodes.size() > 1)
            g.drawEffects(std::move(list));
        else
            g.addDraw(list.area, VZGraphics::DrawCall::DrawRecording, list.nodes.front().source);
    }

    static void addFunction(EffectList& list, View const name, View const argument, Style const& style)
    {
        auto const fontSize = style.getFontSize();
        auto const input = list.output;
        auto& area = list.area;
        if (name == "blur") {
            auto const sigma = std::max(0.0f, getLength(argument, fontSize, 0.0f));
            area = area.expanded(sigma * 3.0f);
            list.add(VZEffects::BLUR, { input, -1 }, area, { vec4(sigma, sigma, 0, 0) }, false);
            return;
        }
        if (name == "drop-shadow") {
            // The colour can be before or after the lengths, and have spaces inside of it.
            std::vector<float> lengths;
            auto colour = style.colour;
            for (auto const& part : split(argument, " \t\r\n")) {
                if (startsWithNumber(part))
                    lengths.push_back(getLength(part, fontSize, 0.0f));
                else
                    colour = part;
            }
            lengths.resize(3);
            auto const sigma = std::max(0.0f, lengths[2]);
            auto const shadowArea = area.expanded(sigma * 3.0f).translated(lengths[0], lengths[1]);
            auto const tint = getLinearColour(getColour(colour, style.colour), false);
            auto const result = list.shadow({ input, area, false }, area.getUnion(shadowArea), tint,
                vec4(sigma, sigma, 0, 0), vec4(lengths[0], lengths[1], 0, 0), false);
            area = result.area;
            return;
        }

        auto const amount = argument.empty() ? 1.0f : std::max(0.0f, getNumber(argument));
        auto const limited = std::min(1.0f, amount);
        Parameters matrix;
        if (name == "saturate" || name == "grayscale")
            matrix = getColourMatrix("saturate", { name == "saturate" ? amount : 1.0f - limited });
        else if (name == "hue-rotate")
            matrix = getColourMatrix("hueRotate", { getNumber(argument) });
        else if (name == "sepia") {
            matrix = { { 0.393f, 0.769f, 0.189f, 0 }, { 0.349f, 0.686f, 0.168f, 0 }, { 0.272f, 0.534f, 0.131f, 0 }, { 0, 0, 0, 1 }, {} };
            auto const identity = getColourMatrix({}, {});
            for (size_t i = 0; i < 3; ++i)
                matrix[i] = mix(identity[i], matrix[i], limited);
        } else if (isOneOf(name, { "brightness", "contrast", "invert", "opacity" })) {
            auto const scale = name == "invert" ? 1.0f - 2.0f * limited : name == "opacity" ? 1.0f : amount;
            auto const bias = name == "invert" ? limited : name == "contrast" ? (1.0f - amount) * 0.5f : 0.0f;
            auto const alpha = name == "opacity" ? limited : 1.0f;
            matrix = { { scale, 0, 0, 0 }, { 0, scale, 0, 0 }, { 0, 0, scale, 0 }, { 0, 0, 0, alpha }, { bias, bias, bias, 0 } };
        } else {
            return;
        }
        list.add(VZEffects::COLOUR_MATRIX, { input, -1 }, area, std::move(matrix), false);
    }

    bool addFilter(VZGraphics& g, EffectList& list, Element const& filter, BoundsFunction const& getElementBounds)
    {
        auto const filterStyle = getStyle(filter);
        auto const area = getEffectArea(filter, filterStyle, "filterUnits", getElementBounds);
        auto const usesBounds = filter.get("primitiveUnits") == "objectBoundingBox";
        auto const bounds = usesBounds ? getElementBounds() : Rect(1.0f, 1.0f);
        auto const scaleX = bounds.getWidth(), scaleY = bounds.getHeight();

        list.area = list.nodes.front().area = area;
        using Result = EffectList::Result;
        Result const source { 0, area, false };
        Result last = source;
        std::unordered_map<View, Result> names;

        for (auto const& e : filter.children) {
            auto const& tag = e.tag;
            if (!tag.starts_with("fe")) continue;

            auto const style = getStyle(e, filterStyle);
            auto const isLinear = style.colourInterpolation != "sRGB";
            auto const floodColour = [&] { return getLinearColour(getColour(style.floodColour, style.colour).withMultipliedAlpha(getOpacity(style.floodOpacity)), isLinear); };

            // Look up the original before converting to the primitive's colour space.
            auto const findInput = [&](View const name) -> Result {
                if (name == "SourceGraphic") return source;
                if (name == "SourceAlpha") {
                    if (list.sourceAlpha < 0)
                        list.sourceAlpha = list.add(VZEffects::COLOUR_MATRIX, { 0, -1 }, area, { {}, {}, {}, vec4(0, 0, 0, 1), {} }, std::nullopt).index;
                    return { list.sourceAlpha, area, std::nullopt };
                }
                if (name == "BackgroundImage" || name == "BackgroundAlpha" || name == "FillPaint" || name == "StrokePaint")
                    return { -1, area, std::nullopt };
                auto const named = names.find(name);
                return named == names.end() ? last : named->second;
            };
            auto const getInput = [&](View const name) { return list.convert(findInput(name), isLinear); };

            auto const getPartArea = [&](Rect const& defaultArea) {
                auto const fontSize = style.getFontSize();
                auto const get = [&](View const name, float const defaultValue, float const start, float const fullLength, float const boundsLength) {
                    auto const* value = e.find(name);
                    return !value ? defaultValue : usesBounds ? start + getNumber(*value) * boundsLength : getLength(*value, fontSize, fullLength);
                };
                return Rect(get("x", defaultArea.getX(), bounds.getX(), viewport.x, bounds.getWidth()), get("y", defaultArea.getY(), bounds.getY(), viewport.y, bounds.getHeight()),
                    get("width", defaultArea.getWidth(), 0.0f, viewport.x, bounds.getWidth()), get("height", defaultArea.getHeight(), 0.0f, viewport.y, bounds.getHeight()));
            };

            Result result;
            if (tag == "feFlood") {
                auto const colour = floodColour();
                result = list.add(VZEffects::FLOOD, { -1, -1 }, getPartArea(area), { vec4(rgb(colour) * colour.w, colour.w) }, isLinear);
            } else if (tag == "feImage") {
                auto const reference = e.get("href");
                if (reference.empty()) continue;

                auto const imageArea = getPartArea(area);
                auto image = g.record([&](VZGraphics& targetGraphics) {
                    if (!reference.starts_with('#')) {
                        drawImage(targetGraphics, reference, e.get("preserveAspectRatio"), imageArea, style);
                    } else if (auto const* target = find(reference)) {
                        ScopedReference const scopedReference(*this, *target);
                        targetGraphics.addTransform(Transform::translation(imageArea.getPosition()));
                        if (scopedReference.isValid)
                            drawElement(targetGraphics, *target, getStyle(*target));
                    }
                }, g.state().transform);
                result = list.add(VZEffects::SOURCE, { -1, -1 }, imageArea, {}, false);
                auto& node = list.nodes.back();
                node.source = std::move(image);
                if (!reference.starts_with('#'))
                    node.image = std::make_shared<VZEffects::ImageReference const>(std::string(reference), std::string(e.get("preserveAspectRatio")), std::string(style.imageRendering));
            } else if (tag == "feTurbulence") {
                auto const partArea = getPartArea(area);
                auto frequency = getPair(e.get("baseFrequency"));
                vec4 stitch(0.0f);
                if (e.get("stitchTiles") == "stitch") {
                    // Changes the frequency so that a whole number of them fits
                    auto const adjust = [](float const value, float const size) {
                        if (value <= 0.0f || size <= 0.0f) return value;
                        auto const low = std::floor(size * value) / size, high = std::ceil(size * value) / size;
                        return low > 0.0f && value / low < high / value ? low : high;
                    };
                    frequency = { adjust(frequency.x, partArea.getWidth()), adjust(frequency.y, partArea.getHeight()) };
                    auto const width = std::round(partArea.getWidth() * frequency.x), height = std::round(partArea.getHeight() * frequency.y);
                    stitch = vec4(width, height, std::trunc(partArea.getX() * frequency.x) + width, std::trunc(partArea.getY() * frequency.y) + height);
                }
                auto const numOctaves = std::clamp(getInteger(e.get("numOctaves", "1")), 0, 9);
                result = list.add(VZEffects::TURBULENCE, { -1, -1 }, partArea, { vec4(frequency.x, frequency.y, static_cast<float>(numOctaves), e.get("type") == "fractalNoise" ? 1.0f : 0.0f), stitch }, isLinear);
                list.nodes.back().seed = static_cast<int>(std::trunc(e.number("seed")));
            } else if (tag == "feMerge") {
                std::optional<Result> merged;
                for (auto const& node : e.children) {
                    if (node.tag != "feMergeNode") continue;
                    auto const input = getInput(node.get("in"));
                    merged = merged ? list.addOver(input, *merged, getPartArea(input.area.getUnion(merged->area)), isLinear) : input;
                }
                if (!merged) continue;
                result = *merged;
            } else {
                // Offsets, tiling and the displaced image retain their input colour space.
                auto const isDisplacement = tag == "feDisplacementMap";
                auto const keepSpace = isDisplacement || tag == "feOffset" || tag == "feTile";
                auto const name = e.get("in");
                auto const input = keepSpace ? findInput(name) : getInput(name);
                auto const hasSecond = isDisplacement || tag == "feBlend" || tag == "feComposite";
                auto const second = hasSecond ? getInput(e.get("in2")) : Result {};
                auto const partArea = getPartArea(tag == "feTile" ? area : hasSecond ? input.area.getUnion(second.area) : input.area);
                result = input;
                auto const apply = [&](VZEffects::Type const type, Parameters values, std::optional<bool> const space) {
                    result = list.add(type, { result.index, second.index }, partArea, std::move(values), space);
                };
                auto const offset = [&](float const fallback) { return vec4(e.number("dx", fallback) * scaleX, e.number("dy", fallback) * scaleY, 0.0f, 0.0f); };
                auto const radius = [&](Point const r, float const mode = 0.0f) { return vec4(std::max(0.0f, r.x * scaleX), std::max(0.0f, r.y * scaleY), mode, 0.0f); };

                if (isDisplacement) {
                    auto const getChannel = [&](View const name) {
                        auto const c = e.get(name, "A");
                        return vec4(c == "R", c == "G", c == "B", c == "A");
                    };
                    auto const scale = e.number("scale") * (usesBounds ? std::hypot(scaleX, scaleY) / std::numbers::sqrt2_v<float> : 1.0f);
                    // Only the displacement map uses the primitive's colour space. The image retains its own.
                    apply(VZEffects::DISPLACEMENT, { vec4(scale, 0, 0, 0), getChannel("xChannelSelector"), getChannel("yChannelSelector") }, isLinear);
                    result.isLinear = input.isLinear;
                } else if (tag == "feBlend") {
                    apply(VZEffects::BLEND, { vec4(static_cast<float>(getBlendMode(e.get("mode"))), 0.0f, 0.0f, 0.0f) }, isLinear);
                } else if (tag == "feComposite") {
                    apply(VZEffects::COMPOSITE, getComposite(e), isLinear);
                } else if (tag == "feGaussianBlur") {
                    apply(VZEffects::BLUR, { radius(getPair(e.get("stdDeviation"))) }, input.isLinear);
                } else if (tag == "feOffset") {
                    apply(VZEffects::COPY, { offset(0.0f) }, input.isLinear);
                } else if (tag == "feDropShadow") {
                    result = list.shadow(input, partArea, floodColour(), radius(getPair(e.get("stdDeviation"), 2.0f)), offset(2.0f), isLinear);
                } else if (tag == "feColorMatrix") {
                    apply(VZEffects::COLOUR_MATRIX, getColourMatrix(e.get("type"), getNumbers(e.get("values"))), isLinear);
                } else if (tag == "feComponentTransfer") {
                    apply(VZEffects::TRANSFER, getTransfer(e), isLinear);
                } else if (tag == "feMorphology") {
                    apply(VZEffects::MORPHOLOGY, { radius(getPair(e.get("radius")), e.get("operator") == "dilate" ? 1.0f : -1.0f) }, input.isLinear);
                } else if (tag == "feTile") {
                    if (input.index > 0)
                        apply(VZEffects::TILE, {}, input.isLinear);
                } else if (tag == "feConvolveMatrix") {
                    if (auto kernel = getConvolution(e); !kernel.empty())
                        apply(VZEffects::CONVOLUTION, std::move(kernel), isLinear);
                } else if (tag == "feDiffuseLighting" || tag == "feSpecularLighting") {
                    if (auto light = getLighting(e, style, isLinear, bounds); !light.empty())
                        apply(VZEffects::LIGHTING, std::move(light), isLinear);
                } else {
                    continue;
                }
            }

            last = result;
            if (auto const* name = e.find("result"))
                names[*name] = result;
        }

        list.output = list.convert(last, false).index;
        return list.output >= 0 && list.nodes.size() > 1;
    }

    static Parameters getComposite(Element const& e)
    {
        auto const op = e.get("operator");
        if (op == "arithmetic")
            return { { e.number("k2"), 0, e.number("k3"), 0 }, { e.number("k1"), e.number("k4"), 0, 0 } };

        for (auto const& [name, factors] : VZEffects::composites)
            if (op == name) return { factors, {} };
        return { VZEffects::composites[0].second, {} };
    }

    static Parameters getColourMatrix(View const type, std::vector<float> const& numbers)
    {
        auto const first = numbers.empty() ? 0.0f : numbers.front();
        vec4 const alpha(0.0f, 0.0f, 0.0f, 1.0f);
        if (type == "luminanceToAlpha")
            return { {}, {}, {}, vec4(0.2126f, 0.7152f, 0.0722f, 0.0f), {} };
        if (type == "saturate" || type == "hueRotate") {
            // The colour without its saturation, and what that and a rotation add to it
            auto const angle = toRadians(first);
            auto const c = type == "saturate" ? numbers.empty() ? 1.0f : first : std::cos(angle), s = type == "saturate" ? 0.0f : std::sin(angle);
            return { vec4(0.213f + c * 0.787f - s * 0.213f, 0.715f - c * 0.715f - s * 0.715f, 0.072f - c * 0.072f + s * 0.928f, 0.0f),
                vec4(0.213f - c * 0.213f + s * 0.143f, 0.715f + c * 0.285f + s * 0.140f, 0.072f - c * 0.072f - s * 0.283f, 0.0f),
                vec4(0.213f - c * 0.213f - s * 0.787f, 0.715f - c * 0.715f + s * 0.715f, 0.072f + c * 0.928f + s * 0.072f, 0.0f), alpha, {} };
        }
        if (numbers.size() != 20)
            return { vec4(1.0f, 0.0f, 0.0f, 0.0f), vec4(0.0f, 1.0f, 0.0f, 0.0f), vec4(0.0f, 0.0f, 1.0f, 0.0f), alpha, {} };

        auto const getRow = [&](size_t const row) { return vec4(numbers[row * 5], numbers[row * 5 + 1], numbers[row * 5 + 2], numbers[row * 5 + 3]); };
        return { getRow(0), getRow(1), getRow(2), getRow(3), vec4(numbers[4], numbers[9], numbers[14], numbers[19]) };
    }

    // Each channel has one descriptor and space for 48 table entries in the shader.
    static Parameters getTransfer(Element const& e)
    {
        constexpr std::array tags { "feFuncR", "feFuncG", "feFuncB", "feFuncA" };
        constexpr size_t tableSize = 48;
        Parameters values(4 + tags.size() * tableSize / 4);
        auto const children = std::views::reverse(e.children);
        for (size_t i = 0; i < tags.size(); ++i) {
            auto const it = std::ranges::find(children, tags[i], &Element::tag);
            if (it == children.end()) continue;

            auto const type = it->get("type");
            if (type == "table" || type == "discrete") {
                auto table = getNumbers(it->get("tableValues"));
                if (table.empty()) continue;
                values[i] = { type == "table" ? 1.0f : 2.0f, static_cast<float>(std::min(tableSize, table.size())), 0.0f, 0.0f };
                table.resize(tableSize);
                for (size_t j = 0; j < tableSize; j += 4)
                    values[4 + (i * tableSize + j) / 4] = { table[j], table[j + 1], table[j + 2], table[j + 3] };
            } else if (type == "linear") {
                values[i] = { 3.0f, it->number("slope", 1.0f), it->number("intercept"), 0.0f };
            } else if (type == "gamma") {
                values[i] = { 4.0f, it->number("amplitude", 1.0f), it->number("exponent", 1.0f), it->number("offset") };
            }
        }
        return values;
    }

    static Parameters getConvolution(Element const& e)
    {
        auto const order = getPair(e.get("order", "3"));
        auto const width = static_cast<int>(order.x), height = static_cast<int>(order.y);
        auto kernel = getNumbers(e.get("kernelMatrix"));
        if (width < 1 || height < 1 || width > 224 || height > 224 || width * height > 224 || kernel.size() != static_cast<size_t>(width * height))
            return {};

        auto divisor = e.number("divisor");
        if (divisor == 0.0f)
            divisor = std::accumulate(kernel.begin(), kernel.end(), 0.0f);
        if (divisor == 0.0f)
            divisor = 1.0f;

        auto const edgeMode = e.get("edgeMode");
        Parameters values { vec4(static_cast<float>(width), static_cast<float>(height), std::trunc(e.number("targetX", static_cast<float>(width / 2))), std::trunc(e.number("targetY", static_cast<float>(height / 2)))),
            vec4(e.number("bias"), 0.0f, 0.0f, 0.0f), vec4(edgeMode == "none" ? 0.0f : edgeMode == "wrap" ? 2.0f : 1.0f, e.get("preserveAlpha") == "true" ? 1.0f : 0.0f, 0.0f, 0.0f), {} };

        // Convolution reads the kernel in reverse order.
        std::ranges::reverse(kernel);
        kernel.resize((kernel.size() + 3) / 4 * 4);
        for (size_t i = 0; i < kernel.size(); i += 4)
            values.push_back(vec4(kernel[i], kernel[i + 1], kernel[i + 2], kernel[i + 3]) / divisor);
        return values;
    }

    static Parameters getLighting(Element const& e, Style const& style, bool const isLinear, Rect const& units)
    {
        auto const isSpecular = e.tag == "feSpecularLighting";
        Parameters values { vec4(e.number("surfaceScale", 1.0f), e.number(isSpecular ? "specularConstant" : "diffuseConstant", 1.0f), e.number("specularExponent", 1.0f), isSpecular ? 1.0f : 0.0f), {}, {},
            vec4(rgb(getLinearColour(getColour(style.lightingColour, style.colour), isLinear)), 1.0f) };

        for (auto const& light : e.children) {
            auto const getPosition = [&](View const x, View const y, View const z, float const kind) {
                return vec4(units.getX() * (units.getWidth() == 1.0f ? 0.0f : 1.0f) + light.number(x) * units.getWidth(), units.getY() * (units.getHeight() == 1.0f ? 0.0f : 1.0f) + light.number(y) * units.getHeight(), light.number(z), kind);
            };
            if (light.tag == "feDistantLight") {
                auto const azimuth = toRadians(light.number("azimuth")), elevation = toRadians(light.number("elevation"));
                values[1] = vec4(std::cos(azimuth) * std::cos(elevation), std::sin(azimuth) * std::cos(elevation), std::sin(elevation), 0.0f);
                return values;
            }
            if (light.tag == "fePointLight" || light.tag == "feSpotLight") {
                values[1] = getPosition("x", "y", "z", light.tag == "fePointLight" ? 1.0f : 2.0f);
                values[2] = getPosition("pointsAtX", "pointsAtY", "pointsAtZ", light.has("limitingConeAngle") ? std::cos(toRadians(std::abs(light.number("limitingConeAngle")))) : 0.0f);
                values[3].w = light.number("specularExponent", 1.0f);
                return values;
            }
        }
        return {};
    }

    static std::string decodeURL(View text)
    {
        std::string result;
        while (!text.empty()) {
            result += take(text, text.find('%'));
            auto const high = text.size() > 2 ? getHexDigit(text[1]) : -1, low = text.size() > 2 ? getHexDigit(text[2]) : -1;
            if (high >= 0 && low >= 0) {
                result += static_cast<char>(high * 16 + low);
                take(text, 3);
            } else {
                result += take(text, 1);
            }
        }
        return result;
    }

    static std::optional<std::string> fromBase64(View const text)
    {
        std::string result;
        result.reserve(text.size() / 4 * 3);
        uint32_t bits = 0;
        int numBits = 0;
        for (auto const c : text) {
            if (isSpace(c) || c == '=') continue;
            auto const digit = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
            if (digit < 0) return std::nullopt;
            bits = bits << 6 | static_cast<uint32_t>(digit);
            numBits += 6;
            if (numBits >= 8) {
                numBits -= 8;
                result += static_cast<char>(bits >> numBits);
            }
        }
        return result;
    }

    // What is in front of the data, or nothing if it's a file
    static std::string getDataType(View const reference)
    {
        auto const isData = toLower(reference.substr(0, 5)) == "data:";
        return isData ? toLower(reference.substr(0, reference.find(','))) : std::string();
    }

    std::optional<std::string> load(View const reference) const
    {
        auto const type = getDataType(reference);
        auto text = decodeURL(type.empty() ? reference : after(reference, ','));
        return type.empty() ? loadFile(text) : contains(type, ";base64") ? fromBase64(text) : std::optional(std::move(text));
    }

    std::optional<std::string> loadFile(std::string const& path) const; // only if it's inside of the folder
    VZImage loadImage(std::string const& data) const;

    void drawImage(VZGraphics& g, View const reference, View const aspectRatio, Rect const& area, Style const& style)
    {
        if (area.isEmpty() || !canContinue()) return;
        auto const data = load(reference);
        if (!data) return;

        VZGraphics::ScopedSaveState const state(g);
        g.reduceClipRegion(area);
        auto const type = getDataType(reference);
        if (type.empty() ? toLower(reference).ends_with(".svg") : contains(type, "svg")) {
            // Nested SVGs have independent IDs and no base folder.
            auto nestedOptions = options;
            nestedOptions.folder = VZFile();
            VZSVGPainter painter(*data, nestedOptions, defaultFont, Point(area.getWidth(), area.getHeight()));
            painter.depth = depth + 1;
            painter.numElements = numElements;
            g.addTransform(Transform::translation(area.getPosition()));
            painter.draw(g);
            numElements = painter.numElements;
            return;
        }

        auto const image = loadImage(*data);
        if (!image.isValid()) return;

        g.setColour(VZColours::white);
        g.setImageQuality(style.imageRendering == "pixelated" || style.imageRendering == "optimizeSpeed" ? VZImageQuality::pixelated : VZImageQuality::mipmapped);
        g.drawImageTransformed(image, getFit(aspectRatio, image.getBounds().toFloat(), area));
    }

    static int getWeight(View const weight)
    {
        auto const number = getInteger(weight);
        return weight.starts_with("bold") ? 700 : number > 0 ? std::min(1000, number) : 400;
    }

    static bool isItalicStyle(View const style) { return style == "italic" || style == "oblique"; }

    void addFont(Properties const& properties)
    {
        EmbeddedFont font;
        for (auto const& [name, value] : properties) {
            if (name == "font-family")
                font.family = unquote(value);
            else if (name == "font-weight")
                font.isBold = getWeight(value) >= 600;
            else if (name == "font-style")
                font.isItalic = isItalicStyle(value);
            else if (name == "src" && !font.typeface) {
                for (auto url : split(value, ",")) {
                    if (!consume(url, "url(")) continue;
                    auto const data = load(unquote(trim(takeUntil(url, ")"))));
                    if (!data) continue;
                    font.hash = std::hash<std::string>()(*data);
                    loadTypeface(font, *data);
                    if (font.typeface) break;
                }
            }
        }
        if (font.typeface)
            fonts.push_back(font);
    }

    EmbeddedFont const* findEmbeddedFont(View const family, Style const& style) const
    {
        EmbeddedFont const* best = nullptr;
        auto const isItalic = isItalicStyle(style.fontStyle), isBold = getWeight(style.fontWeight) >= 600;
        auto const getScore = [&](EmbeddedFont const& font) { return (font.isItalic == isItalic ? 2 : 0) + (font.isBold == isBold ? 1 : 0); };
        for (auto const& font : fonts)
            if (toLower(font.family) == toLower(family) && (!best || getScore(font) > getScore(*best)))
                best = &font;
        return best;
    }

    // Reuses typefaces across draws, so the glyph cache stays effective
    static void loadTypeface(EmbeddedFont& font, std::string const& data);
    VZFont getFont(Style const& style) const;

    // Adds one line of text without a style, with its baseline at the origin. Returns its width
    static float addGlyphs(std::vector<Glyph>& glyphs, VZFont const& font, std::string const& text);

    // Collapse whitespace across adjacent runs unless xml:space preserves it.
    static void forEachCharacter(View text, bool& wasSpace, bool const preserve, auto const& emit)
    {
        while (!text.empty()) {
            size_t size = 1;
            while (size < text.size() && (text[size] & 0xc0) == 0x80)
                size++;
            auto c = take(text, size);
            if (c == "\n" || c == "\t")
                c = " ";
            if (c == "\r" || (c == " " && wasSpace && !preserve))
                continue;
            wasSpace = c == " ";
            emit(c);
        }
    }

    void addText(TextLayout& layout, Element const& e, Style const& style, float baselineShift = 0.0f, float const parentSize = 0.0f)
    {
        if (!canContinue() || style.display == "none") return;
        ScopedValue const scopedDepth(depth, depth + 1);

        auto const fontSize = style.getFontSize();
        auto const getList = [&](View const name, float const fullLength) { return getNumbers(e.get(name), fontSize, fullLength); };
        auto const x = getList("x", viewport.x), y = getList("y", viewport.y), dx = getList("dx", viewport.x), dy = getList("dy", viewport.y), rotate = getList("rotate", 1.0f);
        auto const numPositions = std::max({ x.size(), y.size(), dx.size(), dy.size(), rotate.size() });
        auto const font = getFont(style);
        auto const raise = style.baselineShift;
        baselineShift -= raise == "super" ? parentSize / 3.0f : raise == "sub" ? parentSize / -5.0f : getLength(raise, fontSize, fontSize);
        auto const shift = baselineShift + getBaseline(style, font);
        auto const letterSpacing = getLength(style.letterSpacing, fontSize, fontSize), wordSpacing = getLength(style.wordSpacing, fontSize, fontSize);
        auto const firstGlyph = layout.glyphs.size();

        size_t character = 0;
        auto const move = [&] {
            if (character < x.size() || character < y.size()) {
                layout.finishChunk();
                layout.position = { character < x.size() ? x[character] : layout.position.x, character < y.size() ? y[character] : layout.position.y };
            }
            layout.position += Point(character < dx.size() ? dx[character] : 0.0f, character < dy.size() ? dy[character] : 0.0f);
        };
        auto const addRun = [&](std::string const& text) {
            auto const first = layout.glyphs.size();
            auto width = addGlyphs(layout.glyphs, font, text), spacing = 0.0f;
            for (auto& glyph : std::span(layout.glyphs).subspan(first)) {
                glyph.style = &style;
                glyph.position = layout.position + Point(glyph.position.x + spacing, glyph.position.y + shift);
                glyph.rotation = rotate.empty() ? 0.0f : toRadians(rotate[std::min(character, rotate.size() - 1)]);
                spacing += letterSpacing + (glyph.isSpace ? wordSpacing : 0.0f);
            }
            layout.position.x += spacing + width;
        };

        // If there is nothing in it, it can still move what comes after it
        move();
        for (auto const& child : e.children) {
            if (!child.isText()) {
                if (child.tag == "tspan" || child.tag == "a" || child.tag == "textPath") {
                    auto& span = layout.spans.emplace_back(std::make_unique<Style>(getStyle(child, style)));
                    addText(layout, child, *span, baselineShift, fontSize);
                }
                continue;
            }

            // The last explicit position starts a run. Keep its kerning and ligatures.
            std::string text;
            forEachCharacter(child.text, layout.wasSpace, style.space == "preserve", [&](View const c) {
                if (character > 0 && character < numPositions)
                    move();
                if (character + 1 < numPositions)
                    addRun(std::string(c));
                else
                    text += c;
                ++character;
            });
            if (!text.empty())
                addRun(text);
        }

        auto const added = std::span(layout.glyphs).subspan(firstGlyph);
        if (auto const* target = e.tag == "textPath" ? find(e.get("href"), "path") : nullptr; target && !added.empty())
            putOnPath(layout, added, *target, e, fontSize);
    }

    void putOnPath(TextLayout& layout, std::span<Glyph> const glyphs, Element const& target, Element const& e, float const fontSize)
    {
        auto const targetStyle = getStyle(target);
        auto path = getShape(target, targetStyle).value_or(VZPath());
        path.applyTransform(getTransform(target, targetStyle));
        auto const length = getPathLength(path);
        layout.finishChunk();

        // The anchor is relative to the offset
        auto const width = glyphs.back().position.x + glyphs.back().width - glyphs.front().position.x;
        auto const start = getLength(e.get("startOffset"), fontSize, length) - glyphs.front().position.x - width * glyphs.front().anchor();
        auto const baseline = layout.position.y;
        for (auto& glyph : glyphs) {
            auto const middle = start + glyph.position.x + glyph.width * 0.5f;
            if (middle < 0.0f || middle > length) {
                glyph.isSpace = true;
                continue;
            }
            auto const before = getPointOnPath(path, std::max(0.0f, middle - 0.1f)), after = getPointOnPath(path, std::min(length, middle + 0.1f));
            glyph.rotation = std::atan2(after.y - before.y, after.x - before.x);
            glyph.position = getPointOnPath(path, middle) + Point(glyph.width * -0.5f, glyph.position.y - baseline).transformedBy(Transform::rotation(glyph.rotation));
        }
    }

    static float getBaseline(Style const& style, VZFont const& font)
    {
        auto const ascent = font.getAscent(), descent = font.getDescent(), size = font.getHeightInPoints();
        auto const baseline = style.baseline;
        return baseline == "middle" ? size * 0.26f : baseline == "central" ? (ascent - descent) * 0.5f : baseline == "hanging" ? ascent * 0.8f
            : baseline == "text-before-edge" || baseline == "text-top" || baseline == "before-edge" ? ascent
            : baseline == "text-after-edge" || baseline == "text-bottom" || baseline == "after-edge" || baseline == "ideographic" ? -descent : 0.0f;
    }

    static std::optional<Rect> getTextBounds(std::span<Glyph const> const glyphs)
    {
        std::optional<Rect> result;
        for (auto const& glyph : glyphs) {
            auto const ascent = glyph.font.getAscent(), descent = glyph.font.getDescent();
            auto const area = Rect(0.0f, -ascent, glyph.width, ascent + descent).transformedBy(Transform::rotation(glyph.rotation).translated(glyph.position));
            result = result ? result->getUnion(area) : area;
        }
        return result;
    }

    void drawText(VZGraphics& g, std::span<Glyph const> glyphs, BoundsFunction const& bounds)
    {
        auto const transform = g.state().transform;
        auto const scale = std::sqrt(std::abs(transform.getDeterminant()));
        std::vector<uint16_t> numbers;
        std::vector<Point> positions;
        while (!glyphs.empty()) {
            auto const& first = glyphs.front();
            auto const& style = *first.style;
            size_t count = 1;
            if (first.rotation == 0.0f)
                while (count < glyphs.size() && glyphs[count].style == first.style && glyphs[count].font == first.font && glyphs[count].rotation == 0.0f)
                    ++count;
            auto const run = glyphs.first(count);
            glyphs = glyphs.subspan(count);
            if (style.isHidden()) continue;

            VZPath outline;
            auto const hasStroke = !style.stroke.empty() && style.stroke != "none";
            auto const isLarge = first.font.getHeightInPoints() * scale > 1000.0f;
            numbers.clear();
            positions.clear();
            for (auto const& glyph : run) {
                if (glyph.isSpace || glyph.position.transformedBy(transform).getDistanceFromOrigin() > 1.0e6f)
                    continue;
                numbers.push_back(static_cast<uint16_t>(glyph.number));
                positions.push_back(first.rotation == 0.0f ? glyph.position : Point());
                if (hasStroke || isLarge)
                    glyph.addOutline(outline);
            }
            paint(g, style, bounds, [&](VZGraphics& target) {
                target.setFont(first.font);
                if (isLarge)
                    target.fillPath(outline);
                else if (!numbers.empty())
                    target.drawGlyphs(numbers, positions, first.rotation == 0.0f ? Transform() : Transform::rotation(first.rotation).translated(first.position));

                auto const thickness = first.font.getHeightInPoints() * 0.1f, ascent = first.font.getAscent();
                auto const& last = run.back();
                for (auto const& [name, offset] : { std::pair("underline", thickness * 0.5f), std::pair("line-through", ascent / -3.0f - thickness * 0.5f), std::pair("overline", -ascent) })
                    if (contains(style.textDecoration, name) && first.rotation == 0.0f)
                        target.fillRect(Rect(first.position.x, first.position.y + offset, last.position.x + last.width - first.position.x, thickness));
            }, [&](VZGraphics& target, VZStroke const& type) { target.strokePath(outline, type); });
        }
    }

    // The text of an HTML element
    void drawHTML(VZGraphics& g, Element const& e, Style const& parentStyle);

    static constexpr int maxDepth = 100, maxElements = 200000;

    VZGraphics::SVGOptions const options;
    VZFont const defaultFont; // without JUCE, text uses this if the image doesn't have its font
    bool const hasBlendModes;

    std::deque<std::string> strings; // that aren't literally in the document
    Element root;
    std::unordered_map<View, Element*> ids;
    std::vector<Rule> rules; // the most important ones are last
    using Timeline = std::unordered_map<View, std::vector<Keyframe>>;
    std::unordered_map<View, Timeline> keyframes;
    std::vector<Element*> animations;
    std::vector<EmbeddedFont> fonts;
    bool hasSize = false;

    Point viewport; // the size of the svg element that we're in, for percentages
    View contextFill = "none", contextStroke = "none"; // from the path that has the marker that we're in
    int depth = 0, numElements = 0;
};

void VZGraphics::drawSVG(VZString const& svg, SVGOptions const& options)
{
    auto const document = toStdString(svg);
    VZSVGPainter(document, options, state().font).draw(*this);
}
