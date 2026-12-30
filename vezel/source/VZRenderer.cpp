/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on NanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include "VZRenderer.h"

#include <cstring>
#include <mutex>
#include <numbers>
#include <unordered_map>

// Flattens a path, and turns it into triangles for a fill or a stroke
class VZTessellator {
public:
    void setPixelRatio(float const ratio)
    {
        tessellationTolerance = 0.25f / ratio;
        distanceTolerance = 0.01f / ratio;
        fringeWidth = 1.0f / ratio;
    }

    float getFringeWidth() const { return fringeWidth; }

    // Turns the curves into lines
    void flatten(juce::Path const& path, juce::AffineTransform const& transform, bool const findHoles)
    {
        points.clear();
        subpaths.clear();

        for (juce::Path::Iterator i(path); i.next();) {
            // After the end of a closed subpath, a fill continues from its first point and a stroke from its last one, like in JUCE
            if (i.elementType != juce::Path::Iterator::startNewSubPath && i.elementType != juce::Path::Iterator::closePath && !subpaths.empty() && subpaths.back().closed) {
                auto const start = findHoles ? points[static_cast<size_t>(subpaths.back().first)] : points.back();
                subpaths.push_back({ .first = static_cast<int>(points.size()) });
                addPoint(start.x, start.y);
            }

            switch (i.elementType) {
            case juce::Path::Iterator::startNewSubPath:
                transform.transformPoint(i.x1, i.y1);
                subpaths.push_back({ .first = static_cast<int>(points.size()) });
                addPoint(i.x1, i.y1);
                break;
            case juce::Path::Iterator::lineTo:
                transform.transformPoint(i.x1, i.y1);
                addPoint(i.x1, i.y1);
                break;
            case juce::Path::Iterator::quadraticTo:
                transform.transformPoints(i.x1, i.y1, i.x2, i.y2);
                if (!points.empty()) {
                    // Turns into a cubic curve
                    juce::Point<float> const start(points.back().x, points.back().y), control(i.x1, i.y1), end(i.x2, i.y2);
                    addBezier(start, start + (control - start) * (2.0f / 3.0f), end + (control - end) * (2.0f / 3.0f), end);
                }
                break;
            case juce::Path::Iterator::cubicTo:
                transform.transformPoints(i.x1, i.y1, i.x2, i.y2, i.x3, i.y3);
                if (!points.empty())
                    addBezier({ points.back().x, points.back().y }, { i.x1, i.y1 }, { i.x2, i.y2 }, { i.x3, i.y3 });
                break;
            case juce::Path::Iterator::closePath:
                if (!subpaths.empty())
                    subpaths.back().closed = true;
                break;
            }
        }

        finishSubpaths(findHoles, !path.isUsingNonZeroWinding());
    }

    void setLine(juce::Line<float> line, juce::AffineTransform const& transform)
    {
        line.applyTransform(transform);
        points.clear();
        subpaths.assign(1, {});
        addPoint(line.getStartX(), line.getStartY());
        addPoint(line.getEndX(), line.getEndY());
        finishSubpaths(false, false);
    }

    void expandFill()
    {
        calculateJoins(fringeWidth, juce::PathStrokeType::mitered, 2.4f, true);

        // Convex shapes only get the outer half of the fringe, so they can be drawn without a stencil
        auto const convex = subpaths.size() == 1 && subpaths[0].convex;
        auto const inset = 0.5f * fringeWidth;
        if (convex) // the inside doesn't have inner bevels, so there would be holes between it and its fringe
            for (auto& p : getPoints(subpaths[0])) {
                p.flags &= ~Point::InnerBevel;
                if (p.flags & Point::Bevel) { // in a sharp corner this can be past the other end of the shape
                    p.dmx = (std::clamp(p.x + p.dmx * inset, bounds.x1, bounds.x2) - p.x) / inset;
                    p.dmy = (std::clamp(p.y + p.dmy * inset, bounds.y1, bounds.y2) - p.y) / inset;
                }
            }

        // Enough for the shape and its fringe, bevels need extra ones
        int maxVertices = 0;
        for (auto const& subpath : subpaths)
            maxVertices += subpath.numPoints + subpath.numBevels + 1 + (subpath.numPoints + subpath.numBevels * 5 + 1) * 2;

        Strip strip {
            .end = reserveVertices(maxVertices),
            .leftWidth = convex ? inset : fringeWidth + inset,
            .rightWidth = fringeWidth - inset,
            .leftU = convex ? 0.5f : 0.0f
        };

        // Where a shape crosses itself or is very thin, this would make it larger. It has to stay inside of the bounds, because only
        // that part of the stencil gets cleared
        auto const addInside = [&](float const x, float const y) {
            strip.add(std::clamp(x, bounds.x1, bounds.x2), std::clamp(y, bounds.y1, bounds.y2), 0.5f);
        };

        for (auto& subpath : subpaths) {
            // There's nothing inside of a flat shape, but it would still get a fringe
            auto const loop = getPoints(subpath);
            VZBounds area;
            area.include(loop);
            if (area.x2 - area.x1 < distanceTolerance || area.y2 - area.y1 < distanceTolerance || loop.size() < 3)
                continue;

            auto* start = strip.end;

            // The shape itself, half a fringe smaller
            for (auto const* previous = &loop.back(); auto const& p : loop) {
                if ((p.flags & Point::Bevel) && !(p.flags & Point::Left)) {
                    addInside(p.x + previous->dy * inset, p.y - previous->dx * inset);
                    addInside(p.x + p.dy * inset, p.y - p.dx * inset);
                } else {
                    addInside(p.x + p.dmx * inset, p.y + p.dmy * inset);
                }
                previous = &p;
            }
            // The stencil needs the direction that it had in the path, to count how many times it goes around
            if (subpath.reversed && subpaths.size() > 1)
                std::reverse(start, strip.end);
            subpath.fill = { start, strip.end };

            // The antialiased fringe around it
            start = strip.end;
            strip.addLoop(loop, 0);
            subpath.stroke = { start, strip.end };
        }
    }

    // Transparent lines that cross themselves can't be drawn directly, so this also finds out which ones do
    void expandStroke(float const width, juce::PathStrokeType const& type, bool const isTransparent)
    {
        auto const cap = type.getEndStyle();
        auto const joint = type.getJointStyle();

        // Points per half circle, that's one more than the lines in between them
        auto const numRoundPoints = static_cast<int>(std::ceil(pi / (std::acos(width / (width + tessellationTolerance)) * 2.0f))) + 1;

        auto const inset = fringeWidth * 0.5f;
        calculateJoins(width + inset, joint, getMiterLimit(type), false);

        crossesItself = isTransparent && canCrossItself(width);
        auto const numJoinPoints = joint == juce::PathStrokeType::curved ? numRoundPoints : 0;
        int maxVertices = 0;
        for (auto const& subpath : subpaths)
            maxVertices += (subpath.numPoints + subpath.numBevels * (std::max(numJoinPoints, 3) + 2) + (numRoundPoints + 1) * 2) * 2;

        Strip strip { .end = reserveVertices(maxVertices), .leftWidth = width + inset, .rightWidth = width + inset };

        for (auto& subpath : subpaths) {
            if (subpath.numPoints < 2)
                continue;

            auto const* start = strip.end;
            auto const line = getPoints(subpath);

            if (subpath.closed) {
                strip.addLoop(line, numJoinPoints);
            } else {
                // Square ends stick out by half of the line width
                auto const addCap = [&](Point const& point, Point const& direction, bool const isStart) {
                    if (cap == juce::PathStrokeType::rounded)
                        strip.addRoundCap(point, direction, numRoundPoints, isStart);
                    else
                        strip.addFlatCap(point, direction, cap == juce::PathStrokeType::square ? width - inset : -inset, fringeWidth, isStart);
                };

                addCap(line.front(), line.front(), true);
                for (size_t i = 1; i < line.size() - 1; i++)
                    strip.addJoin(line[i - 1], line[i], numJoinPoints);
                addCap(line.back(), line[line.size() - 2], false);
            }

            subpath.stroke = { start, strip.end };
            if (crossesItself)
                bounds.include(subpath.stroke);
        }
    }

    // For custom shaders, which draw the edges and the ends of the line themselves
    void expandWide(float const width)
    {
        calculateJoins(width, juce::PathStrokeType::mitered, 10.0f, false);

        Strip strip { .end = reserveVertices(static_cast<int>(points.size() + subpaths.size()) * 2), .leftWidth = width, .rightWidth = width };

        for (auto& subpath : subpaths) {
            if (subpath.numPoints < 2)
                continue;

            auto const* start = strip.end;
            auto const line = getPoints(subpath);
            auto const segments = subpath.closed ? line : line.first(line.size() - 1);

            float length = 0.0f;
            for (auto const& segment : segments)
                length += segment.length / width;
            lineLength = std::max(length, 1.01f); // positions have to stay below 2

            // t goes from 0 to 1 along the line, and a bit further on both sides to have space for the round ends
            strip.addPair(line[0], line[0], -width, 1, -1.0f / lineLength);
            float t = 0.0f;
            for (size_t i = 1; i < segments.size(); i++) {
                t += line[i - 1].length / width / lineLength;
                strip.addCorner(line[i], t);
            }
            strip.addPair(subpath.closed ? line.front() : line.back(), segments.back(), width, 1, (length + 1.0f) / lineLength);

            subpath.stroke = { start, strip.end };
        }
    }

    std::span<VZSubpath const> getSubpaths() const { return subpaths; }
    VZBounds const& getBounds() const { return bounds; }

    // Whether the last line from expandStroke() is transparent, and may cross itself
    bool doesCrossItself() const { return crossesItself; }

    // Length of the last line from expandWide(), relative to half of its width
    float getLineLength() const { return lineLength; }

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

private:
    static constexpr auto pi = std::numbers::pi_v<float>;

    struct Point {
        enum Flags : uint8_t {
            Left = 1 << 0,
            Bevel = 1 << 1,
            InnerBevel = 1 << 2
        };

