#include "asset/texture_loader.h"
#include "render/atmosphere/fog_voxelization.h"
#include "render/atmosphere/volumetric_fog_settings.h"

#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <string>

using namespace hbg;
using namespace hbg::render;

TEST_CASE("volumetric fog settings use HDRP fog defaults") {
    const VolumetricFogSettings settings;
    CHECK_FALSE(settings.enabled);
    CHECK(settings.meanFreePath == doctest::Approx(400.0f));
    CHECK(settings.albedo.x == doctest::Approx(1.0f));
    CHECK(settings.albedo.y == doctest::Approx(1.0f));
    CHECK(settings.albedo.z == doctest::Approx(1.0f));
    CHECK(settings.baseHeight == doctest::Approx(0.0f));
    CHECK(settings.maximumHeight == doctest::Approx(50.0f));
    CHECK(settings.anisotropy == doctest::Approx(0.0f));
    CHECK(settings.depthExtent == doctest::Approx(64.0f));
    CHECK(settings.stepCount == 16u);
    CHECK(settings.directionalShadows);
    CHECK(settings.globalLightProbeDimmer == doctest::Approx(1.0f));
    CHECK(settings.resolutionScale == doctest::Approx(0.5f));
    CHECK(settings.temporal);
    CHECK(settings.temporalHistoryWeight == doctest::Approx(0.85f));
    CHECK(settings.temporalJitter);
    CHECK(settings.punctualLights);
    CHECK(settings.punctualShadows);
    CHECK(settings.maxPunctualLights == 8u);
    CHECK(settings.localVolumes);
    CHECK_FALSE(settings.vBuffer);
    CHECK(settings.vBufferWidth == 160u);
    CHECK(settings.vBufferHeight == 90u);
    CHECK(settings.vBufferDepth == 64u);
    CHECK(settings.vBufferDepthDistribution == VBufferDepthDistribution::Uniform);
    CHECK(settings.vBufferDepthExtent == doctest::Approx(64.0f));
    CHECK(settings.vBufferMaxLights == 8u);
    CHECK(settings.vBufferFiltering);
    CHECK(settings.vBufferTemporal);
    CHECK(settings.vBufferHistoryWeight == doctest::Approx(0.85f));
    CHECK(settings.vBufferMultipleScattering);
    CHECK(settings.vBufferFallbackScreenSpace);
    CHECK(settings.vBufferBudgetMB == doctest::Approx(64.0f));
    CHECK_FALSE(settings.clouds);
    CHECK(settings.cloudCoverage == doctest::Approx(0.55f));
    CHECK(settings.cloudExtinction == doctest::Approx(0.08f));
    CHECK(settings.cloudBaseHeight == doctest::Approx(6.0f));
    CHECK(settings.cloudTopHeight == doctest::Approx(24.0f));
    CHECK(settings.cloudScale == doctest::Approx(0.08f));
    CHECK(settings.cloudSpeed == doctest::Approx(0.5f));
    CHECK(settings.cloudColor.x == doctest::Approx(1.0f));
    CHECK(settings.cloudColor.y == doctest::Approx(1.0f));
    CHECK(settings.cloudColor.z == doctest::Approx(1.0f));
    CHECK_FALSE(settings.cloudsActive());
    CHECK_FALSE(settings.areaLights);
    CHECK_FALSE(settings.vfxFog);
    CHECK_FALSE(settings.active());
    CHECK_FALSE(settings.vBufferActive());
    CHECK(settings.vBufferVoxelCount() == 160ull * 90ull * 64ull);
    CHECK(settings.vBufferBytes() == 160ull * 90ull * 64ull * 8ull * 2ull);

    VolumetricFogSettings enabled = settings;
    enabled.enabled = true;
    CHECK(enabled.active());
}

TEST_CASE("volumetric fog derived values follow HDRP height fog") {
    VolumetricFogSettings settings;
    settings.enabled = true;
    CHECK(settings.scaleHeight() == doctest::Approx(50.0f * 0.144765f));
    CHECK(settings.extinction() == doctest::Approx(1.0f / 400.0f));
    const Vec3 scattering = settings.scattering();
    CHECK(scattering.x == doctest::Approx(1.0f / 400.0f));
    CHECK(scattering.y == doctest::Approx(1.0f / 400.0f));
    CHECK(scattering.z == doctest::Approx(1.0f / 400.0f));

    settings.baseHeight = 10.0f;
    settings.maximumHeight = 30.0f;
    CHECK(settings.scaleHeight() == doctest::Approx(20.0f * 0.144765f));
}

