/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

// CPU implementation of Vezel's built-in shaders. Paths arrive as edges, pixels are
// premultiplied BGRA, and custom shaders are unsupported.
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <future>
#include <optional>
#include <span>
#include <thread>
#include <unordered_map>
#include <vector>

class SoftwareBackend final : public VZBackend {
public:
    // Without a number it leaves half of the processor to others. More than 4 threads gain less and less
    explicit SoftwareBackend(int const numThreads = 0)
        : workers(static_cast<size_t>(numThreads > 0 ? numThreads : std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 4)))
    {
        usesEdges = true;
    }

    // Draws into these pixels, on top of what's there. The top row comes first
    void setFramebuffer(void* pixels, int width, int height, int bytesPerRow)
    {
        screen = { static_cast<uint8_t*>(pixels), bytesPerRow, width, height };
        framebufferBounds = { width, height };
    }

    // A copy of the framebuffer
    VZImage getImage() const
    {
        VZImage image(VZPixelFormat::ARGB, std::max(1, screen.width), std::max(1, screen.height), true);
        VZImage::BitmapData const pixels(image, VZImage::BitmapData::writeOnly);
        for (int y = 0; y < screen.height; y++)
            std::memcpy(pixels.getLinePointer(y), screen.get(0, y), static_cast<size_t>(screen.width) * 4);
        return image;
    }

    void createImage(int image, VZPixelFormat format, int width, int height, int flags, void const* data) override
    {
        auto& texture = textures[image];
        texture = { width, height, format == VZPixelFormat::SingleChannel ? 1 : 4, (flags & VZImageFlags::Repeat) != 0 };
        texture.pixels.assign(static_cast<size_t>(width) * height * texture.channels, 0);
        if (data)
            updateImage(image, 0, 0, width, height, getBytesPerRow(format, width), data);
    }

    void updateImage(int image, int x, int y, int width, int height, int bytesPerRow, void const* data) override
    {
        auto& texture = textures[image];
        auto const* source = static_cast<uint8_t const*>(data);
        for (int row = 0; row < height; row++) {
            auto const offset = (static_cast<size_t>(y + row) * texture.width + x) * texture.channels;
            std::memcpy(texture.pixels.data() + offset, source + static_cast<ptrdiff_t>(row) * bytesPerRow, static_cast<size_t>(width) * texture.channels);
        }
    }

    void deleteImage(int image) override { textures.erase(image); }

    bool createFramebuffer(int width, int height) override
    {
        owned.assign(static_cast<size_t>(width) * height * 4, 0);
        setFramebuffer(owned.data(), width, height, width * 4);
        return true;
    }

    void present(int, int, float, VZColour) override { } // use getImage(), or your own pixels

    void beginFrame(float width, float height, bool clear) override
    {
        viewSize[0] = width;
        viewSize[1] = height;
        if (clear)
            for (int y = 0; y < screen.height; y++)
                std::memset(screen.get(0, y), 0, static_cast<size_t>(screen.width) * 4);
    }

    void endFrame(std::span<VZRectangle<int> const> areas) override
    {
        if (masks.size() > 8192 || maskBytes > 8 * 1024 * 1024) {
            masks.clear();
            maskBytes = 0;
        }
        if (std::ranges::any_of(passes, [](Pass const& pass) { return !pass.isEmpty(); })) {
            arrange(areas);
            drawLayers([&](Pass const& pass, bool) {
                auto& texture = textures[pass.image];
                target = { texture.pixels.data(), texture.width * 4, texture.width, pass.rows.getHeight() }; // it can be higher than this frame needs
                std::memset(target.data, 0, static_cast<size_t>(target.bytesPerRow) * target.height);
                drawBatches(pass, { target.width, target.height });
                drawShapes();
            });
            target = screen;
            for (auto const& area : areas)
                drawBatches(passes.front(), area);
            drawShapes();
        }
        clearBatches();
        uniformData.clear();
    }

    void beginTimer() override { }
    void endTimer() override { }
    std::optional<double> getTimerResult() override { return 0.0; }