        float x, y;
        float dx, dy; // direction to the next point
        float length; // distance to the next point
        float dmx, dmy; // extrusion of the corner
        uint8_t flags;
    };

    // Writes the triangle strip for a stroke or fringe
    struct Strip {
        VZVertex* end;
        float leftWidth, rightWidth;
        float leftU = 0.0f, rightU = 1.0f; // position across the line for the antialiasing, 0 and 1 are the edges and 0.5 is the middle

        // Only custom shaders use `s` and `t`, for the position across and along the line
        void add(float const x, float const y, float const u, float const v = 1.0f, float const s = 0.0f, float const t = 0.0f)
        {
            constexpr int one = 1 << 14;
            end->x = x;
            end->y = y;
            end->u = static_cast<int16_t>(u * one);
            end->v = static_cast<int16_t>(v * one);
            end->s = static_cast<int16_t>(s * one);
            end->t = static_cast<int16_t>(t * one);
            end++;
        }

        void addCorner(Point const& p, float const t = 0.0f)
        {
            add(p.x + p.dmx * leftWidth, p.y + p.dmy * leftWidth, leftU, 1, -1, t);
            add(p.x - p.dmx * rightWidth, p.y - p.dmy * rightWidth, rightU, 1, 1, t);
        }

        // Adds the corner at p1, where the line from p0 ends and the next one starts
        void addJoin(Point const& p0, Point const& p1, int const numRoundPoints)
        {
            // A miter without any bevels only needs one pair
            if ((p1.flags & (Point::Bevel | Point::InnerBevel)) == 0) {
                addCorner(p1);
                return;
            }

            bool const isLeft = p1.flags & Point::Left;
            auto const inner = isLeft ? leftWidth : -rightWidth, outer = isLeft ? -rightWidth : leftWidth;
            auto const innerU = isLeft ? leftU : rightU, outerU = isLeft ? rightU : leftU;

            // Adds a pair with a point on the inside and one on the outside of the corner, a strip always needs the left one first
            auto const addAcross = [&](float const innerX, float const innerY, float const u, float const outerX, float const outerY) {
                if (isLeft)
                    add(innerX, innerY, u);
                add(outerX, outerY, outerU);
                if (!isLeft)
                    add(innerX, innerY, u);
            };
            auto const addLineEnd = [&](Point const& line) {
                bool const bevel = p1.flags & Point::InnerBevel;
                addAcross(p1.x + (bevel ? line.dy : p1.dmx) * inner, p1.y + (bevel ? -line.dx : p1.dmy) * inner, innerU, p1.x + line.dy * outer, p1.y - line.dx * outer);
            };

            addLineEnd(p0);
            if (numRoundPoints > 0) {
                // A fan that goes around the outside of the corner
                auto const start = std::atan2(-p0.dx, p0.dy);
                auto angle = std::atan2(-p1.dx, p1.dy) - start;
                if (isLeft ? angle > 0.0f : angle < 0.0f)
                    angle += isLeft ? -2.0f * pi : 2.0f * pi;

                auto const n = std::clamp(static_cast<int>(std::ceil(std::abs(angle) / pi * (numRoundPoints - 1))) + 1, 2, numRoundPoints);
                for (int i = 0; i < n; i++) {
                    auto const a = start + i / static_cast<float>(n - 1) * angle;
                    addAcross(p1.x, p1.y, 0.5f, p1.x + std::cos(a) * outer, p1.y + std::sin(a) * outer);
                }
            } else if (!(p1.flags & Point::Bevel)) {
                // Only the inside has a bevel, so the outside still gets a sharp corner
                auto const x = p1.x + p1.dmx * outer, y = p1.y + p1.dmy * outer;
                addAcross(p1.x, p1.y, 0.5f, p1.x + p0.dy * outer, p1.y - p0.dx * outer);
                addAcross(x, y, outerU, x, y);
                addAcross(p1.x, p1.y, 0.5f, p1.x + p1.dy * outer, p1.y - p1.dx * outer);
            }
            addLineEnd(p1);
        }

        void addLoop(std::span<Point const> const loop, int const numRoundPoints)
        {
            if (loop.empty())
                return;

            auto const* start = end;
            auto const* previous = &loop.back();
            for (auto const& point : loop) {
                addJoin(*previous, point, numRoundPoints);
                previous = &point;
            }
            end = std::copy_n(start, 2, end); // back to the first pair
        }

        // Two vertices across the line, at some distance from the point
        void addPair(Point const& p, Point const& line, float const distance, float const v, float const t = 0.0f)
        {
            auto const x = p.x + line.dx * distance, y = p.y + line.dy * distance;
            add(x + line.dy * leftWidth, y - line.dx * leftWidth, leftU, v, -1, t);
            add(x - line.dy * rightWidth, y + line.dx * rightWidth, rightU, v, 1, t);
        }

        // `extension` is how far it goes past the end of the line
        void addFlatCap(Point const& p, Point const& line, float const extension, float const fringe, bool const isStart)
        {
            // The start goes from the outside to the line, and the end from the line to the outside
            if (isStart) {
                addPair(p, line, -extension - fringe, 0.0f);
                addPair(p, line, -extension, 1.0f);
            } else {
                addPair(p, line, extension, 1.0f);
                addPair(p, line, extension + fringe, 0.0f);
            }
        }

        void addRoundCap(Point const& p, Point const& line, int const numPoints, bool const isStart)
        {
            if (!isStart)
                addPair(p, line, 0, 1);

            for (int i = 0; i < numPoints; i++) {
                auto const a = i / static_cast<float>(numPoints - 1) * pi;
                auto const across = std::cos(a) * leftWidth, along = std::sin(a) * (isStart ? -leftWidth : leftWidth);
                if (!isStart)
                    add(p.x, p.y, 0.5f);
                add(p.x - line.dy * across + line.dx * along, p.y + line.dx * across + line.dy * along, leftU);
                if (isStart)
                    add(p.x, p.y, 0.5f);
            }

            if (isStart)
                addPair(p, line, 0, 1);
        }
    };

    void finishSubpaths(bool const findHoles, bool const evenOdd)
    {
        bounds = {};
        crossesItself = false;

        subpathBounds.clear();
        if (findHoles && subpaths.size() > 1)
            for (auto const& subpath : subpaths)
                subpathBounds.emplace_back().include(getPoints(subpath));

        for (int j = 0; j < static_cast<int>(subpaths.size()); j++) {
            auto& subpath = subpaths[j];

            // If the first and last points are the same, remove the last and mark it as closed
            if (auto const line = getPoints(subpath); isSamePoint(line.back(), line.front())) {
                subpath.numPoints--;
                subpath.closed = true;
            }

            // Holes go the other way around
            if (findHoles && subpath.numPoints > 2) {
                auto const hole = subpaths.size() > 1 && isHole(j, evenOdd);
                auto const area = getArea(getPoints(subpath));
                if (hole ? area > 0.0f : area < 0.0f) {
                    std::ranges::reverse(getPoints(subpath));
                    subpath.reversed = true;
                }
            }

            if (subpath.numPoints == 0)
                continue;

            bounds.include(getPoints(subpath));
            for (auto* previous = &getPoints(subpath).back(); auto& p : getPoints(subpath)) {
                previous->dx = p.x - previous->x;
                previous->dy = p.y - previous->y;
                previous->length = normalise(previous->dx, previous->dy);
                previous = &p;
            }
        }
    }

    void addPoint(float const x, float const y)
    {
        if (subpaths.empty())
            return;

        auto& subpath = subpaths.back();
        Point const point { .x = x, .y = y };
        if (subpath.numPoints > 0 && isSamePoint(points.back(), point))
            return;

        points.push_back(point);
        subpath.numPoints++;
    }

    // Adaptive forward differencing
    void addBezier(juce::Point<float> const p1, juce::Point<float> const p2, juce::Point<float> const p3, juce::Point<float> const p4)
    {
        // Power basis
        auto const a = -p1 + p2 * 3.0f - p3 * 3.0f + p4;
        auto const b = p1 * 3.0f - p2 * 6.0f + p3 * 3.0f;
        auto const c = p1 * -3.0f + p2 * 3.0f;

        // Transform to forward difference basis (stepsize 1)
        auto p = p1, d1 = a + b + c, d2 = a * 6.0f + b * 2.0f, d3 = a * 6.0f;

        constexpr int one = 1 << 10;
        float const tolerance = tessellationTolerance * 4.0f;
        auto const getCurvature = [&] { return d2.getDistanceSquaredFromOrigin() + d3.getDistanceSquaredFromOrigin(); };

        for (int t = 0, dt = one; t < one; t += dt) {
            // Halve the step size if we're moving a lot, or overshooting the end
            while ((getCurvature() > tolerance && dt > 1) || t + dt > one) {
                d1 = d1 * 0.5f - d2 * 0.125f + d3 * 0.0625f;
                d2 = d2 * 0.25f - d3 * 0.125f;
                d3 *= 0.125f;
                dt >>= 1;
            }

            // Double the step size if we're really flat, and wouldn't overshoot the end
            while (getCurvature() > 0.0f && getCurvature() < tolerance / 32.0f && dt < one && t + 2 * dt <= one) {
                d1 = d1 * 2.0f + d2;
                d2 = d2 * 4.0f + d3 * 4.0f;
                d3 *= 8.0f;
                dt <<= 1;
            }

            p += d1;
            d1 += d2;
            d2 += d3;
            addPoint(p.x, p.y);
        }
    }

