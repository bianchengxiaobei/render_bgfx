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
    Vec2 surfaceCurrentDirection{1.0f, 0.0f};
    float surfaceNormalStrength = 0.0f;
    float surfaceRefraction = 0.0f;
    float surfaceMaxRefractionDistance = 0.1f;
    float surfaceEndSmoothness = 0.85f;
    float surfaceSmoothnessFadeStart = 100.0f;
    float surfaceSmoothnessFadeDistance = 500.0f;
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
    float surfaceLargeChaosAmount() const;
    float surfaceRipplesChaosAmount() const;
    float surfaceFoamWindAttenuation() const;
    Vec3 underWaterExtinction() const;
};

void sanitizeWaterSettings(WaterSettings& settings);

} // namespace hbg::render
