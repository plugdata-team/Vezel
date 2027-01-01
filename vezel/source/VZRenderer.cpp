/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on NanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <numbers>
#include <unordered_map>

// Draws everything from VZGraphics on the GPU, on the render thread
class VZRenderer final {
public:
    explicit VZRenderer(std::unique_ptr<VZBackend> backend);
    ~VZRenderer();

    VZBackend& getBackend();

    // Runs a function on the render thread before the next frame, for example to change a texture. This is safe to call from any thread
    void addTask(std::function<void(VZBackend&)> task);
    void runTasks();

    // Only draws inside of these areas, in physical pixels
    void beginFrame(float width, float height, float pixelRatio, bool clear, std::vector<VZRectangle<int>> areas);
    void endFrame();

    void draw(VZGraphics const& graphics);

private:
    struct Impl;
    std::unique_ptr<Impl> const impl;
};

// Turns the curves of a path into straight lines, and prepares those for the shader that gives them their width.
class VZLineEncoder {
public:
    // How far a line can be from the curve
    explicit VZLineEncoder(float const maxError = 0.25f)
        : tolerance(maxError)
    {
    }

    // Turns the curves into lines
    void flatten(VZPath const& path, VZTransform const& transform)
    {
        points.clear();
        subpaths.clear();

        for (VZPath::Iterator i(path); i.next();) {
            // After the end of a closed subpath, a line continues from its last point, like in JUCE
            if (i.elementType != VZPath::Iterator::startNewSubPath && i.elementType != VZPath::Iterator::closePath && !subpaths.empty() && subpaths.back().closed) {
                auto const start = points.back();
                subpaths.push_back({ .first = points.size() });
                addPoint(start);
            }

            auto const p1 = Point(i.x1, i.y1).transformedBy(transform), p2 = Point(i.x2, i.y2).transformedBy(transform), p3 = Point(i.x3, i.y3).transformedBy(transform);
            auto const last = points.empty() ? Point() : points.back();
            switch (i.elementType) {
            case VZPath::Iterator::startNewSubPath:
                subpaths.push_back({ .first = points.size() });
                addPoint(p1);
                break;
            case VZPath::Iterator::lineTo:
                addPoint(p1);
                break;
            case VZPath::Iterator::quadraticTo:
                addBezier(last, last + (p1 - last) * (2.0f / 3.0f), p2 + (p1 - p2) * (2.0f / 3.0f), p2);
                break;
            case VZPath::Iterator::cubicTo:
                addBezier(last, p1, p2, p3);
                break;
            case VZPath::Iterator::closePath:
                if (!subpaths.empty())
                    subpaths.back().closed = true;
                break;
            }
        }

        finishSubpaths();
    }

    // This only stores the points along the middle of the line. The vertex shader moves them to both sides after the transform, so they can
    // stay the same if the line moves, rotates or zooms a bit. Every subpath has its straight parts first, and then its corners and caps:
    //
    //     0 ------- 1     points 0 to 2: the straight parts from 0 to 1 and from 1 to 2. The last one only marks the end
    //               |     after that: a corner at 1, and caps at 0 and 2. Instead of a position, these have how many points back that is
    //               2
    //
    // `width` is half of the line. Pixels can be up to 2 wide, that's only important for transparent lines
    void makeLine(float const width, VZStroke const& stroke, bool const isTransparent)
    {
        line.clear();
        crossesItself = isTransparent && canCrossItself(width + 1.0f);

        auto const isRound = stroke.joint == VZStroke::curved;
        auto const numWedges = static_cast<int>(std::ceil(std::min(256.0f, pi / (std::acos(width / (width + tolerance)) * 2.0f)))); // of half a circle, a part has two of them

        // Below this angle, all types of corners look the same. That's about 16 degrees, or less for wide lines
        auto const cosine = width / (width + tolerance * 0.5f);
        auto const straight = stroke.joint == VZStroke::mitered ? 0.96f : std::max(0.96f, 2.0f * cosine * cosine - 1.0f);

        for (auto const& subpath : subpaths) {
            auto const corners = getPoints(subpath);
            auto const n = corners.size();
            if (n < 2)
                continue;

            auto const add = [this](Point const p, float const flags) { line.push_back({ p.x, p.y, 0.0f, flags }); };
            if (subpath.closed)
                add(corners.back(), VZLineFlags::Hidden);
            auto const first = line.size();
            for (auto const p : corners)
                add(p, 0.0f);
            if (subpath.closed) {
                add(corners[0], VZLineFlags::Hidden);
                add(corners[1], VZLineFlags::Hidden);
            } else {
                line[first].w = VZLineFlags::Start;
                line[first + n - 2].w += VZLineFlags::End;
                line[first + n - 1].w = VZLineFlags::Hidden;
            }

            auto const addParts = [&](size_t const index, float const flags, int const count, bool const hasInside) {
                for (int i = hasInside && isTransparent && !crossesItself ? -1 : 0; i < count; i++)
                    line.push_back({ static_cast<float>(line.size() - index), static_cast<float>(i), 0.0f, flags + VZLineFlags::Part + static_cast<float>(count) * VZLineFlags::PartCount });
            };
            for (size_t i = subpath.closed ? 0 : 1; i < (subpath.closed ? n : n - 1); i++) {
                auto const d1 = corners[i] - (i > 0 ? corners[i - 1] : corners.back()), d2 = (i + 1 < n ? corners[i + 1] : corners[0]) - corners[i];
                auto const dot = d1.getDotProduct(d2), lengths = d1.getDistanceSquaredFromOrigin() * d2.getDistanceSquaredFromOrigin();
                if (dot > 0.0f && dot * dot >= straight * straight * lengths)
                    continue;

                line[first + i].w += VZLineFlags::Corner;
                if (subpath.closed && i == 0)
                    line[first + n].w += VZLineFlags::Corner;
                auto const angle = isRound ? std::acos(std::clamp(dot / std::sqrt(lengths), -1.0f, 1.0f)) : 0.0f;
                addParts(first + i, 0.0f, std::max(1, static_cast<int>(std::ceil(angle / pi * static_cast<float>(numWedges) * 0.5f))), true);
            }
            if (!subpath.closed) {
                auto const isRoundCap = stroke.cap == VZStroke::rounded;
                auto const count = isRoundCap ? (numWedges + 1) / 2 : 1;
                addParts(first, VZLineFlags::Start, count, isRoundCap);
                addParts(first + n - 1, VZLineFlags::End, count, isRoundCap);
            }
        }
    }

    // The outline of the lines for a fill, without holes in wide bends. `width` is half of the line
    VZPath getOutline(float const width, VZStroke const& stroke) const
    {
        constexpr float maxError = 0.1f;
        auto const joint = stroke.joint;
        auto const cap = stroke.cap;
        auto const maxAngle = std::max(0.01f, 2.0f * std::acos(std::max(0.0f, 1.0f - maxError / width))); // for one line of a round corner

        // If a corner is almost straight, all types look the same
        auto const miterLimit = std::max(1.0f + maxError / width, joint == VZStroke::mitered ? stroke.miterLimit : 0.0f);

        VZPath outline;
        auto isNew = true;
        auto const add = [&](Point const p) {
            if (std::exchange(isNew, false))
                outline.startNewSubPath(p);
            else
                outline.lineTo(p);
        };
        auto const getNormal = [](Point const direction) { return Point(direction.y, -direction.x); };
        auto const addArc = [&](Point const centre, Point const direction, float const angle) { // from the left side to the front
            auto const n = std::ceil(angle / maxAngle);
            for (float i = 0.0f; i <= n; i++)
                add(centre + (getNormal(direction) * std::cos(angle * i / n) + direction * std::sin(angle * i / n)) * width);
        };

        // The left side of a corner
        auto const addCorner = [&](Point const before, Point const p, Point const after) {
            auto const length1 = p.getDistanceFrom(before), length2 = after.getDistanceFrom(p);
            auto const d1 = (p - before) / length1, d2 = (after - p) / length2;
            auto const n1 = getNormal(d1) * width, n2 = getNormal(d2) * width;
            auto const cross = d1.x * d2.y - d1.y * d2.x, cosine = 1.0f + d1.getDotProduct(d2);

            if (cross < 0.0f && cosine > 1.0e-5f) { // otherwise it goes straight back, and both of these are rounding errors
                // On the inside, both edges can only be cut off where they meet if they are long enough
                if (-cross * width * 2.0f <= cosine * std::min(length1, length2)) {
                    add(p + (n1 + n2) / cosine);
                } else {
                    for (auto const& offset : { n1, Point(), n2 })
                        add(p + offset);
                }
            } else if (cosine * miterLimit * miterLimit >= 2.0f) {
                add(p + (n1 + n2) / cosine);
            } else if (joint == VZStroke::curved) {
                addArc(p, d1, std::atan2(std::abs(cross), cosine - 1.0f)); // cross can be -0
            } else {
                add(p + n1);
                add(p + n2);
            }
        };

        for (auto const& subpath : subpaths) {
            auto const n = subpath.numPoints;
            if (n < 2 || width <= 0.0f)
                continue;

            for (auto const goesBack : { false, true }) {
                auto const get = [&](size_t const i) { return points[subpath.first + (goesBack ? n - 1 - i % n : i % n)]; };
                for (size_t i = 1; i < (subpath.closed ? n + 1 : n - 1); i++)
                    addCorner(get(i - 1), get(i), get(i + 1));

                if (!subpath.closed) {
                    auto const end = get(n - 1), direction = (end - get(n - 2)) / end.getDistanceFrom(get(n - 2));
                    if (cap == VZStroke::rounded) {
                        addArc(end, direction, pi);
                    } else {
                        auto const middle = cap == VZStroke::square ? end + direction * width : end;
                        add(middle + getNormal(direction) * width);
                        add(middle - getNormal(direction) * width);
                    }
                }
                if (subpath.closed || goesBack) {
                    outline.closeSubPath();
                    isNew = true;
                }
            }
        }
        return outline;
    }

    std::span<VZPathPoint const> getLine() const
    {
        return line;
    }

    VZBounds const& getBounds() const
    {
        return bounds;
    }

    // Whether the last transparent line may cross itself
    bool doesCrossItself() const
    {
        return crossesItself;
    }

    // Calls the function with the start and end of every line segment
    template<typename Function>
    void forEachSegment(Function&& function)
    {
        for (auto const& subpath : subpaths) {
            auto const loop = getPoints(subpath);
            for (auto const* previous = loop.data() + loop.size() - 1; auto const& p : loop) {
                function(previous->x, previous->y, p.x, p.y);
                previous = &p;
            }
        }
    }

    // Also with whether it's the first line of its subpath, and whether it closes that
    void forEachLine(auto const& function) const
    {
        for (auto const& subpath : subpaths) {
            auto const corners = getPoints(subpath);
            auto const num = corners.size() - (subpath.closed ? 0 : 1);
            for (size_t i = 0; i < num; i++)
                function(corners[i], corners[(i + 1) % corners.size()], i == 0, subpath.closed && i + 1 == num);
        }
    }

private:
    using Point = VZPoint<float>;

    static constexpr auto pi = std::numbers::pi_v<float>;

    struct Subpath {
        size_t first = 0, numPoints = 0;
        bool closed = false;
    };

    void finishSubpaths()
    {
        bounds = {};
        for (auto& subpath : subpaths) {
            // If the first and last points are the same, remove the last and mark it as closed
            auto const corners = getPoints(subpath);
            if (isSamePoint(corners.back(), corners.front())) {
                subpath.numPoints--;
                subpath.closed = true;
            }
            for (auto const p : getPoints(subpath))
                bounds.include({ p.x, p.y, p.x, p.y });
        }
    }

    void addPoint(Point const p)
    {
        if (subpaths.empty() || (subpaths.back().numPoints > 0 && isSamePoint(points.back(), p)))
            return;

        points.push_back(p);
        subpaths.back().numPoints++;
    }

    // In equal steps, so that the lines are at most half of the tolerance away from the curve
    void addBezier(Point const p1, Point const p2, Point const p3, Point const p4)
    {
        auto const a = p4 - p3 * 3.0f + p2 * 3.0f - p1, b = (p3 - p2 * 2.0f + p1) * 3.0f, c = (p2 - p1) * 3.0f;
        auto const bend = std::max((p1 - p2 * 2.0f + p3).getDistanceFromOrigin(), (p2 - p3 * 2.0f + p4).getDistanceFromOrigin());
        auto const n = std::clamp(std::ceil(std::sqrt(1.5f * bend / tolerance)), 1.0f, 1024.0f);
        auto const outward = 1.0f / (6.0f * n * n); // so the lines are as much outside of the curve as inside of it
        for (float i = 1.0f; i < n; i++) {
            auto const t = i / n;
            addPoint(((a * t + b) * t + c) * t + p1 - (a * (3.0f * t) + b) * outward);
        }
        addPoint(p4);
    }

    // Whether a part of the line can be on top of another part. `width` includes the antialiasing. It can't if every part of it goes
    // towards its end, or if it's a convex shape
    bool canCrossItself(float const width) const
    {
        if (subpaths.size() != 1 || subpaths[0].numPoints < 2)
            return true;

        auto const closed = subpaths[0].closed;
        auto const corners = getPoints(subpaths[0]);
        auto const direction = corners.back() - corners.front();
        Point last;
        float lastLength = 0.0f, minCross = 0.0f, maxCross = 0.0f;
        int numReversals = 0;
        if (closed) {
            last = corners.front() - corners.back();
            lastLength = last.getDistanceFromOrigin();
            last /= lastLength;
        }

        for (size_t i = 0; i < corners.size() - (closed ? 0 : 1); i++) {
            auto next = corners[(i + 1) % corners.size()] - corners[i];
            auto const length = next.getDistanceFromOrigin();
            next /= length;
            if (!closed && next.getDotProduct(direction) <= 0.0f)
                return true;

            if (closed || i > 0) {
                // In a sharp corner, both sides overlap for a while
                auto const cross = next.x * last.y - last.x * next.y, dot = last.getDotProduct(next);
                if (dot < -0.9999f || std::abs(cross) * width * 2.0f >= (1.0f + dot) * std::min(lastLength, length))
                    return true;

                minCross = std::min(minCross, cross);
                maxCross = std::max(maxCross, cross);
                numReversals += (last.x < 0.0f) != (next.x < 0.0f);
            }
            last = next;
            lastLength = length;
        }
        return closed && (numReversals > 2 || std::min(-minCross, maxCross) > 0.001f);
    }

    std::span<Point const> getPoints(Subpath const& subpath) const
    {
        return std::span(points).subspan(subpath.first, subpath.numPoints);
    }

    bool isSamePoint(Point const a, Point const b) const
    {
        return a.getDistanceSquaredFrom(b) < tolerance * tolerance * 0.0016f;
    }

    std::vector<Point> points;
    std::vector<Subpath> subpaths;
    std::vector<VZPathPoint> line;
    VZBounds bounds;
    bool crossesItself = false;
    float const tolerance;
};

