#include "render/scene/reflection_probe.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace hbg::render {
namespace {

constexpr float kDegreesToRadians = 3.14159265358979323846f / 180.0f;
constexpr float kMinimumExtent = 1.0e-4f;
constexpr float kMinimumBlend = 1.0e-4f;

} // namespace

Mat4 probeRotation(const Vec3& rotationDegrees) {
    const float x = rotationDegrees.x * kDegreesToRadians;
    const float y = rotationDegrees.y * kDegreesToRadians;
    const float z = rotationDegrees.z * kDegreesToRadians;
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

Mat4 probeToWorld(const ReflectionProbe& probe) {
    Mat4 matrix = probeRotation(probe.rotation);
    matrix[12] = probe.position.x;
    matrix[13] = probe.position.y;
    matrix[14] = probe.position.z;
    return matrix;
}

Mat4 probeWorldToProbe(const ReflectionProbe& probe) {
    return inverse(probeToWorld(probe));
}

float probeInfluenceWeight(const ReflectionProbe& probe, const Vec3& worldPosition) {
    const Vec3 local = transformPoint(probeWorldToProbe(probe), worldPosition);
    const Vec3 extents(std::max(std::abs(probe.boxExtents.x), kMinimumExtent),
                       std::max(std::abs(probe.boxExtents.y), kMinimumExtent),
                       std::max(std::abs(probe.boxExtents.z), kMinimumExtent));
    const Vec3 distanceToFace(extents.x - std::abs(local.x), extents.y - std::abs(local.y),
                              extents.z - std::abs(local.z));
    const float faceDistance = std::min(distanceToFace.x, std::min(distanceToFace.y, distanceToFace.z));
    if (faceDistance <= 0.0f) {
        return 0.0f;
    }
    return std::clamp(faceDistance / std::max(probe.blendDistance, kMinimumBlend), 0.0f, 1.0f);
}

bool probeContainsWorld(const ReflectionProbe& probe, const Vec3& worldPosition) {
    return probeInfluenceWeight(probe, worldPosition) > 0.0f;
}

float probeFadeWeight(const ReflectionProbe& probe, const Vec3& cameraPosition) {
    const float weight = std::max(probe.weight, 0.0f);
    const float fadeDistance = std::max(probe.fadeDistance, 0.0f);
    if (fadeDistance <= 0.0f) {
        return weight;
    }

    // HDUtils.GetScaleAndBiasForLinearDistanceFade: fade starts at 90% of fadeDistance.
    const float distanceToCamera = length(cameraPosition - probe.position);
    const float distanceFadeNear = 0.9f * fadeDistance;
    const float denominator = std::max(fadeDistance - distanceFadeNear, 1.0e-6f);
    const float scale = 1.0f / denominator;
    const float bias = -distanceFadeNear / denominator;
    return (1.0f - std::clamp(distanceToCamera * scale + bias, 0.0f, 1.0f)) * weight;
}

void sanitizeReflectionProbe(ReflectionProbe& probe) {
    probe.importance = std::clamp(probe.importance, 0, 32767);
    probe.weight = std::max(probe.weight, 0.0f);
    probe.fadeDistance = std::max(probe.fadeDistance, 0.0f);
    probe.blendDistance = std::max(probe.blendDistance, 0.0f);
    probe.intensity = std::max(probe.intensity, 0.0f);
    probe.boxExtents = Vec3(std::max(std::abs(probe.boxExtents.x), kMinimumExtent),
                            std::max(std::abs(probe.boxExtents.y), kMinimumExtent),
                            std::max(std::abs(probe.boxExtents.z), kMinimumExtent));
}

std::array<int, kMaxActiveReflectionProbes>
selectReflectionProbes(const std::vector<ReflectionProbe>& probes, const Vec3& cameraPosition) {
    std::array<int, kMaxActiveReflectionProbes> selected;
    selected.fill(-1);
    struct Candidate {
        int importance = 0;
        float distanceSqr = 0.0f;
        int index = -1;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(std::min(probes.size(), kMaxReflectionProbes));

    for (std::size_t index = 0; index < probes.size() && index < kMaxReflectionProbes; ++index) {
        const ReflectionProbe& probe = probes[index];
        if (!probe.enabled || probe.image < 0 || !probeContainsWorld(probe, cameraPosition) ||
            probeFadeWeight(probe, cameraPosition) <= 0.0f) {
            continue;
        }
        const Vec3 local = transformPoint(probeWorldToProbe(probe), cameraPosition);
        candidates.push_back({probe.importance, dot(local, local), static_cast<int>(index)});
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& lhs, const Candidate& rhs) {
        if (lhs.importance != rhs.importance) {
            return lhs.importance > rhs.importance;
        }
        if (lhs.distanceSqr != rhs.distanceSqr) {
            return lhs.distanceSqr < rhs.distanceSqr;
        }
        return lhs.index < rhs.index;
    });

    for (std::size_t index = 0; index < candidates.size() && index < selected.size(); ++index) {
        selected[index] = candidates[index].index;
    }
    return selected;
}


std::vector<int> selectResidentProbes(const std::vector<ReflectionProbe>& probes,
                                      const Vec3* cameraPosition, std::size_t limit) {
    struct Candidate {
        int importance = 0;
        float distanceSqr = 0.0f;
        int index = -1;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(std::min(probes.size(), kMaxReflectionProbes));
    for (std::size_t index = 0; index < probes.size() && index < kMaxReflectionProbes; ++index) {
        const ReflectionProbe& probe = probes[index];
        if (!probe.enabled || probe.image < 0 || probe.weight <= 0.0f) {
            continue;
        }
        float distanceSqr = 0.0f;
        if (cameraPosition != nullptr) {
            if (!probeContainsWorld(probe, *cameraPosition) ||
                probeFadeWeight(probe, *cameraPosition) <= 0.0f) {
                continue;
            }
            const Vec3 local = transformPoint(probeWorldToProbe(probe), *cameraPosition);
            distanceSqr = dot(local, local);
        }
        candidates.push_back({probe.importance, distanceSqr, static_cast<int>(index)});
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& lhs, const Candidate& rhs) {
        if (lhs.importance != rhs.importance) {
            return lhs.importance > rhs.importance;
        }
        if (lhs.distanceSqr != rhs.distanceSqr) {
            return lhs.distanceSqr < rhs.distanceSqr;
        }
        return lhs.index < rhs.index;
    });
    std::vector<int> selected;
    const std::size_t count = std::min(limit, candidates.size());
    selected.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        selected.push_back(candidates[index].index);
    }
    return selected;
}
Vec3 probeCaptureFaceForward(std::size_t face) {
    switch (face) {
    case 0:
        return Vec3(1.0f, 0.0f, 0.0f);
    case 1:
        return Vec3(-1.0f, 0.0f, 0.0f);
    case 2:
        return Vec3(0.0f, 1.0f, 0.0f);
    case 3:
        return Vec3(0.0f, -1.0f, 0.0f);
    case 4:
        return Vec3(0.0f, 0.0f, 1.0f);
    default:
        return Vec3(0.0f, 0.0f, -1.0f);
    }
}

Vec3 probeCaptureFaceUp(std::size_t face) {
    if (face == 2) {
        return Vec3(0.0f, 0.0f, 1.0f);
    }
    if (face == 3) {
        return Vec3(0.0f, 0.0f, -1.0f);
    }
    return Vec3(0.0f, -1.0f, 0.0f);
}

Mat4 probeCaptureFaceWorld(std::size_t face, const Vec3& position) {
    const Vec3 forward = probeCaptureFaceForward(face);
    return inverse(lookAtRH(position, position + forward, probeCaptureFaceUp(face)));
}

} // namespace hbg::render