TEST_CASE("volumetric fog settings sanitize invalid values") {
    VolumetricFogSettings settings;
    settings.enabled = true;
    settings.meanFreePath = std::numeric_limits<float>::quiet_NaN();
    settings.albedo = Vec3(std::numeric_limits<float>::infinity(), -1.0f, 6.0f);
    settings.baseHeight = 100.0f;
    settings.maximumHeight = 50.0f;
    settings.anisotropy = 2.0f;
    settings.depthExtent = -4.0f;
    settings.stepCount = 0;
    settings.globalLightProbeDimmer = 3.0f;
    settings.resolutionScale = 0.1f;
    settings.temporalHistoryWeight = 2.0f;
    settings.maxPunctualLights = 20;
    settings.vBufferWidth = 4;
    settings.vBufferHeight = 999;
    settings.vBufferDepth = 1;
    settings.vBufferDepthExtent = -10.0f;
    settings.vBufferMaxLights = 99;
    settings.vBufferHistoryWeight = 2.0f;
    settings.vBufferBudgetMB = 1.0f;
    settings.cloudCoverage = 2.0f;
    settings.cloudExtinction = -1.0f;
    settings.cloudBaseHeight = 200.0f;
    settings.cloudTopHeight = 100.0f;
    settings.cloudScale = 0.0f;
    settings.cloudSpeed = 200.0f;
    settings.cloudColor = Vec3(std::numeric_limits<float>::infinity(), -1.0f, 6.0f);

    sanitizeVolumetricFogSettings(settings);
    CHECK(settings.meanFreePath == doctest::Approx(400.0f));
    CHECK(settings.albedo.x == doctest::Approx(1.0f));
    CHECK(settings.albedo.y == doctest::Approx(0.0f));
    CHECK(settings.albedo.z == doctest::Approx(4.0f));
    CHECK(settings.baseHeight == doctest::Approx(100.0f));
    CHECK(settings.maximumHeight == doctest::Approx(100.01f));
    CHECK(settings.anisotropy == doctest::Approx(0.99f));
    CHECK(settings.depthExtent == doctest::Approx(0.1f));
    CHECK(settings.stepCount == 4u);
    CHECK(settings.globalLightProbeDimmer == doctest::Approx(2.0f));
    CHECK(settings.resolutionScale == doctest::Approx(0.25f));
    CHECK(settings.temporalHistoryWeight == doctest::Approx(0.95f));
    CHECK(settings.maxPunctualLights == 16u);
    CHECK(settings.vBufferWidth == 16u);
    CHECK(settings.vBufferHeight == 512u);
    CHECK(settings.vBufferDepth == 8u);
    CHECK(settings.vBufferDepthExtent == doctest::Approx(0.1f));
    CHECK(settings.vBufferMaxLights == 32u);
    CHECK(settings.vBufferHistoryWeight == doctest::Approx(0.95f));
    CHECK(settings.vBufferBudgetMB == doctest::Approx(8.0f));
    CHECK(settings.cloudCoverage == doctest::Approx(1.0f));
    CHECK(settings.cloudExtinction == doctest::Approx(0.0f));
    CHECK(settings.cloudBaseHeight == doctest::Approx(200.0f));
    CHECK(settings.cloudTopHeight == doctest::Approx(200.01f));
    CHECK(settings.cloudScale == doctest::Approx(0.001f));
    CHECK(settings.cloudSpeed == doctest::Approx(100.0f));
    CHECK(settings.cloudColor.x == doctest::Approx(1.0f));
    CHECK(settings.cloudColor.y == doctest::Approx(0.0f));
    CHECK(settings.cloudColor.z == doctest::Approx(4.0f));

    settings.stepCount = 100;
    sanitizeVolumetricFogSettings(settings);
    CHECK(settings.stepCount == 64u);
}

