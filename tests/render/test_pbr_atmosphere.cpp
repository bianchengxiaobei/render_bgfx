#include "render/atmosphere/pbr_atmosphere.h"
#include "render/scene/render_scene.h"

#include <doctest/doctest.h>

#include <cmath>
#include <limits>

namespace {

double imageLuminance(const hbg::asset::ImageAsset& image) {
    const auto* pixels = reinterpret_cast<const float*>(image.pixels.data());
    double luminance = 0.0;
    for (std::size_t index = 0; index + 3 < image.pixels.size() / sizeof(float); index += 4) {
        luminance += 0.2126 * pixels[index] + 0.7152 * pixels[index + 1] + 0.0722 * pixels[index + 2];
    }
    return luminance;
}

hbg::Vec3 sunDirection(float height, float forward) {
    return hbg::normalize(hbg::Vec3(0.0f, height, forward));
}

} // namespace

TEST_CASE("PBR atmosphere settings sanitize") {
    hbg::render::PbrAtmosphereSettings settings;
    settings.width = 1;
    settings.height = 1;
    settings.viewSamples = 1;
    settings.lightSamples = 1;
    settings.planetRadiusKm = -1.0f;
    settings.atmosphereHeightKm = -1.0f;
    settings.cameraHeightKm = 200.0f;
    settings.rayleighScaleHeightKm = -1.0f;
    settings.mieScaleHeightKm = -1.0f;
    settings.rayleighScattering = hbg::Vec3(-1.0f, std::numeric_limits<float>::infinity(), 100.0f);
    settings.mieScattering = -1.0f;
    settings.mieAnisotropy = 4.0f;
    settings.sunIntensity = -5.0f;

    hbg::render::sanitizePbrAtmosphereSettings(settings);

    CHECK(settings.width == 64);
    CHECK(settings.height == 32);
    CHECK(settings.viewSamples == 8);
    CHECK(settings.lightSamples == 2);
    CHECK(settings.planetRadiusKm == doctest::Approx(1000.0f));
    CHECK(settings.atmosphereHeightKm == doctest::Approx(1.0f));
    CHECK(settings.cameraHeightKm <= settings.atmosphereHeightKm);
    CHECK(settings.rayleighScaleHeightKm == doctest::Approx(0.01f));
    CHECK(settings.mieScaleHeightKm == doctest::Approx(0.01f));
    CHECK(settings.rayleighScattering.x == doctest::Approx(0.0f));
    CHECK(settings.rayleighScattering.y == doctest::Approx(13.5e-3f));
    CHECK(settings.rayleighScattering.z == doctest::Approx(10.0f));
    CHECK(settings.mieScattering == doctest::Approx(0.0f));
    CHECK(settings.mieAnisotropy == doctest::Approx(0.99f));
    CHECK(settings.sunIntensity == doctest::Approx(0.0f));
}

TEST_CASE("PBR atmosphere sky is finite and follows the sun") {
    hbg::render::PbrAtmosphereSettings settings;
    settings.width = 64;
    settings.height = 32;
    settings.viewSamples = 8;
    settings.lightSamples = 4;

    hbg::asset::ImageAsset daylight;
    std::string error;
    REQUIRE(hbg::render::renderPbrAtmosphereSky(settings, sunDirection(0.9f, 0.4f), daylight, &error));
    CHECK(daylight.valid());
    CHECK(daylight.format == hbg::gfx::TextureFormat::RGBA32F);
    CHECK(daylight.pixels.size() == static_cast<std::size_t>(settings.width) * settings.height * 4u * sizeof(float));

    const auto* pixels = reinterpret_cast<const float*>(daylight.pixels.data());
    bool finite = true;
    bool alpha = true;
    for (std::size_t index = 0; index + 3 < daylight.pixels.size() / sizeof(float); index += 4) {
        finite = finite && std::isfinite(pixels[index]) && std::isfinite(pixels[index + 1]) &&
                 std::isfinite(pixels[index + 2]);
        alpha = alpha && pixels[index + 3] == 1.0f;
    }
    CHECK(finite);
    CHECK(alpha);

    hbg::asset::ImageAsset night;
    REQUIRE(hbg::render::renderPbrAtmosphereSky(settings, sunDirection(-0.9f, 0.4f), night, &error));
    CHECK(imageLuminance(daylight) > imageLuminance(night));
}

TEST_CASE("PBR atmosphere uses the brightest directional light") {
    hbg::render::RenderScene scene;
    hbg::render::Light dim;
    dim.type = hbg::render::LightType::Directional;
    dim.intensity = 1.0f;
    dim.world = hbg::Mat4::identity();
    hbg::render::Light bright;
    bright.type = hbg::render::LightType::Directional;
    bright.intensity = 4.0f;
    bright.world = hbg::Mat4::identity();
    scene.lights = {dim, bright};

    const hbg::Vec3 sun = hbg::render::primarySunDirection(scene);
    CHECK(sun.x == doctest::Approx(0.0f));
    CHECK(sun.y == doctest::Approx(0.0f));
    CHECK(sun.z == doctest::Approx(-1.0f));
}