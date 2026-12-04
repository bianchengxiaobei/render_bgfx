#pragma once

#include "render/atmosphere/local_fog_volume.h"
#include "render/atmosphere/volumetric_fog_settings.h"

#include <cstddef>
#include <cstdint>

namespace hbg::asset {
struct ImageAsset;
}

namespace hbg::render {

struct FogVBufferSample {
    Vec3 scattering{};
    float extinction = 0.0f;
};

struct FogAreaLightSample {
    Vec3 direction{0.0f, 0.0f, 0.0f};
    float distanceSquared = 0.0f;
    float attenuation = 0.0f;
};

FogAreaLightSample sampleFogAreaLight(const Vec3& center, const Vec3& right, float halfWidth,
                                     const Vec3& up, float halfHeight, bool tube, float range,
                                     const Vec3& samplePosition);

float vBufferSliceDistance(uint32_t slice, uint32_t sliceCount, float depthExtent,
                           VBufferDepthDistribution distribution);

Vec3 reconstructWorldPosition(const Mat4& invViewProj, const Vec2& uv, float rawDepth);
Vec3 vBufferRayDirection(const Mat4& invViewProj, const Vec3& cameraPosition, const Vec2& ndc);

bool fogVBufferSurfaceHistoryMatches(float currentDistance, const Vec3& currentNormal, float previousDistance,
                                     const Vec3& previousNormal);

FogVBufferSample evaluateFogVBufferDensity(const VolumetricFogSettings& settings, const LocalFogVolume* volumes,
                                           std::size_t volumeCount, const Vec3& worldPosition,
                                           float cameraDistance, const asset::ImageAsset* maskImages = nullptr,
                                           std::size_t maskImageCount = 0);

} // namespace hbg::render