TEST_CASE("volumetric fog settings parse JSON") {
    VolumetricFogSettings settings;
    std::string error;
    REQUIRE(parseVolumetricFogSettings(R"({
        "enabled": true,
        "meanFreePath": 50.0,
        "albedo": [0.8, 0.7, 0.6],
        "baseHeight": 5.0,
        "maximumHeight": 75.0,
        "anisotropy": -0.25,
        "depthExtent": 32.0,
        "stepCount": 24,
        "directionalShadows": false,
        "globalLightProbeDimmer": 0.75,
        "resolutionScale": 0.25,
        "temporal": false,
        "temporalHistoryWeight": 0.5,
        "temporalJitter": false,
        "punctualLights": false,
        "punctualShadows": false,
        "maxPunctualLights": 4,
        "localVolumes": false,
        "vBuffer": true,
        "vBufferResolution": "96x54x32",
        "vBufferDepthDistribution": "log",
        "vBufferDepthExtent": 40.0,
        "vBufferMaxLights": 6,
        "vBufferFiltering": false,
        "vBufferTemporal": false,
        "vBufferHistoryWeight": 0.6,
        "vBufferMultipleScattering": false,
        "vBufferFallbackScreenSpace": false,
        "vBufferBudgetMB": 32.0,
        "clouds": true,
        "cloudCoverage": 0.4,
        "cloudExtinction": 0.12,
        "cloudBaseHeight": 8.0,
        "cloudTopHeight": 20.0,
        "cloudScale": 0.05,
        "cloudSpeed": 1.5,
        "cloudColor": [0.9, 0.8, 0.7],
        "areaLights": true,
        "vfxFog": true
    })",
                                    settings, error));
    CHECK(settings.enabled);
    CHECK(settings.meanFreePath == doctest::Approx(50.0f));
    CHECK(settings.albedo.x == doctest::Approx(0.8f));
    CHECK(settings.albedo.y == doctest::Approx(0.7f));
    CHECK(settings.albedo.z == doctest::Approx(0.6f));
    CHECK(settings.baseHeight == doctest::Approx(5.0f));
    CHECK(settings.maximumHeight == doctest::Approx(75.0f));
    CHECK(settings.anisotropy == doctest::Approx(-0.25f));
    CHECK(settings.depthExtent == doctest::Approx(32.0f));
    CHECK(settings.stepCount == 24u);
    CHECK_FALSE(settings.directionalShadows);
    CHECK(settings.globalLightProbeDimmer == doctest::Approx(0.75f));
    CHECK(settings.resolutionScale == doctest::Approx(0.25f));
    CHECK_FALSE(settings.temporal);
    CHECK(settings.temporalHistoryWeight == doctest::Approx(0.5f));
    CHECK_FALSE(settings.temporalJitter);
    CHECK_FALSE(settings.punctualLights);
    CHECK_FALSE(settings.punctualShadows);
    CHECK(settings.maxPunctualLights == 4u);
    CHECK_FALSE(settings.localVolumes);
    CHECK(settings.vBuffer);
    CHECK(settings.vBufferWidth == 96u);
    CHECK(settings.vBufferHeight == 54u);
    CHECK(settings.vBufferDepth == 32u);
    CHECK(settings.vBufferDepthDistribution == VBufferDepthDistribution::Log);
    CHECK(settings.vBufferDepthExtent == doctest::Approx(40.0f));
    CHECK(settings.vBufferMaxLights == 6u);
    CHECK_FALSE(settings.vBufferFiltering);
    CHECK_FALSE(settings.vBufferTemporal);
    CHECK(settings.vBufferHistoryWeight == doctest::Approx(0.6f));
    CHECK_FALSE(settings.vBufferMultipleScattering);
    CHECK_FALSE(settings.vBufferFallbackScreenSpace);
    CHECK(settings.vBufferBudgetMB == doctest::Approx(32.0f));
    CHECK(settings.clouds);
    CHECK(settings.cloudCoverage == doctest::Approx(0.4f));
    CHECK(settings.cloudExtinction == doctest::Approx(0.12f));
    CHECK(settings.cloudBaseHeight == doctest::Approx(8.0f));
    CHECK(settings.cloudTopHeight == doctest::Approx(20.0f));
    CHECK(settings.cloudScale == doctest::Approx(0.05f));
    CHECK(settings.cloudSpeed == doctest::Approx(1.5f));
    CHECK(settings.cloudColor.x == doctest::Approx(0.9f));
    CHECK(settings.cloudColor.y == doctest::Approx(0.8f));
    CHECK(settings.cloudColor.z == doctest::Approx(0.7f));
    CHECK(settings.cloudsActive());
    CHECK(settings.areaLights);
    CHECK(settings.vfxFog);

    CHECK_FALSE(parseVolumetricFogSettings(R"({"enabled":"yes"})", settings, error));
    CHECK_FALSE(parseVolumetricFogSettings(R"({"albedo":[1,1]})", settings, error));
    CHECK_FALSE(parseVolumetricFogSettings(R"({"vBufferResolution":"96x54"})", settings, error));
    CHECK_FALSE(parseVolumetricFogSettings(R"({"vBufferResolution":"0x54x32"})", settings, error));
    CHECK_FALSE(parseVolumetricFogSettings(R"({"vBufferDepthDistribution":"linear"})", settings, error));
    CHECK_FALSE(parseVolumetricFogSettings(R"({"cloudColor":[1,1]})", settings, error));
    CHECK_FALSE(parseVolumetricFogSettings(R"({"vfxFog":"yes"})", settings, error));
    CHECK_FALSE(parseVolumetricFogSettings("[1,2,3]", settings, error));
}

