#include "render/atmosphere/pbr_atmosphere.h"

#include "core/log.h"
#include "render/scene/render_scene.h"
#include "render/sky/environment_processor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace hbg::render {
namespace {

constexpr double kPi = 3.14159265358979323846;

struct Vec3d {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

Vec3d toVec3d(const Vec3& value) {
    return Vec3d{value.x, value.y, value.z};
}

Vec3d operator+(const Vec3d& lhs, const Vec3d& rhs) {
    return Vec3d{lhs.x + rhs.x, lhs.y + rhs.y, lhs.z + rhs.z};
}

Vec3d operator*(const Vec3d& value, double scalar) {
    return Vec3d{value.x * scalar, value.y * scalar, value.z * scalar};
}

Vec3d operator*(const Vec3d& lhs, const Vec3d& rhs) {
    return Vec3d{lhs.x * rhs.x, lhs.y * rhs.y, lhs.z * rhs.z};
}

double dot(const Vec3d& lhs, const Vec3d& rhs) {
    return lhs.x * rhs.x + lhs.y * rhs.y + lhs.z * rhs.z;
}

double length(const Vec3d& value) {
    return std::sqrt(dot(value, value));
}

Vec3d normalizeOr(const Vec3d& value, const Vec3d& fallback) {
    const double magnitude = length(value);
    return magnitude > 1.0e-12 ? value * (1.0 / magnitude) : fallback;
}

void setError(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
}

bool finiteOrFalse(float value) {
    return std::isfinite(value);
}

bool raySphere(const Vec3d& origin, const Vec3d& direction, double radius, double& nearDistance,
               double& farDistance) {
    const double b = dot(origin, direction);
    const double c = dot(origin, origin) - radius * radius;
    const double discriminant = b * b - c;
    if (discriminant < 0.0) {
        return false;
    }
    const double root = std::sqrt(discriminant);
    nearDistance = -b - root;
    farDistance = -b + root;
    return farDistance > 0.0;
}

double opticalDepth(const Vec3d& origin, const Vec3d& direction, double distance, double planetRadius,
                    double rayleighScaleHeight, double mieScaleHeight, uint32_t samples, double& rayleigh,
                    double& mie) {
    rayleigh = 0.0;
    mie = 0.0;
    if (distance <= 0.0 || samples == 0) {
        return 0.0;
    }
    const double step = distance / static_cast<double>(samples);
    for (uint32_t index = 0; index < samples; ++index) {
        const Vec3d position = origin + direction * ((static_cast<double>(index) + 0.5) * step);
        const double height = std::max(length(position) - planetRadius, 0.0);
        rayleigh += std::exp(-height / rayleighScaleHeight) * step;
        mie += std::exp(-height / mieScaleHeight) * step;
    }
    return distance;
}

bool sunVisible(const Vec3d& origin, const Vec3d& sunDirection, double planetRadius) {
    double nearDistance = 0.0;
    double farDistance = 0.0;
    if (!raySphere(origin, sunDirection, planetRadius, nearDistance, farDistance)) {
        return true;
    }
    return nearDistance <= 0.0;
}

double phaseRayleigh(double cosine) {
    return (3.0 / (16.0 * kPi)) * (1.0 + cosine * cosine);
}

double phaseMie(double cosine, double anisotropy) {
    const double g = anisotropy;
    const double g2 = g * g;
    const double denominator = std::max(1.0 + g2 - 2.0 * g * cosine, 1.0e-4);
    return (3.0 / (8.0 * kPi)) * ((1.0 - g2) * (1.0 + cosine * cosine)) /
           ((2.0 + g2) * std::pow(denominator, 1.5));
}

Vec3d sampleSky(const PbrAtmosphereSettings& settings, const Vec3d& sunDirection, const Vec3& viewDirection) {
    const double planetRadius = settings.planetRadiusKm;
    const double atmosphereRadius = planetRadius + settings.atmosphereHeightKm;
    const Vec3d origin{0.0, planetRadius + std::max(settings.cameraHeightKm, 0.0f), 0.0};
    const Vec3d direction = normalizeOr(toVec3d(viewDirection), Vec3d{0.0, 1.0, 0.0});

    double atmosphereNear = 0.0;
    double atmosphereFar = 0.0;
    if (!raySphere(origin, direction, atmosphereRadius, atmosphereNear, atmosphereFar) || atmosphereFar <= 0.0) {
        return {};
    }

    double viewDistance = atmosphereFar;
    double groundNear = 0.0;
    double groundFar = 0.0;
    if (raySphere(origin, direction, planetRadius, groundNear, groundFar) && groundNear > 0.0) {
        viewDistance = std::min(viewDistance, groundNear);
    }
    if (viewDistance <= 0.0) {
        return {};
    }

    const double rayleighScaleHeight = std::max(settings.rayleighScaleHeightKm, 0.01f);
    const double mieScaleHeight = std::max(settings.mieScaleHeightKm, 0.01f);
    const Vec3d rayleighScattering = toVec3d(settings.rayleighScattering);
    const double mieScattering = settings.mieScattering;
    const double sunIntensity = settings.sunIntensity;
    const uint32_t viewSamples = std::max(settings.viewSamples, 1u);
    const uint32_t lightSamples = std::max(settings.lightSamples, 1u);
    const double viewStep = viewDistance / static_cast<double>(viewSamples);
    const double cosine = std::clamp(dot(direction, sunDirection), -1.0, 1.0);
    const double rayleighPhase = phaseRayleigh(cosine);
    const double miePhase = phaseMie(cosine, std::clamp(static_cast<double>(settings.mieAnisotropy), -0.99, 0.99));

    Vec3d accumulated{};
    double viewRayleigh = 0.0;
    double viewMie = 0.0;
    for (uint32_t index = 0; index < viewSamples; ++index) {
        const double distance = (static_cast<double>(index) + 0.5) * viewStep;
        const Vec3d position = origin + direction * distance;
        const double height = std::max(length(position) - planetRadius, 0.0);
        const double densityRayleigh = std::exp(-height / rayleighScaleHeight);
        const double densityMie = std::exp(-height / mieScaleHeight);

        viewRayleigh += densityRayleigh * viewStep;
        viewMie += densityMie * viewStep;
        const Vec3d viewTransmittance{
            std::exp(-(rayleighScattering.x * viewRayleigh + mieScattering * viewMie)),
            std::exp(-(rayleighScattering.y * viewRayleigh + mieScattering * viewMie)),
            std::exp(-(rayleighScattering.z * viewRayleigh + mieScattering * viewMie))};

        double sunRayleigh = 0.0;
        double sunMie = 0.0;
        Vec3d sunTransmittance{};
        if (sunVisible(position, sunDirection, planetRadius)) {
            double sunNear = 0.0;
            double sunFar = 0.0;
            if (raySphere(position, sunDirection, atmosphereRadius, sunNear, sunFar) && sunFar > 0.0) {
                opticalDepth(position, sunDirection, sunFar, planetRadius, rayleighScaleHeight, mieScaleHeight,
                             lightSamples, sunRayleigh, sunMie);
                sunTransmittance = Vec3d{
                    std::exp(-(rayleighScattering.x * sunRayleigh + mieScattering * sunMie)),
                    std::exp(-(rayleighScattering.y * sunRayleigh + mieScattering * sunMie)),
                    std::exp(-(rayleighScattering.z * sunRayleigh + mieScattering * sunMie))};
            }
        }

        const Vec3d sunlight{
            viewTransmittance.x * sunTransmittance.x *
                (rayleighScattering.x * densityRayleigh * rayleighPhase + mieScattering * densityMie * miePhase) *
                sunIntensity * viewStep,
            viewTransmittance.y * sunTransmittance.y *
                (rayleighScattering.y * densityRayleigh * rayleighPhase + mieScattering * densityMie * miePhase) *
                sunIntensity * viewStep,
            viewTransmittance.z * sunTransmittance.z *
                (rayleighScattering.z * densityRayleigh * rayleighPhase + mieScattering * densityMie * miePhase) *
                sunIntensity * viewStep};
        accumulated = accumulated + sunlight;
    }
    return accumulated;
}

} // namespace

void sanitizePbrAtmosphereSettings(PbrAtmosphereSettings& settings) {
    settings.width = std::clamp(settings.width, 64u, 1024u);
    settings.height = std::clamp(settings.height, 32u, 512u);
    settings.viewSamples = std::clamp(settings.viewSamples, 8u, 128u);
    settings.lightSamples = std::clamp(settings.lightSamples, 2u, 64u);
    settings.planetRadiusKm = std::clamp(finiteOrFalse(settings.planetRadiusKm) ? settings.planetRadiusKm : 6360.0f,
                                         1000.0f, 100000.0f);
    settings.atmosphereHeightKm =
        std::clamp(finiteOrFalse(settings.atmosphereHeightKm) ? settings.atmosphereHeightKm : 100.0f, 1.0f, 1000.0f);
    settings.cameraHeightKm =
        std::clamp(finiteOrFalse(settings.cameraHeightKm) ? settings.cameraHeightKm : 0.1f, 0.0f,
                   settings.atmosphereHeightKm * 0.95f);
    settings.rayleighScaleHeightKm =
        std::clamp(finiteOrFalse(settings.rayleighScaleHeightKm) ? settings.rayleighScaleHeightKm : 8.0f, 0.01f,
                   1000.0f);
    settings.mieScaleHeightKm =
        std::clamp(finiteOrFalse(settings.mieScaleHeightKm) ? settings.mieScaleHeightKm : 1.2f, 0.01f, 1000.0f);
    const auto sanitizeCoefficient = [](float value, float fallback) {
        return std::clamp(finiteOrFalse(value) ? value : fallback, 0.0f, 10.0f);
    };
    settings.rayleighScattering = Vec3(sanitizeCoefficient(settings.rayleighScattering.x, 5.8e-3f),
                                       sanitizeCoefficient(settings.rayleighScattering.y, 13.5e-3f),
                                       sanitizeCoefficient(settings.rayleighScattering.z, 33.1e-3f));
    settings.mieScattering = sanitizeCoefficient(settings.mieScattering, 21.0e-3f);
    settings.mieAnisotropy =
        std::clamp(finiteOrFalse(settings.mieAnisotropy) ? settings.mieAnisotropy : 0.76f, -0.99f, 0.99f);
    settings.sunIntensity =
        std::clamp(finiteOrFalse(settings.sunIntensity) ? settings.sunIntensity : 20.0f, 0.0f, 1000.0f);
}

Vec3 primarySunDirection(const RenderScene& scene) {
    const Light* primary = nullptr;
    for (const Light& light : scene.lights) {
        if (light.type != LightType::Directional) {
            continue;
        }
        if (primary == nullptr || light.intensity > primary->intensity) {
            primary = &light;
        }
    }
    if (primary == nullptr) {
        return Vec3(0.3f, 0.6f, 0.2f);
    }
    const Vec3 forward = normalize(transformDirection(primary->world, Vec3(0.0f, 0.0f, 1.0f)));
    if (length(forward) < 0.5f) {
        return Vec3(0.3f, 0.6f, 0.2f);
    }
    return normalize(Vec3(-forward.x, -forward.y, -forward.z));
}

bool renderPbrAtmosphereSky(const PbrAtmosphereSettings& input, const Vec3& sunDirection, asset::ImageAsset& image,
                            std::string* error) {
    PbrAtmosphereSettings settings = input;
    sanitizePbrAtmosphereSettings(settings);
    const Vec3 normalizedSun = normalize(sunDirection);
    if (!std::isfinite(normalizedSun.x) || !std::isfinite(normalizedSun.y) || !std::isfinite(normalizedSun.z) ||
        length(normalizedSun) < 0.5f) {
        setError(error, "PBR atmosphere sun direction is invalid");
        return false;
    }

    image = {};
    image.name = "pbrAtmosphere";
    image.width = settings.width;
    image.height = settings.height;
    image.format = gfx::TextureFormat::RGBA32F;
    image.pixels.resize(static_cast<std::size_t>(settings.width) * settings.height * 4u * sizeof(float));
    float* output = reinterpret_cast<float*>(image.pixels.data());
    const Vec3d sun = toVec3d(normalizedSun);

    for (uint32_t y = 0; y < settings.height; ++y) {
        for (uint32_t x = 0; x < settings.width; ++x) {
            const Vec2 uv((static_cast<float>(x) + 0.5f) / static_cast<float>(settings.width),
                          (static_cast<float>(y) + 0.5f) / static_cast<float>(settings.height));
            const Vec3 direction = EnvironmentProcessor::equirectToDirection(uv);
            const Vec3d color = sampleSky(settings, sun, direction);
            const std::size_t offset = (static_cast<std::size_t>(y) * settings.width + x) * 4u;
            output[offset + 0] = static_cast<float>(std::isfinite(color.x) ? color.x : 0.0);
            output[offset + 1] = static_cast<float>(std::isfinite(color.y) ? color.y : 0.0);
            output[offset + 2] = static_cast<float>(std::isfinite(color.z) ? color.z : 0.0);
            output[offset + 3] = 1.0f;
        }
    }
    return true;
}

} // namespace hbg::render