    // Whether fewer shapes go around the inside of this subpath than around its outside
    bool isHole(int const subpathIndex, bool const evenOdd)
    {
        auto const& subpath = subpaths[subpathIndex];
        if (subpath.numPoints < 2)
            return false;

        // Takes a point on the edge, and counts how often the other subpaths go around it
        auto const p = getPoints(subpath);
        auto const testX = (p[0].x + p[1].x) * 0.5f;
        auto const testY = (p[0].y + p[1].y) * 0.5f;

        int winding = 0;
        for (int i = 0; i < static_cast<int>(subpaths.size()); i++) {
            auto const& other = subpaths[i];
            if (i == subpathIndex || other.numPoints < 2)
                continue;

            // It can't go around a point outside of its bounds
            auto const& area = subpathBounds[i];
            if (testX > area.x2 || testX < area.x1 || testY > area.y2 || testY < area.y1)
                continue;

            int otherWinding = 0;
            for (auto const* start = &getPoints(other).back(); auto const& end : getPoints(other)) {
                if ((start->y > testY) != (end.y > testY)) {
                    auto const xIntersect = (end.x - start->x) * (testY - start->y) / (end.y - start->y) + start->x;
                    if (testX < xIntersect)
                        otherWinding += start->y < end.y ? 1 : -1;
                }
                start = &end;
            }
            winding += other.reversed ? -otherWinding : otherWinding;
        }

        return evenOdd ? winding & 1 : std::abs(winding + (getArea(p) > 0.0f ? -1 : 1)) < std::abs(winding);
    }

    void calculateJoins(float const width, juce::PathStrokeType::JointStyle const joint, float const miterLimit, bool const findConvex)
    {
        auto const inverseWidth = width > 0.0f ? 1.0f / width : 0.0f;

        // Calculate which joins need extra vertices, and count them
        for (auto& subpath : subpaths) {
            auto* p1 = points.data() + subpath.first;
            auto* p0 = p1 + subpath.numPoints - 1;
            int numLeft = 0;
            float turning = 0.0f;
            subpath.numBevels = 0;

            for (int i = 0; i < subpath.numPoints; i++) {
                // Extrusion, the average of both normals. It gets longer in sharp corners, to keep the line equally wide
                p1->dmx = (p0->dy + p1->dy) * 0.5f;
                p1->dmy = (-p0->dx + -p1->dx) * 0.5f;
                auto const dmr2 = p1->dmx * p1->dmx + p1->dmy * p1->dmy;
                if (dmr2 > 0.000001f) {
                    auto const scale = std::min(1.0f / dmr2, 600.0f);
                    p1->dmx *= scale;
                    p1->dmy *= scale;
                }

                p1->flags = 0;

                auto const cross = p1->dx * p0->dy - p0->dx * p1->dy;
                if (cross > 0.0f) {
                    numLeft++;
                    p1->flags |= Point::Left;
                }

                // How far the direction vector has swung, a spiral isn't convex
                if (findConvex && numLeft == i + 1)
                    turning += std::atan2(cross, p0->dx * p1->dx + p0->dy * p1->dy);

                // Bevel or miter for the inner join
                auto const limit = std::max(1.01f, std::min(p0->length, p1->length) * inverseWidth);
                if (dmr2 * limit * limit < 1.0f)
                    p1->flags |= Point::InnerBevel;

                if (joint != juce::PathStrokeType::mitered || dmr2 * miterLimit * miterLimit < 1.0f)
                    p1->flags |= Point::Bevel;

                if (p1->flags & (Point::Bevel | Point::InnerBevel))
                    subpath.numBevels++;

                p0 = p1++;
            }

            subpath.convex = findConvex && numLeft == subpath.numPoints && std::abs(turning) <= 3.0f * pi;
        }
    }

    // Needs the joins. A line can't cross itself if every part of it goes towards its end, or if it's a convex shape
    bool canCrossItself(float const width)
    {
        if (subpaths.size() != 1 || subpaths[0].numPoints < 2)
            return true;

        auto const closed = subpaths[0].closed;
        auto const line = getPoints(subpaths[0]);
        auto const directionX = line.back().x - line.front().x, directionY = line.back().y - line.front().y;
        float minCross = 0.0f, maxCross = 0.0f;
        int numReversals = 0;

        for (size_t i = 0; i < line.size() - (closed ? 0 : 1); i++) {
            auto const &p0 = i > 0 ? line[i - 1] : line.back(), &p1 = line[i];
            if (!closed && p1.dx * directionX + p1.dy * directionY <= 0.0f)
                return true;
            if (!closed && i == 0)
                continue;

            // In a sharp corner, both sides overlap for a while
            auto const cross = p1.dx * p0.dy - p0.dx * p1.dy, dot = p0.dx * p1.dx + p0.dy * p1.dy;
            if ((p1.flags & Point::InnerBevel) || std::abs(cross) * width * 2.0f >= (1.0f + dot) * std::min(p0.length, p1.length))
                return true;

            minCross = std::min(minCross, cross);
            maxCross = std::max(maxCross, cross);
            numReversals += (p0.dx < 0.0f) != (p1.dx < 0.0f);
        }
        return closed && (numReversals > 2 || std::min(-minCross, maxCross) > 0.001f);
    }

    VZVertex* reserveVertices(int const numVertices)
    {
        if (static_cast<size_t>(numVertices) > vertices.size())
            vertices.resize(numVertices);
        return vertices.data();
    }

    std::span<Point> getPoints(VZSubpath const& subpath)
    {
        return std::span(points).subspan(subpath.first, subpath.numPoints);
    }

    static float getArea(std::span<Point const> const polygon)
    {
        float area = 0;
        for (size_t i = 2; i < polygon.size(); i++) {
            auto const &a = polygon[0], &b = polygon[i - 1], &c = polygon[i];
            auto const abx = b.x - a.x, aby = b.y - a.y;
            auto const acx = c.x - a.x, acy = c.y - a.y;
            area += acx * aby - abx * acy;
        }
        return area * 0.5f;
    }

    static float normalise(float& x, float& y)
    {
        auto const d = std::sqrt(x * x + y * y);
        if (d > 1e-6f) {
            auto const id = 1.0f / d;
            x *= id;
            y *= id;
        }
        return d;
    }

    bool isSamePoint(Point const& a, Point const& b) const
    {
        auto const dx = b.x - a.x, dy = b.y - a.y;
        return dx * dx + dy * dy < distanceTolerance * distanceTolerance;
    }

    std::vector<Point> points;
    std::vector<VZSubpath> subpaths;
    std::vector<VZBounds> subpathBounds; // only to find holes
    std::vector<VZVertex> vertices;
    VZBounds bounds;
    float lineLength = 0.0f;
    bool crossesItself = false;

    float tessellationTolerance = 0.25f;
    float distanceTolerance = 0.01f;
    float fringeWidth = 1.0f;
};

// Turns paths into triangles, and keeps the triangles of paths that get drawn more than once
class VZPathCache {
public:
    // Valid until you get the next ones
    struct Triangles {
        std::span<VZSubpath const> subpaths;
        VZBounds bounds;
        float lineLength;
        juce::AffineTransform transform; // to where the path is now
        bool crossesItself = false;
    };

    void beginFrame(float const pixelRatio)
    {
        if (1.0f / pixelRatio != tessellator.getFringeWidth()) {
            tessellator.setPixelRatio(pixelRatio);
            entries.clear();
            numVertices = 0;
        }

        if (numVertices > maxVertices || entries.size() > maxEntries)
            removeUnused();
        frame++;
        blurry = false;
    }

    float getFringeWidth() const { return tessellator.getFringeWidth(); }

    // If this frame had paths that were zooming, with the triangles for another size
    bool isBlurry() const { return blurry; }

    Triangles getFill(juce::Path const& path, juce::AffineTransform const& transform)
    {
        return get(path.isUsingNonZeroWinding() ? 0 : 1, path, transform, [&] {
            tessellator.flatten(path, transform, true);
            tessellator.expandFill();
        });
    }

    Triangles getStroke(juce::Path const& path, juce::AffineTransform const& transform, juce::PathStrokeType const& type, float const scaledWidth, bool const isTransparent)
    {
        uint64_t hash = isTransparent ? 4 : 2;
        addToHash(hash, type.getStrokeThickness());
        addToHash(hash, type.getJointStyle());
        addToHash(hash, type.getEndStyle());
        addToHash(hash, getMiterLimit(type));
        return get(hash, path, transform, [&] {
            tessellator.flatten(path, transform, false);
            tessellator.expandStroke(scaledWidth * 0.5f, type, isTransparent);
        });
    }

    // This is faster than finding it in the cache
    Triangles getLine(juce::Line<float> const& line, juce::AffineTransform const& transform, float const scaledWidth)
    {
        tessellator.setLine(line, transform);
        tessellator.expandStroke(scaledWidth * 0.5f, juce::PathStrokeType(scaledWidth), false);
        return { tessellator.getSubpaths(), tessellator.getBounds(), tessellator.getLineLength(), {} };
    }

    Triangles getWideStroke(juce::Path const& path, juce::AffineTransform const& transform, float const width, float const scaledWidth)
    {
        uint64_t hash = 3;
        addToHash(hash, width);
        return get(hash, path, transform, [&] {
            tessellator.flatten(path, transform, false);
            tessellator.expandWide(scaledWidth * 0.5f);
        });
    }

private:
    static constexpr size_t maxVertices = 1 << 20; // 16 MB
    static constexpr size_t maxEntries = 1 << 13;
    static constexpr uint64_t hashMultiplier = 0x9e3779b97f4a7c15; // from the golden ratio, which spreads the bits well

    struct Entry {
        std::vector<VZSubpath> subpaths;
        std::vector<VZVertex> vertices;
        juce::AffineTransform transform;
        VZBounds bounds;
        float lineLength = 0.0f;
        bool crossesItself = false;

        // About the last time it was drawn
        uint64_t frame = 0; // 0 if it's new
        juce::AffineTransform lastTransform;
        bool scaleChanged = false;

        // For example a large glyph with two font sizes, then every scale has an entry of its own
        bool hasMultipleScales = false;
    };