// Prepares paths for a shader that finds out how much of every pixel is inside. Splits them into quadratic curves that only go in one
// direction, and then into cells, so that a pixel only has to look at a few of those. It uses the cell that its centre is in.
// This stays right wherever the path gets drawn, if pixels aren't larger than 1 in the coordinates after the transform
class VZPathEncoder {
public:
    void encode(VZPath const& path, VZTransform const& transform)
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
            finishLine();
            if (std::ranges::any_of(std::span(curves).subspan(firstCurve), [](Curve const& c) { return std::isnan(c.p1.x + c.p1.y); }))
                curves.resize(firstCurve);
            firstCurve = curves.size();
        };

        for (VZPath::Iterator i(path); i.next();) {
            auto const p1 = getPoint(i.x1, i.y1);
            switch (i.elementType) {
            case VZPath::Iterator::startNewSubPath:
                finishSubpath();
                start = last = p1;
                break;
            case VZPath::Iterator::lineTo:
                addLine(last, p1);
                last = p1;
                break;
            case VZPath::Iterator::quadraticTo: {
                auto const p2 = getPoint(i.x2, i.y2);
                addCurve(last, p1, p2);
                last = p2;
                break;
            }
            case VZPath::Iterator::cubicTo: {
                auto const p2 = getPoint(i.x2, i.y2), p3 = getPoint(i.x3, i.y3);
                addCubic(last, p1, p2, p3);
                last = p3;
                break;
            }
            case VZPath::Iterator::closePath:
                finishSubpath();
                last = start;
                break;
            }
        }
        finishSubpath();
        makeCells();
    }

    // See VZPathPoint
    std::span<VZPathPoint const> getCurves() const
    {
        return std::span(cellPoints).first(numCellPoints);
    }

    std::span<VZPathPoint const> getCells() const
    {
        return std::span(cells).first(numCells * 2);
    }

    VZBounds const& getBounds() const
    {
        return bounds;
    }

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
    using Point = VZPoint<float>;

    static constexpr float maxError = 0.05f; // of the curves and lines
    static constexpr float margin = 0.51f; // half a pixel, with space for rounding errors
    static constexpr float minGap = 1.0f;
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

    // Combines it with the previous lines if those are almost straight. Outlines often have a lot of points in every pixel, and tiny steps backwards
    void addLine(Point const a, Point const b)
    {
        if (a == b)
            return;

        auto const getCross = [](Point const v, Point const w) { return v.x * w.y - v.y * w.x; };
        auto d = b - lineStart;
        auto length = std::sqrt(d.getDotProduct(d)); // faster than getDistanceFromOrigin()
        if (a != lineEnd || (lineLength > maxError && !(getCross(leftLimit, d) >= 0.0f && getCross(d, rightLimit) >= 0.0f && length > lineLength - maxError))) {
            finishLine();
            lineStart = a;
            d = b - a;
            length = std::sqrt(d.getDotProduct(d));
        }
        lineEnd = b;

        // The next point has to be between these two directions, so that the line goes close enough to this one
        if (length > maxError) {
            auto const side = Point(-d.y, d.x) * (maxError / length), left = d - side, right = d + side;
            auto const isFirst = lineLength <= maxError;
            if (isFirst || getCross(leftLimit, left) > 0.0f)
                leftLimit = left;
            if (isFirst || getCross(right, rightLimit) > 0.0f)
                rightLimit = right;
        }
        lineLength = std::max(lineLength, length);
    }

    void finishLine()
    {
        if (lineStart != lineEnd)
            curves.push_back({ lineStart, (lineStart + lineEnd) * 0.5f, lineEnd, true });
        lineStart = lineEnd = {};
        lineLength = 0.0f;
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

        auto const minBandHeight = std::clamp(8.0f * height / static_cast<float>(n), 3.0f, 6.0f); // lower if there are a lot of curves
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

        auto const addCell = [&](float const x1, float const x2, size_t const firstPoint, int const winding, bool const overlaps, bool const onlyLines) {
            if (winding == 0 && firstPoint == numCellPoints)
                return;
            auto const area = isSwapped ? VZPathPoint { y1, x1, y2, x2 } : VZPathPoint { x1, y1, x2, y2 };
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
            auto overlaps = false;
            std::array<float, 3> down { 1e30f, -1e30f, -1e30f }, up = down; // the top, bottom and right of the edges in this direction
            do {
                if (inBand[i].height != 0.0f) { // horizontal lines only end a group
                    auto const& c = curves[inBand[i].curve];
                    onlyLines = onlyLines && c.isLine;
                    auto const top = std::min(c.p0.y, c.p2.y), bottom = std::max(c.p0.y, c.p2.y);
                    auto& range = inBand[i].height > 0.0f ? down : up;
                    overlaps = overlaps || (top < range[1] && bottom > range[0] && inBand[i].x1 - margin < range[2] + margin);
                    range = { std::min(range[0], top), std::max(range[1], bottom), std::max(range[2], inBand[i].x2) };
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
    Point lineStart, lineEnd, leftLimit, rightLimit; // of the lines that addLine() combines
    float lineLength = 0.0f;
    std::vector<Item> items; // in the order of the bands
    std::vector<uint32_t> bandEnds;
    std::vector<VZPathPoint> cells, innerCells, cellPoints;
    float innerArea = 0.0f;
    size_t numCells = 0, numCellPoints = 0;
    VZBounds bounds;
};

// Visit each segment as a cubic. Straight lines have their control points at their ends.
static void forEachCurve(VZPath const& path, auto const& visit, float scale = 1.0f, float minStep = 0.0f)
{
    using Point = VZPoint<float>;
    Point start, last;
    bool first = true;
    for (VZPath::Iterator i(path); i.next();) {
        auto const a = Point(i.x1, i.y1) * scale, b = Point(i.x2, i.y2) * scale;
        std::array points { last, last, a, a };
        switch (i.elementType) {
        case VZPath::Iterator::startNewSubPath:
            start = last = a;
            first = true;
            continue;
        case VZPath::Iterator::lineTo: break;
        case VZPath::Iterator::quadraticTo:
            points = { last, last + (a - last) * (2.0f / 3.0f), b + (a - b) * (2.0f / 3.0f), b };
            break;
        case VZPath::Iterator::cubicTo: points = { last, a, b, Point(i.x3, i.y3) * scale }; break;
        case VZPath::Iterator::closePath: points = { last, last, start, start }; break;
        }
        // A series of tiny steps can still make a visible line. Accumulate from the last accepted endpoint.
        auto const tiny = [minStep](Point p, Point q) { return p.getDistanceSquaredFrom(q) < minStep * minStep; };
        if (minStep > 0.0f && tiny(last, points[3]) && tiny(last, points[1]) && tiny(points[2], points[3]))
            continue;
        visit(points, first, i.elementType == VZPath::Iterator::closePath);
        last = points[3];
        first = false;
    }
}

// Splits the lines of custom shaders into curves, which the vertex shader follows. Every 16 parts of a curve have four points: two for its
// start, control and end points, one for the directions of what is connected to its start and end (or 0), and then the length of the line
// before this curve, the first of these parts, the number of parts in the curve, and the length of the whole line
class VZWideLineEncoder {
public:
    void encode(VZPath const& path, float const scale)
    {
        points.clear();
        bounds = {};
        miter = 1.0f;
        firstPoint = lastCurve = 0;

        forEachCurve(path, [&](auto const& p, bool first, bool) {
            if (first)
                finishLine();
            addCurve(p[0], p[1], p[2], p[3]);
        }, scale, minStep);
        finishLine();
    }

    std::span<VZPathPoint const> getPoints() const
    {
        return points;
    }

    VZBounds const& getBounds() const
    {
        return bounds;
    }

    float getMiter() const { return miter; } // the longest one, relative to the line width

private:
    using Point = VZPoint<float>;

    void finishLine()
    {
        for (auto i = firstPoint + 3; i < points.size(); i += 4)
            points[i].w = length;
        firstPoint = lastCurve = points.size();
        length = 0.0f;
    }

    static constexpr float minStep = 0.01f;

    void addCurve(Point const a, Point b, Point c, Point const d)
    {
        auto const isSame = [](Point const p1, Point const p2) { return p1.getDistanceSquaredFrom(p2) < minStep * minStep; };
        auto const isLine = isSame(a, b) && isSame(c, d);

        // It needs a direction at both ends
        auto const size = isLine ? 1.0f / 3.0f : 0.01f;
        auto const second = isSame(a, b) ? a + ((isSame(a, c) || isLine ? d : c) - a) * size : b;
        if (isSame(c, d))
            c = d + ((isSame(b, d) || isLine ? a : b) - d) * size;
        b = second;

        auto const getDirection = [](Point const from, Point const to) { return (to - from) / to.getDistanceFrom(from); };
        auto const direction = getDirection(a, b);
        Point before;
        if (lastCurve < points.size()) {
            before = lastDirection;
            for (auto i = lastCurve + 2; i < points.size(); i += 4) {
                points[i].z = direction.x;
                points[i].w = direction.y;
            }
            miter = std::max(miter, 2.0f / std::max((before + direction).getDistanceFromOrigin(), 0.08f));
        }
        lastCurve = points.size();
        lastDirection = getDirection(c, d);

        auto const bend = std::max((a - b * 2.0f + c).getDistanceFromOrigin(), (b - c * 2.0f + d).getDistanceFromOrigin());
        auto const numParts = std::clamp(std::ceil(std::sqrt(5.0f * bend)), 1.0f, 1024.0f);
        for (float part = 0.0f; part < numParts; part += 16.0f)
            points.insert(points.end(), { { a.x, a.y, b.x, b.y }, { c.x, c.y, d.x, d.y }, { before.x, before.y, 0.0f, 0.0f }, { length, part, numParts, 0.0f } });
        for (auto const p : { a, b, c, d })
            bounds.include({ p.x, p.y, p.x, p.y });
        length += getLength(b - a, c - b, d - c);
    }

    // Gauss-Legendre quadrature, just like in the vertex shader
    static float getLength(Point const a, Point const b, Point const c)
    {
        auto const getSpeed = [&](float const t) { return (a * ((1.0f - t) * (1.0f - t)) + b * (2.0f * (1.0f - t) * t) + c * (t * t)).getDistanceFromOrigin(); };
        auto const getPair = [&](float const position, float const weight) { return weight * (getSpeed(0.5f - 0.5f * position) + getSpeed(0.5f + 0.5f * position)); };
        return 1.5f * (getPair(0.1834346425f, 0.3626837834f) + getPair(0.5255324099f, 0.3137066459f) + getPair(0.7966664774f, 0.2223810345f) + getPair(0.9602898565f, 0.1012285363f));
    }

    std::vector<VZPathPoint> points;
    VZBounds bounds;
    Point lastDirection;
    size_t firstPoint = 0, lastCurve = 0; // of the current line
    float length = 0.0f, miter = 1.0f;
};

// Unlike AffineTransform::getScaleFactor(), this also works if it's rotated
static float getAverageScale(VZTransform const& t)
{
    return (std::hypot(t.mat00, t.mat01) + std::hypot(t.mat10, t.mat11)) * 0.5f;
}

// Whether the scale isn't the same in every direction
static bool isStretched(VZTransform const& t)
{
    auto const x = t.mat00 * t.mat00 + t.mat10 * t.mat10, y = t.mat01 * t.mat01 + t.mat11 * t.mat11;
    return std::max(std::abs(x - y), std::abs(t.mat00 * t.mat01 + t.mat10 * t.mat11)) > 0.02f * std::max(x, y);
}

// Everything with the same last bits in its hash shares four places, so nothing has to be cleaned up
template<typename T>
static std::span<T> getSet(std::vector<T>& entries, uint64_t const hash)
{
    constexpr size_t setSize = 4;
    return std::span(entries).subspan((hash & (entries.size() / setSize - 1)) * setSize, setSize);
}

// Keeps paths in the memory of the GPU. A path stays the same when it moves, rotates or changes a bit in size, only the shaders know where
// it is. Lines have one size for every power of two, and other shapes have two
class VZPathCache {
public:
    explicit VZPathCache(VZBackend& vzBackend)
        : backend(vzBackend)
    {
    }

    // Valid until you get the next one
    struct Shape {
        VZGeometry const& geometry;
        VZTransform transform; // to where the path is now
        bool crossesItself = false;
        float miter = 0.0f; // the longest one of a wide line
        float length = 0.0f; // only for lines that may cross themselves
        bool isNew = false; // only for fills, if this is the first time
    };

    void beginFrame()
    {
        frame++;
    }

    // All transforms in here go from the path to the view
    Shape getFill(VZPath const& path, uint64_t const pathHash, VZTransform const& transform, float const pixelRatio)
    {
        // How many pixels one unit has in the path
        auto const determinant = std::abs(transform.getDeterminant()) * pixelRatio;
        auto const scaleX = getFillScale(determinant / std::hypot(transform.mat11, transform.mat01) * 1.01f);
        auto const scaleY = getFillScale(determinant / std::hypot(transform.mat10, transform.mat00) * 1.01f);

        auto isNew = false;
        auto const& entry = findEntry(getHash(pathHash, std::array { 1.0f, scaleX, scaleY }), [&](Entry& e) {
            saveFill(e, path, VZTransform::scale(scaleX, scaleY));
            isNew = true;
        });
        return { .geometry = entry.geometry, .transform = VZTransform::scale(1.0f / scaleX, 1.0f / scaleY).followedBy(transform), .isNew = isNew };
    }

    // `width` is after the transform, which can't be stretched here. Corners would have another angle
    Shape getLine(VZPath const& path, VZTransform const& transform, float const pixelRatio, float const width, VZStroke const& stroke, bool const isTransparent)
    {
        auto const size = getAverageScale(transform), scale = getPowerOfTwo(size * pixelRatio * 1.98f);

        // The width only has to be about right, this is one of 8 steps between two powers of two
        auto const halfWidth = std::exp2(std::ceil(std::log2(width * 0.5f * scale / size) * 8.0f - 0.1f) * 0.125f);
        auto const joint = static_cast<float>(stroke.joint), cap = static_cast<float>(stroke.cap);
        auto const& entry = findEntry(getHash(getPathHash(path), std::array { isTransparent ? 3.0f : 2.0f, scale, halfWidth, joint, cap }), [&](Entry& e) {
            lineEncoder.flatten(path, VZTransform::scale(scale));
            lineEncoder.makeLine(halfWidth, stroke, isTransparent);
            saveLine(e);
        });
        return { .geometry = entry.geometry, .transform = VZTransform::scale(1.0f / scale).followedBy(transform), .crossesItself = entry.crossesItself, .length = entry.length / scale * size };
    }

    // A line as a shape to fill. It gets its width in between the two transforms, and the second one can stretch it
    Shape getOutline(VZPath const& path, VZStroke const& stroke, VZTransform const& transform, VZTransform const& toView, float const pixelRatio)
    {
        // If it's stretched, only this exact shape stays the same
        auto const scale = getPowerOfTwo(getAverageScale(toView) * pixelRatio * 1.01f);
        auto const toPixels = isStretched(toView) ? toView.withAbsoluteTranslation(0.0f, 0.0f).scaled(pixelRatio) : VZTransform::scale(scale);
        auto const position = isStretched(toView) ? VZTransform::scale(1.0f / pixelRatio).translated(toView.getTranslationX(), toView.getTranslationY()) : VZTransform::scale(1.0f / scale).followedBy(toView);

        auto const joint = static_cast<float>(stroke.joint), cap = static_cast<float>(stroke.cap), miterLimit = stroke.miterLimit;
        auto const hash = getHash(getHash(getHash(getPathHash(path), std::array { 5.0f, stroke.thickness, joint, cap, miterLimit }), transform), toPixels);
        auto const& entry = findEntry(hash, [&](Entry& e) {
            auto const outlineScale = getAverageScale(toPixels) * 2.0f; // so that the curves are smooth enough
            lineEncoder.flatten(path, transform.scaled(outlineScale));
            saveFill(e, lineEncoder.getOutline(stroke.thickness * 0.5f * outlineScale, stroke), VZTransform::scale(1.0f / outlineScale).followedBy(toPixels));
        });
        return { .geometry = entry.geometry, .transform = position };
    }

    Shape getWideLine(VZPath const& path, VZTransform const& transform, float const pixelRatio)
    {
        auto const scale = getPowerOfTwo(getAverageScale(transform) * pixelRatio * 1.98f);
        auto const& entry = findEntry(getHash(getPathHash(path), std::array { 4.0f, scale }), [&](Entry& e) {
            wideLine.encode(path, scale);
            auto const points = wideLine.getPoints();
            e.geometry = { .kind = VZGeometry::Kind::WideLine, .numParts = static_cast<int>(points.size()) * 4, .bounds = wideLine.getBounds() };
            e.miter = wideLine.getMiter();
            backend.store(e.geometry, points);
        });
        return { .geometry = entry.geometry, .transform = VZTransform::scale(1.0f / scale).followedBy(transform), .miter = entry.miter };
    }

    static uint64_t getPathHash(VZPath const& path)
    {
        static constexpr int numPoints[] = { 1, 1, 2, 3, 0 }; // of each type of path element

        uint64_t hash = 0;
        for (VZPath::Iterator i(path); i.next();) {
            auto const n = numPoints[i.elementType];
            hash ^= (static_cast<uint64_t>(i.elementType) + 1) * hashMultiplier;
            if (n > 0)
                addToHash(hash, VZPoint<float>(i.x1, i.y1));
            if (n > 1)
                addToHash(hash, VZPoint<float>(i.x2, i.y2));
            if (n > 2)
                addToHash(hash, VZPoint<float>(i.x3, i.y3));
        }
        return hash;
    }

    static uint64_t getHash(uint64_t hash, auto const& values)
    {
        for (auto const& value : values)
            addToHash(hash, value);
        return hash;
    }

    static uint64_t getHash(uint64_t const hash, VZTransform const& t)
    {
        return getHash(hash, std::array { VZPoint<float>(t.mat00, t.mat01), VZPoint<float>(t.mat02, t.mat10), VZPoint<float>(t.mat11, t.mat12) });
    }

private:
    static constexpr size_t maxEntries = 1 << 16;
    static constexpr uint64_t hashMultiplier = 0x9e3779b97f4a7c15; // from the golden ratio, which spreads the bits well

    struct Entry {
        uint64_t hash = 0;
        uint64_t lastFrame = 0; // that used it
        VZGeometry geometry;
        float miter = 0.0f, length = 0.0f;
        bool crossesItself = false;
    };

    Entry& findEntry(uint64_t const hash, auto const& create)
    {
        auto const set = getSet(entries, hash);
        auto entry = std::ranges::find(set, hash, &Entry::hash);
        if (entry != set.end() && backend.keep(entry->geometry)) {
            entry->lastFrame = frame;
            return *entry;
        }

        if (entry == set.end()) {
            entry = std::ranges::min_element(set, {}, &Entry::lastFrame);
            if (entry->lastFrame + 1 >= frame && entries.size() < maxEntries) { // something still needs all of these
                std::vector<Entry> old(entries.size() * 2);
                old.swap(entries);
                for (auto const& e : old)
                    if (e.lastFrame + 1 >= frame)
                        *std::ranges::min_element(getSet(entries, e.hash), {}, &Entry::lastFrame) = e;
                return findEntry(hash, create);
            }
        }

        *entry = { .hash = hash, .lastFrame = frame };
        create(*entry);
        return *entry;
    }

    void saveFill(Entry& entry, VZPath const& path, VZTransform const& transform)
    {
        if (backend.wantsEdges()) {
            edgeEncoder.flatten(path, transform);
            edges.clear();
            edgeEncoder.forEachSegment([&](float x1, float y1, float x2, float y2) { edges.push_back({ x1, y1, x2, y2 }); });
            entry.geometry = { .kind = VZGeometry::Kind::Edges, .numParts = static_cast<int>(edges.size()), .bounds = edgeEncoder.getBounds() };
            backend.store(entry.geometry, edges);
            return;
        }

        encoder.encode(path, transform);
        auto const curves = encoder.getCurves(), cells = encoder.getCells();
        entry.geometry = { .kind = VZGeometry::Kind::Cells, .numParts = static_cast<int>(cells.size() / 2), .numCurvePoints = static_cast<int>(curves.size()), .numInnerParts = encoder.getNumInnerCells(), .innerArea = encoder.getInnerArea(), .bounds = encoder.getBounds() };
        backend.store(entry.geometry, curves, cells);
    }

    void saveLine(Entry& entry)
    {
        auto const line = lineEncoder.getLine();
        entry.geometry = { .kind = VZGeometry::Kind::Line, .numParts = static_cast<int>(line.size()), .bounds = lineEncoder.getBounds() };
        entry.crossesItself = lineEncoder.doesCrossItself();
        if (entry.crossesItself)
            lineEncoder.forEachSegment([&](float const x1, float const y1, float const x2, float const y2) { entry.length += std::hypot(x2 - x1, y2 - y1); });
        backend.store(entry.geometry, line);
    }

    // The largest one that isn't larger than this
    static float getPowerOfTwo(float const x)
    {
        return x > 1.0e-9f && x < 1.0e9f ? std::ldexp(1.0f, std::ilogb(x)) : 1.0f;
    }

    // If this is much smaller than the size on the screen, every pixel has to look at more curves
    static float getFillScale(float const x)
    {
        auto const powerOfTwo = getPowerOfTwo(x);
        return powerOfTwo * (x < powerOfTwo * std::numbers::sqrt2_v<float> ? 1.0f : std::numbers::sqrt2_v<float>);
    }

    template<typename T>
    static void addToHash(uint64_t& hash, T const& value)
    {
        uint64_t block = 0;
        static_assert(sizeof(T) <= sizeof(block));
        std::memcpy(&block, &value, sizeof(T));
        hash = (hash ^ block) * hashMultiplier;
        hash ^= hash >> 29; // not 32, because then the signs of x and y can cancel out those of the previous point
    }

    VZBackend& backend;
    VZLineEncoder lineEncoder, edgeEncoder { 0.1f };
    std::vector<VZPathPoint> edges;
    VZPathEncoder encoder;
    VZWideLineEncoder wideLine;
    std::vector<Entry> entries = std::vector<Entry>(1024);
    uint64_t frame = 2; // so that new entries weren't used in the last frame
};

// Remembers small fills, and where their pixels are in the texture for tiles
class VZTileCache {
public:
    struct Tile {
        uint64_t hash = 0;
        uint32_t firstFrame = 0, lastFrame = 0;
        int generation = -1; // of the texture, the tile is empty if it's an older one
        VZPoint<int> position;
    };

    void beginFrame()
    {
        frame++;
        canAdd = numRepeatedPoints > minRepeatedPoints;
        if (canAdd)
            numRepeatedPoints = 0;
    }

    // Returns nothing if the fill should be drawn without a tile. A frame with new tiles has a fixed cost, so those wait until enough
    // points were drawn again for nothing
    Tile* find(uint64_t const hash, int const numPoints, int const generation)
    {
        auto const set = getSet(tiles, hash);
        auto tile = std::ranges::find(set, hash, &Tile::hash);
        if (tile == set.end()) {
            tile = std::ranges::min_element(set, {}, &Tile::lastFrame);
            *tile = { .hash = hash, .firstFrame = frame };
        }
        tile->lastFrame = frame;
        if (tile->generation == generation)
            return &*tile;
        if (tile->firstFrame == frame)
            return nullptr;

        numRepeatedPoints += numPoints;
        return canAdd ? &*tile : nullptr;
    }

private:
    static constexpr int minRepeatedPoints = 10000;
    std::vector<Tile> tiles = std::vector<Tile>(4096);
    uint32_t frame = 0;
    int numRepeatedPoints = 0;
    bool canAdd = false;
};

// Keeps gradients that aren't just two colours from start to end in the rows of a texture
class VZColourRamps {
public:
    explicit VZColourRamps(VZBackend& vzBackend)
        : backend(vzBackend)
    {
    }

    void beginFrame()
    {
        // Keep one texture, and any others that were used in the last frame
        if (pages.size() > 1)
            std::erase_if(pages, [this](Page const& page) {
                if (page.image == pages.front().image || page.lastUse > previousFrame)
                    return false;
                backend.deleteImage(page.image);
                return true;
            });
        previousFrame = numUses;
    }

    struct Ramp {
        int image;
        uint32_t row;
    };

    Ramp getRamp(VZGradient const& gradient)
    {
        // Only get the stops once, even if there are a lot of rows to compare
        colours.clear();
        for (int i = 0, n = gradient.getNumColours(); i < n; i++)
            colours.emplace_back(gradient.getColourPosition(i), gradient.getColour(i));

        for (auto& page : pages) {
            auto const row = std::ranges::find(page.rows, colours, &Row::colours);
            if (row != page.rows.end())
                return use(page, *row);
        }

        // Draws wait until the end of the frame, so none of their rows can be overwritten yet
        for (auto& page : pages) {
            auto const row = std::ranges::min_element(page.rows, {}, &Row::lastUse);
            if (row->lastUse <= previousFrame)
                return upload(page, *row, gradient);
        }

        auto& page = pages.emplace_back();
        page.image = backend.reserveImage();
        backend.createImage(page.image, VZPixelFormat::ARGB, size, size, 0, nullptr);
        return upload(page, page.rows.front(), gradient);
    }

private:
    static constexpr int size = 256; // also in the shaders

    using Colours = std::vector<std::pair<double, VZColour>>;
    struct Row {
        Colours colours;
        uint64_t lastUse = 0;
    };

    struct Page {
        int image = 0;
        std::array<Row, size> rows;
        uint64_t lastUse = 0;
    };

    Ramp use(Page& page, Row& row)
    {
        page.lastUse = row.lastUse = ++numUses;
        return { page.image, static_cast<uint32_t>(&row - page.rows.data()) };
    }

    Ramp upload(Page& page, Row& row, VZGradient const& gradient)
    {
        row.colours.swap(colours);
        auto const ramp = use(page, row);
        decltype(VZColour().getPixelARGB()) pixels[size];
        gradient.createLookupTable(pixels, size);
        backend.updateImage(ramp.image, 0, static_cast<int>(ramp.row), size, 1, sizeof(pixels), pixels);
        return ramp;
    }

    VZBackend& backend;
    std::vector<Page> pages;
    Colours colours;
    uint64_t numUses = 0, previousFrame = 0;
};

// Keeps the masks of shadows in textures
class VZShadowTextures {
public:
    struct Shadow {
        VZShadowMask mask;
        int image;
        float opacity; // where the image is white
        uint64_t frame; // the last one that drew it
    };

    explicit VZShadowTextures(VZBackend& vzBackend)
        : backend(vzBackend)
    {
    }

    void beginFrame()
    {
        if (numPixels > maxPixels) {
            std::erase_if(shadows, [this](Shadow const& shadow) {
                if (shadow.frame == frame)
                    return false;
                backend.deleteImage(shadow.image);
                numPixels -= getSize(shadow.mask);
                return true;
            });
        }
        frame++;
    }

    // Valid until you get the next one
    Shadow const& get(std::span<VZGraphics::ShadowLayer const> const layers, float const cornerSize, VZPath const& path, float const scale)
    {
        auto shadow = std::ranges::find_if(shadows, [&](Shadow const& s) { return s.mask.isFor(layers, cornerSize, path, scale); });
        if (shadow == shadows.end()) {
            shadows.push_back(create({ layers, cornerSize, path, scale, true }));
            shadow = shadows.end() - 1;
        }
        shadow->frame = frame;
        return *shadow;
    }

private:
    static constexpr size_t maxPixels = 1 << 22; // 4 MB

    static size_t getSize(VZShadowMask const& mask)
    {
        return static_cast<size_t>(mask.getWidth()) * mask.getHeight();
    }

    Shadow create(VZShadowMask mask)
    {
        // Most shadows are very transparent, so use the whole range of the image. Colours only have 256 levels, so this is one of those
        auto const width = mask.getWidth(), height = mask.getHeight();
        auto const& alpha = mask.getPixels();
        auto const opacity = std::ceil(std::ranges::max(alpha) * 255.0f - 0.001f) / 255.0f;
        auto const bytesPerRow = VZBackend::getBytesPerRow(VZPixelFormat::SingleChannel, width);
        std::vector<uint8_t> pixels(static_cast<size_t>(bytesPerRow) * height);
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width && opacity > 0.0f; x++)
                pixels[static_cast<size_t>(y) * bytesPerRow + x] = static_cast<uint8_t>(std::min(255.0f, alpha[static_cast<size_t>(y) * width + x] / opacity * 255.0f + 0.5f));

        auto const image = backend.reserveImage();
        backend.createImage(image, VZPixelFormat::SingleChannel, width, height, 0, pixels.data());
        mask.clearPixels();
        numPixels += getSize(mask);
        return { std::move(mask), image, opacity, frame };
    }

    VZBackend& backend;
    std::vector<Shadow> shadows;
    size_t numPixels = 0;
    uint64_t frame = 0;
};

// Keeps signed distance fields of glyphs in a texture, so the same glyph can be drawn at different sizes
class VZGlyphAtlas {
public:
    struct Glyph {
        int image = 0;
        float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f; // in ems
        VZPathPoint coordinates {}; // in the image
        VZBounds bounds {}; // of the outline itself, relative to the tile. From 0 to 1
        float pixelsPerEm = 0.0f;
        VZPath outline; // in ems
        uint64_t outlineHash = 0;
        bool hasColours = false; // then the image is only for this glyph

        // The distance field becomes inaccurate if it's enlarged too much. Above this size, it needs the outline
        float getMaxPixelsPerEm() const
        {
            return outline.isEmpty() ? std::numeric_limits<float>::max() : image == 0 ? 0.0f : pixelsPerEm * 1.5f;
        }
    };

    explicit VZGlyphAtlas(VZBackend& vzBackend)
        : backend(vzBackend)
    {
    }

    // Starts again if there are too many glyphs, their indices are only valid for one generation
    bool clearIfFull()
    {
        if (numBytes < maxBytes)
            return false;

        for (auto const image : images)
            backend.deleteImage(image);
        images.clear();
        glyphs.clear();
        indices.clear();
        page = {};
        numBytes = 0;
        generation++;
        return true;
    }

    int getGeneration() const
    {
        return generation;
    }

    Glyph const& operator[](int const index) const { return glyphs[static_cast<size_t>(index)]; }

    // Adds the glyph if it's new, the distance field gets rendered at a fixed size
    int getIndex(VZFont const& font, uint32_t const fontId, int const number)
    {
        constexpr int pixelsPerEm = 32;
        constexpr int padding = 4;
        constexpr int maxTileSize = 256;
        constexpr float distanceScale = 32.0f; // also in the shaders

        auto const [it, isNew] = indices.try_emplace(static_cast<uint64_t>(fontId) << 32 | static_cast<uint32_t>(number), static_cast<int>(glyphs.size()));
        auto const index = it->second;
        if (!isNew)
            return index;

        auto [outline, colourImage, imageArea] = VZGraphics::getGlyphShape(font, number);

        auto& glyph = glyphs.emplace_back();
        if (colourImage.isValid()) {
            VZImage::BitmapData const pixels(colourImage, VZImage::BitmapData::readOnly);
            glyph = { .image = addImage(static_cast<size_t>(pixels.width) * pixels.height * 4 * 4 / 3), .x = imageArea.getX(), .y = imageArea.getY(), .width = imageArea.getWidth(), .height = imageArea.getHeight(), .hasColours = true };
            backend.createImage(glyph.image, VZPixelFormat::ARGB, pixels.width, pixels.height, VZImageFlags::GenerateMipmaps, nullptr);
            backend.updateImage(glyph.image, 0, 0, pixels.width, pixels.height, pixels.lineStride, pixels.data);
            return index;
        }

        lineEncoder.flatten(outline, VZTransform::scale(pixelsPerEm, pixelsPerEm));
        auto const& bounds = lineEncoder.getBounds();
        if (bounds.x2 <= bounds.x1 || bounds.y2 <= bounds.y1)
            return index;

        glyph.pixelsPerEm = pixelsPerEm;
        glyph.outline = std::move(outline);
        glyph.outlineHash = VZPathCache::getPathHash(glyph.outline);

        auto const left = bounds.x1 - padding, top = bounds.y1 - padding;
        auto const width = (static_cast<int>(std::ceil(bounds.x2 - bounds.x1 + 2 * padding)) + 3) & ~3; // a multiple of 4
        auto const height = static_cast<int>(std::ceil(bounds.y2 - bounds.y1 + 2 * padding));
        if (backend.wantsEdges() || width > maxTileSize || height > maxTileSize)
            return index;

        auto const numPixels = static_cast<size_t>(width) * height;
        std::vector<Segment> segments; // relative to the centre of the first pixel
        std::vector<int> windings(numPixels); // first only of the segments between this pixel and the next one
        lineEncoder.forEachSegment([&](float const x1, float const y1, float const x2, float const y2) {
            auto const& s = segments.emplace_back(Segment { x1 - left - 0.5f, y1 - top - 0.5f, x2 - left - 0.5f, y2 - top - 0.5f });
            auto const [minY, maxY] = std::minmax(s.y1, s.y2);
            for (int row = static_cast<int>(std::ceil(minY)); row < maxY; row++)
                windings[static_cast<size_t>(row) * width + static_cast<size_t>(s.x1 + (row - s.y1) / (s.y2 - s.y1) * (s.x2 - s.x1))] += s.y2 > s.y1 ? 1 : -1;
        });

        // From right to left, because the segments on the right side of a pixel decide if it's inside the glyph
        bool hasOverlaps = false;
        for (int row = 0; row < height; row++) {
            int winding = 0;
            for (int column = width - 1; column >= 0; column--) {
                winding = windings[static_cast<size_t>(row) * width + column] += winding;
                hasOverlaps = hasOverlaps || std::abs(winding) > 1;
            }
        }
        if (hasOverlaps)
            segments = getOuterSegments(segments);

        // The distance field has a range of 4 pixels, so a segment only changes the pixels around it
        constexpr float range = 4.0f;
        std::vector<float> distances(numPixels, range * range); // squared
        for (auto const& [startX, startY, endX, endY] : segments) {
            auto const dx = endX - startX, dy = endY - startY;
            auto const length = dx * dx + dy * dy;
            auto const [minX, maxX] = std::minmax(startX, endX);
            auto const [minY, maxY] = std::minmax(startY, endY);
            auto const firstColumn = std::max(static_cast<int>(minX - range), 0), lastColumn = std::min(static_cast<int>(maxX + range) + 1, width);
            auto const firstRow = std::max(static_cast<int>(minY - range), 0), lastRow = std::min(static_cast<int>(maxY + range) + 1, height);

            for (int row = firstRow; row < lastRow; row++) {
                auto const offset = static_cast<size_t>(row) * width;
                auto const y = row - startY;
                for (int column = firstColumn; column < lastColumn; column++) {
                    // The distance to the closest point on the segment
                    auto const x = column - startX;
                    auto const t = length > 0.0f ? std::clamp((x * dx + y * dy) / length, 0.0f, 1.0f) : 0.0f;
                    auto const ex = x - t * dx, ey = y - t * dy;
                    distances[offset + column] = std::min(distances[offset + column], ex * ex + ey * ey);
                }
            }
        }

        std::vector<uint8_t> pixels(numPixels);
        for (size_t i = 0; i < numPixels; i++) {
            auto const distance = std::sqrt(distances[i]) * (windings[i] != 0 ? 1.0f : -1.0f);
            pixels[i] = static_cast<uint8_t>(std::clamp(static_cast<int>(127.0f + distanceScale * distance + 0.5f), 0, 255));
        }

        auto const w = static_cast<float>(width), h = static_cast<float>(height);
        glyph.bounds = { (bounds.x1 - left) / w, (bounds.y1 - top) / h, (bounds.x2 - left) / w, (bounds.y2 - top) / h };
        glyph.x = left / pixelsPerEm;
        glyph.y = top / pixelsPerEm;
        glyph.width = static_cast<float>(width) / pixelsPerEm;
        glyph.height = static_cast<float>(height) / pixelsPerEm;
        addTile(glyph, width, height, pixels);
        return index;
    }

    struct Segment {
        float x1, y1, x2, y2;
    };

    // Variable fonts have shapes that overlap. This leaves out the parts of their edges that are inside of the glyph
    static std::vector<Segment> getOuterSegments(std::vector<Segment> const& segments)
    {
        auto const isInside = [&](float const x, float const y) {
            int winding = 0;
            for (auto const& [x1, y1, x2, y2] : segments)
                if ((y1 <= y) != (y2 <= y) && x1 + (y - y1) / (y2 - y1) * (x2 - x1) > x)
                    winding += y2 > y1 ? 1 : -1;
            return winding != 0;
        };

        std::vector<Segment> result;
        for (auto const& [x1, y1, x2, y2] : segments) {
            auto const length = std::hypot(x2 - x1, y2 - y1);
            auto const numParts = std::ceil(length * 4.0f);
            auto const dx = (x2 - x1) / numParts, dy = (y2 - y1) / numParts;
            auto const offsetX = 0.01f * (y2 - y1) / length, offsetY = -0.01f * (x2 - x1) / length;
            bool wasVisible = false;
            for (float i = 0.0f; i < numParts; i++) {
                auto const x = x1 + (i + 0.5f) * dx, y = y1 + (i + 0.5f) * dy;
                auto const isVisible = isInside(x + offsetX, y + offsetY) != isInside(x - offsetX, y - offsetY);
                if (isVisible && !wasVisible)
                    result.push_back({ x1 + i * dx, y1 + i * dy, 0.0f, 0.0f });
                if (isVisible) {
                    result.back().x2 = x1 + (i + 1.0f) * dx;
                    result.back().y2 = y1 + (i + 1.0f) * dy;
                }
                wasVisible = isVisible;
            }
        }
        return result;
    }

private:
    struct Page {
        int image = 0;
        VZBackend::Rows rows;
    };

    int addImage(size_t const size)
    {
        numBytes += size;
        return images.emplace_back(backend.reserveImage());
    }

    void addTile(Glyph& glyph, int const width, int const height, std::vector<uint8_t> const& pixels)
    {
        constexpr int gutter = 4; // empty space around the tile
        auto const fullWidth = width + 2 * gutter, fullHeight = height + 2 * gutter;

        auto position = page.rows.add(fullWidth, fullHeight, pageSize, page.image != 0 ? pageSize : 0);
        if (!position) {
            page = { .image = addImage(pageSize * pageSize), .rows = {} };
            backend.createImage(page.image, VZPixelFormat::SingleChannel, pageSize, pageSize, 0, nullptr);
            position = page.rows.add(fullWidth, fullHeight, pageSize, pageSize);
        }

        // Metal wants the rows aligned to 256 bytes if it has to copy them with the GPU
        auto const bytesPerRow = (fullWidth + 255) & ~255;
        std::vector<uint8_t> tile(static_cast<size_t>(bytesPerRow) * fullHeight);
        for (int row = 0; row < height; row++)
            std::memcpy(tile.data() + static_cast<size_t>(row + gutter) * bytesPerRow + gutter, pixels.data() + static_cast<size_t>(row) * width, width);
        backend.updateImage(page.image, position->x, position->y, fullWidth, fullHeight, bytesPerRow, tile.data());

        glyph.image = page.image;
        auto const x = static_cast<float>(position->x + gutter), y = static_cast<float>(position->y + gutter);
        glyph.coordinates = { x / pageSize, y / pageSize, (x + static_cast<float>(width)) / pageSize, (y + static_cast<float>(height)) / pageSize };
    }

    VZBackend& backend;
    VZLineEncoder lineEncoder { 0.125f };
    std::vector<Glyph> glyphs;
    std::unordered_map<uint64_t, int> indices;
    Page page;
    std::vector<int> images;
    size_t numBytes = 0;
    int generation = 0;

    static constexpr int pageSize = 2048;
    static constexpr size_t maxBytes = 128 * 1024 * 1024; // about 1000 emoji, everything in a window has to fit
};

// What this keeps to draw text more than once
struct VZGraphics::GlyphCache {
    struct Run {
        int image;
        size_t firstGlyph;
        bool hasColours; // then this is one glyph, with an image of its own
        VZGeometry geometry {};
    };

    int generation; // of the glyph atlas
    std::vector<Glyph> glyphs;
    std::vector<Run> runs;
    float runPixelsPerEm = 0.0f; // the smallest size that the runs are for
    float maxPixelsPerEm = std::numeric_limits<float>::max(); // anything larger needs outlines
};

struct VZRenderer::Impl final {
    explicit Impl(std::unique_ptr<VZBackend> vzBackend)
        : backend(std::move(vzBackend))
        , paths(*backend)
        , glyphAtlas(*backend)
        , colourRamps(*backend)
        , shadows(*backend)
    {
    }

    struct State {
        VZPaint paint = VZPaint::colour(VZColours::black);
        VZScissor scissor;
        VZTransform transform;
        VZBlendMode blendMode = VZBlendMode::sourceOver;
        float alpha = 1.0f;
        size_t numLayers = 0;
    };

    // Everything that needs a texture of its own: the parts of a layer that are on top of each other share their opacity, and
    // clip regions of any shape cut it off when it's finished
    struct Layer {
        State state; // from the outside
        VZRectangle<int> area; // in physical pixels
        std::function<void()> finish; // draws something inside of the layer
        std::function<void()> fill; // fills the shape of the clip region
    };

    State& state()
    {
        return states.back();
    }

    State const& state() const
    {
        return states.back();
    }

    // By anything other than a quarter turn, or skewed
    static bool isRotated(VZTransform const& t)
    {
        auto const [smallest, largest] = std::minmax({ std::max(std::abs(t.mat00), std::abs(t.mat11)), std::max(std::abs(t.mat01), std::abs(t.mat10)) });
        return smallest > 0.001f * largest;
    }

    static void applyAlpha(VZPaint& paint, float const alpha)
    {
        if (alpha == 1.0f)
            return;

        paint.innerColour = paint.innerColour.withMultipliedAlpha(alpha);
        paint.outerColour = paint.outerColour.withMultipliedAlpha(alpha);
        paint.majorDotColour = paint.majorDotColour.withMultipliedAlpha(alpha);
    }

    // Moves the paint to where we're drawing, and applies the alpha
    VZPaint getPaint(VZPaint const& paint) const
    {
        auto result = paint;
        if (paint.type != VZPaintType::Colour && paint.type != VZPaintType::Layer)
            result.transform = paint.transform.followedBy(state().transform);
        applyAlpha(result, state().alpha);
        return result;
    }

    VZBackend::Style getStyle(VZPaint const& paint) const
    {
        // Just like in JUCE, the blend mode is only for images. Those can also be inside of a clip region that needs a texture, then all of it gets the blend mode
        auto const isImage = paint.type == VZPaintType::Image || paint.type == VZPaintType::AlphaImage || paint.type == VZPaintType::PixelImage || paint.type == VZPaintType::Layer;
        return { paint, state().scissor, isImage ? state().blendMode : VZBlendMode::sourceOver };
    }

    void save()
    {
        states.push_back(state());
    }

    void restore()
    {
        if (states.size() <= 1)
            return;

        states.pop_back();
        while (layers.size() > state().numLayers)
            endTexture();
    }

    void addTransform(VZTransform const& transform)
    {
        state().transform = transform.followedBy(state().transform);
    }

    void beginLayer(float const opacity, bool const needsTexture, VZRectangle<float> const& bounds)
    {
        save();
        state().alpha *= opacity;
        if (VEZEL_ACCURATE_LAYERS && (needsTexture || state().blendMode != VZBlendMode::sourceOver)) {
            // The blend mode is only for the images inside of the layer
            auto const blendMode = std::exchange(state().blendMode, VZBlendMode::sourceOver);
            beginTexture(nullptr, nullptr, (bounds.transformedBy(state().transform) * pixelRatio).getSmallestIntegerContainer().expanded(1));
            state().blendMode = blendMode;
        }
    }

    // Returns false if there's nothing to see, or if the clip region should only be an approximation
    bool beginClip(std::function<void()> fill = nullptr, std::function<void()> finish = nullptr)
    {
        return VEZEL_ACCURATE_CLIPS && beginTexture(std::move(fill), std::move(finish));
    }

    // In physical pixels
    VZRectangle<int> getVisibleArea() const
    {
        auto const& scissor = state().scissor;
        auto area = scissor.cut.getIntersection(layers.empty() ? backend->getFramebufferBounds() : layers.back().area);
        if (layers.empty())
            area = area.getIntersection(std::accumulate(damage.begin(), damage.end(), VZRectangle<int>(), [](auto const& a, auto const& b) { return a.getUnion(b); }));

        auto const clip = VZRectangle<float>().expanded(std::max(0.0f, scissor.extent[0]), std::max(0.0f, scissor.extent[1]));
        return area.getIntersection((clip.transformedBy(scissor.transform) * pixelRatio).getSmallestIntegerContainer().expanded(1));
    }

    // Returns false if there's nothing to see. If you know where everything is, in physical pixels, the texture can be smaller
    bool beginTexture(std::function<void()> fill = nullptr, std::function<void()> finish = nullptr, std::optional<VZRectangle<int>> const bounds = {})
    {
        auto area = getVisibleArea();
        if (bounds)
            area = area.getIntersection(*bounds);
        if (area.isEmpty())
            return false;

        // GPUs draw in blocks of 2x2 pixels. This keeps those in the same place, so that the antialiasing looks the same as without a texture
        area = VZRectangle<int>::leftTopRightBottom(area.getX() & ~1, area.getY() & ~1, (area.getRight() + 1) & ~1, (area.getBottom() + 1) & ~1);
        backend->beginLayer(area);
        layers.push_back({ state(), area, std::move(finish), std::move(fill) });
        state().scissor = {};
        state().blendMode = VZBlendMode::sourceOver;
        state().alpha = 1.0f;
        state().numLayers = layers.size();
        return true;
    }

    void endTexture()
    {
        if (layers.back().finish)
            layers.back().finish();

        auto const layer = std::move(layers.back());
        layers.pop_back();
        auto const result = backend->endLayer();
        if (!result)
            return;

        auto const& [paint, area] = *result;
        states.push_back(layer.state);
        state().paint = paint;
        if (layer.fill) {
            layer.fill();
        } else {
            state().transform = paint.transform;
            drawRect(area, paint);
        }
        states.pop_back();
    }

    // The margin is for the antialiasing, and for windows that get rounded to whole pixels
    bool isVisible(VZRectangle<float> const& area) const
    {
        auto const& scissor = state().scissor;
        auto const bounds = (transformBounds(area, state().transform) * pixelRatio).expanded(2.0f);
        auto const isInside = [&bounds](VZRectangle<int> const& visible) { return bounds.intersects(visible.toFloat()); };
        return isInside(scissor.cut) && bounds.intersects(scissor.getBounds() * pixelRatio) && std::ranges::any_of(damage, isInside);
    }

    // Then there's no need to check the parts of it
    bool isFullyVisible(VZRectangle<float> const& area) const
    {
        auto const& scissor = state().scissor;
        auto const bounds = transformBounds(area, state().transform) * pixelRatio;
        auto const isInside = [&bounds](VZRectangle<int> const& visible) { return visible.toFloat().contains(bounds); };
        return isInside(scissor.cut) && (scissor.getBounds() * pixelRatio).expanded(2.0f).contains(bounds) && std::ranges::any_of(damage, isInside);
    }

    void drawEffects(std::shared_ptr<VZEffectDrawing const> const& effects)
    {
        auto const [passes, sourceTransform] = effects->getPlan(state().transform.scaled(pixelRatio), getVisibleArea(), std::min(8192, backend->getMaxImageSize()) - 2, 16000000);
        if (passes.empty() || passes.back().area.isEmpty())
            return;

        // Every pass is a layer, with an empty pixel around it so that everything outside of it is transparent as well.
        // The first one has to be the deepest, because all others can use it
        for (auto const& pass : std::views::reverse(passes))
            if (!pass.area.isEmpty())
                backend->beginLayer(pass.area.expanded(1));

        std::vector<std::optional<std::pair<VZPaint, VZRectangle<float>>>> results;
        for (auto const& pass : passes) {
            if (pass.area.isEmpty()) {
                results.emplace_back();
                continue;
            }

            if (pass.source) {
                layers.push_back({ .area = pass.area });
                states.push_back({ .scissor = { .cut = pass.area }, .transform = sourceTransform.scaled(1.0f / pixelRatio), .numLayers = layers.size() });
                // A filter can need source pixels outside the damage on the screen.
                auto const screenDamage = std::exchange(damage, { pass.area });
                pass.source->replay(*this);
                damage = screenDamage;
                states.pop_back();
                layers.pop_back();
            } else {
                std::array<VZBackend::EffectInput, 2> inputs;
                for (size_t i = 0; i < 2; i++) {
                    if (pass.inputs[i] < 0 || !results[pass.inputs[i]])
                        continue;

                    auto const& [paint, textureArea] = *results[pass.inputs[i]];
                    auto const area = passes[pass.inputs[i]].area.expanded(1).toFloat();
                    inputs[i] = { paint.image, area, textureArea.getPosition() - area.getPosition() };
                }
                if (pass.type == VZEffectDrawing::TURBULENCE)
                    inputs[1].image = getNoise(pass.seed);
                backend->drawEffect(pass, inputs);
            }
            results.push_back(backend->endLayer());
        }

        if (auto const& result = results.back()) {
            save();
            state().transform = result->first.transform;
            drawRect(result->second, result->first);
            restore();
        }
    }

    int getNoise(int const seed)
    {
        auto const [it, isNew] = noises.try_emplace(seed);
        if (isNew) {
            it->second = backend->reserveImage();
            backend->createImage(it->second, VZPixelFormat::ARGB, 256, 3, 0, VZEffectDrawing::getNoise(seed).data());
        }
        return it->second;
    }

    // With space for the antialiasing
    VZRectangle<float> getAreaWithEdges(VZRectangle<float> const& area) const
    {
        return area.expanded(1.0f / std::max(0.001f, getAverageScale(state().transform)));
    }

    // JUCE rounds the edges of rectangles to whole pixels, unless they are rotated or mirrored
    bool hasSharpClips() const
    {
        return hasUprightScale(state().transform);
    }

    // The tolerance is for edges that are on whole pixels, apart from rounding errors
    VZRectangle<int> getPixels(VZRectangle<float> const& area) const
    {
        return (area.transformedBy(state().transform) * pixelRatio).reduced(0.01f).getSmallestIntegerContainer();
    }

    VZRectangle<float> fromPixels(VZRectangle<int> const& pixels) const
    {
        return (pixels.toFloat() / pixelRatio).transformedBy(state().transform.inverted());
    }

    // The same as fromPixels(getPixels(area)), but without inverting the transform. Only for hasSharpClips()
    VZRectangle<float> roundToPixels(VZRectangle<float> const& area) const
    {
        auto const& t = state().transform;
        auto const round = [this](float const start, float const end, float const scale, float const offset) {
            // Converting to int and back is a lot faster than std::floor() and std::ceil() if those are function calls
            auto const floor = [](float const position) {
                auto const whole = static_cast<float>(static_cast<int>(position));
                return whole > position ? whole - 1.0f : whole;
            };
            constexpr float tolerance = 0.01f;
            auto const first = (start * scale + offset) * pixelRatio, last = (end * scale + offset) * pixelRatio;
            auto const firstPixel = floor(first + tolerance), lastPixel = -floor(tolerance - last);
            if (first == firstPixel && last == lastPixel)
                return std::pair(start, end); // it already is on whole pixels

            return std::pair((firstPixel / pixelRatio - offset) / scale, (lastPixel / pixelRatio - offset) / scale);
        };
        auto const [left, right] = round(area.getX(), area.getRight(), t.mat00, t.mat02);
        auto const [top, bottom] = round(area.getY(), area.getBottom(), t.mat11, t.mat12);
        return VZRectangle<float>::leftTopRightBottom(left, top, right, bottom);
    }

    void clipToPath(VZPath const& path)
    {
        reduceClip(getAreaWithEdges(path.getBounds()), 0.0f);
        beginClip([this, &path] { fillPath(path, {}); });
    }

    // It's faster to draw everything in each part of a clip region than to use a texture, unless there are a lot
    static constexpr size_t maxParts = 8;

    void clipToRectangles(std::span<VZRectangle<int> const> const areas)
    {
        auto const areOnWholePixels = std::ranges::all_of(areas, [this](auto const& area) { return isOnWholePixels(area.toFloat(), state().transform); });
        VZRectangle<float> bounds;
        for (auto const& area : areas)
            bounds = bounds.getUnion(area.toFloat());
        reduceClip(areOnWholePixels ? bounds : getAreaWithEdges(bounds), 0.0f);

        if (areOnWholePixels && areas.size() <= maxParts) {
            std::vector<VZRectangle<int>> parts;
            for (auto const& area : areas) {
                auto const pixels = (area.toFloat().transformedBy(state().transform) * pixelRatio).toNearestIntEdges();
                parts = subtract(parts, pixels);
                parts.push_back(pixels);
            }
            if (auto const& others = state().scissor.parts) {
                std::vector<VZRectangle<int>> visible;
                for (auto const& part : parts)
                    for (auto const& other : *others)
                        if (auto const both = part.getIntersection(other); !both.isEmpty())
                            visible.push_back(both);
                parts.swap(visible);
            }
            if (parts.size() <= maxParts) {
                state().scissor.parts = std::make_shared<std::vector<VZRectangle<int>>>(std::move(parts));
                return;
            }
        }

        beginClip([this, areas = std::vector(areas.begin(), areas.end()), areOnWholePixels] { // this happens later
            if (areOnWholePixels) {
                for (auto const& area : areas)
                    fillRect(area.toFloat());
            } else {
                // Where two of them touch each other, another one goes on top so that you don't see the edges
                VZPath path;
                for (auto const& area : areas)
                    path.addRectangle(area);
                for (auto const& a : areas) {
                    for (auto const& b : areas) {
                        for (auto const& [x, y] : { std::pair(1, 0), std::pair(0, 1) })
                            if (&a < &b && a.expanded(x, y).intersects(b))
                                path.addRectangle(a.expanded(x, y).getIntersection(b.expanded(x, y)));
                    }
                }
                fillPath(path, {});
            }
        });
    }

    void excludeClip(VZRectangle<float> const& area, VZRectangle<float> const& clipBounds)
    {
        if (!hasSharpClips()) {
            auto const bounds = clipBounds.toNearestInt();
            clipToRectangles(subtract({ &bounds, 1 }, area.toNearestInt()));
            return;
        }

        auto parts = state().scissor.parts ? *state().scissor.parts : std::vector { getPixels(clipBounds) };
        parts = subtract(parts, (area.transformedBy(state().transform) * pixelRatio).expanded(0.01f).getLargestIntegerWithin());
        if (parts.size() <= maxParts) {
            state().scissor.parts = std::make_shared<std::vector<VZRectangle<int>>>(std::move(parts));
            return;
        }

        beginClip([this, parts] {
            for (auto const& part : parts)
                fillRect(fromPixels(part));
        });
    }

    void clipToImage(VZTexture::Ptr const& texture, VZTransform const& transform)
    {
        auto const toView = transform.followedBy(state().transform);
        auto const fill = [this, &texture, toView] {
            state().transform = toView;
            fillRect(texture->getTiles().back().bounds.getUnion({ 1, 1 }).toFloat());
        };
        beginClip(fill, [this, &texture, toView] {
            states.push_back({ .transform = toView, .blendMode = VZBlendMode::destinationIn });
            drawTexture(texture, {}, VZColours::white, VZImageQuality::smooth);
            states.pop_back();
        });
    }

    void endLayer()
    {
        restore();
    }

    void setBlendMode(VZBlendMode const mode)
    {
        state().blendMode = mode;
    }

    // Whether a rounded rectangle is completely inside of the scissor
    static bool isInside(VZScissor const& scissor, VZRectangle<float> const& area, float const radius, VZTransform const& toScissor)
    {
        auto const scale = std::max(std::hypot(toScissor.mat00, toScissor.mat01), std::hypot(toScissor.mat10, toScissor.mat11));
        auto const centres = area.reduced(radius);
        return std::ranges::all_of(std::array { centres.getTopLeft(), centres.getTopRight(), centres.getBottomLeft(), centres.getBottomRight() }, [&](auto const& centre) {
            // How far the circle in this corner is from the edge of the scissor, negative if it's inside
            auto const p = centre.transformedBy(toScissor);
            auto const x = std::abs(p.x) - scissor.extent[0] + scissor.radius, y = std::abs(p.y) - scissor.extent[1] + scissor.radius;
            auto const distance = std::hypot(std::max(x, 0.0f), std::max(y, 0.0f)) + std::min(std::max(x, y), 0.0f) - scissor.radius;
            return distance + radius * scale < 0.01f;
        });
    }

    void reduceClip(VZRectangle<float> area, float const cornerSize)
    {
        if (cornerSize <= 0.0f && !area.isEmpty() && area.toNearestInt().toFloat() == area && hasSharpClips())
            area = roundToPixels(area);

        auto const radius = std::min({ cornerSize, area.getWidth() * 0.5f, area.getHeight() * 0.5f });

        // Bring the current scissor into the current transform. This is an approximation if the rotation is different
        auto& scissor = state().scissor;
        auto const t = scissor.transform.followedBy(state().transform.inverted());
        auto const extentX = scissor.extent[0] * std::abs(t.mat00) + scissor.extent[1] * std::abs(t.mat01);
        auto const extentY = scissor.extent[0] * std::abs(t.mat10) + scissor.extent[1] * std::abs(t.mat11);
        auto const current = VZRectangle<float>(t.mat02, t.mat12, 0.0f, 0.0f).expanded(extentX, extentY);
        auto const visible = area.getIntersection(current);

        auto const setScissor = [&](VZRectangle<float> const& newArea) {
            scissor.transform = VZTransform::translation(newArea.getCentre()).followedBy(state().transform);
            scissor.extent[0] = newArea.getWidth() * 0.5f;
            scissor.extent[1] = newArea.getHeight() * 0.5f;
            scissor.radius = radius;
        };
        auto const cutScissor = [&](VZRectangle<float> const& newArea) {
            if (isRotated(state().transform) && beginClip())
                setScissor(area);
            else
                scissor.cut = scissor.cut.getIntersection((newArea.transformedBy(state().transform) * pixelRatio).toNearestIntEdges());
        };

        if (visible.isEmpty()) {
            setScissor(visible);
            scissor.extent[0] = scissor.extent[1] = -VZScissor::unlimited;
            return;
        }

        // Two shapes that can both cut something off, and don't fit in one scissor
        if (isRotated(t) || (radius > 0.0f && scissor.radius > 0.0f)) {
            if (isInside(scissor, area, radius, t.inverted()) || beginClip()) {
                setScissor(area);
                return;
            }
        }

        // Round corners have to stay where they are, so a rounded scissor can only become smaller by cutting it
        if (radius > 0.0f) {
            if (!current.contains(area))
                cutScissor(current);
            setScissor(area);
            return;
        }

        // If the corners aren't visible, it can become a normal rectangle
        auto const corner = scissor.radius * getAverageScale(t);
        if (scissor.radius > 0.0f && !current.reduced(corner, 0.0f).contains(visible) && !current.reduced(0.0f, corner).contains(visible)) {
            if (!area.contains(current))
                cutScissor(area);
            return;
        }

        setScissor(visible);
    }

    void setColour(VZColour const colour)
    {
        state().paint = VZPaint::colour(colour);
    }

    void setGradient(VZGradient const& gradient, VZTransform const& transform, float const opacity)
    {
        auto const lastColour = gradient.getNumColours() - 1;
        VZPaint paint;
        paint.innerColour = gradient.getColour(0).withMultipliedAlpha(opacity);
        paint.outerColour = gradient.getColour(lastColour).withMultipliedAlpha(opacity);

        auto const isConical = hasStartCircle(gradient);
        if (isConical) {
#if JUCE_MAJOR_VERSION != 8
            auto const difference = gradient.point2 - gradient.point1;
            paint.transform = VZTransform::translation(gradient.point1);
            paint.extent[0] = difference.x;
            paint.extent[1] = difference.y;
            paint.radius = gradient.startRadius;
            paint.feather = gradient.endRadius - gradient.startRadius;
#endif
        } else if (gradient.isRadial) {
            // A circle, with an edge that is so soft that it reaches from the middle to the end of the gradient
            auto const [centre, radius] = getGradientCircle(gradient);
            paint.transform = VZTransform::translation(centre);
            paint.feather = std::max(1.0e-6f, radius);
            paint.radius = paint.extent[0] = paint.extent[1] = paint.feather * 0.5f;
        } else {
            // A box that is so large that you only see one side of it, which has a soft edge between the two points
            auto const start = gradient.point1, end = gradient.point2;
            auto const length = start.getDistanceFrom(end);
            paint.feather = std::max(1.0e-6f, length);
            auto const large = 1.0e5f / std::max(1.0e-6f, getAverageScale(transform));
            auto const direction = length > 0.0001f ? (end - start) / length : VZPoint<float>(0.0f, 1.0f);
            paint.transform = { direction.y, direction.x, start.x - direction.x * large, -direction.x, direction.y, start.y - direction.y * large };
            paint.extent[0] = large;
            paint.extent[1] = large + length * 0.5f;
        }
        auto const usesRamp = gradient.getNumColours() > 2 || gradient.getColourPosition(0) > 0.0 || gradient.getColourPosition(lastColour) < 1.0
            || (paint.innerColour.getAlpha() != paint.outerColour.getAlpha() && paint.innerColour.withAlpha(1.0f) != paint.outerColour.withAlpha(1.0f));
        uint32_t spread = 0;
#if JUCE_MAJOR_VERSION != 8
        spread = gradient.spreadMethod == VZGradient::SpreadMethod::reflect ? 1 : gradient.spreadMethod == VZGradient::SpreadMethod::repeat ? 2 : 0;
#endif
        paint.transform = paint.transform.followedBy(transform);
        if (isConical || usesRamp || spread != 0) {
            paint.type = isConical ? VZPaintType::ConicalRamp : VZPaintType::ColourRamp;
            paint.innerColour = VZColours::white.withAlpha(opacity);
            auto const ramp = colourRamps.getRamp(gradient);
            paint.ramp = ramp.row;
            paint.spread = spread;
            paint.image = ramp.image;
        }
        state().paint = paint;
    }

    static VZPaint getImagePaint(VZTexture const& texture, VZTexture::Tile const& tile, VZTransform const& transform, VZColour const colour)
    {
        VZPaint paint;
        paint.type = texture.isAlphaOnly() ? VZPaintType::AlphaImage : VZPaintType::Image;
        paint.transform = transform;
        paint.imageSize[0] = static_cast<float>(tile.bounds.getWidth());
        paint.imageSize[1] = static_cast<float>(tile.bounds.getHeight());
        paint.innerColour = colour;
        paint.image = tile.image;
        return paint;
    }

    void setTiledImage(VZTexture::Ptr const& texture, VZTransform const& transform, float const opacity)
    {
        state().paint = getImagePaint(*texture, texture->getTiles().front(), transform, VZColours::white.withAlpha(opacity));
    }

    void drawTexture(VZTexture::Ptr const& texture, VZTransform const& transform, VZColour const colour, VZImageQuality const quality)
    {
        states.push_back(state());
        addTransform(transform);
        for (auto const& tile : texture->getTiles()) {
            auto const area = tile.bounds.toFloat();
            state().paint = getImagePaint(*texture, tile, VZTransform::translation(area.getX(), area.getY()), texture->isAlphaOnly() ? colour : VZColours::white.withAlpha(colour.getFloatAlpha()));
            if (quality == VZImageQuality::pixelated && !texture->isAlphaOnly())
                state().paint.type = VZPaintType::PixelImage;
            fillRect(area);
        }
        states.pop_back();
    }

    void fillPath(VZPath const& path, VZTransform const& transform)
    {
        fillPathWith(getPaint(state().paint), path, VZPathCache::getPathHash(path), transform.followedBy(state().transform));
    }

    // Keeps the pixels of small fills that look the same in more than one frame. Only the colour and whole pixels of the position can change
    bool drawTile(VZPaint const& paint, VZPath const& path, uint64_t const hash, VZTransform const& toView, VZPathCache::Shape const& shape)
    {
        constexpr int minPoints = 10; // simpler shapes aren't faster with a tile
        if (paint.type != VZPaintType::Colour || shape.geometry.numCurvePoints < minPoints)
            return false;

        auto const maxSize = shape.geometry.numCurvePoints < 500 ? 100.0f : 300.0f; // a large tile is only worth it for a complicated shape
        auto const toPixels = toView.scaled(tileScale.x, tileScale.y);
        if (!(std::max(std::abs(toPixels.mat02), std::abs(toPixels.mat12)) < 1.0e5f))
            return false;

        auto const position = VZPoint<float>(std::round(toPixels.mat02 * tileSteps), std::round(toPixels.mat12 * tileSteps)) / tileSteps;
        auto const whole = VZPoint<float>(std::floor(position.x), std::floor(position.y));
        auto const offset = position - whole;
        auto const inTile = toPixels.withAbsoluteTranslation(offset.x, offset.y);
        auto const bounds = path.getBoundsTransformed(inTile);
        if (!(std::max(bounds.getWidth(), bounds.getHeight()) <= maxSize && std::max(std::abs(bounds.getX()), std::abs(bounds.getY())) < 1.0e5f))
            return false;

        auto const tileHash = VZPathCache::getHash(VZPathCache::getHash(hash, inTile), std::array { path.isUsingNonZeroWinding() });
        auto const generation = backend->getTileGeneration();
        auto* const tile = tiles.find(tileHash, shape.geometry.numCurvePoints, generation);
        if (!tile)
            return false;

        auto const tileBounds = bounds.expanded(0.51f).getSmallestIntegerContainer();
        auto const area = tileBounds + whole.toInt();
        if (tile->generation != generation) {
            auto const slot = backend->beginTile(area.getWidth(), area.getHeight());
            if (!slot)
                return false;

            tile->generation = generation;
            tile->position = *slot;
            auto const white = VZPaint::colour(VZColours::white);
            VZScissor const everything;
            auto const positionInTile = (offset - tileBounds.getPosition().toFloat()) / tileScale;
            backend->draw({ .paint = white, .scissor = everything, .blendMode = VZBlendMode::sourceOver, .evenOdd = !path.isUsingNonZeroWinding() }, shape.geometry, shape.transform.withAbsoluteTranslation(positionInTile.x, positionInTile.y));
            backend->endLayer();
        }

        auto tilePaint = backend->getLayerPaint(VZBackend::tilePass, tile->position - area.getPosition());
        tilePaint.innerColour = paint.innerColour;
        auto const source = area.withPosition(tile->position).toFloat();
        drawRects({ { source.getX(), source.getY(), source.getRight(), source.getBottom() } }, { tilePaint, state().scissor, VZBlendMode::sourceOver }, tilePaint.transform);
        return true;
    }

    void fillPathWith(VZPaint const& paint, VZPath const& path, uint64_t const hash, VZTransform const& toView)
    {
        // The shader thinks that pixels are upright rectangles in the coordinates of the path. Those can't be rotated and stretched at once
        if (isStretched(toView) && isRotated(toView)) {
            auto transformed = path;
            transformed.applyTransform(toView.withAbsoluteTranslation(0.0f, 0.0f));
            fillPathWith(paint, transformed, VZPathCache::getPathHash(transformed), VZTransform::translation(toView.getTranslationX(), toView.getTranslationY()));
            return;
        }

        auto const shape = paths.getFill(path, hash, toView, pixelRatio);
        if (!backend->wantsEdges() && !shape.isNew && drawTile(paint, path, hash, toView, shape))
            return;

        auto style = getStyle(paint);
        style.evenOdd = !path.isUsingNonZeroWinding();
        style.opaque = isOpaque(paint) && isOnWholePixels(state().scissor.getBounds(), {});
        backend->draw(style, shape.geometry, shape.transform);
    }

    struct VisibleWidth {
        float width, alpha;
    };

    // Lines that are thinner than a pixel become transparent instead
    VisibleWidth getVisibleWidth(float const width) const
    {
        auto const fringe = 1.0f / pixelRatio;
        auto const scaledWidth = std::clamp(width * getAverageScale(state().transform), 0.0f, 1000.0f);
        auto const alpha = std::min(scaledWidth / fringe, 1.0f);
        return { std::max(scaledWidth, fringe), alpha };
    }

    // A line is a row of separate shapes. Where those overlap, a transparent line would be less transparent, because the GPU blends the
    // same pixel twice. So there are a few ways to draw one:
    // - Stretched more in one direction: fills its outline, because the width isn't the same everywhere
    // - Opaque, or it can't cross itself: draws the parts directly. If it's transparent, the corners also don't overlap with the rest
    // - Transparent and may cross itself, with a large area for its length: fills its outline, which draws every pixel once
    // - Any other transparent line that may cross itself: keeps the strongest colour of every pixel in a texture, and then draws that
    void strokePath(VZPath const& path, VZStroke const& stroke, VZTransform const& transform)
    {
        if (backend->wantsEdges() || isStretched(state().transform)) {
            drawOutline(path, stroke, transform, state().transform);
            return;
        }

        if (isStretched(transform)) {
            auto transformed = path;
            transformed.applyTransform(transform);
            strokePath(transformed, stroke, {});
            return;
        }

        auto paint = getPaint(state().paint);
        auto const [width, alpha] = getVisibleWidth(stroke.thickness);
        applyAlpha(paint, alpha);
        auto const isTransparent = VEZEL_ACCURATE_STROKES && !isOpaquePaint(paint);
        auto const shape = paths.getLine(path, transform.followedBy(state().transform), pixelRatio, width, stroke, isTransparent);
        if (!shape.crossesItself) {
            drawLineShape(paint, shape.geometry, shape.transform, width, stroke, isTransparent);
            return;
        }

        auto const [x1, y1, x2, y2] = shape.geometry.bounds;
        auto const extra = width * 0.5f * std::max(1.5f, stroke.joint == VZStroke::mitered ? stroke.miterLimit : 0.0f) + 1.0f / pixelRatio;
        auto const area = VZRectangle<float>::leftTopRightBottom(x1, y1, x2, y2).transformedBy(shape.transform).expanded(extra) * pixelRatio;
        auto const visibleArea = area.getIntersection(backend->getFramebufferBounds().toFloat());

        // The time for a texture depends on the area, and the time for an outline depends on the length of the line
        if (visibleArea.getWidth() * visibleArea.getHeight() > shape.length * pixelRatio * 128.0f) {
            auto outline = stroke;
            outline.thickness /= getAverageScale(transform);
            drawOutline(path, outline, {}, transform.followedBy(state().transform));
            return;
        }

        // Every part of the line that goes over a pixel draws it again, but only the strongest one should count. That needs a texture,
        // so that it doesn't include what is behind the line
        save();
        state().alpha = 1.0f; // the paint has it already
        state().blendMode = VZBlendMode::sourceOver; // that's only for images
        if (beginTexture(nullptr, nullptr, area.getSmallestIntegerContainer()))
            drawLineShape(paint, shape.geometry, shape.transform, width, stroke, false, VZBlendMode::maximum);
        restore();
    }

    void drawOutline(VZPath const& path, VZStroke const& stroke, VZTransform const& transform, VZTransform const& toView)
    {
        auto const outline = paths.getOutline(path, stroke, transform, toView, pixelRatio);
        backend->draw(getStyle(getPaint(state().paint)), outline.geometry, outline.transform);
    }

    void drawLineShape(VZPaint const& paint, VZGeometry const& geometry, VZTransform const& transform, float const width, VZStroke const& stroke, bool const isSeparate, std::optional<VZBlendMode> const blendMode = {})
    {
        auto const joint = stroke.joint;
        auto const cap = stroke.cap;
        auto style = getStyle(paint);
        style.lineWidth = width;
        style.miterLimit = joint == VZStroke::mitered ? stroke.miterLimit : 0.0f;
        style.lineStyle = (joint == VZStroke::mitered ? VZLineStyle::Mitered : 0) | (joint == VZStroke::curved ? VZLineStyle::RoundJoint : 0)
            | (cap == VZStroke::square ? VZLineStyle::SquareCap : 0) | (cap == VZStroke::rounded ? VZLineStyle::RoundCap : 0) | (isSeparate ? VZLineStyle::Separate : 0);
        if (blendMode)
            style.blendMode = *blendMode;
        backend->draw(style, geometry, transform);
    }

    void drawLine(VZPoint<float> const start, VZPoint<float> const end, float const thickness)
    {
        auto const [x1, y1, x2, y2] = std::array { start.x, start.y, end.x, end.y };
        if (x1 == x2 && y1 == y2)
            return;

        if (backend->wantsEdges() || isStretched(state().transform)) {
            VZPath path;
            path.startNewSubPath(start);
            path.lineTo(end);
            drawOutline(path, VZStroke(thickness), {}, state().transform);
            return;
        }

        // One straight part and two caps
        constexpr auto cap = VZLineFlags::Part + VZLineFlags::PartCount;
        VZPathPoint const points[] = { { x1, y1, 0.0f, VZLineFlags::Start + VZLineFlags::End }, { x2, y2, 0.0f, VZLineFlags::Hidden }, { 2.0f, 0.0f, 0.0f, VZLineFlags::Start + cap }, { 2.0f, 0.0f, 0.0f, VZLineFlags::End + cap } };
        VZGeometry geometry { .kind = VZGeometry::Kind::Line, .numParts = 4, .bounds = { std::min(x1, x2), std::min(y1, y2), std::max(x1, x2), std::max(y1, y2) } };
        backend->store(geometry, points);

        auto paint = getPaint(state().paint);
        auto const [width, alpha] = getVisibleWidth(thickness);
        applyAlpha(paint, alpha);
        drawLineShape(paint, geometry, state().transform, width, VZStroke(thickness), true);
    }

    void drawDashedLine(VZPoint<float> const start, VZPoint<float> const end, float const thickness, float const dashLength)
    {
        auto const length = start.getDistanceFrom(end);
        if (length <= 0.0f)
            return;

        // The shader draws it along the y axis, in line widths
        VZPaint paint;
        paint.type = VZPaintType::DashedLine;
        paint.innerColour = state().paint.innerColour;
        auto const [scaledWidth, alpha] = getVisibleWidth(thickness);
        applyAlpha(paint, alpha);
        auto const visibleWidth = scaledWidth / getAverageScale(state().transform);
        paint.dashLength = dashLength * 2.0f / visibleWidth;
        auto const direction = (end - start) * (visibleWidth / length);

        save();
        addTransform({ direction.y, direction.x, start.x, -direction.x, direction.y, start.y });
        drawRect({ -0.5f, 0.0f, 1.0f, length / visibleWidth }, paint);
        restore();
    }

    static VZShader::Parameters withAlpha(VZShader::Parameters parameters, float const alpha)
    {
        if (alpha < 1.0f)
            for (auto& colour : parameters.colours)
                colour = colour.withMultipliedAlpha(alpha);
        return parameters;
    }

    static VZPaintType getPaintType(size_t const shader)
    {
        return static_cast<VZPaintType>(static_cast<size_t>(VZPaintType::Custom) + shader);
    }

    void fillWithShader(size_t const shader, VZRectangle<float> const area, VZRectangle<float> const hole, VZShader::Parameters const& parameters)
    {
        auto const visible = withAlpha(parameters, state().alpha);
        drawRect(area, getPaintForRect(area, getPaintType(shader), 0.0f), hole, &visible);
    }

    void strokeWithShader(size_t const shader, std::shared_ptr<VZPath const> const& path, float const thickness, VZShader::Parameters const& parameters)
    {
        auto const [width, alpha] = getVisibleWidth(thickness);
        auto const visible = withAlpha(parameters, state().alpha * alpha);
        VZPaint const paint { .type = getPaintType(shader), .transform = state().transform };
        auto style = getStyle(paint);
        style.parameters = &visible;
        style.lineWidth = width;

        // The shader measures along the line, which has to be the same in all directions
        auto transform = state().transform;
        VZPath stretched;
        if (isStretched(transform)) {
            stretched = *path;
            stretched.applyTransform(std::exchange(transform, {}));
        }
        auto const shape = paths.getWideLine(stretched.isEmpty() ? *path : stretched, transform, pixelRatio);
        style.miterLimit = shape.miter;
        style.lineLength = getAverageScale(shape.transform) / width;
        backend->draw(style, shape.geometry, shape.transform);
    }

    static bool isUpright(VZTransform const& transform)
    {
        return transform.mat01 == 0.0f && transform.mat10 == 0.0f;
    }

    static constexpr VZPathPoint plainQuad { 0.5f, 1.0f, 0.5f, 1.0f }; // the middle of a line, so that it doesn't have soft edges

    void addQuad(VZGeometry& geometry, VZBounds const& area, VZPathPoint const& coordinates)
    {
        points.push_back({ area.x1, area.y1, area.x2, area.y2 });
        points.push_back(coordinates);
        geometry.bounds.include(area);
        geometry.numParts++;
    }

    void drawRects(std::initializer_list<VZBounds> const areas, VZBackend::Style const& style, VZTransform const& transform)
    {
        std::array<VZPathPoint, 16> corners;
        jassert(areas.size() * 2 <= corners.size());
        VZGeometry geometry;
        auto next = corners.begin();
        for (auto const& area : areas) {
            *next++ = { area.x1, area.y1, area.x2, area.y2 };
            *next++ = plainQuad;
            geometry.bounds.include(area);
            geometry.numParts++;
        }
        backend->store(geometry, { corners.begin(), next });
        backend->draw(style, geometry, transform);
    }

    // Leaves out the hole if there is one, so the GPU doesn't need to shade it
    void drawRect(VZRectangle<float> const& area, VZPaint const& paint, VZRectangle<float> const& hole = {}, VZShader::Parameters const* parameters = nullptr, VZRectangle<float> const& cover = {})
    {
        auto const x1 = area.getX(), y1 = area.getY(), x2 = area.getRight(), y2 = area.getBottom();
        auto const left = hole.getX(), top = hole.getY(), right = hole.getRight(), bottom = hole.getBottom();
        auto const finalPaint = getPaint(paint);
        auto style = getStyle(finalPaint);
        style.parameters = parameters;
        style.cover = cover;
        if (hole.isEmpty())
            drawRects({ { x1, y1, x2, y2 } }, style, state().transform);
        else // they share all corners, otherwise there can be gaps if it's rotated
            drawRects({ { x1, y1, left, top }, { left, y1, right, top }, { right, y1, x2, top }, { x1, top, left, bottom }, { right, top, x2, bottom }, { x1, bottom, left, y2 }, { left, bottom, right, y2 }, { right, bottom, x2, y2 } }, style, state().transform);
    }

    // Fills the visible part of a rectangle if it hides everything behind it, returns false if it doesn't
    bool fillOpaque(VZRectangle<float> const& area, VZPaint const& paint)
    {
        auto const& t = state().transform;
        if (state().alpha < 1.0f || !isOpaque(paint) || !isUpright(t))
            return false;

        auto const visible = area.transformedBy(t).getIntersection(state().scissor.getBounds());
        if (!isOnWholePixels(visible, {})) // otherwise the edges need antialiasing
            return false;

        // It already ends at the scissor, whose antialiasing would make the corners transparent
        VZScissor const cut { .cut = state().scissor.cut, .parts = state().scissor.parts };
        if (paint.type == VZPaintType::Colour && backend->fillOpaque(visible, paint.innerColour, cut))
            return true;

        auto const finalPaint = getPaint(paint);
        drawRects({ { visible.getX(), visible.getY(), visible.getRight(), visible.getBottom() } }, { .paint = finalPaint, .scissor = cut, .blendMode = VZBlendMode::sourceOver, .opaque = true, .cover = visible }, {});
        return true;
    }

    static bool isOpaquePaint(VZPaint const& paint)
    {
        switch (paint.type) {
        case VZPaintType::Colour: return paint.innerColour.isOpaque();
        case VZPaintType::Gradient: return paint.innerColour.isOpaque() && paint.outerColour.isOpaque();
        case VZPaintType::DotGrid: return paint.outerColour.isOpaque();
        default: return false;
        }
    }

    // Whether the paint and the clip region have no transparent pixels, except for the edges of that region
    bool isOpaque(VZPaint const& paint) const
    {
        return isOpaquePaint(paint) && state().scissor.radius <= 0.0f && isUpright(state().scissor.transform);
    }

    bool isOnWholePixels(VZRectangle<float> const& area, VZTransform const& t) const
    {
        auto const isWhole = [](float const position) { return std::abs(position - std::round(position)) < 0.01f; };
        auto const pixels = area.transformedBy(t) * pixelRatio;
        return isUpright(t) && isWhole(pixels.getX()) && isWhole(pixels.getRight()) && isWhole(pixels.getY()) && isWhole(pixels.getBottom());
    }

    // The shaders draw an outline with a width of 1, so this scales the paint to get another border
    static VZPaint getPaintForRect(VZRectangle<float> const& area, VZPaintType const type, float const radius, float const border = 1.0f)
    {
        VZPaint paint;
        paint.type = type;
        paint.transform.mat00 = paint.transform.mat11 = border;
        paint.transform.mat02 = area.getCentreX();
        paint.transform.mat12 = area.getCentreY();
        paint.extent[0] = area.getWidth() * 0.5f / border;
        paint.extent[1] = area.getHeight() * 0.5f / border;
        paint.radius = std::min(radius, std::min(area.getWidth(), area.getHeight()) * 0.5f) / border;
        return paint;
    }

    void fillRect(VZRectangle<float> const area)
    {
        if (fillOpaque(area, state().paint))
            return;

        // Only needs antialiasing if it's in between pixels. An image that replaces what is behind it can't have transparent edges
        auto const mode = getStyle(state().paint).blendMode;
        if (isOnWholePixels(area, state().transform) || mode == VZBlendMode::source || mode == VZBlendMode::destinationIn) {
            auto const hidesEverything = isOpaquePaint(state().paint) && state().alpha == 1.0f;
            drawRect(area, state().paint, {}, nullptr, hidesEverything ? area : VZRectangle<float>());
            return;
        }

        // Needs half a pixel of extra space for the antialiasing
        auto const& t = state().transform;
        auto const scaleX = std::hypot(t.mat00, t.mat10) * pixelRatio, scaleY = std::hypot(t.mat01, t.mat11) * pixelRatio;
        auto const larger = area.expanded(0.5f / scaleX, 0.5f / scaleY);
        if (state().paint.type == VZPaintType::Colour) {
            // The shader measures in pixels here
            auto paint = getPaintForRect(area, VZPaintType::Rect, 0.0f);
            paint.transform = VZTransform::scale(1.0f / scaleX, 1.0f / scaleY).followedBy(paint.transform);
            paint.extent[0] *= scaleX;
            paint.extent[1] *= scaleY;
            paint.innerColour = state().paint.innerColour;
            drawRect(larger, paint);
            hideBehind(area.reduced(0.5f / scaleX, 0.5f / scaleY), paint.innerColour);
            return;
        }

        // The sides fade out like those of a line, and both halves have one of the ends
        auto const width = area.getWidth() * scaleX, height = area.getHeight() * scaleY;
        if (std::min(width, height) >= 1.0f && !backend->wantsEdges()) {
            auto const paint = getPaint(state().paint);
            auto style = getStyle(paint);
            style.lineWidth = width / pixelRatio;
            auto const middle = larger.getCentreY(), depth = (height + 1.0f) * 0.5f;
            points.clear();
            VZGeometry geometry;
            addQuad(geometry, { larger.getX(), larger.getY(), larger.getRight(), middle }, { 0.0f, 0.0f, 1.0f, depth });
            addQuad(geometry, { larger.getX(), middle, larger.getRight(), larger.getBottom() }, { 0.0f, depth, 1.0f, 0.0f });
            backend->store(geometry, points);
            backend->draw(style, geometry, t);
            return;
        }

        VZPath path;
        path.addRectangle(area);
        fillPath(path, {});
    }

    // The size of a pixel before the transform, or the longest side if it's stretched
    float getPixelSize() const
    {
        auto const& t = state().transform;
        return 1.0f / std::max(1.0e-6f, std::min(std::hypot(t.mat00, t.mat10), std::hypot(t.mat01, t.mat11)) * pixelRatio);
    }

    // How much smaller a rectangle needs to be, so that everything inside is at least this far from the edge of a rounded one
    static float getInset(float const radius, float const distance)
    {
        return std::max(distance, radius - (radius - distance) * 0.7071f);
    }

    // For a shape that was just drawn, and that has this colour everywhere in this area. Then the GPU doesn't have to draw what is behind it
    void hideBehind(VZRectangle<float> const& inside, VZColour const colour)
    {
        if (colour.isOpaque() && state().alpha == 1.0f && isUpright(state().transform))
            backend->fillOpaque(inside.transformedBy(state().transform), colour, state().scissor, true);
    }

    void drawShape(VZRectangle<float> const& area, float const radius, VZColour const fill, VZColour const outline, float const border = 1.0f)
    {
        auto paint = getPaintForRect(area, VZPaintType::RoundedRect, radius, border);
        paint.innerColour = fill;
        paint.outerColour = outline;

        // The antialiasing goes up to 0.71 pixels further
        auto const extra = 0.75f * getPixelSize();
        auto const& t = state().transform;
        auto const inside = area.reduced(getInset(radius, border + extra));

        // The middle of a large shape is a plain rectangle, which is a lot cheaper to fill. It ends on whole pixels, so it exactly fits in the edge
        if (!fill.isTransparent() && inside.getWidth() * inside.getHeight() * std::abs(t.getDeterminant()) > VZBackend::singleFillArea) {
            auto const toPixels = t.scaled(pixelRatio);
            auto const middle = inside.transformedBy(toPixels).getLargestIntegerWithin().reduced(1).toFloat().transformedBy(toPixels.inverted());
            if (isOnWholePixels(middle, t)) {
                auto const colour = VZPaint::colour(fill);
                if (!fillOpaque(middle, colour))
                    drawRect(middle, colour);
                drawRect(area.expanded(extra), paint, middle);
                return;
            }
        }

        // An outline without a fill has nothing to draw in the middle
        drawRect(area.expanded(extra), paint, fill.isTransparent() ? inside : VZRectangle<float>());
        hideBehind(inside, fill);
    }

    void drawRoundedRect(VZRectangle<float> const area, float const radius, VZColour const fill, VZColour const outline)
    {
        drawShape(area, radius, fill, outline);
    }

    void strokeRect(VZRectangle<float> area, float const thickness)
    {
        for (auto const& edge : { area.removeFromTop(thickness), area.removeFromBottom(thickness), area.removeFromLeft(thickness), area.removeFromRight(thickness) })
            if (!edge.isEmpty())
                fillRect(edge);
    }

    static VZPath getRoundedRectangle(VZRectangle<float> const& area, float const radius)
    {
        VZPath path;
        path.addRoundedRectangle(area, std::min({ radius, area.getWidth() * 0.5f, area.getHeight() * 0.5f }));
        return path;
    }

    static VZPath getEllipse(VZRectangle<float> const& area)
    {
        VZPath path;
        path.addEllipse(area);
        return path;
    }

    void fillRoundedRect(VZRectangle<float> const area, float const radius)
    {
        if (state().paint.type == VZPaintType::Colour)
            drawShape(area, radius, state().paint.innerColour, state().paint.innerColour);
        else
            fillPath(getRoundedRectangle(area, radius), {});
    }

    static bool isSquare(VZRectangle<float> const& area)
    {
        return std::abs(area.getWidth() - area.getHeight()) <= area.getWidth() * std::numeric_limits<float>::epsilon();
    }

    void fillEllipse(VZRectangle<float> const area)
    {
        if (isSquare(area))
            fillRoundedRect(area, area.getWidth() * 0.5f);
        else
            fillPath(getEllipse(area), {});
    }

    void strokeEllipse(VZRectangle<float> const area, float const thickness)
    {
        if (isSquare(area))
            strokeRoundedRect(area, area.getWidth() * 0.5f, thickness);
        else
            strokePath(getEllipse(area), VZStroke(thickness), {});
    }

    void strokeRoundedRect(VZRectangle<float> const area, float const radius, float const thickness)
    {
        if (thickness <= 0.0f)
            return;

        if (state().paint.type != VZPaintType::Colour) {
            strokePath(getRoundedRectangle(area, radius), VZStroke(thickness), {});
            return;
        }

        auto const grow = thickness * 0.5f;
        drawShape(area.expanded(grow), radius > 0.0f ? radius + grow : 0.0f, {}, state().paint.innerColour, thickness);
    }

    void drawShadow(VZRectangle<float> const area, float const cornerSize, std::span<VZGraphics::ShadowLayer const> const layers, VZColour const colour)
    {
        drawShadowMask(area, cornerSize, {}, layers, colour, state().transform);
    }

    void drawPathShadow(VZPath const& path, std::span<VZGraphics::ShadowLayer const> const layers, VZColour const colour, VZTransform const& transform)
    {
        drawShadowMask({}, 0.0f, path, layers, colour, transform.followedBy(state().transform));
    }

    void drawShadowMask(VZRectangle<float> const area, float const cornerSize, VZPath const& path, std::span<VZGraphics::ShadowLayer const> const layers, VZColour const colour, VZTransform const& transform)
    {
        auto const scale = getAverageScale(transform) * pixelRatio;
        if (scale <= 0.0f)
            return;

        auto const& [mask, image, opacity, lastFrame] = shadows.get(layers, cornerSize, path, scale);
        auto const pixels = area * mask.getScale();
        auto const width = static_cast<float>(mask.getWidth()), height = static_cast<float>(mask.getHeight());
        auto const columns = mask.getColumns(pixels.getX(), pixels.getRight()), rows = mask.getRows(pixels.getY(), pixels.getBottom());
        points.clear();
        VZGeometry geometry;
        for (auto const& y : rows)
            for (auto const& x : columns)
                if (x.start < x.end && y.start < y.end && (&x != &columns[1] || &y != &rows[1])) // whatever is in the middle covers the shadow
                    addQuad(geometry, { x.start, y.start, x.end, y.end }, { x.maskStart / width, y.maskStart / height, x.maskEnd / width, y.maskEnd / height });
        backend->store(geometry, points);
        auto const paint = getPaint({ .type = VZPaintType::Shadow, .innerColour = colour.withMultipliedAlpha(opacity), .image = image });
        backend->draw(getStyle(paint), geometry, VZTransform::scale(1.0f / mask.getScale()).followedBy(transform));
    }

    void drawDotGrid(VZRectangle<float> const area, float const spacing, float const majorInterval, float const radius, VZColour const background, VZColour const dots, VZColour const majorDots)
    {
        VZPaint paint;
        paint.type = VZPaintType::DotGrid;
        paint.dotSpacing = spacing;
        paint.radius = radius;
        paint.majorInterval = majorInterval;
        paint.innerColour = dots;
        paint.outerColour = background;
        paint.majorDotColour = majorDots;
        if (background.isOpaque() && drawDots(area, paint))
            return;
        if (!fillOpaque(area, paint))
            drawRect(area, paint);
    }

    // Only a few pixels have a dot in them. This fills the rest with a plain colour, which is a lot cheaper. Returns false if that isn't possible
    bool drawDots(VZRectangle<float> const& area, VZPaint const& paint)
    {
        constexpr int maxDots = 1 << 14;
        auto const& t = state().transform;
        if (!isUpright(t) || t.isSingularity() || paint.dotSpacing <= 0.0f)
            return false;

        auto const damaged = std::accumulate(damage.begin(), damage.end(), VZRectangle<int>(), [](auto const& a, auto const& b) { return a.getUnion(b); });
        auto const visible = area.getIntersection((damaged.toFloat() / pixelRatio).transformedBy(t.inverted()));
        auto const spacing = paint.dotSpacing, extent = paint.radius + 0.75f * getPixelSize();
        auto const left = std::ceil((visible.getX() - extent) / spacing), right = std::floor((visible.getRight() + extent) / spacing);
        auto const top = std::ceil((visible.getY() - extent) / spacing), bottom = std::floor((visible.getBottom() + extent) / spacing);
        if (extent * 4.0f > spacing || (right - left + 1.0f) * (bottom - top + 1.0f) > maxDots || !fillOpaque(area, VZPaint::colour(paint.outerColour)))
            return false;

        points.clear();
        VZGeometry geometry;
        auto const areaLeft = area.getX(), areaTop = area.getY(), areaRight = area.getRight(), areaBottom = area.getBottom();
        auto const interval = static_cast<int>(paint.majorInterval);
        for (auto y = static_cast<int>(top); y <= static_cast<int>(bottom); y++) {
            auto const step = y % interval == 0 ? 1 : interval; // the other rows only have dots on the major columns
            for (auto x = static_cast<int>(std::ceil(left / static_cast<float>(step))) * step; x <= static_cast<int>(right); x += step) {
                auto const centreX = static_cast<float>(x) * spacing, centreY = static_cast<float>(y) * spacing;
                VZBounds const dot { std::max(areaLeft, centreX - extent), std::max(areaTop, centreY - extent), std::min(areaRight, centreX + extent), std::min(areaBottom, centreY + extent) };
                if (dot.x1 < dot.x2 && dot.y1 < dot.y2)
                    addQuad(geometry, dot, plainQuad);
            }
        }
        if (geometry.numParts > 0) {
            backend->store(geometry, points);
            auto const finalPaint = getPaint(paint);
            backend->draw(getStyle(finalPaint), geometry, t);
        }
        return true;
    }

    template<typename Text>
    VZGraphics::GlyphCache& getGlyphs(Text const& text)
    {
        // The glyphs only need to be looked up the first time
        if (!isValid(text.cache)) {
            text.cache = std::make_shared<VZGraphics::GlyphCache>(glyphAtlas.getGeneration());
            auto& cache = *text.cache;
            cache.glyphs = text.layout([this](VZFont const& font, uint32_t const fontId, int const glyph) { return glyphAtlas.getIndex(font, fontId, glyph); });
            for (auto const& glyph : cache.glyphs)
                cache.maxPixelsPerEm = std::min(cache.maxPixelsPerEm, glyphAtlas[glyph.index].getMaxPixelsPerEm());
        }
        return *text.cache;
    }

    bool isValid(std::shared_ptr<VZGraphics::GlyphCache> const& cache) const
    {
        return cache && cache->generation == glyphAtlas.getGeneration();
    }

    void drawString(VZGraphics::Text const& text)
    {
        if (!isValid(text.cache))
            text.cache = findText(text);
        drawGlyphs(*text.cache, VZTransform::translation(text.area.getPosition()));
    }

    // Laying out text is slow, so this keeps the glyphs for the next frames. They are relative to the area
    std::shared_ptr<VZGraphics::GlyphCache> findText(VZGraphics::Text const& text)
    {
        auto const hash = VZPathCache::getHash(std::hash<VZString>()(text.text), std::array { text.area.getWidth(), text.area.getHeight() });
        auto const set = getSet(texts, hash);
        auto entry = std::ranges::find_if(set, [&text](auto const& e) { return e.text && e.text->looksLike(text); });
        if (entry == set.end()) {
            entry = std::ranges::min_element(set, {}, &TextEntry::lastFrame);
            if (entry->text)
                numTextGlyphs -= entry->text->cache->glyphs.size();
            entry->text = text;
            entry->text->area.setPosition(0.0f, 0.0f);
            numTextGlyphs += getGlyphs(*entry->text).glyphs.size();
        }
        entry->lastFrame = frame;
        return entry->text->cache;
    }

    void drawGlyphRun(VZGraphics::GlyphRun const& run, VZTransform const& transform)
    {
        drawGlyphs(getGlyphs(run), transform);
    }

    // Puts all glyphs on the GPU, with one run for every image that they use
    void storeGlyphs(VZGraphics::GlyphCache& cache)
    {
        cache.runs.clear();
        points.clear();
        VZGeometry geometry;
        auto const finishRun = [&] {
            if (geometry.numParts > 0) {
                backend->store(geometry, points);
                cache.runs.back().geometry = geometry;
            }
            geometry = {};
            points.clear();
        };

        for (size_t i = 0; i < cache.glyphs.size(); i++) {
            auto const& [index, x, y, scaleX, scaleY] = cache.glyphs[i];
            auto const& info = glyphAtlas[index];
            if (info.image == 0)
                continue;

            if (cache.runs.empty() || info.hasColours || info.image != cache.runs.back().image) {
                finishRun();
                cache.runs.push_back({ .image = info.image, .firstGlyph = i, .hasColours = info.hasColours });
            }

            // Leaves out what is too far from the outline to be visible: more than a pixel, with half a pixel of the image for the interpolation
            auto const margin = 1.0f / cache.runPixelsPerEm + 0.5f / info.pixelsPerEm;
            auto const marginX = margin / info.width, marginY = margin / info.height;
            auto const left = std::max(0.0f, info.bounds.x1 - marginX), right = std::min(1.0f, info.bounds.x2 + marginX);
            auto const top = std::max(0.0f, info.bounds.y1 - marginY), bottom = std::min(1.0f, info.bounds.y2 + marginY);
            auto const getPosition = [&](float const u, float const v) { return VZPoint<float>(x + (info.x + u * info.width) * scaleX, y + (info.y + v * info.height) * scaleY); };
            auto const start = getPosition(left, top), end = getPosition(right, bottom);
            auto const [u1, v1, u2, v2] = info.coordinates;
            addQuad(geometry, { start.x, start.y, end.x, end.y }, { u1 + left * (u2 - u1), v1 + top * (v2 - v1), u1 + right * (u2 - u1), v1 + bottom * (v2 - v1) });
        }
        finishRun();
    }

    void drawGlyphs(VZGraphics::GlyphCache& cache, VZTransform const& transform)
    {
        auto const& glyphs = cache.glyphs;
        if (glyphs.empty())
            return;

        auto const t = transform.followedBy(state().transform);
        auto paint = getPaint(state().paint);

        // Large text uses outlines. Draw all glyphs in the same way, they are the same size anyway. The atlas only works with paints that
        // don't have an image
        auto const pixelsPerEm = getAverageScale(VZTransform::scale(glyphs[0].scaleX, glyphs[0].scaleY).followedBy(t)) * pixelRatio;
        if (pixelsPerEm > cache.maxPixelsPerEm || (paint.type != VZPaintType::Colour && paint.type != VZPaintType::Gradient)) {
            for (auto const& glyph : glyphs) {
                auto const& [index, x, y, scaleX, scaleY] = glyph;
                auto const& info = glyphAtlas[index];
                if (info.hasColours)
                    drawGlyphImage(glyph, transform);
                else if (!info.outline.isEmpty())
                    fillPathWith(paint, info.outline, info.outlineHash, VZTransform::scale(scaleX, scaleY).translated(x, y).followedBy(t));
            }
            return;
        }

        // They fit more tightly around the glyphs if those are larger, so there are four sizes between two powers of two
        auto const runPixelsPerEm = std::exp2(std::floor(std::log2(std::max(1.0f, pixelsPerEm)) * 4.0f) * 0.25f);
        auto const isStored = cache.runPixelsPerEm == runPixelsPerEm && !cache.runs.empty() && std::ranges::all_of(cache.runs, [this](auto& run) { return backend->keep(run.geometry); });
        if (!isStored) {
            cache.runPixelsPerEm = runPixelsPerEm;
            storeGlyphs(cache);
        }

        paint.type = paint.type == VZPaintType::Gradient ? VZPaintType::GradientText : VZPaintType::Text;
        for (auto const& run : cache.runs) {
            if (run.hasColours) {
                drawGlyphImage(glyphs[run.firstGlyph], transform);
                continue;
            }
            paint.image = run.image;
            backend->draw(getStyle(paint), run.geometry, t);
        }
    }

    void drawGlyphImage(VZGraphics::Glyph const& glyph, VZTransform const& transform)
    {
        auto const& info = glyphAtlas[glyph.index];
        VZRectangle<float> const area(glyph.x + info.x * glyph.scaleX, glyph.y + info.y * glyph.scaleY, info.width * glyph.scaleX, info.height * glyph.scaleY);
        VZPaint paint { .type = VZPaintType::Image, .transform = VZTransform::translation(area.getPosition()), .innerColour = VZColours::white.withAlpha(state().paint.innerColour.getFloatAlpha()), .image = info.image };
        paint.imageSize[0] = area.getWidth();
        paint.imageSize[1] = area.getHeight();
        states.push_back(state());
        addTransform(transform);
        drawRect(area, paint);
        states.pop_back();
    }

    std::unique_ptr<VZBackend> const backend;

    std::mutex taskLock;
    std::vector<std::function<void(VZBackend&)>> tasks;

    std::vector<State> states = { State() };
    std::vector<Layer> layers;
    std::vector<VZRectangle<int>> damage;
    float pixelRatio = 1.0f;
    VZPoint<float> tileScale;
    float tileSteps = 256.0f;

    VZPathCache paths;
    VZTileCache tiles;
    VZGlyphAtlas glyphAtlas;
    VZColourRamps colourRamps;
    std::unordered_map<int, int> noises; // the images for turbulence, by their seed
    VZShadowTextures shadows;
    std::vector<VZPathPoint> points; // of the geometry that we're making

    struct TextEntry {
        std::optional<VZGraphics::Text> text;
        uint64_t lastFrame = 0; // that used it
    };
    std::vector<TextEntry> texts = std::vector<TextEntry>(4096);
    static constexpr size_t maxTextGlyphs = 1500000; // 30 MB
    size_t numTextGlyphs = 0;
    uint64_t frame = 0;
};

VZRenderer::VZRenderer(std::unique_ptr<VZBackend> backend)
    : impl(std::make_unique<Impl>(std::move(backend)))
{
}

VZRenderer::~VZRenderer() = default;

VZBackend& VZRenderer::getBackend()
{
    return *impl->backend;
}

void VZRenderer::addTask(std::function<void(VZBackend&)> task)
{
    std::lock_guard const lock(impl->taskLock);
    impl->tasks.push_back(std::move(task));
}

void VZRenderer::runTasks()
{
    std::vector<std::function<void(VZBackend&)>> tasks;
    {
        std::lock_guard const lock(impl->taskLock);
        tasks.swap(impl->tasks);
    }
    for (auto const& task : tasks)
        task(*impl->backend);
}

void VZRenderer::beginFrame(float const width, float const height, float const pixelRatio, bool const clear, std::vector<VZRectangle<int>> areas)
{
    impl->states.assign(1, {});
    impl->damage = std::move(areas);
    impl->pixelRatio = pixelRatio;
    // At fractional scales the window rounds to whole pixels. Tiles have to line up with the actual pixels on both axes
    auto const framebuffer = impl->backend->getFramebufferBounds();
    impl->tileScale = { framebuffer.getWidth() / width, framebuffer.getHeight() / height };
    // Rounding also makes whole-pixel scrolling drift by tiny fractions. Share tiles within 1/32 pixel of each step then
    impl->tileSteps = impl->tileScale.x == pixelRatio && impl->tileScale.y == pixelRatio ? 256.0f : 16.0f;
    impl->frame++;
    impl->paths.beginFrame();
    impl->colourRamps.beginFrame();
    impl->shadows.beginFrame();
    if (impl->glyphAtlas.clearIfFull() || impl->numTextGlyphs > Impl::maxTextGlyphs) {
        impl->texts.assign(impl->texts.size(), {});
        impl->numTextGlyphs = 0;
    }
    impl->tiles.beginFrame();
    if (impl->noises.size() > 32) {
        for (auto const& [_, image] : impl->noises)
            impl->backend->deleteImage(image);
        impl->noises.clear();
    }
    impl->backend->beginFrame(width, height, clear);
}

void VZRenderer::endFrame()
{
    while (!impl->layers.empty())
        impl->endTexture();
    impl->backend->endFrame(impl->damage);
}

void VZRenderer::draw(VZGraphics const& graphics)
{
    graphics.replay(*impl);
}

VZTexture::VZTexture(std::shared_ptr<VZRenderer> const& targetRenderer, VZImage const& image, int const flags, bool const shouldCopy)
    : renderer(targetRenderer)
    , bounds(image.getBounds())
    , alphaOnly(image.isSingleChannel())
{
    if (targetRenderer) {
        auto& backend = targetRenderer->getBackend();
        auto const maxSize = backend.getMaxImageSize();
        for (int y = 0; y < bounds.getHeight(); y += maxSize)
            for (int x = 0; x < bounds.getWidth(); x += maxSize)
                tiles.push_back({ backend.reserveImage(), VZRectangle<int>(x, y, maxSize, maxSize).getIntersection(bounds) });
    }
    setImage(image, shouldCopy, flags);
}

VZTexture::~VZTexture()
{
    {
        std::lock_guard const guard(pixels->lock);
        pixels->image = {};
    }
    if (auto const target = renderer.lock())
        for (auto const& tile : tiles)
            target->addTask([id = tile.image](VZBackend& backend) { backend.deleteImage(id); });
}

void VZTexture::update(VZImage const& image, bool const shouldCopy)
{
    jassert(image.getBounds() == bounds && image.isSingleChannel() == alphaOnly);
    setImage(image, shouldCopy, {});
}

void VZTexture::detach()
{
    std::lock_guard const guard(pixels->lock);
    if (!pixels->isNeeded) {
        pixels->image = {};
    } else if (!pixels->isCopy) {
        pixels->image = pixels->image.createCopy();
        pixels->isCopy = true;
    }
}

static VZImage getCopy(VZImage const& image)
{
#if JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED
    // Only software images work on every thread
    if (auto const softwareImage = juce::SoftwareImageType().convert(image); softwareImage != image)
        return softwareImage;
#endif
    return image.createCopy();
}

void VZTexture::setImage(VZImage const& image, bool const shouldCopy, std::optional<int> const newFlags)
{
    auto const target = renderer.lock();
    auto newImage = shouldCopy ? getCopy(image) : image;
    if (target && !image.isARGB() && !image.isSingleChannel())
        newImage = newImage.convertedToFormat(VZPixelFormat::ARGB);

    // If the previous image is still waiting, this one takes its place
    std::lock_guard const guard(pixels->lock);
    auto const isWaiting = pixels->isNeeded.exchange(true);
    pixels->image = newImage;
    pixels->isCopy = shouldCopy;
    if (isWaiting || !target)
        return;

    target->addTask([pixels = pixels, tiles = tiles, newFlags](VZBackend& backend) {
        std::lock_guard const uploadGuard(pixels->lock);
        if (pixels->image.isNull()) // the texture is already deleted
            return;

        for (auto const& [id, area] : tiles) {
            auto const width = area.getWidth(), height = area.getHeight();
            VZImage::BitmapData const data(pixels->image, area, VZImage::BitmapData::readOnly);
            auto const canCreateWithPixels = data.lineStride == VZBackend::getBytesPerRow(data.pixelFormat, width);
            if (newFlags)
                backend.createImage(id, data.pixelFormat, width, height, *newFlags, canCreateWithPixels ? data.data : nullptr);
            if (!newFlags || !canCreateWithPixels)
                backend.updateImage(id, 0, 0, width, height, data.lineStride, data.data);
        }
        if (pixels->isCopy)
            pixels->image = {};
        pixels->isNeeded = false;
    });
}
