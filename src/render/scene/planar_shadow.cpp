#include "render/scene/planar_shadow.h"

#include "render/scene/planar_light.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace hbg::render {
namespace {

constexpr float kShadowEpsilon = 1.0e-6f;

Vec2 shadowAdd(const Vec2& lhs, const Vec2& rhs) {
    return Vec2(lhs.x + rhs.x, lhs.y + rhs.y);
}

Vec2 shadowSubtract(const Vec2& lhs, const Vec2& rhs) {
    return Vec2(lhs.x - rhs.x, lhs.y - rhs.y);
}

Vec2 shadowScale(const Vec2& value, float scalar) {
    return Vec2(value.x * scalar, value.y * scalar);
}

float shadowDot(const Vec2& lhs, const Vec2& rhs) {
    return lhs.x * rhs.x + lhs.y * rhs.y;
}

float shadowCross(const Vec2& lhs, const Vec2& rhs) {
    return lhs.x * rhs.y - lhs.y * rhs.x;
}

float shadowLength(const Vec2& value) {
    return std::sqrt(shadowDot(value, value));
}

Vec2 shadowNormalize(const Vec2& value) {
    const float magnitude = shadowLength(value);
    if (magnitude <= kShadowEpsilon) {
        return Vec2(0.0f, 0.0f);
    }
    return shadowScale(value, 1.0f / magnitude);
}

bool pointInTriangle(const Vec2& point, const Vec2& a, const Vec2& b, const Vec2& c) {
    const float ab = shadowCross(shadowSubtract(b, a), shadowSubtract(point, a));
    const float bc = shadowCross(shadowSubtract(c, b), shadowSubtract(point, b));
    const float ca = shadowCross(shadowSubtract(a, c), shadowSubtract(point, c));
    const bool hasNegative = ab < -kShadowEpsilon || bc < -kShadowEpsilon || ca < -kShadowEpsilon;
    const bool hasPositive = ab > kShadowEpsilon || bc > kShadowEpsilon || ca > kShadowEpsilon;
    return !(hasNegative && hasPositive);
}

std::vector<Vec2> cleanOutline(const std::vector<Vec2>& outline) {
    std::vector<Vec2> path;
    path.reserve(std::min(outline.size(), kMaxPlanarShapePoints));
    for (const Vec2& point : outline) {
        if (!std::isfinite(point.x) || !std::isfinite(point.y)) {
            continue;
        }
        if (!path.empty() && shadowLength(shadowSubtract(point, path.back())) <= kShadowEpsilon) {
            continue;
        }
        path.push_back(point);
        if (path.size() == kMaxPlanarShapePoints) {
            break;
        }
    }
    if (path.size() > 1 && shadowLength(shadowSubtract(path.front(), path.back())) <= kShadowEpsilon) {
        path.pop_back();
    }

    float area = 0.0f;
    for (std::size_t index = 0; index < path.size(); ++index) {
        area += shadowCross(path[index], path[(index + 1) % path.size()]);
    }
    if (std::abs(area) <= kShadowEpsilon) {
        return {};
    }
    if (area < 0.0f) {
        std::reverse(path.begin(), path.end());
    }
    return path;
}

bool triangulate(const std::vector<Vec2>& path, std::vector<std::uint32_t>& indices) {
    std::vector<std::uint32_t> polygon(path.size());
    for (std::size_t index = 0; index < path.size(); ++index) {
        polygon[index] = static_cast<std::uint32_t>(index);
    }

    while (polygon.size() > 3) {
        bool clipped = false;
        for (std::size_t index = 0; index < polygon.size(); ++index) {
            const std::uint32_t previous = polygon[(index + polygon.size() - 1) % polygon.size()];
            const std::uint32_t current = polygon[index];
            const std::uint32_t next = polygon[(index + 1) % polygon.size()];
            const Vec2& a = path[previous];
            const Vec2& b = path[current];
            const Vec2& c = path[next];
            if (shadowCross(shadowSubtract(b, a), shadowSubtract(c, b)) <= kShadowEpsilon) {
                continue;
            }

            bool containsVertex = false;
            for (const std::uint32_t candidate : polygon) {
                if (candidate == previous || candidate == current || candidate == next) {
                    continue;
                }
                if (pointInTriangle(path[candidate], a, b, c)) {
                    containsVertex = true;
                    break;
                }
            }
            if (containsVertex) {
                continue;
            }

            indices.push_back(previous);
            indices.push_back(current);
            indices.push_back(next);
            polygon.erase(polygon.begin() + static_cast<std::ptrdiff_t>(index));
            clipped = true;
            break;
        }
        if (!clipped) {
            return false;
        }
    }

    if (polygon.size() == 3) {
        indices.push_back(polygon[0]);
        indices.push_back(polygon[1]);
        indices.push_back(polygon[2]);
    }
    return !indices.empty();
}

} // namespace

PlanarShadowMesh buildPlanarShadowMesh(const std::vector<Vec2>& outline, const Vec2& lightPosition,
                                       float shadowRadius) {
    PlanarShadowMesh mesh;
    const std::vector<Vec2> path = cleanOutline(outline);
    if (path.size() < 3) {
        return mesh;
    }

    for (const Vec2& point : path) {
        mesh.fillVertices.push_back(Vec3(point.x, point.y, 0.0f));
    }
    if (!triangulate(path, mesh.fillIndices)) {
        mesh.fillVertices.clear();
        mesh.fillIndices.clear();
    }

    if (!std::isfinite(shadowRadius) || shadowRadius <= kShadowEpsilon) {
        return mesh;
    }

    for (std::size_t index = 0; index < path.size(); ++index) {
        const Vec2& current = path[index];
        const Vec2& next = path[(index + 1) % path.size()];
        const Vec2 edge = shadowSubtract(next, current);
        const Vec2 outward(edge.y, -edge.x);
        const Vec2 midpoint = shadowScale(shadowAdd(current, next), 0.5f);
        if (shadowDot(outward, shadowSubtract(midpoint, lightPosition)) <= kShadowEpsilon) {
            continue;
        }

        const Vec2 currentDirection = shadowNormalize(shadowSubtract(current, lightPosition));
        const Vec2 nextDirection = shadowNormalize(shadowSubtract(next, lightPosition));
        if (shadowLength(currentDirection) <= kShadowEpsilon || shadowLength(nextDirection) <= kShadowEpsilon) {
            continue;
        }

        const float farDistance =
            std::max(shadowRadius, std::max(shadowLength(shadowSubtract(current, lightPosition)),
                                            shadowLength(shadowSubtract(next, lightPosition))));
        const Vec2 farCurrent = shadowAdd(lightPosition, shadowScale(currentDirection, farDistance));
        const Vec2 farNext = shadowAdd(lightPosition, shadowScale(nextDirection, farDistance));
        const std::uint32_t base = static_cast<std::uint32_t>(mesh.volumeVertices.size());
        mesh.volumeVertices.push_back(Vec3(current.x, current.y, 0.0f));
        mesh.volumeVertices.push_back(Vec3(next.x, next.y, 0.0f));
        mesh.volumeVertices.push_back(Vec3(farNext.x, farNext.y, 0.0f));
        mesh.volumeVertices.push_back(Vec3(farCurrent.x, farCurrent.y, 0.0f));
        mesh.volumeIndices.push_back(base);
        mesh.volumeIndices.push_back(base + 1u);
        mesh.volumeIndices.push_back(base + 2u);
        mesh.volumeIndices.push_back(base);
        mesh.volumeIndices.push_back(base + 2u);
        mesh.volumeIndices.push_back(base + 3u);
    }
    return mesh;
}

} // namespace hbg::render