#pragma once

#include "core/math.h"

namespace hbg::render {

enum class WaterSurfaceType : uint8_t { OceanSeaLake = 0, River = 1, Pool = 2 };

struct WaterSettings {
    bool enabled = false;
    float height = 0.0f;
    Vec3 extinction{0.45f, 0.15f, 0.1f};
    float absorptionDistanceMultiplier = 1.0f;
    Vec3 underwaterColor{0.01f, 0.06f, 0.08f};
    bool scatteringColorEnabled = false;
    Vec3 scatteringColor{0.0f, 0.27f, 0.23f};
    bool surfaceEnabled = false;
    WaterSurfaceType surfaceType = WaterSurfaceType::OceanSeaLake;
    Vec3 surfaceColor{0.02f, 0.10f, 0.13f};
    float surfaceSmoothness = 0.85f;
    float surfaceOpacity = 0.8f;
    float surfaceReflection = 1.0f;
    float surfaceWaveScale = 0.2f;
    float surfaceWaveSpeed = 0.5f;
    float surfaceRepetitionSize = 75.0f;
    bool surfaceRipples = true;
    float surfaceLargeOrientation = 0.0f;
    bool surfaceRipplesOrientationInherit = true;
    float surfaceRipplesOrientation = 0.0f;
    float surfaceCurrentSpeed = 0.0f;
    float surfaceLargeCurrentSpeed = 0.0f;
    bool surfaceLargeCurrentSpeedSpecified = false;
    float surfaceRipplesCurrentSpeed = 0.0f;
    bool surfaceRipplesCurrentSpeedSpecified = false;
    Vec2 surfaceCurrentDirection{1.0f, 0.0f};
    int surfaceLargeCurrentMapImage = -1;
    Vec2 surfaceLargeCurrentRegionExtent{100.0f, 100.0f};
    Vec2 surfaceLargeCurrentRegionOffset{0.0f, 0.0f};
    float surfaceLargeCurrentMapInfluence = 1.0f;
    int surfaceRipplesCurrentMapImage = -1;
    Vec2 surfaceRipplesCurrentRegionExtent{100.0f, 100.0f};
    Vec2 surfaceRipplesCurrentRegionOffset{0.0f, 0.0f};
    float surfaceRipplesCurrentMapInfluence = 1.0f;
    bool surfaceCurrentDecalEnabled = false;
    Vec3 surfaceCurrentDecalPosition{0.0f, 0.0f, 0.0f};
    Vec3 surfaceCurrentDecalRotation{0.0f, 0.0f, 0.0f};
    Vec3 surfaceCurrentDecalSize{100.0f, 1.0f, 100.0f};
    float surfaceNormalStrength = 0.0f;
    float surfaceRefraction = 0.0f;
    float surfaceMaxRefractionDistance = 0.1f;
    float surfaceEndSmoothness = 0.85f;
    float surfaceSmoothnessFadeStart = 100.0f;
    float surfaceSmoothnessFadeDistance = 500.0f;
    bool surfaceOceanThreeBand = false;
    float surfaceLargeBand1Multiplier = 1.0f;
    float surfaceLargeBand1SizeRatio = 5.0f;
    float surfaceLargeBand0FadeStart = 1500.0f;
    float surfaceLargeBand0FadeDistance = 3000.0f;
    float surfaceLargeBand1FadeStart = 300.0f;
    float surfaceLargeBand1FadeDistance = 800.0f;
    float surfaceRipplesFadeStart = 50.0f;
    float surfaceRipplesFadeDistance = 200.0f;
    float surfaceLargeWindSpeed = 30.0f;
    bool surfaceLargeWindSpeedSpecified = false;
    float surfaceLargeChaos = 0.8f;
    bool surfaceLargeChaosSpecified = false;
    float surfaceRipplesWindSpeed = 8.0f;
    float surfaceRipplesChaos = 0.8f;
    bool surfaceRipplesChaosSpecified = false;
    int surfaceWaterMaskImage = -1;
    Vec2 surfaceWaterMaskExtent{100.0f, 100.0f};
    Vec2 surfaceWaterMaskOffset{0.0f, 0.0f};
    Vec2 surfaceWaterMaskRemap{0.0f, 1.0f};
    bool surfaceFoamEnabled = false;
    Vec3 surfaceFoamColor{1.0f, 1.0f, 1.0f};
    float surfaceSimulationFoamAmount = 0.3f;
    float surfaceFoamSmoothness = 0.3f;
    int surfaceFoamTextureImage = -1;
    float surfaceFoamTextureTiling = 0.2f;
    float surfaceFoamCurrentInfluence = 0.6f;
    Vec2 surfaceFoamCurrentDirection{1.0f, 0.0f};
    int surfaceFoamMaskImage = -1;
    Vec2 surfaceFoamMaskExtent{100.0f, 100.0f};
    Vec2 surfaceFoamMaskOffset{0.0f, 0.0f};
    bool causticsEnabled = false;
    float causticsIntensity = 0.5f;
    float causticsTilingFactor = 1.0f;

    bool active() const;
    bool surfaceActive() const;
    bool surfaceFoamActive() const;
    float surfaceEnvPerceptualRoughness() const;
    float surfaceLargeWindAmplitude() const;
    float surfaceLargeCurrentSpeedValue() const;
    float surfaceRipplesCurrentSpeedValue() const;
    float surfaceLargeChaosAmount() const;
    float surfaceRipplesChaosAmount() const;
    float surfaceFoamWindAttenuation() const;
    Vec3 underWaterExtinction() const;
};

void sanitizeWaterSettings(WaterSettings& settings);

} // namespace hbg::render
