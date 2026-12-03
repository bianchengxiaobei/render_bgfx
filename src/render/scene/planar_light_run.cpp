#include "render/scene/planar_light_run.h"

#include "core/log.h"
#include "render/scene/planar_light.h"
#include "render/scene/render_scene.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace hbg::render {
namespace {

bool targetsSortingLayer(const std::array<std::int32_t, kMaxPlanarTargetSortingLayers>& layers,
                         std::uint8_t layerCount, int sortingLayer) {
    if (layerCount == 0) {
        return true;
    }
    for (std::size_t index = 0; index < layerCount; ++index) {
        if (layers[index] == sortingLayer) {
            return true;
        }
    }
    return false;
}

bool planarLightAffectsSprite(const PlanarLight& light, const Sprite& sprite) {
    if (!sprite.lit) {
        return false;
    }
    if ((light.lightLayerMask & sprite.lightLayerMask) == 0) {
        return false;
    }
    return targetsSortingLayer(light.targetSortingLayers, light.targetSortingLayerCount, sprite.sortingLayer);
}

bool planarShadowCasterAffectsSprite(const PlanarShadowCaster& caster, const Sprite& sprite) {
    if (!sprite.lit || (!caster.castsShadows && !caster.selfShadows)) {
        return false;
    }
    if ((caster.lightLayerMask & sprite.lightLayerMask) == 0) {
        return false;
    }
    return targetsSortingLayer(caster.targetSortingLayers, caster.targetSortingLayerCount, sprite.sortingLayer);
}

std::uint64_t signatureKey(const Sprite& sprite) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sprite.sortingLayer)) << 16) |
           sprite.lightLayerMask;
}

struct PlanarLightSignature {
    std::vector<std::uint32_t> lightIndices;
    std::vector<std::uint32_t> shadowIndices;
    std::uint32_t activeStyleMask = 0;
    bool needsNormals = false;
    bool hasVolume = false;
    bool hasVolumetricShadows = false;

    friend bool operator==(const PlanarLightSignature&, const PlanarLightSignature&) = default;
};

PlanarLightSignature makeSignature(const RenderScene& scene, const Sprite& sprite) {
    PlanarLightSignature signature;
    bool hasShadowLight = false;
    for (std::size_t index = 0; index < scene.planarLights.size(); ++index) {
        const PlanarLight& light = scene.planarLights[index];
        if (!planarLightAffectsSprite(light, sprite)) {
            continue;
        }
        signature.lightIndices.push_back(static_cast<std::uint32_t>(index));
        if (light.blendStyle >= 0 && light.blendStyle < static_cast<int>(kMaxPlanarLightStyles)) {
            signature.activeStyleMask |= std::uint32_t{1} << static_cast<std::uint32_t>(light.blendStyle);
        }
        signature.needsNormals = signature.needsNormals || light.useNormalMap;
        signature.hasVolume = signature.hasVolume || (light.volumetricEnabled && light.volumeIntensity > 0.0f);
        signature.hasVolumetricShadows =
            signature.hasVolumetricShadows ||
            (light.volumetricEnabled && light.volumetricShadowsEnabled && light.volumeIntensity > 0.0f &&
             light.shadowVolumeIntensity > 0.0f);
        hasShadowLight = hasShadowLight || light.shadowsEnabled;
    }

    std::stable_sort(signature.lightIndices.begin(), signature.lightIndices.end(),
                     [&scene](std::uint32_t lhs, std::uint32_t rhs) {
                         return scene.planarLights[lhs].lightOrder < scene.planarLights[rhs].lightOrder;
                     });

    if (hasShadowLight) {
        for (std::size_t index = 0; index < scene.planarShadowCasters.size(); ++index) {
            if (planarShadowCasterAffectsSprite(scene.planarShadowCasters[index], sprite)) {
                signature.shadowIndices.push_back(static_cast<std::uint32_t>(index));
            }
        }
    }
    return signature;
}

} // namespace

PlanarLightRuns buildPlanarLightRuns(const RenderScene& scene,
                                     const std::vector<const Sprite*>& sortedSprites) {
    PlanarLightRuns result;
    result.stats.lightCount = static_cast<std::uint32_t>(scene.planarLights.size());
    result.stats.shadowCasterCount = static_cast<std::uint32_t>(scene.planarShadowCasters.size());
    if (sortedSprites.empty()) {
        return result;
    }

    std::vector<PlanarLightSignature> signatures;
    std::unordered_map<std::uint64_t, std::size_t> signatureCache;
    const auto signatureIndex = [&](const Sprite& sprite) {
        const std::uint64_t key = signatureKey(sprite);
        const auto cached = signatureCache.find(key);
        if (cached != signatureCache.end()) {
            return cached->second;
        }
        PlanarLightSignature signature = makeSignature(scene, sprite);
        const auto existing = std::find(signatures.begin(), signatures.end(), signature);
        const std::size_t index =
            existing != signatures.end() ? static_cast<std::size_t>(existing - signatures.begin())
                                         : signatures.size();
        if (existing == signatures.end()) {
            signatures.push_back(std::move(signature));
        }
        signatureCache.emplace(key, index);
        return index;
    };

    bool runOpen = false;
    std::size_t currentSignature = 0;
    static bool warnedRunLimit = false;
    for (std::size_t index = 0; index < sortedSprites.size(); ++index) {
        const Sprite* sprite = sortedSprites[index];
        if (sprite == nullptr) {
            continue;
        }
        if (!sprite->lit) {
            runOpen = false;
            ++result.stats.unlitSpriteCount;
            continue;
        }
        const std::size_t sigIndex = signatureIndex(*sprite);
        const PlanarLightSignature& signature = signatures[sigIndex];
        if (signature.lightIndices.empty()) {
            runOpen = false;
            ++result.stats.unlitSpriteCount;
            continue;
        }
        ++result.stats.litSpriteCount;
        if (runOpen && currentSignature == sigIndex) {
            result.runs.back().spriteEnd = static_cast<std::uint32_t>(index + 1);
            continue;
        }

        PlanarLightRun run;
        run.spriteBegin = static_cast<std::uint32_t>(index);
        run.spriteEnd = static_cast<std::uint32_t>(index + 1);
        run.lightIndices = signature.lightIndices;
        run.shadowIndices = signature.shadowIndices;
        run.activeStyleMask = signature.activeStyleMask;
        run.needsNormals = signature.needsNormals;
        run.hasVolume = signature.hasVolume;
        run.hasVolumetricShadows = signature.hasVolumetricShadows;
        result.runs.push_back(std::move(run));
        runOpen = true;
        currentSignature = sigIndex;

        if (result.runs.size() > kMaxPlanarLightRuns && !result.stats.runLimitExceeded) {
            result.stats.runLimitExceeded = true;
            if (!warnedRunLimit) {
                HBG_LOGW("planar light: {} runs exceed limit {}; lighting may be incomplete",
                         result.runs.size(), kMaxPlanarLightRuns);
                warnedRunLimit = true;
            }
        }
    }
    result.stats.runCount = static_cast<std::uint32_t>(result.runs.size());
    return result;
}

} // namespace hbg::render