/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <span>

// Text without JUCE. The typefaces say which glyphs to draw, and this puts them in the right place

static uint32_t getNextFontId()
{
    static std::atomic<uint32_t> lastId = 0;
    return ++lastId;
}

VZTypeface::VZTypeface(float const ascentToUse, float const descentToUse)
    : ascent(ascentToUse)
    , descent(descentToUse)
    , id(getNextFontId())
{
}

std::vector<VZTypeface::Glyph> const& VZTypeface::getGlyphs(std::u32string const& text)
{
    if (auto const found = lines.find(text); found != lines.end())
        return found->second;
    if (lines.size() >= 4096)
        lines.clear();
    return lines[text] = layOut(text);
}

static std::u32string decode(std::string const& text)
{
    std::u32string result;
    for (size_t i = 0; i < text.size();) {
        auto const first = static_cast<uint8_t>(text[i++]);
        if (first == '\n' || first == '\r')
            break;
        auto const numMore = first >= 0xf0 ? 3 : first >= 0xe0 ? 2 : first >= 0xc0 ? 1 : 0;
        char32_t character = first & (0x7f >> (numMore == 0 ? 0 : numMore + 1));
        for (int more = 0; more < numMore && i < text.size() && (text[i] & 0xc0) == 0x80; more++)
            character = character << 6 | static_cast<char32_t>(text[i++] & 0x3f);
        result += character;
    }
    return result;
}

static bool isSpace(char32_t const c)
{
    return c == '\t' || c == ' ' || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x202f || c == 0x205f || c == 0x3000;
}

namespace {
struct LaidOutLine {
    struct Glyph {
        char32_t character;
        int index;
        VZPoint<float> position;
        VZFont font;
        float width;
    };

    std::vector<Glyph> glyphs;
    float width = 0.0f;
};
}

static LaidOutLine layOut(VZFont const& font, std::u32string const& text)
{
    auto const size = font.getHeightInPoints(), width = size * font.getHorizontalScale();
    LaidOutLine line;
    for (auto const& glyph : font.getTypefacePtr()->getGlyphs(text)) {
        auto glyphFont = font;
        if (auto const& fallback = glyph.fallback) {
            glyphFont = VZFont(fallback, size * (fallback->ascent + fallback->descent)); // the same size in ems
            glyphFont.setHorizontalScale(font.getHorizontalScale());
        }
        line.glyphs.push_back({ text[glyph.character], glyph.index, { line.width + glyph.x * width, -glyph.y * size }, glyphFont, glyph.advance * width });
        line.width += glyph.advance * width;
    }
    return line;
}

// Returns the line with all glyphs at their place in the area, and the position where it starts
static std::pair<LaidOutLine, VZPoint<float>> layOut(VZGraphics::Text const& text)
{
    auto const& font = text.font;
    if (!font.getTypefacePtr())
        return {};

    auto const characters = decode(text.text);
    auto const maxWidth = text.area.getWidth() + 0.01f;
    auto line = layOut(font, characters);
    if (line.width > maxWidth) {
        // Some characters belong together, so it can only end where a glyph starts
        std::vector<size_t> lengths { 0 };
        for (auto const& glyph : font.getTypefacePtr()->getGlyphs(characters))
            lengths.push_back(glyph.character);
        std::ranges::sort(lengths);

        auto const& ellipsis = font.getTypefacePtr()->getGlyphs(U"\u2026");
        std::u32string const ending = !text.useEllipsis ? U"" : !ellipsis.empty() && ellipsis[0].index != 0 ? U"\u2026" : U"...";

        // The longest start of the text that fits. Lays it out again every time, because it can go in any direction
        size_t longest = 0;
        for (size_t end = lengths.size() - 1; longest < end;) {
            auto const middle = (longest + end + 1) / 2;
            if (layOut(font, characters.substr(0, lengths[middle]) + ending).width <= maxWidth)
                longest = middle;
            else
                end = middle - 1;
        }
        line = layOut(font, characters.substr(0, lengths[longest]) + ending);
    }

    auto const start = text.justification.appliedToRectangle({ line.width, font.getHeight() }, text.area).getPosition() + VZPoint<float>(0.0f, font.getAscent());
    for (auto& glyph : line.glyphs)
        glyph.position += start;
    return { std::move(line), start };
}

VZFont VZFont::withHeight(float const newHeight) const
{
    auto font = *this;
    font.height = newHeight;
    return font;
}

float VZFont::getHeightInPoints() const
{
    return typeface ? height / (typeface->ascent + typeface->descent) : height;
}

float VZFont::getAscent() const
{
    return typeface ? typeface->ascent * getHeightInPoints() : height * 0.8f;
}

