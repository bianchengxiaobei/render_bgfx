#pragma once

#include "core/math.h"
#include "render/volume/volume_profile.h"

#include <cstdint>
#include <memory>
#include <string>

namespace hbg::render {

// Mirrors UnityEngine.Rendering.VolumeShape for the collider types we support.
enum class VolumeShape : uint8_t {
    Box,
    Sphere,
};

// Mirrors UnityEngine.Rendering.Volume (minus ScriptableObject/physics dependencies).
// `size` is the full extent, matching LocalFogVolume: box half extents = size * 0.5,
// sphere radii = size * 0.5 (ellipsoid).
struct RenderVolume {
    std::string name;
    bool enabled = true;
    bool isGlobal = false;
    float priority = 0.0f;
    float blendDistance = 0.0f;
    float weight = 1.0f;
    uint32_t layerMask = 0xffffffffu;
    VolumeShape shape = VolumeShape::Box;
    Vec3 center{0.0f, 0.0f, 0.0f};
    Vec3 rotation{0.0f, 0.0f, 0.0f};
    Vec3 size{1.0f, 1.0f, 1.0f};
    std::shared_ptr<const VolumeProfile> profile;

    bool influences(float weightValue) const { return enabled && profile != nullptr && weightValue > 0.0f; }
};

void sanitizeRenderVolume(RenderVolume& volume);

// Squared distance from `point` to the closest point on the volume (0 when inside).
// Mirrors Collider.ClosestPoint + VolumeManager's squared-distance blend math.
float volumeClosestDistanceSqr(const RenderVolume& volume, const Vec3& point);

const char* volumeShapeName(VolumeShape shape);

} // namespace hbg::render