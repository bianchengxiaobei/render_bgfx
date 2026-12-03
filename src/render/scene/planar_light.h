#pragma once

#include "core/math.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace hbg::render {

inline constexpr std::size_t kMaxPlanarLightStyles = 4;
inline constexpr std::size_t kMaxPlanarTargetSortingLayers = 16;
inline constexpr std::size_t kMaxPlanarLightRuns = 64;
inline constexpr std::size_t kMaxPlanarShapePoints = 256;
inline constexpr std::size_t kMaxPlanarShadowLightsPerRun = 8;

enum class PlanarLightShape : std::uint8_t {
    Freeform = 1,
    Sprite = 2,
    Point = 3,
    Global = 4,
};

enum class PlanarLightBlendMode : std::uint8_t {
    Additive,
    Multiply,
    Subtractive,
};

enum class PlanarLightMaskChannel : std::uint8_t {
    None,
    R,
    G,
    B,
    A,
    OneMinusR,
    OneMinusG,
    OneMinusB,
    OneMinusA,
};

enum class PlanarLightOverlapOperation : std::uint8_t {
    Additive,
    AlphaBlend,
};

struct PlanarLightStyle {
    bool enabled = false;
    PlanarLightBlendMode blendMode = PlanarLightBlendMode::Additive;
    PlanarLightMaskChannel maskChannel = PlanarLightMaskChannel::None;
};

struct PlanarLightVertex {
    Vec3 position;
    Vec4 color;
    Vec2 uv;
};

struct PlanarLight {
    PlanarLightShape shape = PlanarLightShape::Point;
    Mat4 world = Mat4::identity();
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    float intensity = 1.0f;
    float falloffIntensity = 0.5f;
    float falloffDistance = 0.5f;
    float pointInnerRadius = 0.0f;
    float pointOuterRadius = 1.0f;
    float pointInnerAngleRadians = 6.2831853f;
    float pointOuterAngleRadians = 6.2831853f;
    int blendStyle = 0;
    int lightOrder = 0;
    PlanarLightOverlapOperation overlapOperation = PlanarLightOverlapOperation::Additive;
    bool useNormalMap = false;
    float normalMapDistance = 3.0f;
    int cookieImageIndex = -1;
    Vec4 cookieUvRect{0.0f, 0.0f, 1.0f, 1.0f};
    bool shadowsEnabled = true;
    float shadowIntensity = 0.75f;
    float shadowSoftness = 0.3f;
    float shadowSoftnessFalloff = 0.5f;
    bool volumetricEnabled = false;
    float volumeIntensity = 1.0f;
    bool volumetricShadowsEnabled = false;
    float shadowVolumeIntensity = 0.75f;
    std::array<std::int32_t, kMaxPlanarTargetSortingLayers> targetSortingLayers{};
    std::uint8_t targetSortingLayerCount = 0;
    std::uint16_t lightLayerMask = 0xffffu;
    std::uint32_t vertexOffset = 0;
    std::uint32_t vertexCount = 0;
    std::uint32_t indexOffset = 0;
    std::uint32_t indexCount = 0;
};

struct PlanarShadowCaster {
    std::uint32_t pointOffset = 0;
    std::uint32_t pointCount = 0;
    int imageIndex = -1;
    Vec4 uvRect{0.0f, 0.0f, 1.0f, 1.0f};
    Mat4 world = Mat4::identity();
    Vec2 size{1.0f, 1.0f};
    Vec2 pivot{0.5f, 0.5f};
    float alphaCutoff = 0.1f;
    bool castsShadows = true;
    bool selfShadows = false;
    std::array<std::int32_t, kMaxPlanarTargetSortingLayers> targetSortingLayers{};
    std::uint8_t targetSortingLayerCount = 0;
    std::uint16_t lightLayerMask = 0xffffu;
};

} // namespace hbg::render