float VZFont::getStringWidthFloat(VZString const& text) const
{
    return typeface ? layOut(*this, decode(text)).width : 0.0f;
}

VZFont VZGraphics::getDefaultFont()
{
    return {}; // nothing can find the fonts of the system
}

std::vector<VZGraphics::Glyph> VZGraphics::Text::layout(FindGlyph const& findGlyph) const
{
    std::vector<Glyph> result;
    auto const line = layOut(*this).first;
    for (auto const& [character, index, position, glyphFont, width] : line.glyphs) {
        if (isSpace(character))
            continue;
        auto const size = glyphFont.getHeightInPoints();
        result.push_back({ findGlyph(glyphFont, glyphFont.getTypefacePtr()->id, index), position.x, position.y, size * glyphFont.getHorizontalScale(), size });
    }
    return result;
}

std::vector<VZGraphics::Glyph> VZGraphics::GlyphRun::layout(FindGlyph const& findGlyph) const
{
    std::vector<Glyph> result;
    if (!font.getTypefacePtr())
        return result;

    auto const size = font.getHeightInPoints(), width = size * font.getHorizontalScale();
    for (size_t i = 0; i < numbers.size(); i++)
        result.push_back({ findGlyph(font, font.getTypefacePtr()->id, numbers[i]), positions[i].x, positions[i].y, width, size });
    return result;
}

void VZGraphics::drawUnderlinedText(VZString const& text, VZRectangle<float> const area, VZJustification const justification, bool const useEllipsis)
{
    auto const font = state().font;
    auto const [line, start] = layOut(Text { font, text, area, justification, useEllipsis, {} });

    // One call for every part with the same font
    std::vector<uint16_t> glyphs;
    std::vector<VZPoint<float>> positions;
    for (size_t i = 0; i < line.glyphs.size(); i++) {
        glyphs.push_back(static_cast<uint16_t>(line.glyphs[i].index));
        positions.push_back(line.glyphs[i].position);
        if (i + 1 == line.glyphs.size() || line.glyphs[i + 1].font != line.glyphs[i].font) {
            setFont(line.glyphs[i].font);
            drawGlyphs(glyphs, positions, {});
            glyphs.clear();
            positions.clear();
        }
    }
    setFont(font);

    auto const thickness = font.getDescent() * 0.3f;
    fillRect(VZRectangle<float>(start.x, start.y + thickness, line.width, thickness));
}

VZGraphics::GlyphShape VZGraphics::getGlyphShape(VZFont const& font, int const glyph)
{
    GlyphShape shape;
    auto const& typeface = *font.getTypefacePtr();
    shape.image = typeface.getImage(glyph, shape.imageArea);
    if (!shape.image.isValid())
        shape.outline = typeface.getOutline(glyph);
    return shape;
}

// For VZSVG.cpp
void VZSVGPainter::loadTypeface([[maybe_unused]] EmbeddedFont& font, [[maybe_unused]] std::string const& data)
{
#if VEZEL_FREETYPE
    static std::unordered_map<size_t, VZTypeface::Ptr> typefaces;
    if (typefaces.size() > 100)
        typefaces.clear();
    auto const [typeface, isNew] = typefaces.try_emplace(font.hash);
    if (isNew)
        typeface->second = VZTypeface::createFromData(data.data(), data.size());
    font.typeface = typeface->second;
#endif
}

VZFont VZSVGPainter::getFont(Style const& style) const
{
    auto typeface = defaultFont.getTypefacePtr();
    for (auto const family : split(style.fontFamily, ","))
        if (auto const* embedded = findEmbeddedFont(unquote(family), style)) {
            typeface = embedded->typeface;
            break;
        }
    return typeface ? VZFont(typeface, std::max(0.01f, style.getFontSize()) * (typeface->ascent + typeface->descent)) : VZFont();
}

float VZSVGPainter::addGlyphs(std::vector<Glyph>& glyphs, VZFont const& font, std::string const& text)
{
    if (!font.getTypefacePtr())
        return 0.0f;

    auto const line = layOut(font, decode(text));
    for (auto const& glyph : line.glyphs)
        glyphs.push_back({ nullptr, glyph.font, glyph.index, glyph.position, glyph.width, 0.0f, ::isSpace(glyph.character) });
    return line.width;
}

void VZSVGPainter::drawHTML(VZGraphics&, Element const&, Style const&)
{
    // This needs text on more than one line
}

#if VEZEL_FREETYPE
#    include <ft2build.h>
#    include FT_FREETYPE_H
#    include FT_OUTLINE_H
#    include <hb.h>
#    include <raqm.h>

