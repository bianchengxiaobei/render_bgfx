#pragma once

#include "core/math.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace hbg::render {

constexpr std::size_t kMaxReflectionProbes = 16;
constexpr std::size_t kMaxResidentReflectionProbes = 8;
constexpr std::size_t kMaxActiveReflectionProbes = 4;
constexpr std::size_t kProbeCaptureFaceCount = 6;

enum class ReflectionProbeProxyShape : uint8_t {
    Box,
    Sphere,
};

// Mirrors HDProbe's capture source: static baked cubemap/equirect vs realtime capture.
enum class ReflectionProbeMode : uint8_t {
    Static,
    Realtime,
};

struct ReflectionProbe {
    std::string name;
    int image = -1;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 rotation{0.0f, 0.0f, 0.0f};
    Vec3 boxExtents{1.0f, 1.0f, 1.0f};
    ReflectionProbeProxyShape proxyShape = ReflectionProbeProxyShape::Box;
    ReflectionProbeMode mode = ReflectionProbeMode::Static;
    float blendDistance = 0.1f;
    float intensity = 1.0f;
    // HDProbe lighting settings (HDProbe.cs:730-740).
    int importance = 1;
    float weight = 1.0f;
    float fadeDistance = 0.0f;
    bool enabled = true;
};

Mat4 probeRotation(const Vec3& rotationDegrees);
Mat4 probeToWorld(const ReflectionProbe& probe);
Mat4 probeWorldToProbe(const ReflectionProbe& probe);
float probeInfluenceWeight(const ReflectionProbe& probe, const Vec3& worldPosition);
bool probeContainsWorld(const ReflectionProbe& probe, const Vec3& worldPosition);
// HDRP HDUtils.ComputeWeightedLinearFadeDistance: 1 until 90% of fadeDistance, 0 at fadeDistance,
// multiplied by `weight`. Returns 1 for fadeDistance <= 0.
float probeFadeWeight(const ReflectionProbe& probe, const Vec3& cameraPosition);
void sanitizeReflectionProbe(ReflectionProbe& probe);
std::array<int, static_cast<std::size_t>(kMaxActiveReflectionProbes)>
selectReflectionProbes(const std::vector<ReflectionProbe>& probes, const Vec3& cameraPosition);
std::vector<int> selectResidentProbes(const std::vector<ReflectionProbe>& probes,
                                      const Vec3* cameraPosition, std::size_t limit);

// Realtime probe capture: cube face order matches EnvironmentProcessor's
// horizontal cubemap strip (+X, -X, +Y, -Y, +Z, -Z).
Vec3 probeCaptureFaceForward(std::size_t face);
Vec3 probeCaptureFaceUp(std::size_t face);
Mat4 probeCaptureFaceWorld(std::size_t face, const Vec3& position);

} // namespace hbg::render
