#include "render/atmosphere/fog_voxelization.h"

#include "asset/texture_loader.h"

#include <algorithm>
#include <cmath>

namespace hbg::render {
namespace {

constexpr float kLogDepthCurve = 4.0f;

float finiteOr(float value, float fallback) {
    return std::isfinite(value) ? value : fallback;
}

float sampleFogMask(const asset::ImageAsset& image, const Vec2& uv) {
    if (!image.valid() || image.format != gfx::TextureFormat::RGBA8 || image.layers != 1 || image.depth != 1) {
        return 1.0f;
    }

    const float sourceX = uv.x * static_cast<float>(image.width) - 0.5f;
    const float sourceY = uv.y * static_cast<float>(image.height) - 0.5f;
    const float clampedX = std::clamp(sourceX, 0.0f, static_cast<float>(image.width - 1u));
    const float clampedY = std::clamp(sourceY, 0.0f, static_cast<float>(image.height - 1u));
    const uint32_t x0 = static_cast<uint32_t>(std::floor(clampedX));
    const uint32_t y0 = static_cast<uint32_t>(std::floor(clampedY));
    const uint32_t x1 = std::min(x0 + 1u, image.width - 1u);
    const uint32_t y1 = std::min(y0 + 1u, image.height - 1u);
    const float tx = clampedX - static_cast<float>(x0);
    const float ty = clampedY - static_cast<float>(y0);
    const auto read = [&image](uint32_t x, uint32_t y) {
        return static_cast<float>(image.pixels[(static_cast<std::size_t>(y) * image.width + x) * 4u]) / 255.0f;
    };
    const float low = read(x0, y0) * (1.0f - tx) + read(x1, y0) * tx;
    const float high = read(x0, y1) * (1.0f - tx) + read(x1, y1) * tx;
    return low * (1.0f - ty) + high * ty;
}

Vec2 localFogMaskUv(const LocalFogVolume& volume, const Vec3& local) {
    Vec2 maskUv;
    switch (volume.maskPlane) {
    case LocalFogMaskPlane::XY:
        maskUv = Vec2(local.x, local.y);
        break;
    case LocalFogMaskPlane::YZ:
        maskUv = Vec2(local.y, local.z);
        break;
    case LocalFogMaskPlane::XZ:
    default:
        maskUv = Vec2(local.x, local.z);
        break;
    }
    maskUv = Vec2(maskUv.x * 0.5f + 0.5f, maskUv.y * 0.5f + 0.5f);
    maskUv = Vec2(maskUv.x * volume.maskTiling.x + volume.maskScroll.x,
                  maskUv.y * volume.maskTiling.y + volume.maskScroll.y);
    maskUv = Vec2(maskUv.x - std::floor(maskUv.x), maskUv.y - std::floor(maskUv.y));
    return maskUv;
}

} // namespace

float vBufferSliceDistance(uint32_t slice, uint32_t sliceCount, float depthExtent,
                           VBufferDepthDistribution distribution) {
    const float extent = std::max(finiteOr(depthExtent, 0.0f), 0.0f);
    if (sliceCount == 0 || extent <= 0.0f) {
        return 0.0f;
    }
    if (sliceCount == 1) {
        return extent * 0.5f;
    }

    const uint32_t clampedSlice = std::min(slice, sliceCount - 1);
    const float normalized = (static_cast<float>(clampedSlice) + 0.5f) / static_cast<float>(sliceCount);
    if (distribution == VBufferDepthDistribution::Uniform) {
        return normalized * extent;
    }

    const float curve = std::exp2(kLogDepthCurve);
    return extent * (std::exp2(kLogDepthCurve * normalized) - 1.0f) / (curve - 1.0f);
}

FogAreaLightSample sampleFogAreaLight(const Vec3& center, const Vec3& right, float halfWidth,
                                     const Vec3& up, float halfHeight, bool tube, float range,
                                     const Vec3& samplePosition) {
    FogAreaLightSample result;
    const float width = std::max(finiteOr(halfWidth, 0.0f), 0.0f);
    const float height = std::max(finiteOr(halfHeight, 0.0f), 0.0f);
    if (width <= 1.0e-6f || (!tube && height <= 1.0e-6f)) {
        return result;
    }

    const Vec3 rightDirection = normalize(right);
    const Vec3 upDirection = normalize(up);
    if (dot(rightDirection, rightDirection) <= 1.0e-8f || (!tube && dot(upDirection, upDirection) <= 1.0e-8f)) {
        return result;
    }

    const Vec3 offset = samplePosition - center;
    Vec3 closest = center + rightDirection * std::clamp(dot(offset, rightDirection), -width, width);
    if (!tube) {
        closest = closest + upDirection * std::clamp(dot(offset, upDirection), -height, height);
    }
    const Vec3 toLight = closest - samplePosition;
    const float distanceSquared = std::max(dot(toLight, toLight), 1.0e-4f);
    const float area = tube ? 2.0f * width : 4.0f * width * height;
    const float areaFactor = std::clamp(area / std::max(area + distanceSquared, 1.0e-6f), 0.0f, 1.0f);
    const float rangeSquared = std::max(finiteOr(range, 0.0f) * finiteOr(range, 0.0f), 1.0e-4f);
    const float distanceRatioSquared = distanceSquared / rangeSquared;
    const float window = std::max(1.0f - distanceRatioSquared * distanceRatioSquared, 0.0f);
    result.direction = normalize(toLight);
    result.distanceSquared = distanceSquared;
    result.attenuation = (window * window) / distanceSquared * areaFactor;
    return result;
}

Vec3 reconstructWorldPosition(const Mat4& invViewProj, const Vec2& uv, float rawDepth) {
    const float ndcX = uv.x * 2.0f - 1.0f;
    const float ndcY = uv.y * 2.0f - 1.0f;
    const float* matrix = invViewProj.values.data();
    const float x = matrix[0] * ndcX + matrix[4] * ndcY + matrix[8] * rawDepth + matrix[12];
    const float y = matrix[1] * ndcX + matrix[5] * ndcY + matrix[9] * rawDepth + matrix[13];
    const float z = matrix[2] * ndcX + matrix[6] * ndcY + matrix[10] * rawDepth + matrix[14];
    const float w = matrix[3] * ndcX + matrix[7] * ndcY + matrix[11] * rawDepth + matrix[15];
    if (std::abs(w) <= 1.0e-8f) {
        return Vec3(0.0f, 0.0f, 0.0f);
    }
    const float rcpW = 1.0f / w;
    return Vec3(x * rcpW, y * rcpW, z * rcpW);
}

Vec3 vBufferRayDirection(const Mat4& invViewProj, const Vec3& cameraPosition, const Vec2& ndc) {
    const Vec2 uv(ndc.x * 0.5f + 0.5f, ndc.y * 0.5f + 0.5f);
    const Vec3 farPosition = reconstructWorldPosition(invViewProj, uv, 1.0f);
    return normalize(farPosition - cameraPosition);
}

bool fogVBufferSurfaceHistoryMatches(float currentDistance, const Vec3& currentNormal, float previousDistance,
                                     const Vec3& previousNormal) {
    constexpr float kRelativeDepthTolerance = 0.02f;
    constexpr float kAbsoluteDepthTolerance = 0.05f;
    constexpr float kNormalThreshold = 0.9f;
    const float tolerance =
        std::max(kAbsoluteDepthTolerance, kRelativeDepthTolerance * std::max(std::abs(currentDistance), 1.0f));
    return std::abs(currentDistance - previousDistance) <= tolerance &&
           dot(normalize(currentNormal), normalize(previousNormal)) >= kNormalThreshold;
}

FogVBufferSample evaluateFogVBufferDensity(const VolumetricFogSettings& settings, const LocalFogVolume* volumes,
                                           std::size_t volumeCount, const Vec3& worldPosition,
                                           float cameraDistance, const asset::ImageAsset* maskImages,
                                           std::size_t maskImageCount) {
    FogVBufferSample result;
    if (!settings.active()) {
        return result;
    }

    const float scaleHeight = std::max(settings.scaleHeight(), 0.01f);
    const float height = std::max(worldPosition.y - settings.baseHeight, 0.0f);
    const float heightMultiplier = std::exp(-height / scaleHeight);
    const float globalExtinction = settings.extinction() * heightMultiplier;
    result.extinction = globalExtinction;
    result.scattering = settings.albedo * globalExtinction;

    if ((!settings.localVolumes && !settings.vfxFog) || volumes == nullptr) {
        return result;
    }

    const float distance = std::max(finiteOr(cameraDistance, 0.0f), 0.0f);
    for (std::size_t index = 0; index < volumeCount; ++index) {
        const LocalFogVolume& volume = volumes[index];
        if (!volume.enabled) {
            continue;
        }
        const float fade = localFogFalloff(volume, worldPosition, distance);
        if (fade <= 0.0f) {
            continue;
        }

        float mask = 1.0f;
        if (volume.maskIntensity > 0.0f && maskImages != nullptr && volume.maskImage >= 0 &&
            static_cast<std::size_t>(volume.maskImage) < maskImageCount) {
            mask = sampleFogMask(maskImages[static_cast<std::size_t>(volume.maskImage)],
                                 localFogMaskUv(volume, localFogNormalizedPosition(volume, worldPosition)));
            mask = 1.0f + (mask - 1.0f) * std::clamp(volume.maskIntensity, 0.0f, 1.0f);
            if (volume.maskInvert) {
                mask = 1.0f - mask;
            }
            mask = std::clamp(mask, 0.0f, 1.0f);
        }

        const float density = fade * mask;
        result.extinction += volume.extinction() * density;
        result.scattering = result.scattering + volume.scattering() * density;
    }
    return result;
}

} // namespace hbg::render