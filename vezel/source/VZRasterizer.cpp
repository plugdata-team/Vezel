/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

// Fills shapes on the CPU like the software renderer of nanovgXC: every edge only stores how much the coverage changes from one pixel to
// the next, which is then summed along each row
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

class VZRasterizer {
public:
    // `forEachLine` calls what it gets with the start and end of every edge. `span` gets called for what's covered, row by row: the row,
    // the first column, the number of pixels, and their coverage. In a run they all have the same one, and there's one value
    template<bool checkCrossings, typename Lines, typename Span>
    void fill(VZRectangle<int> const area, bool const isEvenOdd, Lines const& forEachLine, Span&& span)
    {
        auto const width = area.getWidth(), height = area.getHeight();
        if (width <= 0 || height <= 0)
            return;

        auto const words = static_cast<size_t>(width + 63) / 64;
        changes.resize(std::max(changes.size(), static_cast<size_t>(width) * height));
        changed.resize(std::max(changed.size(), words * height));
        if constexpr (checkCrossings)
            edgeAt.resize(changes.size());
        int8_t edge = 0; // Only tracked for paths with at most 64 edges
        forEachLine([&](VZPoint<float> a, VZPoint<float> b) {
            if constexpr (checkCrossings)
                ++edge;
            if (!(a.y < b.y || a.y > b.y)) // horizontal, or not a number
                return;
            auto const direction = a.y < b.y ? 1.0f : -1.0f;
            if (direction < 0)
                std::swap(a, b);
            auto const top = static_cast<float>(area.getY()), bottom = static_cast<float>(area.getBottom()), left = static_cast<float>(area.getX());
            if (b.y <= top || a.y >= bottom)
                return;
            auto const slope = (b.x - a.x) / (b.y - a.y);
            auto const last = static_cast<int>(std::ceil(std::min(b.y, bottom)));
            for (int y = static_cast<int>(std::floor(std::max(a.y, top))); y < last; y++) {
                auto const start = std::max(a.y, static_cast<float>(y)), end = std::min(b.y, static_cast<float>(y + 1));
                auto const amount = (end - start) * direction;
                // Relative to the area
                auto const [x1, x2] = std::minmax({ a.x + (start - a.y) * slope - left, a.x + (end - a.y) * slope - left });
                if (x1 >= static_cast<float>(width))
                    continue;

                auto const row = y - area.getY();
                auto const add = [&](int const x, float const change) {
                    changes[static_cast<size_t>(row) * width + x] += change;
                    changed[row * words + x / 64] |= uint64_t(1) << (x % 64);
                };
                auto const mark = [&](int const x) {
                    if constexpr (checkCrossings) {
                        auto& lastEdge = edgeAt[static_cast<size_t>(row) * width + x];
                        // Consecutive edges share a vertex. Other pairs may cross inside the pixel.
                        lastEdge = lastEdge && lastEdge != edge - 1 ? int8_t(-1) : edge;
                    }
                };

                // Most edges only go through one pixel of a row
                auto x = static_cast<int>(std::max(0.0f, x1));
                if (x2 <= static_cast<float>(x + 1) && (x1 >= 0.0f || x2 <= 0.0f)) {
                    auto const inside = amount * std::min(1.0f, static_cast<float>(x + 1) - (x1 + x2) * 0.5f);
                    add(x, inside);
                    if (static_cast<float>(x) < x2)
                        mark(x);
                    if (x + 1 < width && inside != amount)
                        add(x + 1, amount - inside);
                    continue;
                }

                // How much of a pixel is on the right side of the line
                auto const integral = [](float u) { return u <= 0 ? 0.0f : u < 1 ? u * u * 0.5f : u - 0.5f; };
                for (float previous = 0; x < width; x++) {
                    auto const px = static_cast<float>(x + 1);
                    auto const coverage = x2 - x1 > 1.0e-3f ? (integral(px - x1) - integral(px - x2)) / (x2 - x1) : std::clamp(px - x1, 0.0f, 1.0f);
                    add(x, (coverage - previous) * amount);
                    if (static_cast<float>(x) >= x2)
                        break;
                    mark(x);
                    previous = coverage;
                }
            }
        });

        // The average winding can hide opposite edges in a single pixel. Sample those pixels separately.
        auto const refine = [&](int x, int y, uint8_t coverage) {
            int winds[8][8] {};
            forEachLine([&](VZPoint<float> a, VZPoint<float> b) {
                if (std::min(a.y, b.y) >= y + 1 || std::max(a.y, b.y) <= y || std::min(a.x, b.x) >= x + 1 || a.y == b.y)
                    return;
                auto const slope = (b.x - a.x) / (b.y - a.y);
                for (int j = 0; j < 8; j++) {
                    auto const py = y + (j + 0.5f) * 0.125f;
                    if ((a.y > py) == (b.y > py))
                        continue;
                    auto const px = a.x + (py - a.y) * slope;
                    for (int i = 0; i < 8; i++)
                        if (x + (i + 0.5f) * 0.125f >= px)
                            winds[j][i] += a.y < b.y ? 1 : -1;
                }
            });
            int inside = 0;
            for (auto const& row : winds)
                for (auto w : row)
                    inside += isEvenOdd ? (w & 1) : (w != 0);
            // Preserve analytical coverage for differences within one row of samples.
            auto const estimate = static_cast<uint8_t>((inside * 255 + 32) / 64);
            return std::abs(estimate - coverage) > 32 ? estimate : coverage;
        };

        covered.resize(std::max(covered.size(), static_cast<size_t>(width)));
        for (int y = 0; y < height; y++) {
            float winding = 0;
            uint8_t value = 0;
            int x = 0, num = 0; // the next column, and how many before it are in `covered`
            auto const flush = [&] {
                if (num > 0)
                    span(area.getY() + y, area.getX() + x - num, num, covered.data(), false);
                num = 0;
            };
            // Nothing changes up to the next column
            auto const skipTo = [&](int const next) {
                auto const gap = next - x;
                if (gap <= 0)
                    return;
                if (num > 0 && gap < 8) {
                    std::fill_n(covered.data() + num, gap, value);
                    num += gap;
                } else {
                    flush();
                    if (value > 0)
                        span(area.getY() + y, area.getX() + x, gap, &value, true);
                }
                x = next;
            };
            for (size_t word = 0; word < words; word++)
                for (auto bits = std::exchange(changed[y * words + word], 0); bits != 0; bits &= bits - 1) {
                    auto const column = static_cast<int>(word * 64) + std::countr_zero(bits);
                    skipTo(column);
                    winding += std::exchange(changes[static_cast<size_t>(y) * width + column], 0.0f);
                    auto coverage = std::abs(winding);
                    if (isEvenOdd)
                        coverage = 1.0f - std::abs(std::fmod(coverage, 2.0f) - 1.0f);
                    value = static_cast<uint8_t>(std::min(1.0f, coverage) * 255.0f + 0.5f);
                    auto const overlap = checkCrossings && std::exchange(edgeAt[static_cast<size_t>(y) * width + column], 0) < 0;
                    covered[static_cast<size_t>(num++)] = overlap ? refine(area.getX() + column, area.getY() + y, value) : value;
                    x = column + 1;
                }
            skipTo(width);
            flush();
        }
    }

private:
    std::vector<int8_t> edgeAt;
    std::vector<float> changes;
    std::vector<uint64_t> changed; // a bit for every pixel of which the change isn't zero
    std::vector<uint8_t> covered;
};
