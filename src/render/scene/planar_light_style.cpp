#include "render/scene/planar_light_style.h"

#include "render/scene/render_scene.h"

#include <utility>

namespace hbg::render {

std::vector<PlanarLightStylePass> buildPlanarLightStylePasses(const RenderScene& scene,
                                                              const PlanarLightRun& run) {
    std::vector<PlanarLightStylePass> passes;
    for (std::uint32_t styleIndex = 0; styleIndex < static_cast<std::uint32_t>(kMaxPlanarLightStyles);
         ++styleIndex) {
        const std::uint32_t styleBit = std::uint32_t{1} << styleIndex;
        if ((run.activeStyleMask & styleBit) == 0U || !scene.planarLightStyles[styleIndex].enabled) {
            continue;
        }

        PlanarLightStylePass pass;
        pass.styleIndex = styleIndex;
        for (const std::uint32_t lightIndex : run.lightIndices) {
            if (lightIndex >= scene.planarLights.size()) {
                continue;
            }
            const PlanarLight& light = scene.planarLights[lightIndex];
            if (light.shape == PlanarLightShape::Global && light.blendStyle == static_cast<int>(styleIndex)) {
                const float intensity = light.intensity;
                pass.clearColor = Vec4(light.color.x * intensity, light.color.y * intensity,
                                       light.color.z * intensity, light.color.w * intensity);
                break;
            }
        }

        for (const std::uint32_t lightIndex : run.lightIndices) {
            if (lightIndex >= scene.planarLights.size()) {
                continue;
            }
            const PlanarLight& light = scene.planarLights[lightIndex];
            if (light.shape == PlanarLightShape::Global || light.blendStyle != static_cast<int>(styleIndex)) {
                continue;
            }
            if (light.vertexCount == 0 || light.indexCount == 0) {
                continue;
            }
            pass.lightIndices.push_back(lightIndex);
        }

        passes.push_back(std::move(pass));
    }
    return passes;
}

} // namespace hbg::render