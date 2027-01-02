/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <cstring>
#include <fstream>
#include <iterator>
#include <zlib.h>

// What VZTypes.h needs without JUCE

// For VZEffects.cpp
static VZImage rasterize(VZPath const& path, VZTransform const& transform, int const width, int const height)
{
    VZImage image(VZPixelFormat::SingleChannel, width, height, true);
    VZImage::BitmapData const pixels(image, VZImage::BitmapData::writeOnly);
    VZLineEncoder lines(0.1f);
    lines.flatten(path, transform);
    VZRasterizer().fill<false>({ width, height }, !path.isUsingNonZeroWinding(), [&](auto const& add) { lines.forEachSegment([&](float const x1, float const y1, float const x2, float const y2) { add({ x1, y1 }, { x2, y2 }); }); },
        [&](int const y, int const x, int const num, uint8_t const* coverage, bool const isRun) {
            for (int i = 0; i < num; i++)
                *pixels.getPixelPointer(x + i, y) = coverage[isRun ? 0 : i];
        });
    return image;
}

static constexpr float circleControl = 0.5522848f; // for a quarter of a circle with one curve

void VZPath::addRoundedRectangle(VZRectangle<float> const& area, float const cornerSize)
{
    auto const left = area.getX(), top = area.getY(), right = area.getRight(), bottom = area.getBottom();
    auto const width = std::min(cornerSize, area.getWidth() * 0.5f), height = std::min(cornerSize, area.getHeight() * 0.5f);
    auto const x = width * (1.0f - circleControl), y = height * (1.0f - circleControl);
    startNewSubPath(left, top + height);
    cubicTo(left, top + y, left + x, top, left + width, top);
    lineTo(right - width, top);
    cubicTo(right - x, top, right, top + y, right, top + height);
    lineTo(right, bottom - height);
    cubicTo(right, bottom - y, right - x, bottom, right - width, bottom);
    lineTo(left + width, bottom);
    cubicTo(left + x, bottom, left, bottom - y, left, bottom - height);
    closeSubPath();
}

void VZPath::addEllipse(VZRectangle<float> const& area)
{
    auto const centre = area.getCentre();
    auto const width = area.getWidth() * 0.5f, height = area.getHeight() * 0.5f, x = width * circleControl, y = height * circleControl;
    startNewSubPath(centre.x, area.getY());
    cubicTo(centre.x + x, area.getY(), area.getRight(), centre.y - y, area.getRight(), centre.y);
    cubicTo(area.getRight(), centre.y + y, centre.x + x, area.getBottom(), centre.x, area.getBottom());
    cubicTo(centre.x - x, area.getBottom(), area.getX(), centre.y + y, area.getX(), centre.y);
    cubicTo(area.getX(), centre.y - y, centre.x - x, area.getY(), centre.x, area.getY());
    closeSubPath();
}

void VZPath::addPath(VZPath const& other, VZTransform const& transform)
{
    auto copy = other;
    copy.applyTransform(transform);
    for (auto const& element : copy.elements) {
        elements.push_back(element);
        include(element, elements.size() == 1);
    }
}

void VZPath::applyTransform(VZTransform const& transform)
{
    for (size_t i = 0; i < elements.size(); i++) {
        for (auto& point : std::span(elements[i].points).first(getNumPoints(elements[i].type)))
            point = point.transformedBy(transform);
        include(elements[i], i == 0);
    }
}

void VZGradient::createLookupTable(VZColour::Premultiplied* const table, int const numEntries) const
{
    size_t next = 1;
    for (int i = 0; i < numEntries; i++) {
        auto const position = static_cast<double>(i) / (numEntries - 1);
        while (next + 1 < stops.size() && stops[next].first < position)
            next++;
        auto const& [start, colour1] = stops[next - 1];
        auto const& [end, colour2] = stops[std::min(next, stops.size() - 1)];
        auto const proportion = end > start ? std::clamp((position - start) / (end - start), 0.0, 1.0) : 1.0;
        auto const a = colour1.getPixelARGB(), b = colour2.getPixelARGB();
        auto const mix = [&](uint8_t const from, uint8_t const to) { return static_cast<uint8_t>(from + (to - from) * proportion + 0.5); };
        table[i] = { mix(a.blue, b.blue), mix(a.green, b.green), mix(a.red, b.red), mix(a.alpha, b.alpha) };
    }
}