    Triangles get(uint64_t hash, juce::Path const& path, juce::AffineTransform const& transform, auto&& tessellate)
    {
        auto const getUncached = [&]() -> Triangles {
            tessellate();
            return { tessellator.getSubpaths(), tessellator.getBounds(), tessellator.getLineLength(), {}, tessellator.doesCrossItself() };
        };

        // This takes as long as finding them in the cache
        if (isSimple(path))
            return getUncached();

        addToHash(hash, path);
        auto& entry = findEntry(hash, transform);
        auto const isNew = entry.frame == 0;
        auto const scaleChanged = !isNew && !hasSimilarSize(entry.lastTransform.inverted().followedBy(transform), 1.001f);
        auto const isZooming = scaleChanged && entry.scaleChanged; // it also changed the time before
        entry.frame = frame;
        entry.scaleChanged = scaleChanged;
        entry.lastTransform = transform;

        // Only save the triangles when a path comes back, many are only drawn once
        if (isNew)
            return getUncached();

        // The width of the antialiasing depends on the scale, but you can't see that while zooming. VZSurface draws it again afterwards
        auto offset = entry.transform.inverted().followedBy(transform);
        if (entry.vertices.empty() || !hasSimilarSize(offset, isZooming ? 2.0f : 1.01f)) {
            tessellate();
            save(entry, transform);
        }

        // Don't let rounding errors move it
        auto const& saved = entry.transform;
        if (hasSameScale(saved, transform))
            offset = juce::AffineTransform::translation(transform.mat02 - saved.mat02, transform.mat12 - saved.mat12);
        else if (!hasSimilarSize(offset, 1.01f)) // it stays sharp if it only rotates
            blurry = true;
        return { entry.subpaths, entry.bounds, entry.lineLength, offset, entry.crossesItself };
    }

    Entry& findEntry(uint64_t hash, juce::AffineTransform const& transform)
    {
        // If the same frame has it at two scales, they would keep replacing each other
        auto& entry = entries[hash];
        if (entry.frame == frame && !hasSameScale(entry.lastTransform, transform))
            entry.hasMultipleScales = true;
        if (!entry.hasMultipleScales)
            return entry;

        entry.frame = frame;
        float const scale[] = { transform.mat00, transform.mat01, transform.mat10, transform.mat11 };
        addToHash(hash, scale);
        return entries[hash];
    }

    void save(Entry& entry, juce::AffineTransform const& transform)
    {
        numVertices -= entry.vertices.size();
        entry.vertices.clear();
        entry.subpaths.assign(tessellator.getSubpaths().begin(), tessellator.getSubpaths().end());
        for (auto const& subpath : entry.subpaths) {
            entry.vertices.insert(entry.vertices.end(), subpath.fill.begin(), subpath.fill.end());
            entry.vertices.insert(entry.vertices.end(), subpath.stroke.begin(), subpath.stroke.end());
        }
        numVertices += entry.vertices.size();

        // Make the subpaths use our copy of the vertices
        auto const* start = entry.vertices.data();
        for (auto& subpath : entry.subpaths) {
            for (auto* part : { &subpath.fill, &subpath.stroke }) {
                *part = { start, part->size() };
                start += part->size();
            }
        }

        entry.transform = transform;
        entry.bounds = tessellator.getBounds();
        entry.lineLength = tessellator.getLineLength();
        entry.crossesItself = tessellator.doesCrossItself();
    }

    // Only keeps what was drawn in the last frame, or nothing if that is too much already
    void removeUnused()
    {
        std::erase_if(entries, [this](auto const& item) { return item.second.frame != frame; });
        numVertices = 0;
        for (auto const& [hash, entry] : entries)
            numVertices += entry.vertices.size();

        if (numVertices > maxVertices || entries.size() > maxEntries) {
            entries.clear();
            numVertices = 0;
        }
    }

    static constexpr int numPoints[] = { 1, 1, 2, 3, 0 }; // of each type of path element

    static bool isSimple(juce::Path const& path)
    {
        int total = 0;
        for (juce::Path::Iterator i(path); total < 4 && i.next();)
            total += numPoints[i.elementType];
        return total < 4;
    }

    static void addToHash(uint64_t& hash, juce::Path const& path)
    {
        for (juce::Path::Iterator i(path); i.next();) {
            auto const n = numPoints[i.elementType];
            hash ^= (static_cast<uint64_t>(i.elementType) + 1) * hashMultiplier;
            if (n > 0)
                addToHash(hash, juce::Point(i.x1, i.y1));
            if (n > 1)
                addToHash(hash, juce::Point(i.x2, i.y2));
            if (n > 2)
                addToHash(hash, juce::Point(i.x3, i.y3));
        }
    }

    template<typename T>
    static void addToHash(uint64_t& hash, T const& value)
    {
        uint64_t blocks[(sizeof(T) + 7) / 8] = {};
        std::memcpy(blocks, &value, sizeof(T));
        for (auto const block : blocks) {
            hash = (hash ^ block) * hashMultiplier;
            hash ^= hash >> 32;
        }
    }

    static bool hasSameScale(juce::AffineTransform const& a, juce::AffineTransform const& b)
    {
        return a.mat00 == b.mat00 && a.mat01 == b.mat01 && a.mat10 == b.mat10 && a.mat11 == b.mat11;
    }

    // Whether this makes nothing larger or smaller by more than the limit, and doesn't mirror it
    static bool hasSimilarSize(juce::AffineTransform const& t, float const limit)
    {
        // The sum and difference of the largest and smallest scale, the smallest one is negative if it's mirrored
        auto const sum = std::hypot(t.mat00 + t.mat11, t.mat10 - t.mat01), difference = std::hypot(t.mat00 - t.mat11, t.mat10 + t.mat01);
        return sum + difference < 2.0f * limit && (sum - difference) * limit > 2.0f;
    }

    VZTessellator tessellator;
    std::unordered_map<uint64_t, Entry> entries;
    size_t numVertices = 0;
    uint64_t frame = 0;
    bool blurry = false;
};

// Keeps gradients that aren't just two colours from start to end in the rows of an image
class VZColourRamps {
public:
    explicit VZColourRamps(VZBackend& vzBackend)
        : backend(vzBackend)
    {
    }

    int getImage() const { return image; }

    // Returns the row, this replaces the one that wasn't used for the longest time
    uint32_t getRow(juce::ColourGradient const& gradient)
    {
        if (image == 0) {
            image = backend.reserveImage();
            backend.createImage(image, juce::Image::ARGB, size, size, 0, nullptr);
        }

        auto const isEqual = [&gradient](Row const& row) {
            if (static_cast<int>(row.colours.size()) != gradient.getNumColours())
                return false;
            for (int i = 0; i < gradient.getNumColours(); i++)
                if (row.colours[i] != std::pair(gradient.getColourPosition(i), gradient.getColour(i)))
                    return false;
            return true;
        };

        auto row = std::ranges::find_if(rows, isEqual);
        if (row == rows.end()) {
            row = std::ranges::min_element(rows, {}, &Row::lastUse);
            row->colours.clear();
            for (int i = 0; i < gradient.getNumColours(); i++)
                row->colours.emplace_back(gradient.getColourPosition(i), gradient.getColour(i));

            juce::PixelARGB pixels[size];
            gradient.createLookupTable(pixels);
            backend.updateImage(image, 0, static_cast<int>(row - rows.begin()), size, 1, sizeof(pixels), pixels);
        }
        row->lastUse = ++numUses;
        return static_cast<uint32_t>(row - rows.begin());
    }

private:
    static constexpr int size = 256; // also in the shaders

    struct Row {
        std::vector<std::pair<double, juce::Colour>> colours;
        uint64_t lastUse = 0;
    };

    VZBackend& backend;
    int image = 0;
    std::array<Row, size> rows;
    uint64_t numUses = 0;
};

// Keeps signed distance fields of glyphs in a texture, so the same glyph can be drawn at different sizes
class VZGlyphAtlas {
public:
    struct Glyph {
        int image = 0;
        float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f; // in ems
        int16_t u1 = 0, v1 = 0, u2 = 0, v2 = 0;
        float pixelsPerEm = 0.0f;
        juce::Path outline; // in ems
        bool hasColours = false; // then the image is only for this glyph

        // The distance field becomes inaccurate if it's enlarged too much
        bool needsOutline(float const newPixelsPerEm) const
        {
            return !outline.isEmpty() && (image == 0 || newPixelsPerEm > pixelsPerEm * 1.5f);
        }
    };

    explicit VZGlyphAtlas(VZBackend& vzBackend)
        : backend(vzBackend)
    {
        tessellator.setPixelRatio(2.0f);
    }

    Glyph const& operator[](int const index) const { return glyphs[static_cast<size_t>(index)]; }

    // Adds the glyph if it's new, the distance field gets rendered at a fixed size
    int getIndex(juce::Typeface const& typeface, uint32_t const fontId, int const number)
    {
        constexpr int pixelsPerEm = 32;
        constexpr int padding = 4;
        constexpr int maxTileSize = 256;
        constexpr float distanceScale = 32.0f; // also in the shaders

        auto const [it, isNew] = indices.try_emplace(static_cast<uint64_t>(fontId) << 32 | static_cast<uint32_t>(number), static_cast<int>(glyphs.size()));
        auto const index = it->second;
        if (!isNew)
            return index;

        auto [outline, colourImage, imageArea] = VZGraphics::getGlyphShape(typeface, number);

        auto& glyph = glyphs.emplace_back();
        if (colourImage.isValid()) {
            juce::Image::BitmapData const pixels(colourImage, juce::Image::BitmapData::readOnly);
            glyph = { .image = backend.reserveImage(), .x = imageArea.getX(), .y = imageArea.getY(), .width = imageArea.getWidth(), .height = imageArea.getHeight(), .hasColours = true };
            backend.createImage(glyph.image, juce::Image::ARGB, pixels.width, pixels.height, VZImageFlags::GenerateMipmaps, nullptr);
            backend.updateImage(glyph.image, 0, 0, pixels.width, pixels.height, pixels.lineStride, pixels.data);
            return index;
        }

        tessellator.flatten(outline, juce::AffineTransform::scale(pixelsPerEm, pixelsPerEm), false);
        auto const& bounds = tessellator.getBounds();
        if (tessellator.getSubpaths().empty() || bounds.x2 <= bounds.x1 || bounds.y2 <= bounds.y1)
            return index;

        glyph.pixelsPerEm = pixelsPerEm;
        glyph.outline = std::move(outline);

        auto const left = bounds.x1 - padding, top = bounds.y1 - padding;
        auto const width = (static_cast<int>(std::ceil(bounds.x2 - bounds.x1 + 2 * padding)) + 3) & ~3; // a multiple of 4
        auto const height = static_cast<int>(std::ceil(bounds.y2 - bounds.y1 + 2 * padding));
        if (width > maxTileSize || height > maxTileSize)
            return index;

        // The distance field has a range of 4 pixels, so a segment only changes the pixels around it
        constexpr float range = 4.0f;
        auto const numPixels = static_cast<size_t>(width) * height;
        std::vector<float> distances(numPixels, range * range); // squared
        std::vector<int> crossings(numPixels); // by segments between this pixel and the next one

        tessellator.forEachSegment([&](float const x1, float const y1, float const x2, float const y2) {
            auto const startX = x1 - left - 0.5f, startY = y1 - top - 0.5f;
            auto const endX = x2 - left - 0.5f, endY = y2 - top - 0.5f;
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

                if ((startY <= row) != (endY <= row))
                    crossings[offset + static_cast<size_t>(startX + y / dy * dx)] += dy > 0.0f ? 1 : -1;
            }
        });