TEST_CASE("volumetric fog vbuffer parsing helpers") {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 0;
    CHECK(parseVBufferResolution("160x90x64", width, height, depth));
    CHECK(width == 160u);
    CHECK(height == 90u);
    CHECK(depth == 64u);
    CHECK(parseVBufferResolution("96X54X32", width, height, depth));
    CHECK(width == 96u);
    CHECK_FALSE(parseVBufferResolution("160x90", width, height, depth));
    CHECK_FALSE(parseVBufferResolution("160x0x64", width, height, depth));
    CHECK_FALSE(parseVBufferResolution("", width, height, depth));

    VBufferDepthDistribution distribution = VBufferDepthDistribution::Uniform;
    CHECK(parseVBufferDepthDistribution("log", distribution));
    CHECK(distribution == VBufferDepthDistribution::Log);
    CHECK(parseVBufferDepthDistribution("uniform", distribution));
    CHECK(distribution == VBufferDepthDistribution::Uniform);
    CHECK_FALSE(parseVBufferDepthDistribution("linear", distribution));
    CHECK(std::string(vBufferDepthDistributionName(VBufferDepthDistribution::Log)) == "log");
    CHECK(std::string(vBufferDepthDistributionName(VBufferDepthDistribution::Uniform)) == "uniform");
}

TEST_CASE("vBuffer slice distances follow uniform and log distributions") {
    CHECK(vBufferSliceDistance(0, 64, 64.0f, VBufferDepthDistribution::Uniform) == doctest::Approx(0.5f));
    CHECK(vBufferSliceDistance(63, 64, 64.0f, VBufferDepthDistribution::Uniform) == doctest::Approx(63.5f));
    CHECK(vBufferSliceDistance(0, 1, 64.0f, VBufferDepthDistribution::Log) == doctest::Approx(32.0f));
    CHECK(vBufferSliceDistance(0, 64, 64.0f, VBufferDepthDistribution::Log) <
          vBufferSliceDistance(0, 64, 64.0f, VBufferDepthDistribution::Uniform));
    CHECK(vBufferSliceDistance(63, 64, 64.0f, VBufferDepthDistribution::Log) < 64.0f);

    float previous = -1.0f;
    for (uint32_t slice = 0; slice < 64; ++slice) {
        const float distance = vBufferSliceDistance(slice, 64, 64.0f, VBufferDepthDistribution::Log);
        CHECK(distance > previous);
        previous = distance;
    }
    CHECK(vBufferSliceDistance(0, 0, 64.0f, VBufferDepthDistribution::Uniform) == 0.0f);
    CHECK(vBufferSliceDistance(0, 64, 0.0f, VBufferDepthDistribution::Uniform) == 0.0f);
}

TEST_CASE("vBuffer reconstruction handles perspective divide") {
    const Mat4 identity = Mat4::identity();
    const Vec3 center = reconstructWorldPosition(identity, Vec2(0.5f, 0.5f), 2.0f);
    CHECK(center.x == doctest::Approx(0.0f));
    CHECK(center.y == doctest::Approx(0.0f));
    CHECK(center.z == doctest::Approx(2.0f));

    const Vec3 direction = vBufferRayDirection(identity, Vec3(0.0f, 0.0f, 0.0f), Vec2(0.0f, 0.0f));
    CHECK(direction.z == doctest::Approx(1.0f));
}

