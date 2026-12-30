/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once

#include "VZBackend.h"

#include <cmath>

// Prepares paths for a shader that finds out how much of every pixel is inside. Splits them into quadratic curves that only go in one
// direction, and then into cells, so that a pixel only has to look at a few of those. It uses the cell that its centre is in.
// This stays right wherever the path gets drawn, if pixels aren't larger than 1 in the coordinates after the transform
class VZPathEncoder {
public:
    void encode(juce::Path const& path, juce::AffineTransform const& transform)
    {
        curves.clear();
        numCells = numCellPoints = 0;
        innerCells.clear();
        innerArea = 0.0f;
        bounds = {};

        auto const getCoordinate = [](float const x) { return std::isfinite(x) ? std::clamp(x, -1.0e7f, 1.0e7f) : std::numeric_limits<float>::quiet_NaN(); };
        auto const getPoint = [&](float const x, float const y) { return Point(getCoordinate(x), getCoordinate(y)).transformedBy(transform); };
        Point start, last;
        size_t firstCurve = 0; // of this subpath
        auto const finishSubpath = [&] {
            // Leaves it out if it has an infinite coordinate, just like JUCE
            addLine(last, start);
            if (std::ranges::any_of(std::span(curves).subspan(firstCurve), [](Curve const& c) { return std::isnan(c.p1.x + c.p1.y); }))
                curves.resize(firstCurve);
            firstCurve = curves.size();
        };

        for (juce::Path::Iterator i(path); i.next();) {
            auto const p1 = getPoint(i.x1, i.y1);
            switch (i.elementType) {
            case juce::Path::Iterator::startNewSubPath:
                finishSubpath();
                start = last = p1;
                break;
            case juce::Path::Iterator::lineTo:
                addLine(last, p1);
                last = p1;
                break;
            case juce::Path::Iterator::quadraticTo: {
                auto const p2 = getPoint(i.x2, i.y2);
                addCurve(last, p1, p2);
                last = p2;
                break;
            }
            case juce::Path::Iterator::cubicTo: {
                auto const p2 = getPoint(i.x2, i.y2), p3 = getPoint(i.x3, i.y3);
                addCubic(last, p1, p2, p3);
                last = p3;
                break;
            }
            case juce::Path::Iterator::closePath:
                finishSubpath();
                last = start;
                break;
            }
        }
        finishSubpath();
        makeCells();
    }

    // See VZPoint
    std::span<VZPoint const> getCurves() const
    {
        return std::span(cellPoints).first(numCellPoints);
    }

    std::span<VZPoint const> getCells() const
    {
        return std::span(cells).first(numCells * 2);
    }

    VZBounds const& getBounds() const { return bounds; }

    // The last cells are completely inside, or in a hole with the even-odd rule
    int getNumInnerCells() const
    {
        return static_cast<int>(innerCells.size() / 2);
    }

    float getInnerArea() const
    {
        return innerArea;
    }

private:
    using Point = juce::Point<float>;

    static constexpr float maxError = 0.05f; // of the curves
    static constexpr float margin = 0.51f; // half a pixel, with space for rounding errors
    static constexpr float minBandHeight = 6.0f, minGap = 1.0f;
    static constexpr float cellCost = 150.0f; // how many times the GPU can check one curve for one pixel while the CPU adds one to a cell

    struct Curve {
        Point p0, p1, p2;
        bool isLine;
        uint32_t firstBand = 0, lastBand = 0;
    };

    // The part of a curve that is in one band
    struct Item {
        float x1, x2;
        float height; // negative if it goes up
        uint32_t curve;
    };

    void addLine(Point const a, Point const b)
    {
        if (a != b)
            curves.push_back({ a, (a + b) * 0.5f, b, true });
    }

