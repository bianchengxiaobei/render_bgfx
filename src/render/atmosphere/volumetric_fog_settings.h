#pragma once

#include "core/math.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace hbg::render {

enum class VBufferDepthDistribution : uint8_t {
    Uniform,
    Log,
};

const char* vBufferDepthDistributionName(VBufferDepthDistribution distribution);
bool parseVBufferDepthDistribution(std::string_view value, VBufferDepthDistribution& distribution);
bool parseVBufferResolution(std::string_view value, uint32_t& width, uint32_t& height, uint32_t& depth);

struct VolumetricFogSettings {
    bool enabled = false;
    float meanFreePath = 400.0f;
    Vec3 albedo{1.0f, 1.0f, 1.0f};
    float baseHeight = 0.0f;
    float maximumHeight = 50.0f;
    float anisotropy = 0.0f;
    float depthExtent = 64.0f;
    uint32_t stepCount = 16;
    bool directionalShadows = true;
    float globalLightProbeDimmer = 1.0f;
    float resolutionScale = 0.5f;
    bool temporal = true;
    float temporalHistoryWeight = 0.85f;
    bool temporalJitter = true;
    bool punctualLights = true;
    bool punctualShadows = true;
    uint32_t maxPunctualLights = 8;
    bool localVolumes = true;

    bool vBuffer = false;
    uint32_t vBufferWidth = 160;
    uint32_t vBufferHeight = 90;
    uint32_t vBufferDepth = 64;
    VBufferDepthDistribution vBufferDepthDistribution = VBufferDepthDistribution::Uniform;
    float vBufferDepthExtent = 64.0f;
    uint32_t vBufferMaxLights = 8;
    bool vBufferFiltering = true;
    bool vBufferTemporal = true;
    float vBufferHistoryWeight = 0.85f;
    bool vBufferMultipleScattering = true;
    bool vBufferFallbackScreenSpace = true;
    float vBufferBudgetMB = 64.0f;

    bool clouds = false;
    float cloudCoverage = 0.55f;
    float cloudExtinction = 0.08f;
    float cloudBaseHeight = 6.0f;
    float cloudTopHeight = 24.0f;
    float cloudScale = 0.08f;
    float cloudSpeed = 0.5f;
    Vec3 cloudColor{1.0f, 1.0f, 1.0f};
    bool areaLights = false;
    bool vfxFog = false;

    bool active() const;
    bool vBufferActive() const;
    bool cloudsActive() const;
    float scaleHeight() const;
    float extinction() const;
    Vec3 scattering() const;
    uint64_t vBufferVoxelCount() const;
    uint64_t vBufferBytes(bool withHistory = true) const;
};

void sanitizeVolumetricFogSettings(VolumetricFogSettings& settings);
bool parseVolumetricFogSettings(std::string_view json, VolumetricFogSettings& settings, std::string& error);
bool loadVolumetricFogSettings(const std::string& path, VolumetricFogSettings& settings, std::string& error);

} // namespace hbg::render