TEST_CASE("vBuffer surface history rejects depth and normal discontinuities") {
    const Vec3 normal = Vec3(0.0f, 0.0f, 1.0f);
    CHECK(fogVBufferSurfaceHistoryMatches(10.0f, normal, 10.1f, normal));
    CHECK(fogVBufferSurfaceHistoryMatches(1.0f, normal, 1.04f, normal));
    CHECK_FALSE(fogVBufferSurfaceHistoryMatches(10.0f, normal, 10.5f, normal));
    CHECK_FALSE(fogVBufferSurfaceHistoryMatches(10.0f, normal, 10.0f, Vec3(1.0f, 0.0f, 0.0f)));
    CHECK_FALSE(fogVBufferSurfaceHistoryMatches(10.0f, normal, 10.0f, Vec3(0.0f, 0.0f, -1.0f)));
}

TEST_CASE("fog area light CPU reference clamps to rectangle and tube") {
    const Vec3 center(0.0f, 2.0f, 0.0f);
    const Vec3 right(1.0f, 0.0f, 0.0f);
    const Vec3 up(0.0f, 1.0f, 0.0f);

    const FogAreaLightSample rectangle =
        sampleFogAreaLight(center, right, 1.0f, up, 0.5f, false, 10.0f, Vec3(0.0f, 1.0f, 2.0f));
    CHECK(rectangle.distanceSquared == doctest::Approx(4.25f));
    CHECK(rectangle.direction.x == doctest::Approx(0.0f));
    CHECK(rectangle.direction.y == doctest::Approx(0.2425356f));
    CHECK(rectangle.direction.z == doctest::Approx(-0.9701425f));
    CHECK(rectangle.attenuation > 0.0f);

    const FogAreaLightSample clamped =
        sampleFogAreaLight(center, right, 0.25f, up, 0.25f, false, 10.0f, Vec3(2.0f, 2.0f, 0.0f));
    CHECK(clamped.direction.x == doctest::Approx(-1.0f));
    CHECK(clamped.direction.y == doctest::Approx(0.0f));

    const FogAreaLightSample tube =
        sampleFogAreaLight(center, right, 0.5f, up, 0.5f, true, 10.0f, Vec3(-1.0f, 2.0f, 0.0f));
    CHECK(tube.direction.x == doctest::Approx(1.0f));
    CHECK(tube.direction.y == doctest::Approx(0.0f));
    CHECK(tube.attenuation > 0.0f);

    const FogAreaLightSample outsideRange =
        sampleFogAreaLight(center, right, 1.0f, up, 1.0f, false, 1.0f, Vec3(0.0f, 2.0f, 10.0f));
    CHECK(outsideRange.attenuation == doctest::Approx(0.0f));
}

TEST_CASE("vBuffer density evaluates height fog and local volumes") {
    VolumetricFogSettings settings;
    settings.enabled = true;
    settings.meanFreePath = 10.0f;
    settings.albedo = Vec3(0.5f, 0.25f, 0.125f);
    settings.baseHeight = 0.0f;
    settings.maximumHeight = 50.0f;
    settings.localVolumes = false;

    const FogVBufferSample base = evaluateFogVBufferDensity(settings, nullptr, 0, Vec3(0.0f, 0.0f, 0.0f), 0.0f);
    CHECK(base.extinction == doctest::Approx(0.1f));
    CHECK(base.scattering.x == doctest::Approx(0.05f));
    const FogVBufferSample elevated =
        evaluateFogVBufferDensity(settings, nullptr, 0, Vec3(0.0f, settings.scaleHeight(), 0.0f), 0.0f);
    CHECK(elevated.extinction == doctest::Approx(0.1f * std::exp(-1.0f)));

    LocalFogVolume volume;
    volume.center = Vec3(0.0f, 0.0f, 0.0f);
    volume.size = Vec3(8.0f, 8.0f, 8.0f);
    volume.albedo = Vec3(1.0f, 0.0f, 0.0f);
    volume.meanFreePath = 5.0f;
    volume.positiveFade = Vec3(0.1f, 0.1f, 0.1f);
    volume.negativeFade = Vec3(0.1f, 0.1f, 0.1f);
    volume.distanceFadeStart = 0.0f;
    volume.distanceFadeEnd = 1000.0f;
    settings.localVolumes = true;

    const FogVBufferSample inside =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(0.0f, 0.0f, 0.0f), 1.0f);
    CHECK(inside.extinction > base.extinction);
    CHECK(inside.scattering.x > base.scattering.x);
    const FogVBufferSample outside =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(6.0f, 0.0f, 0.0f), 1.0f);
    CHECK(outside.extinction == doctest::Approx(base.extinction));

    volume.enabled = false;
    const FogVBufferSample disabled =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(0.0f, 0.0f, 0.0f), 1.0f);
    CHECK(disabled.extinction == doctest::Approx(base.extinction));
}