    // Splits it where it turns around horizontally or vertically
    void addCurve(Point const p0, Point const p1, Point const p2)
    {
        auto const getTurn = [](float const a, float const b, float const c) {
            return (b - a) * (c - b) < 0.0f ? (a - b) / (a - 2.0f * b + c) : 0.0f;
        };
        auto const [t1, t2] = std::minmax({ getTurn(p0.x, p1.x, p2.x), getTurn(p0.y, p1.y, p2.y) });

        auto a = p0, b = p1;
        float position = 0.0f;
        for (auto const t : { t1, t2 }) {
            if (t <= position || t >= 1.0f)
                continue;
            auto const local = (t - position) / (1.0f - position);
            auto const ab = a + (b - a) * local, bc = b + (p2 - b) * local, middle = ab + (bc - ab) * local;
            addMonotone(a, ab, middle);
            a = middle;
            b = bc;
            position = t;
        }
        addMonotone(a, b, p2);
    }

    void addMonotone(Point const a, Point const b, Point const c)
    {
        // Rounding errors can put the control point just outside of the others. In this order, NaN becomes one of those
        auto const limit = [](float const x, float const end1, float const end2) { return std::max(std::min(end1, end2), std::min(std::max(end1, end2), x)); };
        auto const control = Point(limit(b.x, a.x, c.x), limit(b.y, a.y, c.y));
        if (a != c)
            curves.push_back({ a, control, c, false });
    }

    void addCubic(Point const p0, Point const p1, Point const p2, Point const p3)
    {
        auto const a = p3 - p2 * 3.0f + p1 * 3.0f - p0, b = (p2 - p1 * 2.0f + p0) * 3.0f, c = (p1 - p0) * 3.0f;
        auto const error = a.getDistanceFromOrigin() * 0.0481125f; // sqrt(3) / 36
        int n = 1;
        while (n < 64 && error > maxError * static_cast<float>(n * n * n))
            n++;

        auto const step = 1.0f / static_cast<float>(n);
        auto start = p0, startSlope = c;
        for (int i = 1; i <= n; i++) {
            auto const t = static_cast<float>(i) * step;
            auto const end = i == n ? p3 : ((a * t + b) * t + c) * t + p0;
            auto const endSlope = (a * (3.0f * t) + b * 2.0f) * t + c;
            addCurve(start, (start + end) * 0.5f + (startSlope - endSlope) * (step * 0.25f), end);
            start = end;
            startSlope = endSlope;
        }
    }

    // With large coordinates, rounding can put `y` just outside of the curve
    static float getX(Curve const& curve, float const y)
    {
        auto const &p0 = curve.p0, &p2 = curve.p2;
        auto const height = p2.y - p0.y;
        auto const getPosition = [&](float const slope) { return slope != 0.0f ? std::clamp((y - p0.y) / slope, 0.0f, 1.0f) : 0.0f; };
        if (curve.isLine)
            return p0.x + (p2.x - p0.x) * getPosition(height);

        auto const a = p0 - curve.p1 * 2.0f + p2, b = curve.p1 - p0;
        auto const t = getPosition(b.y + std::copysign(std::sqrt(std::max(0.0f, b.y * b.y - a.y * (p0.y - y))), height));
        return (a.x * t + 2.0f * b.x) * t + p0.x;
    }