// Marks, joiners and modifiers belong to the character before them
static bool isPartOfPrevious(std::u32string const& text, size_t const index)
{
    if (index == 0)
        return false;
    auto const c = text[index];
    auto const category = hb_unicode_general_category(hb_unicode_funcs_get_default(), c);
    return category == HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK || category == HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK || category == HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK
        || c == 0x200c || c == 0x200d || text[index - 1] == 0x200d || (c >= 0x1f3fb && c <= 0x1f3ff) || (c >= 0xe0020 && c <= 0xe007f);
}

static VZPath convertOutline(FT_Outline& outline, float const scale)
{
    struct Target {
        static Target& get(void* data) { return *static_cast<Target*>(data); }
        VZPoint<float> operator()(FT_Vector const* point) const { return { static_cast<float>(point->x) * scale, static_cast<float>(-point->y) * scale }; }

        float scale;
        VZPath path {};
    } target { scale };

    FT_Outline_Funcs const functions {
        [](FT_Vector const* to, void* data) {
            auto& t = Target::get(data);
            t.path.closeSubPath();
            t.path.startNewSubPath(t(to));
            return 0;
        },
        [](FT_Vector const* to, void* data) {
            auto& t = Target::get(data);
            t.path.lineTo(t(to));
            return 0;
        },
        [](FT_Vector const* control, FT_Vector const* to, void* data) {
            auto& t = Target::get(data);
            t.path.quadraticTo(t(control), t(to));
            return 0;
        },
        [](FT_Vector const* control1, FT_Vector const* control2, FT_Vector const* to, void* data) {
            auto& t = Target::get(data);
            t.path.cubicTo(t(control1), t(control2), t(to));
            return 0;
        },
        0, 0
    };
    FT_Outline_Decompose(&outline, &functions, &target);
    target.path.closeSubPath();
    return target.path;
}

// FreeType reads the font, and libraqm lays out text in any direction and script
class VZFreeTypeFont final : public VZTypeface {
public:
    explicit VZFreeTypeFont(FT_Face const fontFace, std::vector<uint8_t> fontData = {})
        : VZTypeface(static_cast<float>(fontFace->ascender) / fontFace->units_per_EM, static_cast<float>(-fontFace->descender) / fontFace->units_per_EM)
        , data(std::move(fontData))
        , face(fontFace)
    {
    }

    ~VZFreeTypeFont() override
    {
        FT_Done_Face(face);
    }

    static FT_Library getLibrary()
    {
        static FT_Library const library = [] {
            FT_Library result = nullptr;
            FT_Init_FreeType(&result);
            return result;
        }();
        return library;
    }

    void addFallback(Ptr const& typeface) override
    {
        auto const font = std::dynamic_pointer_cast<VZFreeTypeFont>(typeface);
        if (!font)
            return;
        fallbacks.push_back(font);
        lines.clear();
    }

    VZPath getOutline(int const glyph) const override
    {
        if (FT_Load_Glyph(face, static_cast<FT_UInt>(glyph), FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP) != 0 || face->glyph->format != FT_GLYPH_FORMAT_OUTLINE)
            return {};
        return convertOutline(face->glyph->outline, 1.0f / face->units_per_EM);
    }

