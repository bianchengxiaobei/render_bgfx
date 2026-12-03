#pragma once

#include "core/math.h"
#include "render/scene/planar_light_run.h"

#include <cstdint>
#include <vector>

namespace hbg::render {

struct RenderScene;

struct PlanarLightStylePass {
    std::uint32_t styleIndex = 0;
    Vec4 clearColor{0.0f, 0.0f, 0.0f, 1.0f};
    std::vector<std::uint32_t> lightIndices;
};

std::vector<PlanarLightStylePass> buildPlanarLightStylePasses(const RenderScene& scene,
                                                              const PlanarLightRun& run);

} // namespace hbg::render