    // Checking every curve for every pixel would be much too slow, so this finds out which curves matter where. It cuts the path into
    // bands, and each band into cells. This is one band of a ring:
    //
    //     | edge |  inside  | edge |  hole  | edge |  inside  | edge |
    //
    // - Cells at an edge have a list of the curves that go through them, usually just a few
    // - Cells on the inside have no curves, so they are as easy to fill as a rectangle
    // - There are no cells for a hole or the space around the path, so the GPU never looks at those pixels
    //
    // Every cell also has the winding on its left side, which is how many times the path goes around that place. The shader starts counting
    // from there, so it doesn't need the curves that are further to the left
    void makeCells()
    {
        if (curves.empty())
            return;

        // Bands go in the direction where a pixel has to look at the fewest curves. For a waveform that's from top to bottom
        float sumX = 0.0f, sumY = 0.0f;
        for (auto const& c : curves) {
            auto const [x1, x2] = std::minmax(c.p0.x, c.p2.x);
            auto const [y1, y2] = std::minmax(c.p0.y, c.p2.y);
            bounds.include({ x1, y1, x2, y2 });
            sumX += x2 - x1;
            sumY += y2 - y1;
        }
        if (!(sumX + sumY < 1.0e30f)) // nobody can see this, or it isn't a number
            return;

        auto [left, top, right, bottom] = bounds;
        auto const isSwapped = (bottom - top) * sumX < (right - left) * sumY;
        if (isSwapped) {
            for (auto& c : curves)
                for (auto* const p : { &c.p0, &c.p1, &c.p2 })
                    std::swap(p->x, p->y);
            std::swap(sumX, sumY);
            std::swap(left, top);
            std::swap(right, bottom);
        }
        bounds = { bounds.x1 - margin, bounds.y1 - margin, bounds.x2 + margin, bounds.y2 + margin };

        // Low bands need more of them, and high bands have more curves for every pixel. If the edges of cells are whole numbers, they often
        // are between two pixels, so the GPU doesn't have to draw those pixels for both cells
        auto const n = curves.size();
        auto const firstTop = std::floor(top - margin), height = bottom + margin - firstTop;
        if (height <= 0.0f) // a horizontal line, so far away that the margin is a rounding error
            return;

        auto const idealHeight = std::max(minBandHeight, std::sqrt(sumY * cellCost / (std::max(1.0f, right - left) * static_cast<float>(n))));
        auto const bandHeight = std::ceil(std::max(std::min(idealHeight, height), height / static_cast<float>(n * 2 + 8))), bandsPerPixel = 1.0f / bandHeight;
        auto const numBands = static_cast<size_t>(std::ceil(height * bandsPerPixel));

        // A pixel can stick out of its band, so every band has all curves that are up to half a pixel above and below it
        bandEnds.assign(numBands + 1, 0);
        for (auto& c : curves) {
            auto const [y1, y2] = std::minmax(c.p0.y, c.p2.y);
            c.firstBand = static_cast<uint32_t>((y1 - margin - firstTop) * bandsPerPixel);
            c.lastBand = std::min(static_cast<uint32_t>((y2 + margin - firstTop) * bandsPerPixel), static_cast<uint32_t>(numBands - 1));
            for (auto band = c.firstBand; band <= c.lastBand; band++)
                bandEnds[band + 1]++;
        }
        std::partial_sum(bandEnds.begin(), bandEnds.end(), bandEnds.begin());
        auto const numItems = static_cast<size_t>(bandEnds.back());
        reserve(items, numItems);
        reserve(cells, numItems * 4);
        reserve(cellPoints, numItems * 2);

        for (size_t i = 0; i < n; i++) {
            auto const& c = curves[i];
            auto const goesDown = c.p2.y > c.p0.y;
            auto const &start = goesDown ? c.p0 : c.p2, &end = goesDown ? c.p2 : c.p0;
            for (auto band = c.firstBand; band <= c.lastBand; band++) {
                auto const y1 = firstTop - margin + static_cast<float>(band) * bandHeight, y2 = y1 + bandHeight + 2.0f * margin;
                auto const startX = start.y < y1 ? getX(c, y1) : start.x, endX = end.y > y2 ? getX(c, y2) : end.x;
                auto const itemHeight = std::max(0.0f, std::min(end.y, y2) - std::max(start.y, y1));
                items[bandEnds[band]++] = { std::min(startX, endX), std::max(startX, endX), goesDown ? itemHeight : -itemHeight, static_cast<uint32_t>(i) };
            }
        }

        // Every end is now where the next band starts
        for (size_t band = 0, first = 0; band < numBands; first = bandEnds[band++]) {
            auto const inBand = std::span(items).subspan(first, bandEnds[band] - first);
            std::ranges::sort(inBand, {}, &Item::x1);
            auto const y1 = firstTop + static_cast<float>(band) * bandHeight;
            addBand(inBand, y1, y1 + bandHeight, 1.0f / (bandHeight + 2.0f * margin), isSwapped);
        }
        std::ranges::copy(innerCells, &cells[numCells * 2]);
        numCells += innerCells.size() / 2;
    }