private:
    using Point = VZPoint<float>;
    using Area = VZRectangle<int>;
    using Transform = VZTransform;

    // Packed ARGB. Work on the red/blue and alpha/green pairs in parallel.
    static constexpr uint32_t pairs = 0x00ff00ff;

    // Every channel times a number from 0 to 255, divided by 255
    static uint32_t scale(uint32_t colour, uint32_t by)
    {
        auto const divide = [](uint32_t v) { return ((v + 0x00010001 + ((v >> 8) & pairs)) >> 8) & pairs; };
        return divide((colour & pairs) * by + 0x007f007f) | divide(((colour >> 8) & pairs) * by + 0x007f007f) << 8;
    }

    // Interpolate with an eight-bit fractional weight (0 to 256).
    static uint32_t mix(uint32_t a, uint32_t b, uint32_t t)
    {
        auto const interpolate = [t](uint32_t x, uint32_t y) { return (x & pairs) * (256 - t) + (y & pairs) * t + 0x00800080; };
        return ((interpolate(a, b) >> 8) & pairs) | (interpolate(a >> 8, b >> 8) & ~pairs);
    }

    static uint32_t over(uint32_t source, uint32_t destination) { return source + scale(destination, 255 - (source >> 24)); }

    static uint32_t premultiply(VZColour colour) { return std::bit_cast<uint32_t>(colour.getPixelARGB()); }
    static uint32_t toByte(float value) { return static_cast<uint32_t>(value * 255.0f + 0.5f); }
    static float getLength(float x, float y) { return std::sqrt(x * x + y * y); } // std::hypot() is a lot slower
    static uint32_t load(uint8_t const* pixel)
    {
        uint32_t value;
        std::memcpy(&value, pixel, 4);
        return value;
    }
    static Point centre(int x, int y) { return { x + 0.5f, y + 0.5f }; }

    struct Target {
        uint8_t* data = nullptr;
        int bytesPerRow = 0, width = 0, height = 0;
        uint8_t* get(int x, int y) const { return data + static_cast<ptrdiff_t>(y) * bytesPerRow + x * 4; }
    };

    struct Texture {
        int width = 0, height = 0, channels = 4;
        bool repeat = false;
        std::vector<uint8_t> pixels {};

        int wrap(int v, int size) const { return repeat ? (v % size + size) % size : std::clamp(v, 0, size - 1); }
        uint8_t const* getRow(int y) const { return pixels.data() + static_cast<size_t>(wrap(y, height)) * width * channels; }

        uint32_t get(int x, int y) const { return load(getRow(y) + static_cast<size_t>(wrap(x, width)) * 4); }

        // Texel centres are at half-integers. Weights have eight fractional bits.
        static std::pair<int, uint32_t> axis(float position)
        {
            position -= 0.5f;
            auto const start = std::floor(position);
            return { static_cast<int>(start), static_cast<uint32_t>((position - start) * 256.0f) };
        }

        // Interpolates between two rows
        struct Sampler {
            Texture const& texture;
            uint8_t const *top, *bottom;
            uint32_t weight;

            uint32_t getColour(float const position) const
            {
                auto const [x, fraction] = axis(position);
                auto const left = static_cast<size_t>(texture.wrap(x, texture.width)) * 4, right = static_cast<size_t>(texture.wrap(x + 1, texture.width)) * 4;
                // All channels at once, with 16 bits for each
                constexpr uint64_t channels = 0x00ff00ff00ff00ff;
                auto const spread = [](uint64_t colour) { return (colour | colour << 24) & channels; };
                auto const interpolate = [](uint64_t from, uint64_t to, uint64_t amount) { return ((from * (256 - amount) + to * amount + 0x0080008000800080) >> 8) & channels; };
                auto const row = [&](uint8_t const* pixels) { return interpolate(spread(load(pixels + left)), spread(load(pixels + right)), fraction); };
                auto const colour = interpolate(row(top), row(bottom), weight);
                return static_cast<uint32_t>(colour | colour >> 24);
            }

            // For single-channel images round only once, after both interpolations
            uint32_t getAlpha(float const position) const
            {
                auto const [x, fraction] = axis(position);
                auto const left = texture.wrap(x, texture.width), right = texture.wrap(x + 1, texture.width);
                auto const row = [&](uint8_t const* pixels) { return pixels[left] * (256 - fraction) + pixels[right] * fraction; };
                return (row(top) * (256 - weight) + row(bottom) * weight + 32768) >> 16;
            }
        };

        Sampler getSampler(float const position) const
        {
            auto const [y, weight] = axis(position);
            return { *this, getRow(y), getRow(y + 1), weight };
        }
    };

    // Coverage of a small shape, relative to its whole-pixel translation.
    struct Mask {
        Area bounds;
        std::vector<uint8_t> pixels;
        uint8_t* get(int x, int y) { return pixels.data() + static_cast<size_t>(y) * bounds.getWidth() + x; }
    };

    struct Shade {
        Uniforms const& uniforms;
        Texture const* texture;
        VZPaintType type;
        VZBlendMode blendMode;
        uint32_t colour, other;
        Transform toPixels, scissor, paint; // the last two map pixels to local coordinates
        Transform fromPixels {}; // only for quads
    };

    // Something to draw in these pixels
    struct Shape {
        Area area;
        int shade;
        int numEdges; // 0 if it's a quad
        VZPathPoint const* points;
        uint8_t const* coverage = nullptr; // from a mask, for the first pixel
        int bytesPerRow = 0;
    };

    struct NewMask {
        Mask& mask;
        std::span<VZPathPoint const> edges;
        Transform transform;
        bool isEvenOdd;
    };

    // What every thread has for itself
    struct Worker {
        VZRasterizer rasterizer;
        std::vector<uint32_t> colours; // space for one row
        std::vector<uint8_t> clipped;
    };

    void resizePoints(int capacity) override
    {
        std::vector<VZPathPoint> larger(static_cast<size_t>(capacity));
        movePoints(larger.data(), capacity);
        memory.swap(larger);
    }

    std::pair<Uniforms&, int> addUniforms(Batch&) override
    {
        return { uniformData.emplace_back(), static_cast<int>(uniformData.size() - 1) };
    }

    void drawOpaque(int, int) override { jassertfalse; } // No depth pass on the CPU

    void setScissor(Area area) override { clip = area.getIntersection({ target.width, target.height }); }

    void prepareToDraw(Batch const& batch) override
    {
        auto const found = textures.find(batch.image);
        texture = found != textures.end() ? &found->second : nullptr;
    }

    // Only collects the shapes, drawShapes() does the rest
    void draw(Batch const& batch) override
    {
        forEachGeometry(batch, [&](VZGeometry const& geometry, int uniforms, int firstPoint) {
            auto shade = getShade(uniformData[static_cast<size_t>(uniforms)], batch.blendMode);
            using enum VZPaintType;
            auto const type = shade.type;
            if (batch.effect >= 0) {
                drawShapes();
                return drawEffect(effects[static_cast<size_t>(batch.effect)], batch.image, shade, geometry.bounds);
            }
            if (type >= Custom)
                return;
            if (!texture && (type == Image || type == AlphaImage || type == PixelImage || type == ColourRamp || type == ConicalRamp || type == Layer || type == Shadow))
                return;

            auto const* points = memory.data() + firstPoint + geometry.getFirstPoint(0);
            if (geometry.kind == VZGeometry::Kind::Edges) {
                addEdges(shade, geometry, points);
            } else if (geometry.kind == VZGeometry::Kind::Quads) {
                shade.fromPixels = shade.toPixels.inverted();
                for (int i = 0; i < geometry.numParts; i++)
                    addQuad(shade, points + i * 2);
            }
            shades.push_back(shade);
        });
    }

    void addShape(Shape const& shape)
    {
        if (shape.area.isEmpty())
            return;
        auto const last = static_cast<size_t>((shape.area.getBottom() - 1) / rowsPerBand);
        bands.resize(std::max(bands.size(), last + 1));
        for (auto i = static_cast<size_t>(shape.area.getY() / rowsPerBand); i <= last; i++)
            bands[i].push_back(shape);
        numPixels += static_cast<size_t>(shape.area.getWidth()) * shape.area.getHeight();
    }

    // Every thread takes the next band of rows. Pixels don't need their neighbours, so the result doesn't depend on who draws them
    void drawShapes()
    {
        for (auto& worker : workers) {
            worker.colours.resize(std::max(worker.colours.size(), static_cast<size_t>(target.width)));
            worker.clipped.resize(worker.colours.size());
        }
        constexpr size_t masksPerTask = 32;
        run((newMasks.size() + masksPerTask - 1) / masksPerTask, [&](Worker& worker, size_t i) {
            for (auto j = i * masksPerTask; j < std::min(newMasks.size(), (i + 1) * masksPerTask); j++)
                fillMask(worker.rasterizer, newMasks[j]);
        });
        run(bands.size(), [&](Worker& worker, size_t i) {
            auto const first = static_cast<int>(i) * rowsPerBand, end = std::min(first + rowsPerBand, target.height);
            for (auto const& shape : bands[i])
                drawShape(worker, shape, std::max(shape.area.getY(), first), std::min(shape.area.getBottom(), end));
            bands[i].clear();
        });
        newMasks.clear();
        shades.clear();
        numPixels = 0;
    }

    // Calls the function for every number below the count, on several threads if it takes longer than starting them
    void run(size_t const count, auto const& function)
    {
        std::atomic<size_t> next = 0;
        auto const work = [&](Worker& worker) {
            for (auto i = next++; i < count; i = next++)
                function(worker, i);
        };
        std::vector<std::future<void>> others; // at the end this waits for them
        if (numPixels > 50000)
            for (size_t i = 1; i < std::min(workers.size(), count); i++)
                others.push_back(std::async(work, std::ref(workers[i])));
        work(workers.front());
    }

    void drawShape(Worker& worker, Shape const& shape, int const first, int const end) const
    {
        auto const& shade = shades[static_cast<size_t>(shape.shade)];
        auto const& area = shape.area;
        if (shape.coverage) {
            for (int y = first; y < end; y++)
                blendSpan(worker, shade, y, area.getX(), area.getWidth(), shape.coverage + static_cast<ptrdiff_t>(y - area.getY()) * shape.bytesPerRow, false);
        } else if (shape.numEdges > 0) {
            fill(worker.rasterizer, { area.getX(), first, area.getWidth(), end - first }, { shape.points, static_cast<size_t>(shape.numEdges) }, shade.toPixels, shade.uniforms.lineLength != 0.0f,
                [&](int y, int x, int n, uint8_t const* coverage, bool isRun) { blendSpan(worker, shade, y, x, n, coverage, isRun); });
        } else {
            drawQuad(worker, shade, shape, first, end);
        }
    }

    Shade getShade(Uniforms const& u, VZBlendMode const blendMode) const
    {
        // The GPU receives several paint types as images with the real type in the last colour.
        auto type = static_cast<VZPaintType>(u.type);
        auto const subtype = u.colours[3].getARGB();
        if (type == VZPaintType::Image && subtype != 0)
            type = static_cast<VZPaintType>(subtype);

        auto const matrix = [](float const (&m)[6]) { return Transform(m[0], m[1], m[2], m[3], m[4], m[5]); };
        auto const width = getPixelWidth(), height = getPixelHeight();
        auto const toView = Transform::scale(width, height).translated(-u.layerOffset[0], -u.layerOffset[1]);
        auto const toPixels = matrix(u.transform).translated(u.layerOffset[0], u.layerOffset[1]).scaled(1.0f / width, 1.0f / height);
        return { u, texture, type, blendMode, premultiply(u.colours[0]), premultiply(u.colours[1]), toPixels,
            toView.followedBy(matrix(u.scissorTransform)), toView.followedBy(matrix(u.paintTransform)) };
    }

    static bool isUpright(Transform const& t) { return t.mat01 == 0.0f && t.mat10 == 0.0f && t.mat00 > 0.0f && t.mat11 > 0.0f; }

    static float getDistance(Point p, float const (&extent)[2], float radius)
    {
        auto const x = std::abs(p.x) - (extent[0] - radius), y = std::abs(p.y) - (extent[1] - radius);
        auto const outerX = std::max(x, 0.0f), outerY = std::max(y, 0.0f);
        return std::min(std::max(x, y), 0.0f) + std::sqrt(outerX * outerX + outerY * outerY) - radius;
    }

    // Half the width of a rounded rectangle at this height, with this much left out on every side
    static float getInnerWidth(float const (&extent)[2], float radius, float const y, float const inset)
    {
        radius = std::max(radius - inset, 0.0f);
        auto const fromCorner = std::max(std::abs(y) - (extent[1] - inset - radius), 0.0f);
        return fromCorner > radius ? -1.0f : extent[0] - inset - radius + std::sqrt(radius * radius - fromCorner * fromCorner);
    }

    // Turns the distance to an edge into 1 inside and 0 outside, with a pixel of antialiasing in between
    static float getEdge(float distance, float pixel) { return std::clamp(0.5f - distance / std::max(pixel, 2.0e-6f), 0.0f, 1.0f); }

    static float getScissorCoverage(Shade const& shade, int x, int y)
    {
        auto const& u = shade.uniforms;
        auto const& t = shade.scissor;
        auto const p = centre(x, y).transformedBy(t);
        auto const stepX = getLength(t.mat00, t.mat01), stepY = getLength(t.mat10, t.mat11);
        if (u.scissorRadius > 0.0f)
            return getEdge(getDistance(p, u.scissorExtent, u.scissorRadius), stepX);
        return getEdge(std::abs(p.x) - u.scissorExtent[0], stepX) * getEdge(std::abs(p.y) - u.scissorExtent[1], stepY);
    }

    struct Columns {
        int start, end;
        int getLength() const { return end - start; }
    };

    // Integer columns in the inclusive interval [first, last], clipped to [left, right).
    static Columns columns(float first, float last, int left, int right)
    {
        auto const start = std::ceil(std::clamp(first, static_cast<float>(left), static_cast<float>(right)));
        auto const end = std::floor(std::clamp(last, start - 1.0f, static_cast<float>(right - 1))) + 1.0f;
        return { static_cast<int>(start), static_cast<int>(end) };
    }

    // Pixels with full scissor coverage need no per-pixel clip test.
    static Columns getUnclipped(Shade const& shade, int y, int left, int right)
    {
        auto const& u = shade.uniforms;
        if (u.scissorRadius < 0.0f)
            return { left, right };

        auto const& t = shade.scissor;
        auto const row = (y + 0.5f) * t.mat11 + t.mat12;
        if (!isUpright(t) || std::abs(row) > u.scissorExtent[1] - t.mat11 * 0.5f + 1.0e-4f)
            return {};

        auto const inside = getInnerWidth(u.scissorExtent, u.scissorRadius, row, t.mat00 * 0.5f - 1.0e-4f);
        return columns((-inside - t.mat02) / t.mat00 - 0.5f, (inside - t.mat02) / t.mat00 - 0.5f, left, right);
    }

    // The source already includes coverage. Source-over has its own branch-free loop.
    static uint32_t blend(VZBlendMode const blendMode, uint32_t source, uint32_t destination)
    {
        if (blendMode == VZBlendMode::source)
            return source;
        if (blendMode == VZBlendMode::destinationIn)
            return scale(destination, source >> 24);
        if (blendMode == VZBlendMode::destinationOut)
            return scale(destination, 255 - (source >> 24));

        uint32_t result = 0;
        for (uint32_t mask = 0xff; mask; mask <<= 8)
            result |= std::max(source & mask, destination & mask);
        return result;
    }

    // A colour or coverage can be constant or come from an array.
    static uint32_t valueAt(uint32_t value, int) { return value; }
    static uint32_t valueAt(auto const* values, int i) { return values[i]; }

    static void blendRow(VZBlendMode const blendMode, uint32_t* __restrict row, int num, auto colour, auto coverage)
    {
        if (blendMode == VZBlendMode::sourceOver) {
            for (int i = 0; i < num; i++)
                row[i] = over(scale(valueAt(colour, i), valueAt(coverage, i)), row[i]);
        } else {
            // Other blend modes can overwrite the destination even with transparent black.
            for (int i = 0; i < num; i++)
                if (auto const amount = valueAt(coverage, i))
                    row[i] = blend(blendMode, scale(valueAt(colour, i), amount), row[i]);
        }
    }

    // A run has one coverage value for the entire span.
    void blendSpan(Worker& worker, Shade const& shade, int y, int x, int num, uint8_t const* coverage, bool isRun, VZPathPoint const* quad = nullptr) const
    {
        if (isRun && *coverage == 0)
            return;

        auto const inside = getUnclipped(shade, y, x, x + num);
        if (inside.getLength() != num) {
            for (int i = 0; i < num; i++) {
                auto value = coverage[isRun ? 0 : i];
                if (value && (x + i < inside.start || x + i >= inside.end))
                    value = static_cast<uint8_t>(value * getScissorCoverage(shade, x + i, y) + 0.5f);
                worker.clipped[static_cast<size_t>(i)] = value;
            }
            coverage = worker.clipped.data();
            isRun = false;
        }

        auto* const row = reinterpret_cast<uint32_t*>(target.get(x, y));
        auto const blendMode = shade.blendMode;
        if (shade.type == VZPaintType::Colour) {
            if (!isRun)
                return blendRow(blendMode, row, num, shade.colour, coverage);

            auto const value = scale(shade.colour, *coverage);
            if (blendMode == VZBlendMode::source || (blendMode == VZBlendMode::sourceOver && (value >> 24) == 255))
                std::fill_n(row, num, value);
            else
                blendRow(blendMode, row, num, value, 255u);
            return;
        }

        auto* const colours = worker.colours.data();
        auto const flat = paintRow(shade, quad, x, y, num, colours);
        if (!isRun)
            return blendRow(blendMode, row, num, colours, coverage);
        if (*coverage != 255 || blendMode != VZBlendMode::sourceOver)
            return blendRow(blendMode, row, num, colours, *coverage);

        auto const draw = [=](int i, int const end) {
            for (; i < end; i++)
                row[i] = over(colours[i], row[i]);
        };
        auto const isOpaque = flat.getLength() > 0 && (colours[flat.start] >> 24) == 255;
        draw(0, isOpaque ? flat.start : num);
        if (isOpaque) {
            std::copy_n(colours + flat.start, flat.getLength(), row + flat.start);
            draw(flat.end, num);
        }
    }

    // Paint-space position of the first pixel centre and the step to its neighbour.
    struct Row {
        Point start, step;
        int num;
        uint32_t* out;

        Point position(int i) const { return start + step * i; }

        // Returns where all pixels have the same colour
        Columns paint(auto get, Columns flat = {}) const
        {
            for (int i = 0; i < flat.start; i++)
                out[i] = get(position(i));
            if (flat.getLength() > 0)
                std::fill_n(out + flat.start, flat.getLength(), get(position(flat.start)));
            for (int i = flat.end; i < num; i++)
                out[i] = get(position(i));
            return flat;
        }

        // Upright rectangles have a constant interior.
        Columns interior(float halfWidth) const
        {
            if (step.x <= 0.0f || step.y != 0.0f || halfWidth <= 0.0f)
                return {};
            return columns((-halfWidth - start.x) / step.x, (halfWidth - start.x) / step.x, 0, num);
        }

        // Calls `get` with a sampler and a position in its rows
        Columns sample(Texture const& texture, auto get) const
        {
            if (step.y == 0.0f)
                return paint([&, sampler = texture.getSampler(start.y)](Point p) { return get(sampler, p.x); });
            return paint([&](Point p) { return get(texture.getSampler(p.y), p.x); });
        }

        // `position` turns the place in the gradient into a whole number, and `get` turns that into a colour. Compilers can vectorise this, if everything is a copy
        Columns gradient(Uniforms const& u, auto position, auto get) const
        {
            auto const radius = u.values0[0], inverse = 1.0f / u.values0[1], offset = radius > 0.0f ? radius : u.extent[1];
            auto const fill = [=, from = start, by = step, count = num, pixels = out](auto getDistance) {
                auto const distance = [=](int i) { return getDistance(from + by * static_cast<float>(i)) - offset; };
                // A convex distance equal at both ends and the middle is constant across the row.
                auto const isFlat = distance(0) == distance(count - 1) && distance(0) == distance((count - 1) / 2);
                auto const end = isFlat ? 1 : count;
                for (int i = 0; i < end; i++)
                    pixels[i] = static_cast<uint32_t>(position(distance(i) * inverse + 0.5f));
                for (int i = 0; i < end; i++)
                    pixels[i] = get(static_cast<int>(pixels[i]));
                auto const first = pixels[0];
                std::fill(pixels + end, pixels + count, first);
                return Columns { 0, isFlat ? count : 0 };
            };
            return radius > 0.0f ? fill([](Point p) { return std::sqrt(p.x * p.x + p.y * p.y); }) : fill([](Point p) { return p.y; });
        }
    };

    // Mirrors getPaintColour() in the GPU shaders, one row at a time. Returns where all pixels have the same colour, if it knows
    static Columns paintRow(Shade const& shade, VZPathPoint const* quad, int x, int y, int num, uint32_t* out)
    {
        auto const* texture = shade.texture;
        auto const& u = shade.uniforms;
        auto const& p = shade.paint;
        auto const colour = shade.colour, other = shade.other;
        auto const pixel = getLength(p.mat00, p.mat01);
        Row const row { centre(x, y).transformedBy(p), { p.mat00, p.mat10 }, num, out };

        using enum VZPaintType;
        switch (shade.type) {
        case Rect:
            return row.paint([&](Point at) {
                auto const cover = [](float extent, float d) { return std::clamp(extent + 0.5f - std::abs(d), 0.0f, std::min(extent * 2.0f, 1.0f)); };
                return scale(colour, toByte(cover(u.extent[0], at.x) * cover(u.extent[1], at.y)));
            }, row.interior(u.extent[0] - 0.5f));
        case RoundedRect:
            return row.paint([&](Point at) {
                auto const distance = getDistance(at, u.extent, u.values0[0]);
                auto const inner = static_cast<uint32_t>(getEdge(distance + 1.0f, pixel) * 256.0f + 0.5f);
                return scale(mix(other, colour, inner), toByte(getEdge(distance, pixel)));
            }, row.interior(std::max(u.extent[0] - std::max(u.values0[0], 1.0f + pixel), getInnerWidth(u.extent, u.values0[0], row.start.y, 1.0f + pixel * 0.5f)))); // the outline is 1 wide
        case DashedLine: {
            auto const length = u.values0[0];
            auto const from = length * 0.25f + 0.45f, to = length * 0.75f - 0.45f;
            return row.paint([&](Point at) {
                at.y -= length * std::floor(at.y / length);
                auto const dy = at.y - std::clamp(at.y, std::min(from, to), std::max(from, to));
                return scale(colour, toByte(getEdge(std::sqrt(at.x * at.x + dy * dy) - 0.45f, pixel)));
            });
        }
        case DotGrid: {
            auto const spacing = u.extent[0], radius = u.values0[0], interval = u.values0[1];
            auto const index = [spacing](float at) { return std::floor(at / spacing + 0.5f); };
            auto const isMajor = [interval](float i) { return std::abs(i - std::floor(i / interval + 0.5f) * interval) < 0.5f; };
            if (row.step.y == 0.0f && std::abs(row.start.y - index(row.start.y) * spacing) > radius + pixel)
                return row.paint([=](Point) { return other; }, { 0, num }); // between rows of dots
            return row.paint([&, major = premultiply(u.colours[2])](Point at) {
                Point const grid(index(at.x), index(at.y));
                auto const column = isMajor(grid.x), line = isMajor(grid.y);
                if (!column && !line)
                    return other;
                auto const d = at - grid * spacing;
                return over(scale(column && line ? major : colour, toByte(getEdge(getLength(d.x, d.y) - radius, pixel))), other);
            });
        }
        case Gradient:
            return row.gradient(u, [](float t) { return static_cast<int>(std::min(std::max(0.0f, t), 1.0f) * 256.0f + 0.5f); }, [=](int weight) { return mix(colour, other, static_cast<uint32_t>(weight)); });
        case ConicalRamp:
        case ColourRamp: {
            auto const* ramp = reinterpret_cast<uint32_t const*>(texture->getRow(static_cast<int>(u.colours[1].getARGB())));
            auto const last = texture->width - 1;
            auto const spread = u.colours[2].getARGB();
            auto const clamped = [size = last * 256.0f](float t) { return static_cast<int>(std::min(std::max(0.0f, t), 1.0f) * size); }; // with eight fractional bits
            auto const position = [=](float t) { return clamped(spread == 1 ? std::abs(t - 2.0f * std::floor(t * 0.5f + 0.5f)) : spread == 2 ? t - std::floor(t) : t); };
            auto const get = [=](int pos) { return scale(mix(ramp[pos >> 8], ramp[std::min((pos >> 8) + 1, last)], pos & 255), colour >> 24); };
            if (shade.type == ColourRamp)
                return spread == 0 ? row.gradient(u, clamped, get) : row.gradient(u, position, get);

            // Match getConicalPosition() in the shader. Pick the last circle that contains the pixel on its rim.
            Point const d(u.extent[0], u.extent[1]);
            auto const radius = u.values0[0], growth = u.values0[1];
            auto const a = d.getDotProduct(d) - growth * growth;
            return row.paint([&](Point at) {
                auto const b = at.getDotProduct(d) + radius * growth;
                auto const c = at.getDotProduct(at) - radius * radius;
                auto const discriminant = b * b - a * c;
                if (discriminant < 0.0f)
                    return 0u;
                auto t = 0.0f;
                if (std::abs(a) <= 1.0e-4f * d.getDotProduct(d)) {
                    if (b == 0.0f)
                        return 0u;
                    t = c / (2.0f * b);
                } else {
                    auto const root = std::copysign(std::sqrt(discriminant), a);
                    t = (b + root) / a;
                    if (radius + t * growth < 0.0f)
                        t = (b - root) / a;
                }
                return radius + t * growth >= 0.0f ? get(position(t)) : 0u;
            });
        }
        case PixelImage:
            row.paint([&](Point at) {
                auto const index = [](float pos, float size) { return static_cast<int>(std::clamp(pos, 0.0f, size - 1.0f)); };
                return texture->get(index(at.x, u.extent[0]), index(at.y, u.extent[1]));
            });
            break;
        case Image:
        case AlphaImage:
        case Layer:
        case Shadow: {
            // The position in the texture
            auto texels = row;
            if (shade.type == Shadow) {
                auto const &bounds = quad[0], &uv = quad[1];
                auto const texel = [&](int column) {
                    auto const at = centre(column, y).transformedBy(shade.fromPixels);
                    auto const s = uv.x + (at.x - bounds.x) / (bounds.z - bounds.x) * (uv.z - uv.x);
                    auto const t = uv.y + (at.y - bounds.y) / (bounds.w - bounds.y) * (uv.w - uv.y);
                    return Point(s * texture->width, t * texture->height);
                };
                texels.start = texel(x);
                texels.step = texel(x + 1) - texels.start;
            } else if (shade.type != Layer) {
                auto const toTexels = [&](Point at) { return Point(at.x * texture->width / u.extent[0], at.y * texture->height / u.extent[1]); };
                texels.start = toTexels(row.start);
                texels.step = toTexels(row.step);
            }
            if (shade.type == Shadow || shade.type == AlphaImage)
                return texels.sample(*texture, [=](auto const& sampler, float at) { return scale(colour, sampler.getAlpha(at)); });

            auto const start = texels.start - Point(0.5f, 0.5f);
            auto const column = static_cast<int>(std::lrint(start.x)), line = static_cast<int>(std::lrint(start.y));
            auto const isWhole = std::abs(start.x - column) + std::abs(start.y - line) < 1.0f / 256.0f && std::abs(texels.step.x - 1.0f) < 1.0e-5f && texels.step.y == 0.0f;
            if (isWhole && column >= 0 && column + num <= texture->width)
                std::memcpy(out, texture->getRow(line) + static_cast<size_t>(column) * 4, static_cast<size_t>(num) * 4);
            else
                texels.sample(*texture, [](auto const& sampler, float at) { return sampler.getColour(at); });
            break;
        }
        default: jassertfalse; break;
        }
        if ((colour >> 24) < 255)
            for (int i = 0; i < num; i++)
                out[i] = scale(out[i], colour >> 24);
        return {};
    }

    void addQuad(Shade const& shade, VZPathPoint const* quad)
    {
        auto const& q = *quad;
        auto const bounds = VZRectangle<float>::leftTopRightBottom(q.x, q.y, q.z, q.w).transformedBy(shade.toPixels);
        // As on the GPU, include a pixel if its centre is inside the quad.
        auto const firstPixel = [](float edge, int low, int high) {
            return static_cast<int>(std::ceil(std::clamp(edge - 0.5f, static_cast<float>(low), static_cast<float>(high))));
        };
        auto const area = Area::leftTopRightBottom(firstPixel(bounds.getX(), clip.getX(), clip.getRight()), firstPixel(bounds.getY(), clip.getY(), clip.getBottom()),
            firstPixel(bounds.getRight(), clip.getX(), clip.getRight()), firstPixel(bounds.getBottom(), clip.getY(), clip.getBottom()));
        addShape({ area, static_cast<int>(shades.size()), 0, quad });
    }

    void drawQuad(Worker& worker, Shade const& shade, Shape const& shape, int const firstRow, int const endRow) const
    {
        auto const& q = *shape.points;
        auto const upright = isUpright(shade.toPixels);
        auto const left = shape.area.getX(), num = shape.area.getWidth();
        auto const isInside = [&](int y) { return getUnclipped(shade, y, left, left + num).getLength() == num; };
        // Without calls in the loop, processors see one long write. Otherwise a background can take twice as long
        if (upright && shade.type == VZPaintType::Colour && shade.blendMode == VZBlendMode::sourceOver && (shade.colour >> 24) == 255 && isInside(firstRow) && isInside(endRow - 1)) {
            for (int y = firstRow; y < endRow; y++)
                std::fill_n(reinterpret_cast<uint32_t*>(target.get(left, y)), num, shade.colour);
            return;
        }
        auto const inside = [&](int x, int y) {
            auto const p = centre(x, y).transformedBy(shade.fromPixels);
            return p.x >= q.x && p.x < q.z && p.y >= q.y && p.y < q.w;
        };
        uint8_t const full = 255;
        for (int y = firstRow; y < endRow; y++) {
            auto first = shape.area.getX(), last = shape.area.getRight();
            if (!upright) {
                while (first < last && !inside(first, y))
                    ++first;
                while (first < last && !inside(last - 1, y))
                    --last;
            }
            if (first < last)
                blendSpan(worker, shade, y, first, last - first, &full, true, shape.points);
        }
    }

    void drawEffect(Effect const& effect, int const image, Shade const& shade, VZBounds const& bounds)
    {
        using Buffer = VZEffectMath::Buffer<VZEffectDrawing::vec4>;
        auto const type = static_cast<VZEffectDrawing::Type>(effect.values[3].x);
        std::array<Buffer, 2> inputs;
        uint32_t const* noise = nullptr;
        for (int i = 0; i < 2; i++) {
            auto const found = textures.find(i == 0 ? image : effect.secondImage);
            if (found == textures.end())
                continue;
            auto const& source = found->second;
            if (type == VZEffectDrawing::TURBULENCE) {
                noise = reinterpret_cast<uint32_t const*>(source.pixels.data());
                continue;
            }
            // From the middle of the first pixel to the middle of the last one, and those are empty
            auto const& edges = effect.values[static_cast<size_t>(i)];
            auto const inside = VZRectangle<float>::leftTopRightBottom(edges.x + 0.5f, edges.y + 0.5f, edges.z - 0.5f, edges.w - 0.5f).toNearestInt();
            auto const column = inside.getX() + static_cast<int>(std::lrint(effect.values[2][i * 2])), row = inside.getY() + static_cast<int>(std::lrint(effect.values[2][i * 2 + 1]));
            inputs[static_cast<size_t>(i)] = Buffer(inside, [&](int x, int y) {
                VZColour const c(source.get(column + x, row + y));
                return VZEffectDrawing::vec4(c.getFloatRed(), c.getFloatGreen(), c.getFloatBlue(), c.getFloatAlpha());
            });
        }

        auto const pixels = VZRectangle<float>::leftTopRightBottom(bounds.x1, bounds.y1, bounds.x2, bounds.y2).transformedBy(shade.toPixels).toNearestInt().getIntersection(clip);
        auto const origin = Point(static_cast<float>(pixels.getX()), static_cast<float>(pixels.getY())).transformedBy(shade.paint);
        auto const values = std::span<VZEffectDrawing::vec4 const>(effect.values).subspan(4, static_cast<size_t>(effect.numValues) - 4);
        auto result = VZEffectDrawing::run(type, values, { &inputs[0], &inputs[1] }, noise, pixels.withPosition({ static_cast<int>(std::lrint(origin.x)), static_cast<int>(std::lrint(origin.y)) }));
        for (int y = 0; y < pixels.getHeight(); y++) {
            auto* out = target.get(pixels.getX(), pixels.getY() + y);
            auto const* row = result.getRow(y);
            for (int x = 0; x < pixels.getWidth(); x++, out += 4) {
                auto const value = toByte(row[x].w) << 24 | toByte(row[x].x) << 16 | toByte(row[x].y) << 8 | toByte(row[x].z);
                std::memcpy(out, &value, 4);
            }
        }
    }

    // Geometry addresses keep increasing, even when the point buffer wraps.
    struct MaskKey {
        uint64_t address;
        int numEdges, phase;
        float scaleX, scaleY;
        bool operator==(MaskKey const&) const = default;
    };

    struct MaskHash {
        size_t operator()(MaskKey const& key) const { return static_cast<size_t>(key.address * 31 + key.phase); }
    };

    static void fill(VZRasterizer& rasterizer, Area const& area, std::span<VZPathPoint const> const edges, Transform const& transform, bool const isEvenOdd, auto const& span)
    {
        // Only rescan short edge lists. On complex paths that would make rasterization quadratic.
        auto const isShort = edges.size() <= 64;
        auto const top = static_cast<float>(area.getY()), bottom = static_cast<float>(area.getBottom());
        auto const lines = [&](auto const& line) {
            auto const getY = [&](float x, float y) { return transform.mat10 * x + transform.mat11 * y + transform.mat12; };
            for (auto const& e : edges) {
                // Every band goes through all edges, so quickly skip those above and below
                auto const y1 = getY(e.x, e.y), y2 = getY(e.z, e.w);
                if (isShort || (std::max(y1, y2) > top && std::min(y1, y2) < bottom))
                    line(Point(e.x, e.y).transformedBy(transform), Point(e.z, e.w).transformedBy(transform));
            }
        };
        if (isShort)
            rasterizer.fill<true>(area, isEvenOdd, lines, span);
        else
            rasterizer.fill<false>(area, isEvenOdd, lines, span);
    }

    static void fillMask(VZRasterizer& rasterizer, NewMask const& newMask)
    {
        auto& mask = newMask.mask;
        fill(rasterizer, mask.bounds, newMask.edges, newMask.transform, newMask.isEvenOdd, [&](int y, int x, int n, uint8_t const* coverage, bool isRun) {
            auto* out = mask.get(x - mask.bounds.getX(), y - mask.bounds.getY());
            if (isRun)
                std::fill_n(out, n, *coverage);
            else
                std::copy_n(coverage, n, out);
        });
    }

    void addEdges(Shade const& shade, VZGeometry const& geometry, VZPathPoint const* points)
    {
        auto const& b = geometry.bounds;
        auto const& t = shade.toPixels;
        auto const local = VZRectangle<float>::leftTopRightBottom(b.x1, b.y1, b.x2, b.y2);
        auto const bounds = local.transformedBy(t);
        if (!(std::abs(bounds.getX()) < 1.0e7f && std::abs(bounds.getY()) < 1.0e7f && bounds.getWidth() < 1.0e7f && bounds.getHeight() < 1.0e7f))
            return;

        Shape shape { .shade = static_cast<int>(shades.size()), .numEdges = geometry.numParts, .points = points };
        if (!isUpright(t) || std::max(bounds.getWidth(), bounds.getHeight()) > 128.0f) {
            shape.area = bounds.getSmallestIntegerContainer().getIntersection(clip);
        } else {
            // Reuse small upright shapes (especially glyphs), at whole steps of 1/16 of a pixel
            auto const isEvenOdd = shade.uniforms.lineLength != 0.0f;
            auto const column = static_cast<int>(std::lrint(t.mat02 * 16.0f)), row = static_cast<int>(std::lrint(t.mat12 * 16.0f));
            auto const phase = (column & 15) | ((row & 15) << 4) | (isEvenOdd ? 256 : 0);
            auto const [found, isNew] = masks.try_emplace(MaskKey { geometry.address, geometry.numParts, phase, t.mat00, t.mat11 });
            auto& mask = found->second;
            if (isNew) {
                Transform const toMask(t.mat00, 0.0f, static_cast<float>(column & 15) / 16.0f, 0.0f, t.mat11, static_cast<float>(row & 15) / 16.0f);
                mask.bounds = local.transformedBy(toMask).getSmallestIntegerContainer();
                mask.pixels.resize(static_cast<size_t>(mask.bounds.getWidth()) * mask.bounds.getHeight());
                maskBytes += mask.pixels.size();
                newMasks.push_back({ mask, { points, static_cast<size_t>(geometry.numParts) }, toMask, isEvenOdd });
            }
            auto const area = mask.bounds.translated(column >> 4, row >> 4);
            shape.area = area.getIntersection(clip);
            if (shape.area.isEmpty())
                return;
            shape.coverage = mask.get(shape.area.getX() - area.getX(), shape.area.getY() - area.getY());
            shape.bytesPerRow = area.getWidth();
        }
        addShape(shape);
    }

    Target screen, target;
    std::vector<uint8_t> owned; // the framebuffer, if there is no other one
    std::unordered_map<int, Texture> textures;
    std::vector<VZPathPoint> memory; // geometry
    std::vector<Uniforms> uniformData;
    Area clip;
    Texture const* texture = nullptr;
    std::vector<Worker> workers;
    std::vector<Shade> shades;
    std::vector<std::vector<Shape>> bands; // what to draw in each of them, in order
    static constexpr int rowsPerBand = 32;
    size_t numPixels = 0;
    std::vector<NewMask> newMasks;
    std::unordered_map<MaskKey, Mask, MaskHash> masks;
    size_t maskBytes = 0;
};