    VZImage getImage(int const glyph, VZRectangle<float>& area) const override
    {
        if (!FT_HAS_COLOR(face))
            return {};

        setSize(128);
        auto const& bitmap = face->glyph->bitmap;
        if (FT_Load_Glyph(face, static_cast<FT_UInt>(glyph), FT_LOAD_COLOR | FT_LOAD_RENDER) != 0 || bitmap.pixel_mode != FT_PIXEL_MODE_BGRA || bitmap.width == 0 || bitmap.rows == 0)
            return {};

        VZImage const image(VZPixelFormat::ARGB, static_cast<int>(bitmap.width), static_cast<int>(bitmap.rows), false);
        VZImage::BitmapData const pixels(image, VZImage::BitmapData::writeOnly);
        for (int y = 0; y < pixels.height; y++)
            std::memcpy(pixels.getLinePointer(y), bitmap.buffer + static_cast<ptrdiff_t>(y) * bitmap.pitch, static_cast<size_t>(pixels.width) * 4);

        // FreeType puts Apple's emoji on the baseline, but they should be an eighth of an em lower
        auto const pixelsPerEm = static_cast<float>(face->size->metrics.y_ppem);
        auto const offset = FT_HAS_SBIX(face) ? pixelsPerEm / 8.0f : 0.0f;
        area = image.getBounds().toFloat().translated(static_cast<float>(face->glyph->bitmap_left), offset - static_cast<float>(face->glyph->bitmap_top)) / pixelsPerEm;
        return image;
    }

private:
    std::vector<Glyph> layOut(std::u32string const& text) const override
    {
        std::vector<Glyph> result;
        if (text.empty())
            return result;

        auto const fonts = getFonts(text);
        std::unique_ptr<raqm_t, decltype(&raqm_destroy)> const layout(raqm_create(), raqm_destroy);
        raqm_set_text(layout.get(), reinterpret_cast<uint32_t const*>(text.data()), text.size());
        raqm_set_par_direction(layout.get(), RAQM_DIRECTION_DEFAULT);
        raqm_set_freetype_load_flags(layout.get(), FT_LOAD_NO_HINTING | FT_LOAD_COLOR);
        for (size_t start = 0, end = 0; start < text.size(); start = end) {
            while (end < text.size() && fonts[end] == fonts[start])
                end++;
            auto const& font = fonts[start] ? *fonts[start] : *this;
            font.setSize(1024);
            raqm_set_freetype_face_range(layout.get(), font.face, start, end - start);
        }

        size_t num = 0;
        auto const* glyphs = raqm_layout(layout.get()) ? raqm_get_glyphs(layout.get(), &num) : nullptr;
        for (auto const& glyph : std::span(glyphs, num)) {
            auto const scale = 1.0f / (64.0f * glyph.ftface->size->metrics.x_ppem);
            result.push_back({ glyph.cluster, static_cast<int>(glyph.index), glyph.x_offset * scale, glyph.y_offset * scale, glyph.x_advance * scale, fonts[glyph.cluster] });
        }
        return result;
    }

    // Which fallback has each character, or nullptr for this font
    std::vector<std::shared_ptr<VZFreeTypeFont>> getFonts(std::u32string const& text) const
    {
        std::vector<std::shared_ptr<VZFreeTypeFont>> fonts(text.size());
        for (size_t i = 0; i < text.size(); i++) {
            if (isPartOfPrevious(text, i)) {
                fonts[i] = fonts[i - 1];
                continue;
            }

            auto const isUsable = [&](VZFreeTypeFont const& font, bool const mustHaveColour) { return FT_Get_Char_Index(font.face, text[i]) != 0 && (!mustHaveColour || FT_HAS_COLOR(font.face)); };
            auto const find = [&](bool const mustHaveColour) {
                if (isUsable(*this, mustHaveColour))
                    return true;
                auto const found = std::ranges::find_if(fallbacks, [&](auto const& fallback) { return isUsable(*fallback, mustHaveColour); });
                if (found != fallbacks.end())
                    fonts[i] = *found;
                return found != fallbacks.end();
            };

            // This asks for an emoji, even if the first font has a normal version
            auto const wantsColour = i + 1 < text.size() && text[i + 1] == 0xfe0f;
            if (!wantsColour || !find(true))
                find(false);
        }
        return fonts;
    }

    // Fonts with bitmaps only have a few sizes, this takes the smallest one that is large enough
    void setSize(int const pixelsPerEm) const
    {
        if (FT_IS_SCALABLE(face)) {
            FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(pixelsPerEm));
            return;
        }

        int best = 0;
        for (int i = 1; i < face->num_fixed_sizes; i++) {
            auto const size = face->available_sizes[i].y_ppem, bestSize = face->available_sizes[best].y_ppem, wanted = static_cast<FT_Pos>(pixelsPerEm) * 64;
            if (bestSize < wanted ? size > bestSize : size >= wanted && size < bestSize)
                best = i;
        }
        FT_Select_Size(face, best);
    }

    std::vector<uint8_t> const data; // FreeType reads from this
    FT_Face const face;
    std::vector<std::shared_ptr<VZFreeTypeFont>> fallbacks;
};

VZTypeface::Ptr VZTypeface::createFromFile(std::string const& path, int const faceIndex)
{
    FT_Face face = nullptr;
    if (FT_New_Face(VZFreeTypeFont::getLibrary(), path.c_str(), faceIndex, &face) != 0)
        return nullptr;
    return std::make_shared<VZFreeTypeFont>(face);
}

VZTypeface::Ptr VZTypeface::createFromData(void const* const data, size_t const size, int const faceIndex)
{
    std::vector<uint8_t> copy(static_cast<uint8_t const*>(data), static_cast<uint8_t const*>(data) + size);
    FT_Face face = nullptr;
    if (FT_New_Memory_Face(VZFreeTypeFont::getLibrary(), copy.data(), static_cast<FT_Long>(size), faceIndex, &face) != 0)
        return nullptr;
    return std::make_shared<VZFreeTypeFont>(face, std::move(copy));
}
#endif
