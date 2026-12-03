#pragma once

#include "core/math.h"

#include <cstdint>
#include <vector>

namespace hbg::render {

struct PlanarShadowMesh {
    std::vector<Vec3> fillVertices;
    std::vector<std::uint32_t> fillIndices;
    std::vector<Vec3> volumeVertices;
    std::vector<std::uint32_t> volumeIndices;

    bool empty() const { return fillIndices.empty() && volumeIndices.empty(); }
};

PlanarShadowMesh buildPlanarShadowMesh(const std::vector<Vec2>& outline, const Vec2& lightPosition,
                                       float shadowRadius);

} // namespace hbg::render