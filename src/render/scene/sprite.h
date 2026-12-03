#pragma once

#include "core/bounds.h"
#include "core/math.h"

#include <array>
#include <cstdint>

namespace hbg::render {

inline constexpr std::size_t kMaxSpriteSecondaryTextures = 8;
inline constexpr std::uint8_t kMaxSpriteMaskDepth = 4;

enum class SpriteMaskMode : std::uint8_t { None = 0, VisibleInside = 1, VisibleOutside = 2 };

// CPU-side description of one batched sprite quad. Sprites are submitted with
// SpriteRenderer components and rendered by the dedicated sprite pass with a
// shared unit-quad shader. uvRect is normalized to the source texture.
struct Sprite {
    int imageIndex = -1;
    Vec4 uvRect{0.0f, 0.0f, 1.0f, 1.0f};
    Vec2 size{1.0f, 1.0f};
    Vec2 pivot{0.5f, 0.5f};
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    Mat4 world = Mat4::identity();
    Bounds worldBounds;
    int sortingLayer = 0;
    int sortingOrder = 0;
    int rendererPriority = 0;
    bool alphaClip = false;
    float alphaCutoff = 0.5f;
    bool customSortPosition = false;
    Vec3 sortPosition{};
    // >0 enables scene-depth soft-particle fade in the sprite shader.
    float softDistance = 0.0f;
    // Slot 0 is the built-in alpha mask; other slots are custom bindings.
    std::array<std::int32_t, kMaxSpriteSecondaryTextures> secondaryImageIndices{-1, -1, -1, -1, -1, -1, -1, -1};
    std::uint32_t secondaryMask = 0;
    std::int32_t normalImageIndex = -1;
    float normalMapStrength = 1.0f;
    // CPU-skinned sprites provide four world-space corners. When false the
    // renderer derives corners from world/pivot/size as before.
    bool customGeometry = false;
    std::array<Vec3, 4> vertices{};
    // Mask sources are invisible and write the sprite-pass stencil. Normal
    // sprites test up to kMaxSpriteMaskDepth accumulated mask layers.
    bool maskSource = false;
    float maskCutoff = 0.5f;
    SpriteMaskMode maskMode = SpriteMaskMode::None;
    std::uint8_t maskDepth = 0;
    bool lit = true;
    std::uint16_t lightLayerMask = 0xffffu;
};

} // namespace hbg::render