VZImage::BitmapData::BitmapData(VZImage const& image, VZRectangle<int> const area, ReadWriteMode const mode)
    : data(image.pixels->data.data() + static_cast<ptrdiff_t>(area.getY()) * image.pixels->lineStride + static_cast<ptrdiff_t>(area.getX()) * image.pixels->pixelStride)
    , pixelFormat(image.format)
    , lineStride(image.pixels->lineStride)
    , pixelStride(image.pixels->pixelStride)
    , width(area.getWidth())
    , height(area.getHeight())
{
    if (mode != readOnly)
        image.pixels->textures.clear();
}

VZImage VZImage::fromRGBA(int const width, int const height, uint8_t const* pixels)
{
    VZImage image(VZPixelFormat::ARGB, width, height, false);
    BitmapData const target(image, BitmapData::writeOnly);
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++, pixels += 4) {
            auto const pixel = VZColour(pixels[0], pixels[1], pixels[2], pixels[3]).getPixelARGB();
            std::memcpy(target.getPixelPointer(x, y), &pixel, sizeof(pixel));
        }
    return image;
}

VZImage VZImage::convertedToFormat(VZPixelFormat const newFormat) const
{
    if (!isValid())
        return {};

    VZImage result(newFormat, getWidth(), getHeight(), false);
    if (newFormat == format) {
        result.pixels->data = pixels->data;
        return result;
    }

    BitmapData const source(*this, BitmapData::readOnly), target(result, BitmapData::writeOnly);
    for (int y = 0; y < source.height; y++)
        for (int x = 0; x < source.width; x++)
            if (newFormat == VZPixelFormat::SingleChannel)
                *target.getPixelPointer(x, y) = source.getPixelPointer(x, y)[3];
            else
                std::memset(target.getPixelPointer(x, y), *source.getPixelPointer(x, y), 4);
    return result;
}

VZTexture::Ptr VZGraphicsContext::getTexture(VZImage const& image, int const flags, bool const alphaOnly)
{
    auto const isAlphaOnly = alphaOnly || image.isSingleChannel();
    auto const create = [&](bool const shouldCopy) { return std::make_shared<VZTexture>(renderer, isAlphaOnly && !image.isSingleChannel() ? image.convertedToFormat(VZPixelFormat::SingleChannel) : image, flags, shouldCopy); };
    if (!renderer)
        return create(copyImages);

    auto& textures = image.pixels->textures;
    for (auto const& [texture, textureFlags] : textures)
        if (textureFlags == flags && texture->belongsTo(renderer) && texture->isAlphaOnly() == isAlphaOnly)
            return texture;

    std::erase_if(textures, [](auto const& item) { return item.first->isLost(); });
    return textures.emplace_back(create(true), flags).first; // the image itself would keep a reference to itself
}

