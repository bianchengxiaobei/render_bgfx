#pragma once

#include "core/bounds.h"
#include "render/scene/planar_light.h"

#include <cstdint>
#include <vector>

namespace hbg::render {

struct RenderScene;

struct PlanarLightMesh {
    std::vector<PlanarLightVertex> vertices;
    std::vector<std::uint32_t> indices;
    Bounds bounds;

    bool empty() const { return vertices.empty() || indices.empty(); }
};

// Local-space geometry. The light's world matrix is applied by the style light pass.
PlanarLightMesh buildPlanarPointLightMesh(const PlanarLight& light);
PlanarLightMesh buildPlanarSpriteLightMesh(const Vec2& size, const Vec2& pivot, const Vec4& uvRect);
PlanarLightMesh buildPlanarFreeformLightMesh(const std::vector<Vec2>& shapePath, float falloffDistance);

PlanarLightMesh buildPlanarLightMesh(const PlanarLight& light, const std::vector<Vec2>& shapePath,
                                     const Vec2& spriteSize, const Vec2& spritePivot);

// Appends to RenderScene::planarLightVertices/Indices and records the light's offsets.
void appendPlanarLightMesh(RenderScene& scene, PlanarLight& light, const PlanarLightMesh& mesh);

} // namespace hbg::render