        // From right to left, because the segments on the right side of a pixel decide if it's inside the glyph
        std::vector<uint8_t> pixels(numPixels);
        for (int row = 0; row < height; row++) {
            int winding = 0;
            for (int column = width - 1; column >= 0; column--) {
                auto const i = static_cast<size_t>(row) * width + column;
                winding += crossings[i];
                auto const distance = std::sqrt(distances[i]) * (winding != 0 ? 1.0f : -1.0f);
                pixels[i] = static_cast<uint8_t>(std::clamp(static_cast<int>(127.0f + distanceScale * distance + 0.5f), 0, 255));
            }
        }

        glyph.x = left / pixelsPerEm;
        glyph.y = top / pixelsPerEm;
        glyph.width = static_cast<float>(width) / pixelsPerEm;
        glyph.height = static_cast<float>(height) / pixelsPerEm;
        addTile(glyph, width, height, pixels);
        return index;
    }

private:
    struct Page {
        int image = 0;
        int nextX = 0, nextY = 0;
        int rowHeight = 0;
    };

    void addTile(Glyph& glyph, int const width, int const height, std::vector<uint8_t> const& pixels)
    {
        constexpr int gutter = 4; // empty space around the tile
        auto const fullWidth = width + 2 * gutter, fullHeight = height + 2 * gutter;

        if (page.nextX + fullWidth > pageSize) {
            page.nextX = 0;
            page.nextY += page.rowHeight;
            page.rowHeight = 0;
        }

        if (page.image == 0 || page.nextY + fullHeight > pageSize) {
            page = { backend.reserveImage() };
            backend.createImage(page.image, juce::Image::SingleChannel, pageSize, pageSize, 0, nullptr);
        }

        // Metal wants the rows aligned to 256 bytes if it has to copy them with the GPU
        auto const bytesPerRow = (fullWidth + 255) & ~255;
        std::vector<uint8_t> tile(static_cast<size_t>(bytesPerRow) * fullHeight);
        for (int row = 0; row < height; row++)
            std::memcpy(tile.data() + static_cast<size_t>(row + gutter) * bytesPerRow + gutter, pixels.data() + static_cast<size_t>(row) * width, width);
        backend.updateImage(page.image, page.nextX, page.nextY, fullWidth, fullHeight, bytesPerRow, tile.data());

        auto const getCoordinate = [](int const texel) {
            return static_cast<int16_t>(static_cast<float>(texel) / pageSize * (1 << 14));
        };
        glyph.image = page.image;
        glyph.u1 = getCoordinate(page.nextX + gutter);
        glyph.v1 = getCoordinate(page.nextY + gutter);
        glyph.u2 = getCoordinate(page.nextX + gutter + width);
        glyph.v2 = getCoordinate(page.nextY + gutter + height);

        page.nextX += fullWidth;
        page.rowHeight = std::max(page.rowHeight, fullHeight);
    }

    VZBackend& backend;
    VZTessellator tessellator;
    std::vector<Glyph> glyphs;
    std::unordered_map<uint64_t, int> indices;
    Page page;

    static constexpr int pageSize = 2048;
};

struct VZRenderer::Impl final {
    explicit Impl(std::unique_ptr<VZBackend> vzBackend)
        : backend(std::move(vzBackend))
        , glyphAtlas(*backend)
        , colourRamps(*backend)
    {
    }

    struct State {
        VZPaint paint = VZPaint::colour(juce::Colours::black);
        VZScissor scissor;
        juce::AffineTransform transform;
        juce::BlendMode blendMode = juce::BlendMode::sourceOver;
        float alpha = 1.0f;
        size_t numLayers = 0;
    };

    // Everything that needs a texture of its own: the parts of a layer that are on top of each other share their opacity, and
    // clip regions of any shape cut it off when it's finished
    struct Layer {
        State state; // from the outside
        juce::Rectangle<int> area; // in physical pixels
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

    // Unlike AffineTransform::getScaleFactor(), this also works if it's rotated
    static float getAverageScale(juce::AffineTransform const& t)
    {
        return (std::hypot(t.mat00, t.mat01) + std::hypot(t.mat10, t.mat11)) * 0.5f;
    }

    // By anything other than a quarter turn, or skewed
    static bool isRotated(juce::AffineTransform const& t)
    {
        auto const [smallest, largest] = std::minmax({ std::max(std::abs(t.mat00), std::abs(t.mat11)), std::max(std::abs(t.mat01), std::abs(t.mat10)) });
        return smallest > 0.001f * largest;
    }

