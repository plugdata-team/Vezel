#pragma once

// Include vezel_juce.mm or vezel.cpp before this, because the internals of Vezel have no headers

#include <iostream>
#include <map>

inline int failures = 0;

inline void expect(bool condition, char const* message)
{
    if (!condition) {
        std::cerr << message << '\n';
        ++failures;
    }
}

// Exercise the real recorder and renderer without a GPU or a window.
struct TestBackend final : VZBackend {
    int created = 0, updated = 0, deleted = 0;
    int combinedLines = 0; // batches that keep the strongest colour of every pixel
    int numEffects = 0;
    int layerPixels = 0; // in the textures of layers
    int solidBatches = 0; // that don't need blending
    int newTiles = 0;
    int numDraws = 0, numVertices = 0;
    VZColour firstPixel; // of the last image, premultiplied
    std::map<int, VZColour> firstPixels; // of every image
    std::vector<VZRectangle<int>> scissors;
    std::vector<VZRectangle<int>> opaqueAreas; // from the last frame, in pixels
    std::optional<VZColour> background;
    bool usesDepth = false; // for the framebuffer
    Uniforms uniforms {};
    int numUploaded = 0; // points, in the last frame
    std::vector<VZPathPoint> memory, drawn, chunks; // everything for the GPU, and the points and chunks of the shapes in the last frame

    using VZBackend::limitPointCapacity;

    VZShader::Source::Code const* getCode(VZShader::Source const& shader) const override { return &shader.openGL; }

    void createImage(int id, VZPixelFormat, int, int, int, void const* data) override
    {
        ++created;
        if (data)
            setFirstPixel(id, data);
    }
    void updateImage(int id, int, int, int, int, int, void const* data) override
    {
        ++updated;
        setFirstPixel(id, data);
    }
    void setFirstPixel(int id, void const* data)
    {
        auto const* const pixel = static_cast<uint8_t const*>(data);
        firstPixel = VZColour(pixel[2], pixel[1], pixel[0], pixel[3]);
        firstPixels[id] = firstPixel;
    }

    void deleteImage(int) override
    {
        ++deleted;
    }

    bool createFramebuffer(int width, int height) override
    {
        framebufferBounds = { width, height };
        return true;
    }
    void present(int, int, float, VZColour) override { }
    void beginFrame(float width, float height, bool) override
    {
        viewSize[0] = width;
        viewSize[1] = height;
    }
    void endFrame(std::span<VZRectangle<int> const> areas) override
    {
        arrange(areas);
        numUploaded = 0;
        uploadPoints([this](int, int n) { numUploaded += n; });
        drawn.clear();
        chunks.clear();
        opaqueAreas.clear();
        background = passes.front().background;
        usesDepth = passes.front().usesDepth;
        for (auto const& batch : passes[tilePass].batches)
            newTiles += batch.numCalls;
        for (auto const& pass : passes) {
            combinedLines += static_cast<int>(std::ranges::count(pass.batches, VZBlendMode::maximum, &Batch::blendMode));
            layerPixels += pass.rows.next.x * pass.rows.rowHeight;
            solidBatches += static_cast<int>(std::ranges::count_if(pass.batches, [](Batch const& b) { return b.solidColour.has_value(); }));
            drawBatches(pass, framebufferBounds);
        }
        numEffects += static_cast<int>(effects.size());
        clearBatches();
    }
    void beginTimer() override { }
    void endTimer() override { }

    std::optional<double> getTimerResult() override
    {
        return {};
    }

    void resizePoints(int capacity) override
    {
        std::vector<VZPathPoint> newMemory(static_cast<size_t>(capacity));
        movePoints(newMemory.data(), capacity);
        memory = std::move(newMemory);
    }

    std::pair<Uniforms&, int> addUniforms(Batch&) override
    {
        return { uniforms, 0 };
    }

    void setScissor(VZRectangle<int> area) override
    {
        scissors.push_back(area);
    }

    void drawOpaque(int firstPoint, int numAreas) override
    {
        ++numDraws;
        numVertices += numAreas * 4;
        for (int i = 0; i < numAreas; i++) {
            auto const& p = memory[static_cast<size_t>(firstPoint + i * 2)];
            opaqueAreas.push_back(VZRectangle<float>::leftTopRightBottom(p.x, p.y, p.z, p.w).toNearestInt());
        }
    }
    void prepareToDraw(Batch const&) override { }
    void draw(Batch const& batch) override
    {
        ++numDraws;
        numVertices += batch.numChunks * (batch.isWideLine ? 2 + batch.chunkSize * 2 : batch.chunkSize * 4);
        for (auto const& chunk : std::span(memory).subspan(static_cast<size_t>(batch.firstChunk), static_cast<size_t>(batch.numChunks))) {
            auto const numPoints = VZGeometry { .kind = static_cast<VZGeometry::Kind>(static_cast<int>(chunk.z) % 4), .numParts = static_cast<int>(chunk.z) / 4 }.getNumPoints();
            auto const points = std::span(memory).subspan(static_cast<size_t>(chunk.y), static_cast<size_t>(numPoints));
            drawn.insert(drawn.end(), points.begin(), points.end());
            chunks.push_back(chunk);
        }
    }

    // How many times the last path goes around this point of the view, if it only has straight lines
    int getWinding(VZPoint<float> const position) const
    {
        auto const& t = uniforms.transform;
        auto const p = position.transformedBy(VZTransform(t[0], t[1], t[2], t[3], t[4], t[5]).inverted());
        for (auto const& chunk : chunks) {
            for (int i = 0; i < static_cast<int>(chunk.z) / 4; i++) {
                auto const* const cell = &memory[static_cast<size_t>(chunk.y) + static_cast<size_t>(i) * 2];
                if (p.x < cell[0].x || p.y < cell[0].y || p.x >= cell[0].z || p.y >= cell[0].w)
                    continue;

                auto const isSwapped = (static_cast<int>(cell[1].w) & static_cast<int>(VZCellFlags::Swapped)) != 0;
                auto const x = isSwapped ? p.y : p.x, y = isSwapped ? p.x : p.y;
                auto winding = static_cast<int>(cell[1].z);
                for (int j = 0; j < static_cast<int>(cell[1].y); j++) {
                    auto const& [x1, y1, x2, y2] = memory[static_cast<size_t>(chunk.w + cell[1].x) + static_cast<size_t>(j)];
                    if ((y1 <= y) != (y2 <= y) && x1 + (x2 - x1) * (y - y1) / (y2 - y1) < x)
                        winding += y1 <= y ? 1 : -1;
                }
                return winding;
            }
        }
        return 0;
    }
};

// Draws one frame with a new renderer
inline std::shared_ptr<VZRenderer> drawFrame(std::function<void(VZGraphics&)> const& draw, float const scale = 1.0f)
{
    auto renderer = std::make_shared<VZRenderer>(std::make_unique<TestBackend>());
    renderer->getBackend().createFramebuffer(400, 400);
    VZGraphicsContext context(renderer);
    VZGraphics g(context);
    context.beginFrame(g, scale);
    draw(g);
    renderer->runTasks();
    renderer->beginFrame(400.0f / scale, 400.0f / scale, scale, true, { { 400, 400 } });
    renderer->draw(g);
    renderer->endFrame();
    return renderer;
}

inline TestBackend const& getBackend(std::shared_ptr<VZRenderer> const& renderer)
{
    return static_cast<TestBackend const&>(renderer->getBackend());
}