TEST_CASE("vBuffer CPU density includes VFX fog volumes when local volumes are disabled") {
    VolumetricFogSettings settings;
    settings.enabled = true;
    settings.meanFreePath = 10.0f;
    settings.baseHeight = 0.0f;
    settings.localVolumes = false;
    settings.vfxFog = true;

    LocalFogVolume volume;
    volume.center = Vec3(0.0f, 0.0f, 0.0f);
    volume.size = Vec3(4.0f, 4.0f, 4.0f);
    volume.meanFreePath = 4.0f;
    volume.positiveFade = Vec3(0.1f, 0.1f, 0.1f);
    volume.negativeFade = Vec3(0.1f, 0.1f, 0.1f);
    volume.distanceFadeStart = 0.0f;
    volume.distanceFadeEnd = 1000.0f;

    const float base = settings.extinction();
    const FogVBufferSample inside =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(0.0f, 0.0f, 0.0f), 0.0f);
    CHECK(inside.extinction == doctest::Approx(base + volume.extinction()));
    const FogVBufferSample outside =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(4.0f, 0.0f, 0.0f), 0.0f);
    CHECK(outside.extinction == doctest::Approx(base));
}

TEST_CASE("vBuffer CPU density samples local fog mask") {
    VolumetricFogSettings settings;
    settings.enabled = true;
    settings.meanFreePath = 10.0f;
    settings.baseHeight = 0.0f;
    settings.localVolumes = true;

    LocalFogVolume volume;
    volume.center = Vec3(0.0f, 0.0f, 0.0f);
    volume.size = Vec3(8.0f, 8.0f, 8.0f);
    volume.meanFreePath = 5.0f;
    volume.positiveFade = Vec3(0.1f, 0.1f, 0.1f);
    volume.negativeFade = Vec3(0.1f, 0.1f, 0.1f);
    volume.distanceFadeStart = 0.0f;
    volume.distanceFadeEnd = 1000.0f;
    volume.maskImage = 0;
    volume.maskPlane = LocalFogMaskPlane::XZ;
    volume.maskIntensity = 1.0f;

    asset::ImageAsset mask;
    mask.width = 2;
    mask.height = 2;
    mask.format = gfx::TextureFormat::RGBA8;
    mask.pixels = {
        0,   0, 0, 255,
        64,  0, 0, 255,
        128, 0, 0, 255,
        255, 0, 0, 255,
    };

    const float base = settings.extinction();
    const float local = volume.extinction();
    const FogVBufferSample dark =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(-2.0f, 0.0f, -2.0f), 0.0f, &mask, 1);
    CHECK(dark.extinction == doctest::Approx(base));
    const FogVBufferSample bright =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(2.0f, 0.0f, 2.0f), 0.0f, &mask, 1);
    CHECK(bright.extinction == doctest::Approx(base + local));

    const FogVBufferSample center =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(0.0f, 0.0f, 0.0f), 0.0f, &mask, 1);
    const float bilinear = 447.0f / 1020.0f;
    CHECK(center.extinction == doctest::Approx(base + local * bilinear));

    volume.maskIntensity = 0.5f;
    const FogVBufferSample half =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(0.0f, 0.0f, 0.0f), 0.0f, &mask, 1);
    CHECK(half.extinction == doctest::Approx(base + local * (1.0f + (bilinear - 1.0f) * 0.5f)));

    volume.maskIntensity = 1.0f;
    volume.maskInvert = true;
    const FogVBufferSample inverted =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(0.0f, 0.0f, 0.0f), 0.0f, &mask, 1);
    CHECK(inverted.extinction == doctest::Approx(base + local * (1.0f - bilinear)));

    volume.maskImage = -1;
    const FogVBufferSample noMask =
        evaluateFogVBufferDensity(settings, &volume, 1, Vec3(0.0f, 0.0f, 0.0f), 0.0f, &mask, 1);
    CHECK(noMask.extinction == doctest::Approx(base + local));
}