    void addBand(std::span<Item const> const inBand, float const y1, float const y2, float const scale, bool const isSwapped)
    {
        auto const flags = VZCellFlags::Visible + (isSwapped ? VZCellFlags::Swapped : 0.0f);
        std::array<float, 4> rows; // the heights where this looks for edges that overlap
        for (size_t row = 0; row < rows.size(); row++)
            rows[row] = y1 + (y2 - y1) * (static_cast<float>(row) + 0.5f) / static_cast<float>(rows.size());

        auto const addCell = [&](float const x1, float const x2, size_t const firstPoint, int const winding, bool const overlaps, bool const onlyLines) {
            if (winding == 0 && firstPoint == numCellPoints)
                return;
            auto const area = isSwapped ? VZPoint { y1, x1, y2, x2 } : VZPoint { x1, y1, x2, y2 };
            if (firstPoint == numCellPoints) {
                innerCells.insert(innerCells.end(), { area, { 0.0f, 0.0f, static_cast<float>(winding), flags } });
                innerArea += (x2 - x1) * (y2 - y1);
            } else {
                cells[numCells * 2] = area;
                cells[numCells++ * 2 + 1] = { static_cast<float>(firstPoint), static_cast<float>((numCellPoints - firstPoint) / (onlyLines ? 1 : 2)), static_cast<float>(winding), flags + (overlaps ? VZCellFlags::Overlaps : 0.0f) + (onlyLines ? VZCellFlags::OnlyLines : 0.0f) };
            }
        };

        // Between two groups of curves, every pixel is just as much inside of the path
        float height = 0.0f;
        for (size_t i = 0; i < inBand.size();) {
            auto const winding = static_cast<int>(std::lround(height * scale));
            auto const x1 = inBand[i].x1 - margin;
            auto const firstPoint = numCellPoints;
            auto end = inBand[i].x2;
            auto const first = i;
            auto onlyLines = true;
            std::array<int, 4> changes {}, lowest {}, highest {}; // of the winding in each row
            do {
                if (inBand[i].height != 0.0f) { // horizontal lines only end a group
                    auto const& c = curves[inBand[i].curve];
                    onlyLines = onlyLines && c.isLine;
                    for (size_t row = 0; row < rows.size(); row++) {
                        changes[row] += static_cast<int>(c.p0.y <= rows[row]) - static_cast<int>(c.p2.y <= rows[row]);
                        lowest[row] = std::min(lowest[row], changes[row]);
                        highest[row] = std::max(highest[row], changes[row]);
                    }
                }
                end = std::max(end, inBand[i].x2);
                height += inBand[i].height;
                i++;
            } while (i < inBand.size() && std::floor(inBand[i].x1 - margin) < std::ceil(end + margin) + minGap);

            for (auto const& item : inBand.subspan(first, i - first)) {
                if (item.height != 0.0f) {
                    auto const& c = curves[item.curve];
                    auto const p = onlyLines ? c.p2 : c.p1;
                    cellPoints[numCellPoints++] = { c.p0.x, c.p0.y, p.x, p.y };
                    if (!onlyLines)
                        cellPoints[numCellPoints++] = { c.p2.x, c.p2.y, 0.0f, 0.0f };
                }
            }

            auto overlaps = false;
            for (size_t row = 0; row < rows.size(); row++)
                overlaps = overlaps || highest[row] - lowest[row] > 1;

            end += margin;
            addCell(x1, end, firstPoint, winding, overlaps, onlyLines);
            if (i < inBand.size())
                addCell(end, inBand[i].x1 - margin, numCellPoints, static_cast<int>(std::lround(height * scale)), false, false);
        }
    }

    // Only makes it larger, so it doesn't have to be filled again for every path
    template<typename T>
    static void reserve(std::vector<T>& list, size_t const size)
    {
        if (list.size() < size)
            list.resize(size * 2);
    }

    std::vector<Curve> curves;
    std::vector<Item> items; // in the order of the bands
    std::vector<uint32_t> bandEnds;
    std::vector<VZPoint> cells, innerCells, cellPoints;
    float innerArea = 0.0f;
    size_t numCells = 0, numCellPoints = 0;
    VZBounds bounds;
};
