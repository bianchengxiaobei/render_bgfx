#pragma once

#include "render/scene/sprite.h"

#include <cstdint>
#include <vector>

namespace hbg::render {

struct RenderScene;

struct PlanarLightRun {
    std::uint32_t spriteBegin = 0;
    std::uint32_t spriteEnd = 0;
    std::vector<std::uint32_t> lightIndices;
    std::vector<std::uint32_t> shadowIndices;
    std::uint32_t activeStyleMask = 0;
    bool needsNormals = false;
    bool hasVolume = false;
    bool hasVolumetricShadows = false;
};

struct PlanarLightRunStats {
    std::uint32_t runCount = 0;
    std::uint32_t litSpriteCount = 0;
    std::uint32_t unlitSpriteCount = 0;
    std::uint32_t lightCount = 0;
    std::uint32_t shadowCasterCount = 0;
    bool runLimitExceeded = false;
};

struct PlanarLightRuns {
    std::vector<PlanarLightRun> runs;
    PlanarLightRunStats stats;
};

PlanarLightRuns buildPlanarLightRuns(const RenderScene& scene,
                                     const std::vector<const Sprite*>& sortedSprites);

} // namespace hbg::render