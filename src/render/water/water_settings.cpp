#include "render/water/water_settings.h"

#include <algorithm>
#include <cmath>

namespace hbg::render {
namespace {

bool finiteVec2(const Vec2& value) {
    return std::isfinite(value.x) && std::isfinite(value.y);
}

bool finiteVec3(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

float normalizeAngleDegrees(float angle) {
    if (!std::isfinite(angle)) {
        return 0.0f;
    }
    angle = std::fmod(angle, 360.0f);
    if (angle < 0.0f) {
        angle += 360.0f;
    }
    return angle;
}

} // namespace

bool WaterSettings::active() const {
    return enabled && std::isfinite(height) && std::isfinite(absorptionDistanceMultiplier) &&
           absorptionDistanceMultiplier > 0.0f && finiteVec3(extinction) && finiteVec3(underwaterColor);
}

bool WaterSettings::surfaceActive() const {
    return active() && surfaceEnabled && std::isfinite(surfaceSmoothness) &&
           std::isfinite(surfaceOpacity) && std::isfinite(surfaceReflection) && surfaceOpacity > 0.0f &&
           surfaceReflection >= 0.0f && finiteVec3(surfaceColor) && std::isfinite(surfaceWaveScale) &&
           surfaceWaveScale > 0.0f && std::isfinite(surfaceWaveSpeed) &&
           std::isfinite(surfaceRepetitionSize) && surfaceRepetitionSize > 0.0f &&
           std::isfinite(surfaceLargeOrientation) && std::isfinite(surfaceRipplesOrientation) &&
           std::isfinite(surfaceCurrentSpeed) && surfaceCurrentSpeed >= 0.0f &&
           std::isfinite(surfaceLargeCurrentSpeed) && surfaceLargeCurrentSpeed >= 0.0f &&
           std::isfinite(surfaceRipplesCurrentSpeed) && surfaceRipplesCurrentSpeed >= 0.0f &&
           finiteVec2(surfaceCurrentDirection) && finiteVec2(surfaceLargeCurrentRegionExtent) &&
           surfaceLargeCurrentRegionExtent.x > 0.0f && surfaceLargeCurrentRegionExtent.y > 0.0f &&
           finiteVec2(surfaceLargeCurrentRegionOffset) && std::isfinite(surfaceLargeCurrentMapInfluence) &&
           surfaceLargeCurrentMapInfluence >= 0.0f && surfaceLargeCurrentMapInfluence <= 1.0f &&
           finiteVec2(surfaceRipplesCurrentRegionExtent) && surfaceRipplesCurrentRegionExtent.x > 0.0f &&
           surfaceRipplesCurrentRegionExtent.y > 0.0f && finiteVec2(surfaceRipplesCurrentRegionOffset) &&
           std::isfinite(surfaceRipplesCurrentMapInfluence) && surfaceRipplesCurrentMapInfluence >= 0.0f &&
           surfaceRipplesCurrentMapInfluence <= 1.0f && finiteVec3(surfaceCurrentDecalPosition) &&
           finiteVec3(surfaceCurrentDecalRotation) && finiteVec3(surfaceCurrentDecalSize) &&
           surfaceCurrentDecalSize.x > 0.0f && surfaceCurrentDecalSize.y > 0.0f &&
           surfaceCurrentDecalSize.z > 0.0f &&
           std::isfinite(surfaceNormalStrength) && surfaceNormalStrength >= 0.0f &&
           std::isfinite(surfaceRefraction) && surfaceRefraction >= 0.0f &&
           std::isfinite(surfaceMaxRefractionDistance) && surfaceMaxRefractionDistance >= 0.0f &&
           std::isfinite(surfaceEndSmoothness) && surfaceEndSmoothness >= 0.0f &&
           surfaceEndSmoothness <= 1.0f && std::isfinite(surfaceSmoothnessFadeStart) &&
           surfaceSmoothnessFadeStart >= 0.0f && std::isfinite(surfaceSmoothnessFadeDistance) &&
           surfaceSmoothnessFadeDistance >= 0.0f && std::isfinite(surfaceLargeBand1Multiplier) &&
           surfaceLargeBand1Multiplier >= 0.0f && std::isfinite(surfaceLargeBand1SizeRatio) &&
           surfaceLargeBand1SizeRatio >= 1.0f && std::isfinite(surfaceLargeBand0FadeStart) &&
           surfaceLargeBand0FadeStart >= 0.0f && std::isfinite(surfaceLargeBand0FadeDistance) &&
           surfaceLargeBand0FadeDistance >= 0.0f && std::isfinite(surfaceLargeBand1FadeStart) &&
           surfaceLargeBand1FadeStart >= 0.0f && std::isfinite(surfaceLargeBand1FadeDistance) &&
           surfaceLargeBand1FadeDistance >= 0.0f && std::isfinite(surfaceRipplesFadeStart) &&
           surfaceRipplesFadeStart >= 0.0f && std::isfinite(surfaceRipplesFadeDistance) &&
           surfaceRipplesFadeDistance >= 0.0f && std::isfinite(surfaceLargeWindSpeed) &&
           surfaceLargeWindSpeed >= 0.0f && std::isfinite(surfaceLargeChaos) && surfaceLargeChaos >= 0.0f &&
           surfaceLargeChaos <= 1.0f && std::isfinite(surfaceRipplesWindSpeed) &&
           surfaceRipplesWindSpeed >= 0.0f && std::isfinite(surfaceRipplesChaos) && surfaceRipplesChaos >= 0.0f &&
           surfaceRipplesChaos <= 1.0f && finiteVec2(surfaceWaterMaskExtent) &&
           surfaceWaterMaskExtent.x > 0.0f && surfaceWaterMaskExtent.y > 0.0f &&
           finiteVec2(surfaceWaterMaskOffset) && finiteVec2(surfaceWaterMaskRemap) && finiteVec3(surfaceFoamColor) &&
           std::isfinite(surfaceSimulationFoamAmount) && surfaceSimulationFoamAmount >= 0.0f &&
           std::isfinite(surfaceFoamSmoothness) && surfaceFoamSmoothness >= 0.0f &&
           std::isfinite(surfaceFoamTextureTiling) && surfaceFoamTextureTiling >= 0.0f &&
           std::isfinite(surfaceFoamCurrentInfluence) && surfaceFoamCurrentInfluence >= 0.0f &&
           surfaceFoamCurrentInfluence <= 1.0f && finiteVec2(surfaceFoamCurrentDirection) &&
           finiteVec2(surfaceFoamMaskExtent) && surfaceFoamMaskExtent.x >= 0.0f &&
           surfaceFoamMaskExtent.y >= 0.0f && finiteVec2(surfaceFoamMaskOffset);
}

bool WaterSettings::surfaceFoamActive() const {
    // HDRP WaterSurface.Foam.HasSimulationFoam excludes Pool surfaces.
    return surfaceFoamEnabled && surfaceType != WaterSurfaceType::Pool;
}

float WaterSettings::surfaceEnvPerceptualRoughness() const {
    // HDRP WaterSystem fill: Pool surfaces use zero environment roughness;
    // other surfaces lerp 0..0.15 as largeWindSpeed approaches 30.
    if (surfaceType == WaterSurfaceType::Pool) {
        return 0.0f;
    }
    constexpr float kEnvRoughnessWindSpeed = 30.0f;
    constexpr float kMaxEnvRoughness = 0.15f;
    if (!std::isfinite(surfaceLargeWindSpeed) || surfaceLargeWindSpeed <= 0.0f) {
        return 0.0f;
    }
    return kMaxEnvRoughness *
           std::clamp(surfaceLargeWindSpeed / kEnvRoughnessWindSpeed, 0.0f, 1.0f);
}

float WaterSettings::surfaceLargeWindAmplitude() const {
    // HDRP's Phillips spectrum scales the large bands by patchWindSpeed, whose
    // preset value is 30 km/h for Ocean and 17.5 km/h for River
    // (WaterSurface.Presets.cs). Keep the historical procedural amplitude when
    // the sidecar omits largeWindSpeed, and normalize explicit values against
    // the surface preset so existing assets do not shift.
    if (!surfaceLargeWindSpeedSpecified || !std::isfinite(surfaceLargeWindSpeed)) {
        return 1.0f;
    }
    const float reference = surfaceType == WaterSurfaceType::River ? 17.5f : 30.0f;
    return std::clamp(surfaceLargeWindSpeed / reference, 0.0f, 4.0f);
}

float WaterSettings::surfaceLargeCurrentSpeedValue() const {
    if (surfaceLargeCurrentSpeedSpecified && std::isfinite(surfaceLargeCurrentSpeed)) {
        return std::clamp(surfaceLargeCurrentSpeed, 0.0f, 1000.0f);
    }
    return std::clamp(std::isfinite(surfaceCurrentSpeed) ? surfaceCurrentSpeed : 0.0f, 0.0f, 1000.0f);
}

float WaterSettings::surfaceRipplesCurrentSpeedValue() const {
    if (surfaceRipplesOrientationInherit) {
        return surfaceLargeCurrentSpeedValue();
    }
    if (surfaceRipplesCurrentSpeedSpecified && std::isfinite(surfaceRipplesCurrentSpeed)) {
        return std::clamp(surfaceRipplesCurrentSpeed, 0.0f, 1000.0f);
    }
    return std::clamp(std::isfinite(surfaceCurrentSpeed) ? surfaceCurrentSpeed : 0.0f, 0.0f, 1000.0f);
}

float WaterSettings::surfaceLargeChaosAmount() const {
    if (!surfaceLargeChaosSpecified || !std::isfinite(surfaceLargeChaos)) {
        return 0.0f;
    }
    return std::clamp(surfaceLargeChaos, 0.0f, 1.0f);
}

float WaterSettings::surfaceRipplesChaosAmount() const {
    if (!surfaceRipplesChaosSpecified || !std::isfinite(surfaceRipplesChaos)) {
        return 0.0f;
    }
    return std::clamp(surfaceRipplesChaos, 0.0f, 1.0f);
}

float WaterSettings::surfaceFoamWindAttenuation() const {
    // HDRP WaterSystem/WaterSurface.Foam evaluates the simulation foam wind
    // curve at patchWindSpeed.x / k_SwellMaximumWindSpeedMpS. patchWindSpeed.x
    // is largeWindSpeed (km/h) and the default curve is
    // (0,0), (0.2,0), (0.3,1), (1,1). Keep the old attenuation (1) when the
    // sidecar does not specify largeWindSpeed so existing assets are stable.
    if (surfaceType == WaterSurfaceType::Pool) {
        return 0.0f;
    }
    if (!surfaceLargeWindSpeedSpecified || !std::isfinite(surfaceLargeWindSpeed) ||
        surfaceLargeWindSpeed <= 0.0f) {
        return 1.0f;
    }
    constexpr float kSwellMaximumWindSpeed = 250.0f;
    const float x = std::clamp(surfaceLargeWindSpeed / kSwellMaximumWindSpeed, 0.0f, 1.0f);
    if (x <= 0.2f) {
        return 0.0f;
    }
    if (x < 0.3f) {
        return (x - 0.2f) / 0.1f;
    }
    return 1.0f;
}

Vec3 WaterSettings::underWaterExtinction() const {
    const float multiplier = std::max(absorptionDistanceMultiplier, 1.0e-3f);
    return extinction * (1.0f / multiplier);
}

void sanitizeWaterSettings(WaterSettings& settings) {
    settings.height = std::isfinite(settings.height) ? settings.height : 0.0f;
    settings.extinction =
        Vec3(std::clamp(std::isfinite(settings.extinction.x) ? settings.extinction.x : 0.0f, 0.0f, 100.0f),
             std::clamp(std::isfinite(settings.extinction.y) ? settings.extinction.y : 0.0f, 0.0f, 100.0f),
             std::clamp(std::isfinite(settings.extinction.z) ? settings.extinction.z : 0.0f, 0.0f, 100.0f));
    settings.absorptionDistanceMultiplier =
        std::clamp(std::isfinite(settings.absorptionDistanceMultiplier) ? settings.absorptionDistanceMultiplier
                                                                        : 1.0f,
                   1.0e-3f, 1000.0f);
    settings.underwaterColor = Vec3(
        std::clamp(std::isfinite(settings.underwaterColor.x) ? settings.underwaterColor.x : 0.0f, 0.0f, 16.0f),
        std::clamp(std::isfinite(settings.underwaterColor.y) ? settings.underwaterColor.y : 0.0f, 0.0f, 16.0f),
        std::clamp(std::isfinite(settings.underwaterColor.z) ? settings.underwaterColor.z : 0.0f, 0.0f, 16.0f));
    settings.scatteringColor = Vec3(
        std::clamp(std::isfinite(settings.scatteringColor.x) ? settings.scatteringColor.x : 0.0f, 0.0f, 16.0f),
        std::clamp(std::isfinite(settings.scatteringColor.y) ? settings.scatteringColor.y : 0.0f, 0.0f, 16.0f),
        std::clamp(std::isfinite(settings.scatteringColor.z) ? settings.scatteringColor.z : 0.0f, 0.0f, 16.0f));
    settings.surfaceColor = Vec3(
        std::clamp(std::isfinite(settings.surfaceColor.x) ? settings.surfaceColor.x : 0.0f, 0.0f, 16.0f),
        std::clamp(std::isfinite(settings.surfaceColor.y) ? settings.surfaceColor.y : 0.0f, 0.0f, 16.0f),
        std::clamp(std::isfinite(settings.surfaceColor.z) ? settings.surfaceColor.z : 0.0f, 0.0f, 16.0f));
    settings.surfaceSmoothness =
        std::clamp(std::isfinite(settings.surfaceSmoothness) ? settings.surfaceSmoothness : 0.0f, 0.0f, 1.0f);
    settings.surfaceOpacity =
        std::clamp(std::isfinite(settings.surfaceOpacity) ? settings.surfaceOpacity : 0.0f, 0.0f, 1.0f);
    settings.surfaceReflection =
        std::clamp(std::isfinite(settings.surfaceReflection) ? settings.surfaceReflection : 0.0f, 0.0f, 4.0f);
    settings.surfaceWaveScale =
        std::clamp(std::isfinite(settings.surfaceWaveScale) ? settings.surfaceWaveScale : 0.2f, 1.0e-4f, 1000.0f);
    settings.surfaceWaveSpeed =
        std::clamp(std::isfinite(settings.surfaceWaveSpeed) ? settings.surfaceWaveSpeed : 0.0f, 0.0f, 100.0f);
    settings.surfaceRepetitionSize =
        std::clamp(std::isfinite(settings.surfaceRepetitionSize) ? settings.surfaceRepetitionSize : 75.0f, 1.0e-3f,
                   100000.0f);
    settings.surfaceLargeOrientation = normalizeAngleDegrees(settings.surfaceLargeOrientation);
    settings.surfaceRipplesOrientation = normalizeAngleDegrees(settings.surfaceRipplesOrientation);
    settings.surfaceCurrentSpeed =
        std::clamp(std::isfinite(settings.surfaceCurrentSpeed) ? settings.surfaceCurrentSpeed : 0.0f, 0.0f, 1000.0f);
    settings.surfaceLargeCurrentSpeed =
        std::clamp(std::isfinite(settings.surfaceLargeCurrentSpeed) ? settings.surfaceLargeCurrentSpeed : 0.0f, 0.0f,
                   1000.0f);
    settings.surfaceRipplesCurrentSpeed =
        std::clamp(std::isfinite(settings.surfaceRipplesCurrentSpeed) ? settings.surfaceRipplesCurrentSpeed : 0.0f, 0.0f,
                   1000.0f);
    settings.surfaceCurrentDirection =
        Vec2(std::clamp(std::isfinite(settings.surfaceCurrentDirection.x) ? settings.surfaceCurrentDirection.x : 1.0f,
                        -1000.0f, 1000.0f),
             std::clamp(std::isfinite(settings.surfaceCurrentDirection.y) ? settings.surfaceCurrentDirection.y : 0.0f,
                        -1000.0f, 1000.0f));
    settings.surfaceLargeCurrentRegionExtent =
        Vec2(std::clamp(std::isfinite(settings.surfaceLargeCurrentRegionExtent.x)
                            ? settings.surfaceLargeCurrentRegionExtent.x
                            : 100.0f,
                        1.0e-3f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceLargeCurrentRegionExtent.y)
                            ? settings.surfaceLargeCurrentRegionExtent.y
                            : 100.0f,
                        1.0e-3f, 100000.0f));
    settings.surfaceLargeCurrentRegionOffset =
        Vec2(std::clamp(std::isfinite(settings.surfaceLargeCurrentRegionOffset.x)
                            ? settings.surfaceLargeCurrentRegionOffset.x
                            : 0.0f,
                        -100000.0f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceLargeCurrentRegionOffset.y)
                            ? settings.surfaceLargeCurrentRegionOffset.y
                            : 0.0f,
                        -100000.0f, 100000.0f));
    settings.surfaceLargeCurrentMapInfluence =
        std::clamp(std::isfinite(settings.surfaceLargeCurrentMapInfluence) ? settings.surfaceLargeCurrentMapInfluence
                                                                          : 1.0f,
                   0.0f, 1.0f);
    settings.surfaceRipplesCurrentRegionExtent =
        Vec2(std::clamp(std::isfinite(settings.surfaceRipplesCurrentRegionExtent.x)
                            ? settings.surfaceRipplesCurrentRegionExtent.x
                            : 100.0f,
                        1.0e-3f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceRipplesCurrentRegionExtent.y)
                            ? settings.surfaceRipplesCurrentRegionExtent.y
                            : 100.0f,
                        1.0e-3f, 100000.0f));
    settings.surfaceRipplesCurrentRegionOffset =
        Vec2(std::clamp(std::isfinite(settings.surfaceRipplesCurrentRegionOffset.x)
                            ? settings.surfaceRipplesCurrentRegionOffset.x
                            : 0.0f,
                        -100000.0f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceRipplesCurrentRegionOffset.y)
                            ? settings.surfaceRipplesCurrentRegionOffset.y
                            : 0.0f,
                        -100000.0f, 100000.0f));
    settings.surfaceRipplesCurrentMapInfluence =
        std::clamp(std::isfinite(settings.surfaceRipplesCurrentMapInfluence)
                       ? settings.surfaceRipplesCurrentMapInfluence
                       : 1.0f,
                   0.0f, 1.0f);
    settings.surfaceCurrentDecalPosition =
        Vec3(std::clamp(std::isfinite(settings.surfaceCurrentDecalPosition.x) ? settings.surfaceCurrentDecalPosition.x
                                                                              : 0.0f,
                        -100000.0f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceCurrentDecalPosition.y) ? settings.surfaceCurrentDecalPosition.y
                                                                              : 0.0f,
                        -100000.0f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceCurrentDecalPosition.z) ? settings.surfaceCurrentDecalPosition.z
                                                                              : 0.0f,
                        -100000.0f, 100000.0f));
    settings.surfaceCurrentDecalRotation =
        Vec3(std::clamp(std::isfinite(settings.surfaceCurrentDecalRotation.x) ? settings.surfaceCurrentDecalRotation.x
                                                                              : 0.0f,
                        -100000.0f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceCurrentDecalRotation.y) ? settings.surfaceCurrentDecalRotation.y
                                                                              : 0.0f,
                        -100000.0f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceCurrentDecalRotation.z) ? settings.surfaceCurrentDecalRotation.z
                                                                              : 0.0f,
                        -100000.0f, 100000.0f));
    settings.surfaceCurrentDecalSize =
        Vec3(std::clamp(std::isfinite(settings.surfaceCurrentDecalSize.x) ? settings.surfaceCurrentDecalSize.x
                                                                          : 100.0f,
                        1.0e-3f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceCurrentDecalSize.y) ? settings.surfaceCurrentDecalSize.y
                                                                          : 1.0f,
                        1.0e-3f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceCurrentDecalSize.z) ? settings.surfaceCurrentDecalSize.z
                                                                          : 100.0f,
                        1.0e-3f, 100000.0f));
    settings.surfaceNormalStrength =
        std::clamp(std::isfinite(settings.surfaceNormalStrength) ? settings.surfaceNormalStrength : 0.0f, 0.0f, 4.0f);
    settings.surfaceRefraction =
        std::clamp(std::isfinite(settings.surfaceRefraction) ? settings.surfaceRefraction : 0.0f, 0.0f, 1.0f);
    settings.surfaceMaxRefractionDistance =
        std::clamp(std::isfinite(settings.surfaceMaxRefractionDistance) ? settings.surfaceMaxRefractionDistance
                                                                        : 0.0f,
                   0.0f, 1000.0f);
    settings.surfaceEndSmoothness =
        std::clamp(std::isfinite(settings.surfaceEndSmoothness) ? settings.surfaceEndSmoothness : 0.85f, 0.0f, 1.0f);
    settings.surfaceSmoothnessFadeStart =
        std::clamp(std::isfinite(settings.surfaceSmoothnessFadeStart) ? settings.surfaceSmoothnessFadeStart : 100.0f,
                   0.0f, 100000.0f);
    settings.surfaceSmoothnessFadeDistance =
        std::clamp(std::isfinite(settings.surfaceSmoothnessFadeDistance) ? settings.surfaceSmoothnessFadeDistance
                                                                          : 500.0f,
                   0.0f, 100000.0f);
    settings.surfaceLargeBand1Multiplier =
        std::clamp(std::isfinite(settings.surfaceLargeBand1Multiplier) ? settings.surfaceLargeBand1Multiplier : 1.0f,
                   0.0f, 4.0f);
    settings.surfaceLargeBand1SizeRatio =
        std::clamp(std::isfinite(settings.surfaceLargeBand1SizeRatio) ? settings.surfaceLargeBand1SizeRatio : 5.0f,
                   1.0f, 50.0f);
    settings.surfaceLargeBand0FadeStart =
        std::clamp(std::isfinite(settings.surfaceLargeBand0FadeStart) ? settings.surfaceLargeBand0FadeStart : 1500.0f,
                   0.0f, 100000.0f);
    settings.surfaceLargeBand0FadeDistance =
        std::clamp(std::isfinite(settings.surfaceLargeBand0FadeDistance)
                       ? settings.surfaceLargeBand0FadeDistance
                       : 3000.0f,
                   0.0f, 100000.0f);
    settings.surfaceLargeBand1FadeStart =
        std::clamp(std::isfinite(settings.surfaceLargeBand1FadeStart) ? settings.surfaceLargeBand1FadeStart : 300.0f,
                   0.0f, 100000.0f);
    settings.surfaceLargeBand1FadeDistance =
        std::clamp(std::isfinite(settings.surfaceLargeBand1FadeDistance)
                       ? settings.surfaceLargeBand1FadeDistance
                       : 800.0f,
                   0.0f, 100000.0f);
    settings.surfaceRipplesFadeStart =
        std::clamp(std::isfinite(settings.surfaceRipplesFadeStart) ? settings.surfaceRipplesFadeStart : 50.0f,
                   0.0f, 100000.0f);
    settings.surfaceRipplesFadeDistance =
        std::clamp(std::isfinite(settings.surfaceRipplesFadeDistance) ? settings.surfaceRipplesFadeDistance : 200.0f,
                   0.0f, 100000.0f);
    settings.surfaceLargeWindSpeed =
        std::clamp(std::isfinite(settings.surfaceLargeWindSpeed) ? settings.surfaceLargeWindSpeed : 30.0f, 0.0f,
                   100000.0f);
    settings.surfaceLargeChaos =
        std::clamp(std::isfinite(settings.surfaceLargeChaos) ? settings.surfaceLargeChaos : 0.8f, 0.0f, 1.0f);
    settings.surfaceRipplesWindSpeed =
        std::clamp(std::isfinite(settings.surfaceRipplesWindSpeed) ? settings.surfaceRipplesWindSpeed : 8.0f, 0.0f,
                   100000.0f);
    settings.surfaceRipplesChaos =
        std::clamp(std::isfinite(settings.surfaceRipplesChaos) ? settings.surfaceRipplesChaos : 0.8f, 0.0f, 1.0f);
    settings.surfaceWaterMaskExtent =
        Vec2(std::clamp(std::isfinite(settings.surfaceWaterMaskExtent.x) ? settings.surfaceWaterMaskExtent.x : 100.0f,
                        1.0e-3f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceWaterMaskExtent.y) ? settings.surfaceWaterMaskExtent.y : 100.0f,
                        1.0e-3f, 100000.0f));
    settings.surfaceWaterMaskOffset =
        Vec2(std::clamp(std::isfinite(settings.surfaceWaterMaskOffset.x) ? settings.surfaceWaterMaskOffset.x : 0.0f,
                        -100000.0f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceWaterMaskOffset.y) ? settings.surfaceWaterMaskOffset.y : 0.0f,
                        -100000.0f, 100000.0f));
    settings.surfaceWaterMaskRemap =
        Vec2(std::clamp(std::isfinite(settings.surfaceWaterMaskRemap.x) ? settings.surfaceWaterMaskRemap.x : 0.0f,
                        0.0f, 16.0f),
             std::clamp(std::isfinite(settings.surfaceWaterMaskRemap.y) ? settings.surfaceWaterMaskRemap.y : 1.0f,
                        0.0f, 16.0f));
    settings.surfaceFoamColor = Vec3(
        std::clamp(std::isfinite(settings.surfaceFoamColor.x) ? settings.surfaceFoamColor.x : 0.0f, 0.0f, 16.0f),
        std::clamp(std::isfinite(settings.surfaceFoamColor.y) ? settings.surfaceFoamColor.y : 0.0f, 0.0f, 16.0f),
        std::clamp(std::isfinite(settings.surfaceFoamColor.z) ? settings.surfaceFoamColor.z : 0.0f, 0.0f, 16.0f));
    settings.surfaceSimulationFoamAmount =
        std::clamp(std::isfinite(settings.surfaceSimulationFoamAmount) ? settings.surfaceSimulationFoamAmount : 0.0f,
                   0.0f, 1.0f);
    settings.surfaceFoamSmoothness =
        std::clamp(std::isfinite(settings.surfaceFoamSmoothness) ? settings.surfaceFoamSmoothness : 0.0f, 0.0f,
                   1.0f);
    settings.surfaceFoamTextureTiling =
        std::clamp(std::isfinite(settings.surfaceFoamTextureTiling) ? settings.surfaceFoamTextureTiling : 0.2f,
                   0.0f, 1000.0f);
    settings.surfaceFoamCurrentInfluence =
        std::clamp(std::isfinite(settings.surfaceFoamCurrentInfluence) ? settings.surfaceFoamCurrentInfluence : 0.0f,
                   0.0f, 1.0f);
    settings.surfaceFoamCurrentDirection =
        Vec2(std::clamp(std::isfinite(settings.surfaceFoamCurrentDirection.x) ? settings.surfaceFoamCurrentDirection.x
                                                                             : 1.0f,
                        -1000.0f, 1000.0f),
             std::clamp(std::isfinite(settings.surfaceFoamCurrentDirection.y) ? settings.surfaceFoamCurrentDirection.y
                                                                             : 0.0f,
                        -1000.0f, 1000.0f));
    settings.surfaceFoamMaskExtent =
        Vec2(std::clamp(std::isfinite(settings.surfaceFoamMaskExtent.x) ? settings.surfaceFoamMaskExtent.x : 100.0f,
                        0.0f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceFoamMaskExtent.y) ? settings.surfaceFoamMaskExtent.y : 100.0f,
                        0.0f, 100000.0f));
    settings.surfaceFoamMaskOffset =
        Vec2(std::clamp(std::isfinite(settings.surfaceFoamMaskOffset.x) ? settings.surfaceFoamMaskOffset.x : 0.0f,
                        -100000.0f, 100000.0f),
             std::clamp(std::isfinite(settings.surfaceFoamMaskOffset.y) ? settings.surfaceFoamMaskOffset.y : 0.0f,
                        -100000.0f, 100000.0f));
    settings.causticsIntensity =
        std::clamp(std::isfinite(settings.causticsIntensity) ? settings.causticsIntensity : 0.0f, 0.0f, 4.0f);
    settings.causticsTilingFactor =
        std::clamp(std::isfinite(settings.causticsTilingFactor) ? settings.causticsTilingFactor : 1.0f, 1.0e-3f,
                   100.0f);
}

} // namespace hbg::render
