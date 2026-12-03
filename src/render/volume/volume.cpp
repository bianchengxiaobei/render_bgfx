#include "render/volume/volume.h"

#include <algorithm>
#include <cmath>

namespace hbg::render {
namespace {

constexpr float kMinVolumeExtent = 1.0e-3f;
constexpr float kDegreesToRadians = 0.01745329251994329577f;

float finiteOr(float value, float fallback) {
    return std::isfinite(value) ? value : fallback;
}

Vec3 finiteOr(const Vec3& value, const Vec3& fallback) {
    return Vec3(finiteOr(value.x, fallback.x), finiteOr(value.y, fallback.y), finiteOr(value.z, fallback.z));
}

Mat4 rotationDegrees(const Vec3& rotation) {
    const float x = rotation.x * kDegreesToRadians;
    const float y = rotation.y * kDegreesToRadians;
    const float z = rotation.z * kDegreesToRadians;
    const float cx = std::cos(x);
    const float sx = std::sin(x);
    const float cy = std::cos(y);
    const float sy = std::sin(y);
    const float cz = std::cos(z);
    const float sz = std::sin(z);

    Mat4 rotationX = Mat4::identity();
    rotationX[5] = cx;
    rotationX[6] = sx;
    rotationX[9] = -sx;
    rotationX[10] = cx;

    Mat4 rotationY = Mat4::identity();
    rotationY[0] = cy;
    rotationY[2] = -sy;
    rotationY[8] = sy;
    rotationY[10] = cy;

    Mat4 rotationZ = Mat4::identity();
    rotationZ[0] = cz;
    rotationZ[1] = sz;
    rotationZ[4] = -sz;
    rotationZ[5] = cz;

    return rotationZ * rotationY * rotationX;
}

Vec3 inverseRotate(const Mat4& matrix, const Vec3& direction) {
    return Vec3(matrix[0] * direction.x + matrix[1] * direction.y + matrix[2] * direction.z,
                matrix[4] * direction.x + matrix[5] * direction.y + matrix[6] * direction.z,
                matrix[8] * direction.x + matrix[9] * direction.y + matrix[10] * direction.z);
}

Vec3 halfExtents(const RenderVolume& volume) {
    return Vec3(std::max(volume.size.x * 0.5f, kMinVolumeExtent),
                std::max(volume.size.y * 0.5f, kMinVolumeExtent),
                std::max(volume.size.z * 0.5f, kMinVolumeExtent));
}

} // namespace

void sanitizeRenderVolume(RenderVolume& volume) {
    volume.priority = finiteOr(volume.priority, 0.0f);
    volume.blendDistance = std::max(finiteOr(volume.blendDistance, 0.0f), 0.0f);
    volume.weight = std::clamp(finiteOr(volume.weight, 1.0f), 0.0f, 1.0f);
    volume.center = finiteOr(volume.center, Vec3(0.0f, 0.0f, 0.0f));
    volume.rotation = finiteOr(volume.rotation, Vec3(0.0f, 0.0f, 0.0f));
    volume.size = finiteOr(volume.size, Vec3(1.0f, 1.0f, 1.0f));
    volume.size = Vec3(std::max(std::abs(volume.size.x), kMinVolumeExtent),
                       std::max(std::abs(volume.size.y), kMinVolumeExtent),
                       std::max(std::abs(volume.size.z), kMinVolumeExtent));
}

float volumeClosestDistanceSqr(const RenderVolume& volume, const Vec3& point) {
    const Mat4 rotation = rotationDegrees(volume.rotation);
    const Vec3 extents = halfExtents(volume);
    const Vec3 offset = point - volume.center;
    const Vec3 local = inverseRotate(rotation, offset);

    if (volume.shape == VolumeShape::Sphere) {
        const Vec3 normalized(local.x / extents.x, local.y / extents.y, local.z / extents.z);
        const float radial = length(normalized);
        if (radial <= 1.0f || radial <= 1.0e-8f) {
            return 0.0f;
        }
        const Vec3 closestNormalized = normalized * (1.0f / radial);
        const Vec3 closestLocal(closestNormalized.x * extents.x, closestNormalized.y * extents.y,
                                closestNormalized.z * extents.z);
        const Vec3 closestWorld = volume.center + transformDirection(rotation, closestLocal);
        const Vec3 delta = point - closestWorld;
        return dot(delta, delta);
    }

    const Vec3 clamped(std::clamp(local.x, -extents.x, extents.x), std::clamp(local.y, -extents.y, extents.y),
                       std::clamp(local.z, -extents.z, extents.z));
    const Vec3 delta = local - clamped;
    if (delta == Vec3(0.0f, 0.0f, 0.0f)) {
        return 0.0f;
    }
    // Rotation is orthonormal so the local-space distance equals the world-space distance.
    return dot(delta, delta);
}

const char* volumeShapeName(VolumeShape shape) {
    switch (shape) {
    case VolumeShape::Box:
        return "box";
    case VolumeShape::Sphere:
        return "sphere";
    }
    return "box";
}

} // namespace hbg::render