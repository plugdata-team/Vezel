/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <algorithm>
#include <array>
#include <span>
#include <vector>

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
            addRectangles();
        else
            addPaths();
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

    // For a rectangle in pixels of the mask. Parts that don't fit get cut off halfway. A path only has one part
    Parts getColumns(float const left, float const right) const
    {
        return path.isEmpty() ? getParts(left, right, outside.left, inside.left, inside.right, outside.right) : getWhole(origin.x, width);
    }

    Parts getRows(float const top, float const bottom) const
    {
        return path.isEmpty() ? getParts(top, bottom, outside.top, inside.top, inside.bottom, outside.bottom) : getWhole(origin.y, height);
    }

    float getScale() const { return pixelScale * scale; } // pixels per point

    int getWidth() const
    {
        return width;
    }

    int getHeight() const
    {
        return height;
    }

    std::vector<float> const& getPixels() const
    {
        return alpha;
    }

    void clearPixels()
    {
        alpha = {};
    }

private:
    struct Border {
        int top = 0, left = 0, bottom = 0, right = 0;
    };

    static Parts getWhole(int const start, int const size)
    {
        return { { { static_cast<float>(-start), static_cast<float>(size - start), 0.0f, static_cast<float>(size) } } };
    }

    static Parts getParts(float const start, float const end, int const outsideStart, int const insideStart, int const insideEnd, int const outsideEnd)
    {
        auto const half = (end - start) * 0.5f, shift = static_cast<float>(insideStart - insideEnd) * 0.5f; // an offset makes one side longer
        auto const middle = static_cast<float>(outsideStart + insideStart), size = middle + 1.0f + static_cast<float>(insideEnd + outsideEnd);
        auto const depthStart = std::min(static_cast<float>(insideStart), half + shift), depthEnd = std::min(static_cast<float>(insideEnd), half - shift);
        return { { { start - outsideStart, start + depthStart, 0.0f, outsideStart + depthStart },
            { start + depthStart, end - depthEnd, middle + 0.5f, middle + 0.5f },
            { end - depthEnd, end + outsideEnd, size - outsideEnd - depthEnd, size } } };
    }

    void addRectangles()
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

        setSize(outside.left + outside.right + inside.left + inside.right + 1, outside.top + outside.bottom + inside.top + inside.bottom + 1);
        for (auto const& layer : layers)
            addRectangle(layer);
    }

    void addPaths()
    {
        constexpr float maxSize = 2048.0f; // when zooming in, larger ones become blurry
        auto const bounds = path.getBounds();
        scale = std::min(scale, maxSize / (std::max({ bounds.getWidth(), bounds.getHeight(), 1.0f }) * pixelScale));

        VZRectangle<float> area;
        for (auto const& layer : layers)
            area = area.getUnion(((bounds.expanded(layer.spread) + layer.offset) * getScale()).expanded(static_cast<float>(getRadius(layer) + 1)));

        auto const pixels = area.getSmallestIntegerContainer();
        origin = -pixels.getPosition();
        setSize(pixels.getWidth(), pixels.getHeight());
        for (auto const& layer : layers) {
            // The spread makes it larger from the middle
            auto const stretchX = bounds.getWidth() > 0.0f ? std::max(0.0f, 1.0f + 2.0f * layer.spread / bounds.getWidth()) : 1.0f;
            auto const stretchY = bounds.getHeight() > 0.0f ? std::max(0.0f, 1.0f + 2.0f * layer.spread / bounds.getHeight()) : 1.0f;
            auto const transform = VZTransform::scale(stretchX, stretchY, bounds.getCentreX(), bounds.getCentreY()).translated(layer.offset).scaled(getScale()).translated(origin);
            auto const shape = getBlurred(path, transform, width, height, getRadius(layer));
            for (size_t i = 0; i < shape.size(); i++)
                addLayer(alpha[i], shape[i] * layer.opacity);
        }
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

    void setSize(int const newWidth, int const newHeight)
    {
        width = newWidth;
        height = newHeight;
        alpha.assign(static_cast<size_t>(width) * height, 0.0f);
    }

    static void addLayer(float& alpha, float const added)
    {
        alpha += (1.0f - alpha) * added;
    }

    // Everything is the same as next to the corners, also further away from them, where a real shadow would become a bit darker
    void addRectangle(Layer const& layer)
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
            for (int i = 0; i < length; i++)
                positions.push_back(getPosition(std::min(i - first, last - i - 1)));
            return positions;
        };
        auto const columns = getPositions(width, outside.left, outside.right, layer.offset.x);
        auto const rows = getPositions(height, outside.top, outside.bottom, layer.offset.y);

        std::vector<float> row(size), edge(size);
        auto const getRow = [&](Position const& y, std::vector<float>& result) {
            auto const* line = pixels.data() + static_cast<size_t>(y.pixel) * size;
            for (int x = 0; x < size; x++)
                result[x] = line[x] + (line[x + size] - line[x]) * y.fraction;
        };
        auto const getPixel = [](std::vector<float> const& line, Position const& x) { return line[x.pixel] + (line[x.pixel + 1] - line[x.pixel]) * x.fraction; };

        for (int y = 0; y < height; y++) {
            getRow(rows[y], edge);
            auto const edgeAlpha = getPixel(edge, pastCorner);
            if (rows[y].isPastCorner)
                getRow(pastCorner, row);
            else
                row = edge;

            auto* result = alpha.data() + static_cast<size_t>(y) * width;
            for (int x = 0; x < width; x++) {
                auto const isEdge = columns[x].isPastCorner;
                auto const shadow = isEdge && !rows[y].isPastCorner ? edgeAlpha : getPixel(row, columns[x]);
                addLayer(result[x], (isEdge ? std::min(shadow, edgeAlpha) : shadow) * layer.opacity);
            }
        }
    }

    // Every pixel becomes the average of its surroundings, with weights that go down in a straight line
    static std::vector<float> getBlurred(VZPath const& path, VZTransform const& transform, int width, int height, int const radius)
    {
        auto const image = rasterize(path, transform, width, height);

        std::vector<float> pixels(static_cast<size_t>(width) * height), swapped(pixels.size());
        auto const scale = 1.0f / (255.0f * static_cast<float>((radius + 1) * (radius + 1)) * static_cast<float>((radius + 1) * (radius + 1)));
        VZImage::BitmapData const source(image, VZImage::BitmapData::readOnly);
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++)
                pixels[static_cast<size_t>(y) * width + x] = source.getLinePointer(y)[x];

        for (int direction = 0; direction < 2; direction++) {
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
    int width = 0, height = 0;
    std::vector<float> alpha;
    VZPoint<int> origin; // of the path
    Border outside, inside; // how far the shadow of a rectangle goes from every edge, on both sides of it
};
