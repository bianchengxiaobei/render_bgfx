#pragma once

#include "asset/texture_loader.h"
#include "core/math.h"

#include <cstdint>
#include <string>

namespace hbg::render {

struct RenderScene;

struct PbrAtmosphereSettings {
    uint32_t width = 512;
    uint32_t height = 256;
    uint32_t viewSamples = 24;
    uint32_t lightSamples = 6;
    float planetRadiusKm = 6360.0f;
    float atmosphereHeightKm = 100.0f;
    float cameraHeightKm = 0.1f;
    float rayleighScaleHeightKm = 8.0f;
    float mieScaleHeightKm = 1.2f;
    Vec3 rayleighScattering{5.8e-3f, 13.5e-3f, 33.1e-3f};
    float mieScattering = 21.0e-3f;
    float mieAnisotropy = 0.76f;
    float sunIntensity = 20.0f;
};

void sanitizePbrAtmosphereSettings(PbrAtmosphereSettings& settings);

Vec3 primarySunDirection(const RenderScene& scene);

bool renderPbrAtmosphereSky(const PbrAtmosphereSettings& settings, const Vec3& sunDirection,
                            asset::ImageAsset& image, std::string* error = nullptr);

} // namespace hbg::render