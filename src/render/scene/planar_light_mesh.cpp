#include "render/scene/planar_light_mesh.h"

#include "render/scene/render_scene.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace hbg::render {
namespace {

constexpr float kGeometryEpsilon = 1.0e-6f;

Vec2 add(const Vec2& lhs, const Vec2& rhs) {
    return Vec2(lhs.x + rhs.x, lhs.y + rhs.y);
}

Vec2 subtract(const Vec2& lhs, const Vec2& rhs) {
    return Vec2(lhs.x - rhs.x, lhs.y - rhs.y);
}

Vec2 multiply(const Vec2& value, float scalar) {
    return Vec2(value.x * scalar, value.y * scalar);
}

float dot2(const Vec2& lhs, const Vec2& rhs) {
    return lhs.x * rhs.x + lhs.y * rhs.y;
}

float cross2(const Vec2& lhs, const Vec2& rhs) {
    return lhs.x * rhs.y - lhs.y * rhs.x;
}

float length2(const Vec2& value) {
    return std::sqrt(dot2(value, value));
}

Vec2 normalize2(const Vec2& value) {
    const float magnitude = length2(value);
    if (magnitude <= kGeometryEpsilon) {
        return Vec2(0.0f, 0.0f);
    }
    return multiply(value, 1.0f / magnitude);
}

PlanarLightVertex makeVertex(const Vec2& position, float alpha, const Vec2& uv = Vec2(0.0f, 0.0f)) {
    PlanarLightVertex vertex;
    vertex.position = Vec3(position.x, position.y, 0.0f);
    vertex.color = Vec4(0.0f, 0.0f, 0.0f, alpha);
    vertex.uv = uv;
    return vertex;
}

void expandBounds(Bounds& bounds, const PlanarLightVertex& vertex) {
    bounds.expand(vertex.position);
}

bool pointInTriangle(const Vec2& point, const Vec2& a, const Vec2& b, const Vec2& c) {
    const float ab = cross2(subtract(b, a), subtract(point, a));
    const float bc = cross2(subtract(c, b), subtract(point, b));
    const float ca = cross2(subtract(a, c), subtract(point, c));
    const bool hasNegative = ab < -kGeometryEpsilon || bc < -kGeometryEpsilon || ca < -kGeometryEpsilon;
    const bool hasPositive = ab > kGeometryEpsilon || bc > kGeometryEpsilon || ca > kGeometryEpsilon;
    return !(hasNegative && hasPositive);
}

std::vector<Vec2> cleanShapePath(const std::vector<Vec2>& shapePath) {
    std::vector<Vec2> path;
    path.reserve(std::min(shapePath.size(), kMaxPlanarShapePoints));
    for (const Vec2& point : shapePath) {
        if (!std::isfinite(point.x) || !std::isfinite(point.y)) {
            continue;
        }
        if (!path.empty() && length2(subtract(point, path.back())) <= kGeometryEpsilon) {
            continue;
        }
        path.push_back(point);
        if (path.size() == kMaxPlanarShapePoints) {
            break;
        }
    }
    if (path.size() > 1 && length2(subtract(path.front(), path.back())) <= kGeometryEpsilon) {
        path.pop_back();
    }

    float area = 0.0f;
    for (std::size_t index = 0; index < path.size(); ++index) {
        const Vec2& current = path[index];
        const Vec2& next = path[(index + 1) % path.size()];
        area += cross2(current, next);
    }
    if (std::abs(area) <= kGeometryEpsilon) {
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
            if (cross2(subtract(b, a), subtract(c, b)) <= kGeometryEpsilon) {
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

Vec2 outwardOffset(const Vec2& previous, const Vec2& current, const Vec2& next, float distance) {
    const Vec2 previousDirection = normalize2(subtract(current, previous));
    const Vec2 nextDirection = normalize2(subtract(next, current));
    Vec2 previousNormal(previousDirection.y, -previousDirection.x);
    Vec2 nextNormal(nextDirection.y, -nextDirection.x);
    if (length2(previousNormal) <= kGeometryEpsilon) {
        previousNormal = nextNormal;
    }
    if (length2(nextNormal) <= kGeometryEpsilon) {
        nextNormal = previousNormal;
    }
    Vec2 miter = normalize2(add(previousNormal, nextNormal));
    if (length2(miter) <= kGeometryEpsilon) {
        miter = previousNormal;
    }
    const float denominator = dot2(miter, previousNormal);
    const float scale = distance / std::max(denominator, 0.25f);
    return multiply(miter, scale);
}

} // namespace

PlanarLightMesh buildPlanarPointLightMesh(const PlanarLight& light) {
    PlanarLightMesh mesh;
    const float radius = light.pointOuterRadius;
    if (!std::isfinite(radius) || radius <= kGeometryEpsilon) {
        return mesh;
    }

    mesh.vertices = {
        makeVertex(Vec2(-radius, -radius), 1.0f, Vec2(0.0f, 0.0f)),
        makeVertex(Vec2(radius, -radius), 1.0f, Vec2(1.0f, 0.0f)),
        makeVertex(Vec2(radius, radius), 1.0f, Vec2(1.0f, 1.0f)),
        makeVertex(Vec2(-radius, radius), 1.0f, Vec2(0.0f, 1.0f)),
    };
    mesh.indices = {0, 1, 2, 0, 2, 3};
    for (const PlanarLightVertex& vertex : mesh.vertices) {
        expandBounds(mesh.bounds, vertex);
    }
    return mesh;
}

PlanarLightMesh buildPlanarSpriteLightMesh(const Vec2& size, const Vec2& pivot, const Vec4& uvRect) {
    PlanarLightMesh mesh;
    if (!std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= kGeometryEpsilon ||
        size.y <= kGeometryEpsilon) {
        return mesh;
    }

    const float x0 = -pivot.x * size.x;
    const float x1 = (1.0f - pivot.x) * size.x;
    const float y0 = -pivot.y * size.y;
    const float y1 = (1.0f - pivot.y) * size.y;
    mesh.vertices = {
        makeVertex(Vec2(x0, y0), 1.0f, Vec2(uvRect.x, uvRect.w)),
        makeVertex(Vec2(x1, y0), 1.0f, Vec2(uvRect.z, uvRect.w)),
        makeVertex(Vec2(x1, y1), 1.0f, Vec2(uvRect.z, uvRect.y)),
        makeVertex(Vec2(x0, y1), 1.0f, Vec2(uvRect.x, uvRect.y)),
    };
    mesh.indices = {0, 1, 2, 0, 2, 3};
    for (const PlanarLightVertex& vertex : mesh.vertices) {
        expandBounds(mesh.bounds, vertex);
    }
    return mesh;
}

PlanarLightMesh buildPlanarFreeformLightMesh(const std::vector<Vec2>& shapePath, float falloffDistance) {
    PlanarLightMesh mesh;
    const std::vector<Vec2> path = cleanShapePath(shapePath);
    if (path.size() < 3) {
        return mesh;
    }

    for (const Vec2& point : path) {
        mesh.vertices.push_back(makeVertex(point, 1.0f));
    }
    if (!triangulate(path, mesh.indices)) {
        mesh.vertices.clear();
        mesh.indices.clear();
        return mesh;
    }

    const float distance = std::isfinite(falloffDistance) ? std::max(falloffDistance, 0.0f) : 0.0f;
    if (distance > kGeometryEpsilon) {
        const std::size_t innerCount = mesh.vertices.size();
        for (std::size_t index = 0; index < path.size(); ++index) {
            const Vec2& previous = path[(index + path.size() - 1) % path.size()];
            const Vec2& current = path[index];
            const Vec2& next = path[(index + 1) % path.size()];
            const Vec2 outer = add(current, outwardOffset(previous, current, next, distance));
            mesh.vertices.push_back(makeVertex(outer, 0.0f));
        }

        for (std::size_t index = 0; index < path.size(); ++index) {
            const std::uint32_t innerCurrent = static_cast<std::uint32_t>(index);
            const std::uint32_t innerNext = static_cast<std::uint32_t>((index + 1) % path.size());
            const std::uint32_t outerCurrent = static_cast<std::uint32_t>(innerCount + index);
            const std::uint32_t outerNext = static_cast<std::uint32_t>(innerCount + (index + 1) % path.size());
            mesh.indices.push_back(innerCurrent);
            mesh.indices.push_back(outerCurrent);
            mesh.indices.push_back(outerNext);
            mesh.indices.push_back(innerCurrent);
            mesh.indices.push_back(outerNext);
            mesh.indices.push_back(innerNext);
        }
    }

    for (const PlanarLightVertex& vertex : mesh.vertices) {
        expandBounds(mesh.bounds, vertex);
    }
    return mesh;
}

PlanarLightMesh buildPlanarLightMesh(const PlanarLight& light, const std::vector<Vec2>& shapePath,
                                     const Vec2& spriteSize, const Vec2& spritePivot) {
    switch (light.shape) {
    case PlanarLightShape::Point:
        return buildPlanarPointLightMesh(light);
    case PlanarLightShape::Freeform:
        return buildPlanarFreeformLightMesh(shapePath, light.falloffDistance);
    case PlanarLightShape::Sprite:
        return buildPlanarSpriteLightMesh(spriteSize, spritePivot, light.cookieUvRect);
    case PlanarLightShape::Global:
        return {};
    }
    return {};
}

void appendPlanarLightMesh(RenderScene& scene, PlanarLight& light, const PlanarLightMesh& mesh) {
    if (mesh.empty()) {
        light.vertexOffset = 0;
        light.vertexCount = 0;
        light.indexOffset = 0;
        light.indexCount = 0;
        return;
    }

    light.vertexOffset = static_cast<std::uint32_t>(scene.planarLightVertices.size());
    light.vertexCount = static_cast<std::uint32_t>(mesh.vertices.size());
    light.indexOffset = static_cast<std::uint32_t>(scene.planarLightIndices.size());
    light.indexCount = static_cast<std::uint32_t>(mesh.indices.size());
    scene.planarLightVertices.insert(scene.planarLightVertices.end(), mesh.vertices.begin(), mesh.vertices.end());
    for (const std::uint32_t index : mesh.indices) {
        scene.planarLightIndices.push_back(light.vertexOffset + index);
    }
}

} // namespace hbg::render