    // Whether the scale isn't the same in every direction
    static bool isStretched(juce::AffineTransform const& t)
    {
        auto const x = t.mat00 * t.mat00 + t.mat10 * t.mat10, y = t.mat01 * t.mat01 + t.mat11 * t.mat11;
        return std::max(std::abs(x - y), std::abs(t.mat00 * t.mat01 + t.mat10 * t.mat11)) > 0.02f * std::max(x, y);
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
        return { paint, state().scissor, isImage ? state().blendMode : juce::BlendMode::sourceOver, paths.getFringeWidth() };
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

    void addTransform(juce::AffineTransform const& transform)
    {
        state().transform = transform.followedBy(state().transform);
    }

    void beginLayer(float const opacity, bool const needsTexture, juce::Rectangle<float> const& bounds)
    {
        save();
        state().alpha *= opacity;
        if (VEZEL_ACCURATE_LAYERS && (needsTexture || state().blendMode != juce::BlendMode::sourceOver)) {
            // The blend mode is only for the images inside of the layer
            auto const blendMode = std::exchange(state().blendMode, juce::BlendMode::sourceOver);
            beginTexture(nullptr, nullptr, (bounds.transformedBy(state().transform) * pixelRatio).getSmallestIntegerContainer().expanded(1));
            state().blendMode = blendMode;
        }
    }

    // Returns false if there's nothing to see, or if the clip region should only be an approximation
    bool beginClip(std::function<void()> fill = nullptr, std::function<void()> finish = nullptr)
    {
        return VEZEL_ACCURATE_CLIPS && beginTexture(std::move(fill), std::move(finish));
    }

    // Returns false if there's nothing to see. If you know where everything is, in physical pixels, the texture can be smaller
    bool beginTexture(std::function<void()> fill = nullptr, std::function<void()> finish = nullptr, std::optional<juce::Rectangle<int>> const bounds = {})
    {
        auto const& scissor = state().scissor;
        auto area = scissor.cut.getIntersection(layers.empty() ? backend->getFramebufferBounds() : layers.back().area);
        if (bounds)
            area = area.getIntersection(*bounds);
        if (layers.empty())
            area = area.getIntersection(std::accumulate(damage.begin(), damage.end(), juce::Rectangle<int>(), [](auto const& a, auto const& b) { return a.getUnion(b); }));

        auto const clip = juce::Rectangle<float>().expanded(std::max(0.0f, scissor.extent[0]), std::max(0.0f, scissor.extent[1]));
        area = area.getIntersection((clip.transformedBy(scissor.transform) * pixelRatio).getSmallestIntegerContainer().expanded(1));

        if (area.isEmpty())
            return false;

        // GPUs draw in blocks of 2x2 pixels. This keeps those in the same place, so that the antialiasing looks the same as without a texture
        area = juce::Rectangle<int>::leftTopRightBottom(area.getX() & ~1, area.getY() & ~1, (area.getRight() + 1) & ~1, (area.getBottom() + 1) & ~1);
        backend->beginLayer(area);
        layers.push_back({ state(), area, std::move(finish), std::move(fill) });
        state().scissor = {};
        state().blendMode = juce::BlendMode::sourceOver;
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

    void clipToPath(juce::Path const& path)
    {
        reduceClip(path.getBounds().expanded(1.0f / std::max(0.001f, getAverageScale(state().transform))), 0.0f); // with space for the antialiasing
        beginClip([this, &path] { fillPath(path, {}); });
    }

    void clipToRectangles(juce::RectangleList<int> const& areas)
    {
        reduceClip(areas.getBounds().toFloat(), 0.0f);
        auto const areOnWholePixels = std::ranges::all_of(areas, [this](auto const& area) { return isOnWholePixels(area.toFloat(), state().transform); });

        // It's faster to draw everything in each of them than to use a texture, unless there are a lot
        constexpr int maxParts = 8;
        if (areOnWholePixels && areas.getNumRectangles() <= maxParts) {
            auto parts = std::make_shared<juce::RectangleList<int>>();
            for (auto const& area : areas)
                parts->add((area.toFloat().transformedBy(state().transform) * pixelRatio).toNearestIntEdges());
            if (state().scissor.parts)
                parts->clipTo(*state().scissor.parts);
            if (parts->getNumRectangles() <= maxParts) {
                state().scissor.parts = std::move(parts);
                return;
            }
        }

        beginClip([this, &areas, areOnWholePixels] {
            if (areOnWholePixels) {
                for (auto const& area : areas)
                    fillRect(area.toFloat());
            } else {
                // Where two of them touch each other, another one goes on top so that you don't see the edges
                auto path = areas.toPath();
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

    void clipToImage(VZTexture::Ptr const& texture, juce::AffineTransform const& transform)
    {
        auto const toView = transform.followedBy(state().transform);
        auto const fill = [this, &texture, toView] {
            state().transform = toView;
            fillRect(texture->getTiles().back().bounds.getUnion({ 1, 1 }).toFloat());
        };
        beginClip(fill, [this, &texture, toView] {
            states.push_back({ .transform = toView, .blendMode = juce::BlendMode::destinationIn });
            drawTexture(texture, {}, juce::Colours::white, juce::Graphics::mediumResamplingQuality);
            states.pop_back();
        });
    }

    void endLayer()
    {
        restore();
    }

    void setBlendMode(juce::BlendMode const mode)
    {
        state().blendMode = mode;
    }

    // Whether a rounded rectangle is completely inside of the scissor
    static bool isInside(VZScissor const& scissor, juce::Rectangle<float> const& area, float const radius, juce::AffineTransform const& toScissor)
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

    void reduceClip(juce::Rectangle<float> const area, float const cornerSize)
    {
        auto const radius = std::min({ cornerSize, area.getWidth() * 0.5f, area.getHeight() * 0.5f });

        // Bring the current scissor into the current transform. This is an approximation if the rotation is different
        auto& scissor = state().scissor;
        auto const t = scissor.transform.followedBy(state().transform.inverted());
        auto const extentX = scissor.extent[0] * std::abs(t.mat00) + scissor.extent[1] * std::abs(t.mat01);
        auto const extentY = scissor.extent[0] * std::abs(t.mat10) + scissor.extent[1] * std::abs(t.mat11);
        auto const current = juce::Rectangle<float>(t.mat02, t.mat12, 0.0f, 0.0f).expanded(extentX, extentY);
        auto const visible = area.getIntersection(current);

        auto const setScissor = [&](juce::Rectangle<float> const& newArea) {
            scissor.transform = juce::AffineTransform::translation(newArea.getCentre()).followedBy(state().transform);
            scissor.extent[0] = newArea.getWidth() * 0.5f;
            scissor.extent[1] = newArea.getHeight() * 0.5f;
            scissor.radius = radius;
        };
        auto const cutScissor = [&](juce::Rectangle<float> const& newArea) {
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

    void setColour(juce::Colour const colour)
    {
        state().paint = VZPaint::colour(colour);
    }

    void setGradient(juce::ColourGradient const& gradient, juce::AffineTransform const& transform, float const opacity)
    {
        auto const lastColour = gradient.getNumColours() - 1;
        VZPaint paint;
        paint.innerColour = gradient.getColour(0).withMultipliedAlpha(opacity);
        paint.outerColour = gradient.getColour(lastColour).withMultipliedAlpha(opacity);

        if (gradient.isRadial) {
            // A circle, with an edge that is so soft that it reaches from the middle to the end of the gradient
            auto const [centre, radius] = getGradientCircle(gradient);
            paint.transform = juce::AffineTransform::translation(centre);
            paint.feather = std::max(1.0e-6f, radius);
            paint.radius = paint.extent[0] = paint.extent[1] = radius * 0.5f;
        } else {
            // A box that is so large that you only see one side of it, which has a soft edge between the two points
            auto const start = gradient.point1, end = gradient.point2;
            auto const length = start.getDistanceFrom(end);
            paint.feather = std::max(1.0e-6f, length);
            auto const large = 1.0e5f / std::max(1.0e-6f, getAverageScale(transform));
            auto const direction = length > 0.0001f ? (end - start) / length : juce::Point<float>(0.0f, 1.0f);
            paint.transform = { direction.y, direction.x, start.x - direction.x * large, -direction.x, direction.y, start.y - direction.y * large };
            paint.extent[0] = large;
            paint.extent[1] = large + length * 0.5f;
        }
        paint.transform = paint.transform.followedBy(transform);
        if (gradient.getNumColours() > 2 || gradient.getColourPosition(0) > 0.0 || gradient.getColourPosition(lastColour) < 1.0) {
            paint.type = VZPaintType::ColourRamp;
            paint.innerColour = juce::Colours::white.withAlpha(opacity);
            paint.ramp = colourRamps.getRow(gradient);
            paint.image = colourRamps.getImage();
        }
        state().paint = paint;
    }

    static VZPaint getImagePaint(VZTexture const& texture, VZTexture::Tile const& tile, juce::AffineTransform const& transform, juce::Colour const colour)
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

    void setTiledImage(VZTexture::Ptr const& texture, juce::AffineTransform const& transform, float const opacity)
    {
        state().paint = getImagePaint(*texture, texture->getTiles().front(), transform, juce::Colours::white.withAlpha(opacity));
    }

    void drawTexture(VZTexture::Ptr const& texture, juce::AffineTransform const& transform, juce::Colour const colour, juce::Graphics::ResamplingQuality const quality)
    {
        states.push_back(state());
        addTransform(transform);
        for (auto const& tile : texture->getTiles()) {
            auto const area = tile.bounds.toFloat();
            state().paint = getImagePaint(*texture, tile, juce::AffineTransform::translation(area.getX(), area.getY()), texture->isAlphaOnly() ? colour : juce::Colours::white.withAlpha(colour.getFloatAlpha()));
            if (quality == juce::Graphics::lowResamplingQuality && !texture->isAlphaOnly())
                state().paint.type = VZPaintType::PixelImage;
            fillRect(area);
        }
        states.pop_back();
    }

    void fillPath(juce::Path const& path, juce::AffineTransform const& transform)
    {
        auto const triangles = paths.getFill(path, transform.followedBy(state().transform));
        auto const paint = getPaint(state().paint);
        auto style = getStyle(paint);
        style.evenOdd = !path.isUsingNonZeroWinding();
        backend->drawFill(style, triangles.subpaths, triangles.bounds, triangles.transform);
    }

    struct VisibleWidth {
        float width, alpha;
    };

    // Lines that are thinner than a pixel become transparent instead
    VisibleWidth getVisibleWidth(float const width) const
    {
        auto const fringe = paths.getFringeWidth();
        auto const scaledWidth = std::clamp(width * getAverageScale(state().transform), 0.0f, 1000.0f);
        auto const alpha = std::min(scaledWidth / fringe, 1.0f);
        return { std::max(scaledWidth, fringe), alpha };
    }

    // If a line isn't equally wide everywhere, only a fill can have its shape. But a fill can't be thinner than a pixel, so thin lines stay a stroke
    bool needsOutline(float const thickness) const
    {
        auto const& t = state().transform;
        return isStretched(t) && thickness * std::max(std::hypot(t.mat00, t.mat10), std::hypot(t.mat01, t.mat11)) >= 2.0f * paths.getFringeWidth();
    }

    void strokePath(juce::Path const& path, juce::PathStrokeType const& type, juce::AffineTransform const& transform)
    {
        if (needsOutline(type.getStrokeThickness())) {
            juce::Path outline;
            type.createStrokedPath(outline, path, transform, getAverageScale(state().transform) * pixelRatio);
            fillPath(outline, {});
            return;
        }

        auto paint = getPaint(state().paint);
        auto const isTransparent = VEZEL_ACCURATE_STROKES && !(paint.innerColour.isOpaque() && (paint.type == VZPaintType::Colour || (paint.type == VZPaintType::Gradient && paint.outerColour.isOpaque())));
        auto const [width, alpha] = getVisibleWidth(type.getStrokeThickness());
        applyAlpha(paint, alpha);
        auto const triangles = paths.getStroke(path, transform.followedBy(state().transform), type, width, isTransparent);
        if (!triangles.crossesItself) {
            backend->drawStroke(getStyle(paint), triangles.subpaths, width, triangles.lineLength, triangles.transform);
            return;
        }

        // Every part of the line that goes over a pixel draws it again, but only the strongest one should count. That needs a texture,
        // so that it doesn't include what is behind the line
        auto const [x1, y1, x2, y2] = triangles.bounds;
        auto const area = juce::Rectangle<float>::leftTopRightBottom(x1, y1, x2, y2).transformedBy(triangles.transform) * pixelRatio;
        save();
        state().alpha = 1.0f; // the paint has it already
        state().blendMode = juce::BlendMode::sourceOver; // that's only for images
        if (beginTexture(nullptr, nullptr, area.getSmallestIntegerContainer())) {
            auto style = getStyle(paint);
            style.blendMode = maximumBlendMode;
            backend->drawStroke(style, triangles.subpaths, width, triangles.lineLength, triangles.transform);
        }
        restore();
    }

    void drawLine(juce::Line<float> const line, float const thickness)
    {
        if (needsOutline(thickness)) {
            juce::Path outline;
            outline.addLineSegment(line, thickness);
            fillPath(outline, {});
            return;
        }

        auto paint = getPaint(state().paint);
        auto const [width, alpha] = getVisibleWidth(thickness);
        applyAlpha(paint, alpha);
        auto const triangles = paths.getLine(line, state().transform, width);
        backend->drawStroke(getStyle(paint), triangles.subpaths, width, triangles.lineLength, triangles.transform);
    }

    void drawDashedLine(juce::Line<float> const line, float const thickness, float const dashLength)
    {
        auto const length = line.getLength();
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
        auto const direction = (line.getEnd() - line.getStart()) * (visibleWidth / length);

        save();
        addTransform({ direction.y, direction.x, line.getStartX(), -direction.x, direction.y, line.getStartY() });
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

    void fillWithShader(size_t const shader, juce::Rectangle<float> const area, juce::Rectangle<float> const hole, VZShader::Parameters const& parameters)
    {
        auto const visible = withAlpha(parameters, state().alpha);
        drawRect(area, getPaintForRect(area, getPaintType(shader), 0.0f), hole, &visible);
    }

    void strokeWithShader(size_t const shader, std::shared_ptr<juce::Path const> const& path, float const thickness, VZShader::Parameters const& parameters)
    {
        auto const [width, alpha] = getVisibleWidth(thickness);
        auto const visible = withAlpha(parameters, state().alpha * alpha);
        VZPaint const paint { .type = getPaintType(shader), .transform = state().transform };
        auto style = getStyle(paint);
        style.parameters = &visible;
        auto const triangles = paths.getWideStroke(*path, state().transform, thickness, width);
        backend->drawStroke(style, triangles.subpaths, width, triangles.lineLength, triangles.transform);
    }

    // The shaders read these texture coordinates as the coverage of the edge, not as a position in an image
    static constexpr int16_t coverageU = 1 << 13, coverageV = 1 << 14;

    static bool isUpright(juce::AffineTransform const& transform)
    {
        return transform.mat01 == 0.0f && transform.mat10 == 0.0f;
    }

    static bool isMirrored(juce::AffineTransform const& transform)
    {
        return transform.getDeterminant() < 0.0f;
    }

    static void addQuad(VZVertex* vertices, juce::AffineTransform const& transform, bool const mirrored, VZBounds const& area, int16_t const u1 = coverageU, int16_t const v1 = coverageV, int16_t const u2 = coverageU, int16_t const v2 = coverageV)
    {
        auto const getVertex = [&transform](float x, float y, int16_t const u, int16_t const v) -> VZVertex {
            transform.transformPoint(x, y);
            return { x, y, u, v, 0, 0 };
        };

        vertices[0] = getVertex(area.x2, area.y1, u2, v1);
        vertices[1] = getVertex(area.x1, area.y1, u1, v1);
        vertices[2] = getVertex(area.x2, area.y2, u2, v2);
        vertices[3] = getVertex(area.x1, area.y2, u1, v2);

        // The GPU doesn't draw the back of triangles
        if (mirrored)
            std::swap(vertices[0], vertices[3]);
    }

    // At most four, with the same paint
    void drawRects(std::initializer_list<VZBounds> const areas, VZPaint const& paint, VZShader::Parameters const* parameters = nullptr)
    {
        std::array<VZVertex, 16> vertices;
        size_t numVertices = 0;
        for (auto const& area : areas) {
            addQuad(&vertices[numVertices], state().transform, isMirrored(state().transform), area);
            numVertices += 4;
        }

        auto const finalPaint = getPaint(paint);
        auto style = getStyle(finalPaint);
        style.parameters = parameters;
        backend->drawQuads(style, { vertices.data(), numVertices });
    }

    // Leaves out the hole if there is one, so the GPU doesn't need to shade it
    void drawRect(juce::Rectangle<float> const& area, VZPaint const& paint, juce::Rectangle<float> const& hole = {}, VZShader::Parameters const* parameters = nullptr)
    {
        auto const x1 = area.getX(), y1 = area.getY(), x2 = area.getRight(), y2 = area.getBottom();
        auto const left = hole.getX(), top = hole.getY(), right = hole.getRight(), bottom = hole.getBottom();
        if (hole.isEmpty())
            drawRects({ { x1, y1, x2, y2 } }, paint, parameters);
        else
            drawRects({ { x1, y1, x2, top }, { x1, top, left, bottom }, { right, top, x2, bottom }, { x1, bottom, x2, y2 } }, paint, parameters);
    }

    // Fills the visible part of a rectangle if it hides everything behind it, returns false if it doesn't
    bool fillOpaque(juce::Rectangle<float> const& area, VZPaint const& paint)
    {
        auto const& scissor = state().scissor;
        auto const& t = state().transform;
        auto const colour = paint.type == VZPaintType::DotGrid ? paint.backgroundColour : paint.innerColour;
        if (!colour.isOpaque() || state().alpha < 1.0f)
            return false;

        // Then the edges need antialiasing
        if (scissor.radius > 0.0f || !isUpright(t) || !isUpright(scissor.transform))
            return false;

        auto const clip = juce::Rectangle<float>().expanded(scissor.extent[0], scissor.extent[1]).transformedBy(scissor.transform);
        auto const visible = area.transformedBy(t).getIntersection(clip);
        if (!isOnWholePixels(visible, {}))
            return false;

        std::array<VZVertex, 4> vertices;
        addQuad(vertices.data(), {}, false, { visible.getX(), visible.getY(), visible.getRight(), visible.getBottom() });
        auto const finalPaint = getPaint(paint);
        auto style = getStyle(finalPaint);
        style.opaque = true;
        backend->drawQuads(style, vertices);
        return true;
    }

    bool isOnWholePixels(juce::Rectangle<float> const& area, juce::AffineTransform const& t) const
    {
        auto const isWhole = [](float const position) { return std::abs(position - std::round(position)) < 0.01f; };
        auto const pixels = area.transformedBy(t) * pixelRatio;
        return isUpright(t) && isWhole(pixels.getX()) && isWhole(pixels.getRight()) && isWhole(pixels.getY()) && isWhole(pixels.getBottom());
    }

    // The shaders draw an outline with a width of 1, so this scales the paint to get another border
    static VZPaint getPaintForRect(juce::Rectangle<float> const& area, VZPaintType const type, float const radius, float const border = 1.0f)
    {
        VZPaint paint;
        paint.type = type;
        paint.transform = juce::AffineTransform::scale(border).translated(area.getCentre());
        paint.extent[0] = area.getWidth() * 0.5f / border;
        paint.extent[1] = area.getHeight() * 0.5f / border;
        paint.radius = std::min(radius, std::min(area.getWidth(), area.getHeight()) * 0.5f) / border;
        return paint;
    }

    void fillRect(juce::Rectangle<float> const area)
    {
        if (state().paint.type == VZPaintType::Colour && fillOpaque(area, state().paint))
            return;

        // Only needs antialiasing if it's in between pixels
        if (isOnWholePixels(area, state().transform)) {
            drawRect(area, state().paint);
            return;
        }

        // The shader measures in pixels here, and needs half a pixel of extra space for the antialiasing
        if (state().paint.type == VZPaintType::Colour) {
            auto const& t = state().transform;
            auto const scaleX = std::hypot(t.mat00, t.mat10) * pixelRatio, scaleY = std::hypot(t.mat01, t.mat11) * pixelRatio;
            auto paint = getPaintForRect(area, VZPaintType::Rect, 0.0f);
            paint.transform = juce::AffineTransform::scale(1.0f / scaleX, 1.0f / scaleY).followedBy(paint.transform);
            paint.extent[0] *= scaleX;
            paint.extent[1] *= scaleY;
            paint.innerColour = state().paint.innerColour;
            drawRect(area.expanded(0.5f / scaleX, 0.5f / scaleY), paint);
            return;
        }

        juce::Path path;
        path.addRectangle(area);
        fillPath(path, {});
    }

    void drawShape(juce::Rectangle<float> const& area, float const radius, juce::Colour const fill, juce::Colour const outline, float const border = 1.0f)
    {
        auto paint = getPaintForRect(area, VZPaintType::RoundedRect, radius, border);
        paint.innerColour = fill;
        paint.outlineColour = outline;

        // The middle of a large shape is a plain rectangle, which is a lot cheaper to fill. It ends on whole pixels, so it exactly fits in the edge
        auto const& t = state().transform;
        auto const inside = area.reduced(std::max(radius, border));
        if (!fill.isTransparent() && inside.getWidth() * inside.getHeight() * std::abs(t.getDeterminant()) > VZBackend::singleFillArea) {
            auto const toPixels = t.scaled(pixelRatio);
            auto const middle = inside.transformedBy(toPixels).getLargestIntegerWithin().reduced(1).toFloat().transformedBy(toPixels.inverted());
            if (isOnWholePixels(middle, t)) {
                auto const colour = VZPaint::colour(fill);
                if (!fillOpaque(middle, colour))
                    drawRect(middle, colour);
                drawRect(area.expanded(1.5f), paint, middle);
                return;
            }
        }

        // The extra space is for the antialiasing. An outline without a fill has nothing to draw in the middle
        drawRect(area.expanded(1.5f), paint, fill.isTransparent() ? area.reduced(std::max(radius, border) + 1.5f) : juce::Rectangle<float>());
    }

    void drawRoundedRect(juce::Rectangle<float> const area, float const radius, juce::Colour const fill, juce::Colour const outline)
    {
        drawShape(area, radius, fill, outline);
    }

    void strokeRect(juce::Rectangle<float> area, float const thickness)
    {
        for (auto const& edge : { area.removeFromTop(thickness), area.removeFromBottom(thickness), area.removeFromLeft(thickness), area.removeFromRight(thickness) })
            if (!edge.isEmpty())
                fillRect(edge);
    }

    static juce::Path getRoundedRectangle(juce::Rectangle<float> const& area, float const radius)
    {
        juce::Path path;
        path.addRoundedRectangle(area, juce::jmin(radius, area.getWidth() * 0.5f, area.getHeight() * 0.5f));
        return path;
    }

    static juce::Path getEllipse(juce::Rectangle<float> const& area)
    {
        juce::Path path;
        path.addEllipse(area);
        return path;
    }

    void fillRoundedRect(juce::Rectangle<float> const area, float const radius)
    {
        if (state().paint.type == VZPaintType::Colour)
            drawShape(area, radius, state().paint.innerColour, state().paint.innerColour);
        else
            fillPath(getRoundedRectangle(area, radius), {});
    }

    void fillEllipse(juce::Rectangle<float> const area)
    {
        if (juce::approximatelyEqual(area.getWidth(), area.getHeight()))
            fillRoundedRect(area, area.getWidth() * 0.5f);
        else
            fillPath(getEllipse(area), {});
    }

    void strokeEllipse(juce::Rectangle<float> const area, float const thickness)
    {
        if (juce::approximatelyEqual(area.getWidth(), area.getHeight()))
            strokeRoundedRect(area, area.getWidth() * 0.5f, thickness);
        else
            strokePath(getEllipse(area), juce::PathStrokeType(thickness), {});
    }

    void strokeRoundedRect(juce::Rectangle<float> const area, float const radius, float const thickness)
    {
        if (thickness <= 0.0f)
            return;

        if (state().paint.type != VZPaintType::Colour) {
            strokePath(getRoundedRectangle(area, radius), juce::PathStrokeType(thickness), {});
            return;
        }

        // The shader makes shapes 0.04 bigger, which gets scaled as well
        auto const grow = thickness * (0.5f - 0.04f);
        drawShape(area.expanded(grow), radius > 0.0f ? radius + grow : 0.0f, {}, state().paint.innerColour, thickness);
    }

    void drawShadow(juce::Rectangle<float> const area, float const radius, float const blur, juce::Colour const colour)
    {
        auto paint = getPaintForRect(area, VZPaintType::Gradient, radius);
        paint.feather = std::max(1.0f, blur);
        paint.innerColour = colour;
        drawRect(area.expanded(blur), paint);
    }

    void drawDotGrid(juce::Rectangle<float> const area, float const spacing, float const majorInterval, float const radius, juce::Colour const background, juce::Colour const dots, juce::Colour const majorDots)
    {
        VZPaint paint;
        paint.type = VZPaintType::DotGrid;
        paint.dotSpacing = spacing;
        paint.radius = radius;
        paint.majorInterval = majorInterval;
        paint.innerColour = dots;
        paint.backgroundColour = background;
        paint.majorDotColour = majorDots;
        if (!fillOpaque(area, paint))
            drawRect(area, paint);
    }

    // The glyphs only need to be looked up the first time
    template<typename Text>
    static std::span<VZGraphics::Glyph const> getGlyphs(Text const& text, VZGlyphAtlas& atlas)
    {
        if (!text.glyphs)
            text.glyphs = text.layout([&atlas](juce::Typeface const& typeface, uint32_t const fontId, int const glyph) { return atlas.getIndex(typeface, fontId, glyph); });
        return *text.glyphs;
    }

    void drawString(VZGraphics::Text const& text)
    {
        drawGlyphs(getGlyphs(text, glyphAtlas), {});
    }

    void drawGlyphRun(VZGraphics::GlyphRun const& run, juce::AffineTransform const& transform)
    {
        drawGlyphs(getGlyphs(run, glyphAtlas), transform);
    }

    void drawGlyphs(std::span<VZGraphics::Glyph const> const glyphs, juce::AffineTransform const& transform)
    {
        if (glyphs.empty())
            return;

        auto const t = transform.followedBy(state().transform);

        // Large text uses outlines. Draw all glyphs in the same way, they are the same size anyway
        auto const pixelsPerEm = getAverageScale(juce::AffineTransform::scale(glyphs[0].scaleX, glyphs[0].scaleY).followedBy(t)) * pixelRatio;
        auto const useOutlines = std::ranges::any_of(glyphs, [&](VZGraphics::Glyph const& glyph) { return glyphAtlas[glyph.index].needsOutline(pixelsPerEm); });

        auto paint = getPaint(state().paint);

        auto const drawImage = [&](VZGraphics::Glyph const& glyph) {
            auto const& info = glyphAtlas[glyph.index];
            juce::Rectangle<float> const area(glyph.x + info.x * glyph.scaleX, glyph.y + info.y * glyph.scaleY, info.width * glyph.scaleX, info.height * glyph.scaleY);
            VZPaint imagePaint { .type = VZPaintType::Image, .transform = juce::AffineTransform::translation(area.getPosition()), .innerColour = juce::Colours::white.withAlpha(state().paint.innerColour.getFloatAlpha()), .image = info.image };
            imagePaint.imageSize[0] = area.getWidth();
            imagePaint.imageSize[1] = area.getHeight();
            states.push_back(state());
            addTransform(transform);
            drawRect(area, imagePaint);
            states.pop_back();
        };

        // The atlas only works with paints that don't have an image
        if (useOutlines || (paint.type != VZPaintType::Colour && paint.type != VZPaintType::Gradient)) {
            for (auto const& glyph : glyphs) {
                if (glyphAtlas[glyph.index].hasColours)
                    drawImage(glyph);

                auto const& [index, x, y, scaleX, scaleY] = glyph;
                auto const& outline = glyphAtlas[index].outline;
                if (outline.isEmpty())
                    continue;

                auto const triangles = paths.getFill(outline, juce::AffineTransform::scale(scaleX, scaleY).translated(x, y).followedBy(t));
                backend->drawFill(getStyle(paint), triangles.subpaths, triangles.bounds, triangles.transform);
            }
            return;
        }

        paint.type = paint.type == VZPaintType::Gradient ? VZPaintType::GradientText : VZPaintType::Text;

        if (glyphVertices.size() < glyphs.size() * 4)
            glyphVertices.resize(glyphs.size() * 4);

        size_t numVertices = 0;
        auto const drawVertices = [&] {
            if (numVertices > 0)
                backend->drawQuads(getStyle(paint), { glyphVertices.data(), numVertices });
            numVertices = 0;
        };

        auto const mirrored = isMirrored(t);
        for (auto const& glyph : glyphs) {
            auto const& [index, x, y, scaleX, scaleY] = glyph;
            auto const& info = glyphAtlas[index];
            if (info.image == 0)
                continue;

            if (info.hasColours) {
                drawVertices();
                drawImage(glyph);
                continue;
            }

            // This glyph is on another page of the atlas
            if (info.image != paint.image)
                drawVertices();
            paint.image = info.image;

            auto const x1 = x + info.x * scaleX, y1 = y + info.y * scaleY;
            auto const x2 = x1 + info.width * scaleX, y2 = y1 + info.height * scaleY;
            addQuad(&glyphVertices[numVertices], t, mirrored, { x1, y1, x2, y2 }, info.u1, info.v1, info.u2, info.v2);
            numVertices += 4;
        }
        drawVertices();
    }

    std::unique_ptr<VZBackend> const backend;

    std::mutex taskLock;
    std::vector<std::function<void(VZBackend&)>> tasks;

    std::vector<State> states = { State() };
    std::vector<Layer> layers;
    std::vector<juce::Rectangle<int>> damage;
    float pixelRatio = 1.0f;

    VZPathCache paths;
    VZGlyphAtlas glyphAtlas;
    VZColourRamps colourRamps;
    std::vector<VZVertex> glyphVertices;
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

void VZRenderer::beginFrame(float const width, float const height, float const pixelRatio, bool const clear, std::vector<juce::Rectangle<int>> areas)
{
    impl->states.assign(1, {});
    impl->damage = std::move(areas);
    impl->pixelRatio = pixelRatio;
    impl->paths.beginFrame(pixelRatio);
    impl->backend->beginFrame(width, height, clear);
}

void VZRenderer::endFrame()
{
    while (!impl->layers.empty())
        impl->endTexture();
    impl->backend->endFrame(impl->damage);
}

bool VZRenderer::isBlurry() const
{
    return impl->paths.isBlurry();
}

void VZRenderer::draw(VZGraphics const& graphics)
{
    graphics.replay(*impl);
}

// Copies the pixels without any space between the rows, except that rows of alpha images are padded to 4 bytes
static std::vector<juce::uint8> getPackedPixels(juce::Image const& image, juce::Rectangle<int> const area)
{
    juce::Image::BitmapData const source(image, area, juce::Image::BitmapData::readOnly);
    auto const bytesPerRow = VZBackend::getBytesPerRow(image.getFormat(), area.getWidth());

    std::vector<juce::uint8> pixels(static_cast<size_t>(bytesPerRow) * area.getHeight());
    for (int y = 0; y < area.getHeight(); y++)
        std::memcpy(pixels.data() + static_cast<size_t>(y) * bytesPerRow, source.getLinePointer(y), static_cast<size_t>(area.getWidth()) * source.pixelStride);
    return pixels;
}

static juce::Image withSupportedFormat(juce::Image const& image)
{
    return image.isRGB() ? image.convertedToFormat(juce::Image::ARGB) : image;
}

VZTexture::VZTexture(std::shared_ptr<VZRenderer> const& targetRenderer, juce::Image const& source, int const flags)
    : renderer(targetRenderer)
    , bounds(source.getBounds())
    , alphaOnly(source.isSingleChannel())
{
    if (!targetRenderer) {
        image = source;
        return;
    }

    auto const maxTextureSize = targetRenderer->getBackend().getMaxImageSize();
    auto const pixelImage = withSupportedFormat(source);
    for (int y = 0; y < bounds.getHeight(); y += maxTextureSize) {
        for (int x = 0; x < bounds.getWidth(); x += maxTextureSize) {
            auto const area = juce::Rectangle<int>(x, y, maxTextureSize, maxTextureSize).getIntersection(bounds);
            auto const id = targetRenderer->getBackend().reserveImage();
            targetRenderer->addTask([=, format = pixelImage.getFormat(), pixels = getPackedPixels(pixelImage, area)](VZBackend& backend) {
                backend.createImage(id, format, area.getWidth(), area.getHeight(), flags, pixels.data());
            });
            tiles.push_back({ id, area });
        }
    }
}

VZTexture::~VZTexture()
{
    if (auto const target = renderer.lock())
        for (auto const& tile : tiles)
            target->addTask([id = tile.image](VZBackend& backend) { backend.deleteImage(id); });
}

void VZTexture::update(juce::Image const& source)
{
    jassert(source.getBounds() == bounds && source.isSingleChannel() == alphaOnly);

    if (auto const target = renderer.lock()) {
        auto const pixelImage = withSupportedFormat(source);
        for (auto const& [id, area] : tiles) {
            auto const width = area.getWidth(), height = area.getHeight(), bytesPerRow = VZBackend::getBytesPerRow(pixelImage.getFormat(), width);
            target->addTask([=, pixels = getPackedPixels(pixelImage, area)](VZBackend& backend) { backend.updateImage(id, 0, 0, width, height, bytesPerRow, pixels.data()); });
        }
    } else {
        image = source;
    }
}