// For VZSVGRenderer.cpp
static std::string encodePNG(VZImage const& image)
{
    VZImage::BitmapData const pixels(image, VZImage::BitmapData::readOnly);
    std::string rows;
    for (int y = 0; y < pixels.height; y++) {
        rows += '\0'; // no filter
        for (int x = 0; x < pixels.width; x++) {
            auto const* pixel = pixels.getPixelPointer(x, y);
            auto const isMask = pixels.pixelFormat == VZPixelFormat::SingleChannel;
            auto const alpha = pixel[isMask ? 0 : 3];
            for (int channel = 2; channel >= 0; channel--)
                rows += static_cast<char>(isMask ? 255 : alpha == 0 ? 0 : std::min(255, (pixel[channel] * 255 + alpha / 2) / alpha));
            rows += static_cast<char>(alpha);
        }
    }

    auto compressedSize = compressBound(static_cast<uLong>(rows.size()));
    std::string compressed(compressedSize, '\0');
    compress(reinterpret_cast<Bytef*>(compressed.data()), &compressedSize, reinterpret_cast<Bytef const*>(rows.data()), static_cast<uLong>(rows.size()));
    compressed.resize(compressedSize);

    auto const getBytes = [](uint32_t const value) {
        return std::string { static_cast<char>(value >> 24), static_cast<char>(value >> 16), static_cast<char>(value >> 8), static_cast<char>(value) };
    };
    auto const getChunk = [&](std::string const& type, std::string const& data) {
        auto const content = type + data;
        return getBytes(static_cast<uint32_t>(data.size())) + content + getBytes(static_cast<uint32_t>(crc32(0, reinterpret_cast<Bytef const*>(content.data()), static_cast<uInt>(content.size()))));
    };
    auto const header = getBytes(static_cast<uint32_t>(pixels.width)) + getBytes(static_cast<uint32_t>(pixels.height)) + std::string("\x08\x06\0\0\0", 5); // RGBA with 8 bits per channel
    return "\x89PNG\r\n\x1a\n" + getChunk("IHDR", header) + getChunk("IDAT", compressed) + getChunk("IEND", {});
}

// For VZSVG.cpp
std::optional<std::string> VZSVGPainter::loadFile(std::string const& path) const
{
    auto const folder = options.folder.lexically_normal(), file = (folder / std::u8string(path.begin(), path.end())).lexically_normal();
    auto const relative = file.lexically_relative(folder);
    if (folder.empty() || relative.empty() || *relative.begin() == "..")
        return std::nullopt;

    std::ifstream stream(file, std::ios::binary);
    return stream ? std::optional(std::string(std::istreambuf_iterator(stream), {})) : std::nullopt;
}

VZImage VZSVGPainter::loadImage(std::string const& data) const
{
    return options.loadImage ? options.loadImage(data) : VZImage();
}

// There's nothing that can draw it to an image, so this draws the tile again and again behind a mask
void VZSVGPainter::fillWithPattern(VZGraphics& g, VZImage&, Rect const& area, Transform const& transform, float const opacity, DrawFunction const& drawTile, DrawFunction const& draw)
{
    auto const drawMask = [&](VZGraphics& target) {
        target.setColour(VZColours::white);
        draw(target);
    };
    auto const shape = VZEffectDrawing::recordSource(g, drawMask).area.getIntersection(g.getClipBounds().toFloat());
    if (shape.isEmpty() || !isUsable(transform))
        return;

    auto const visible = (shape.transformedBy(transform.inverted()) - area.getPosition());
    auto const left = std::floor(visible.getX() / area.getWidth()), right = std::ceil(visible.getRight() / area.getWidth());
    auto const top = std::floor(visible.getY() / area.getHeight()), bottom = std::ceil(visible.getBottom() / area.getHeight());
    if ((right - left) * (bottom - top) > 200000.0f)
        return;

    auto const tile = g.record(drawTile, transform.followedBy(g.state().transform));
    g.drawMasked([&](VZGraphics& target) {
        target.addTransform(transform);
        target.beginTransparencyLayer(opacity);
        // Adding 1 to a large position can give the same number
        for (auto row = 0.0f; row < bottom - top && left < right; row++)
            for (auto column = 0.0f; column < right - left; column++) {
                VZGraphics::ScopedSaveState const state(target);
                target.addTransform(Transform::translation(area.getX() + (left + column) * area.getWidth(), area.getY() + (top + row) * area.getHeight()));
                target.reduceClipRegion(area.withZeroOrigin());
                target.addDraw(area.withZeroOrigin(), VZGraphics::DrawCall::DrawRecording, tile);
            }
        target.endTransparencyLayer();
    }, drawMask, shape);
}
