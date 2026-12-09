#include "render/passes/forward_renderer.h"

#include "asset/texture_loader.h"
#include "core/log.h"
#include "gfx/encoder.h"
#include "gfx/state.h"
#include "render/culling/frustum.h"
#include "render/atmosphere/fog_voxelization.h"
#include "render/lighting/ltc_lut.h"
#include "render/passes/prepass_utils.h"
#include "render/scene/planar_shadow.h"
#include "render/vfx/hbg_vfx_backend.h"

#include "vfx/asset.h"
#include "vfx/runtime.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_set>
#include <utility>

#ifndef HBG_SHADER_ROOT
#define HBG_SHADER_ROOT ""
#endif

namespace hbg::render {
namespace {

struct FullscreenVertex {
    float position[3];
};

constexpr FullscreenVertex kFullscreenVertices[] = {
    {{-1.0f, -1.0f, 0.0f}},
    {{3.0f, -1.0f, 0.0f}},
    {{-1.0f, 3.0f, 0.0f}},
};

struct SpritePassVertex {
    float x;
    float y;
    float z;
    float u;
    float v;
    std::uint32_t color;
    float alphaCutoff;
    float alphaClip;
    float softDistance;
    float secondaryMask;
};

bgfx::VertexLayout spritePassLayout() {
    bgfx::VertexLayout layout;
    layout.begin()
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Uint8, true)
        .add(bgfx::Attrib::TexCoord1, 4, bgfx::AttribType::Float)
        .end();
    return layout;
}

const bgfx::VertexLayout kSpritePassLayout = spritePassLayout();

bgfx::VertexLayout planarLightPassLayout() {
    bgfx::VertexLayout layout;
    layout.begin()
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .end();
    return layout;
}

const bgfx::VertexLayout kPlanarLightPassLayout = planarLightPassLayout();

struct PlanarLightPassVertex {
    float x;
    float y;
    float z;
    float r;
    float g;
    float b;
    float a;
    float u;
    float v;
};

bgfx::VertexLayout planarShadowPassLayout() {
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
    return layout;
}

const bgfx::VertexLayout kPlanarShadowPassLayout = planarShadowPassLayout();

struct PlanarShadowPassVertex {
    float x;
    float y;
    float z;
};

constexpr std::uint32_t kPlanarShadowStencilMask = 0x01u;
constexpr std::uint32_t kPlanarShadowMarkStencil =
    BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_REF(1) | BGFX_STENCIL_FUNC_RMASK(kPlanarShadowStencilMask) |
    BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_REPLACE;
constexpr std::uint32_t kPlanarShadowClearStencil =
    BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_REF(0) | BGFX_STENCIL_FUNC_RMASK(kPlanarShadowStencilMask) |
    BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_REPLACE;
constexpr std::uint32_t kPlanarShadowProjectedStencil =
    BGFX_STENCIL_TEST_NOTEQUAL | BGFX_STENCIL_FUNC_REF(1) | BGFX_STENCIL_FUNC_RMASK(kPlanarShadowStencilMask) |
    BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_KEEP;
constexpr std::uint32_t kPlanarShadowUnshadowStencil =
    BGFX_STENCIL_TEST_EQUAL | BGFX_STENCIL_FUNC_REF(1) | BGFX_STENCIL_FUNC_RMASK(kPlanarShadowStencilMask) |
    BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_KEEP;

bool planarCasterAffectsLight(const PlanarShadowCaster& caster, const PlanarLight& light) {
    if (!caster.castsShadows && !caster.selfShadows) {
        return false;
    }
    return (caster.lightLayerMask & light.lightLayerMask) != 0;
}

float planarLightShadowRadius(const RenderScene& scene, const PlanarLight& light) {
    const Vec2 center(light.world.values[12], light.world.values[13]);
    float radius = std::isfinite(light.falloffDistance) ? std::max(light.falloffDistance, 0.0f) : 0.0f;
    if (light.shape == PlanarLightShape::Point && std::isfinite(light.pointOuterRadius)) {
        radius = std::max(radius, light.pointOuterRadius);
    }
    const std::uint64_t vertexEnd = static_cast<std::uint64_t>(light.vertexOffset) + light.vertexCount;
    if (vertexEnd <= scene.planarLightVertices.size()) {
        for (std::uint32_t index = 0; index < light.vertexCount; ++index) {
            const Vec3 world =
                transformPoint(light.world, scene.planarLightVertices[light.vertexOffset + index].position);
            const float dx = world.x - center.x;
            const float dy = world.y - center.y;
            radius = std::max(radius, std::sqrt(dx * dx + dy * dy));
        }
    }
    return radius;
}

std::uint32_t packPlanarColor(const Vec4& color) {
    const auto channel = [](float value) {
        return static_cast<std::uint32_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return (channel(color.x) << 24u) | (channel(color.y) << 16u) | (channel(color.z) << 8u) |
           channel(color.w);
}

Vec2 planarBlendFactors(PlanarLightBlendMode mode) {
    switch (mode) {
    case PlanarLightBlendMode::Additive:
        return Vec2(0.0f, 1.0f);
    case PlanarLightBlendMode::Multiply:
        return Vec2(1.0f, 0.0f);
    case PlanarLightBlendMode::Subtractive:
        return Vec2(0.0f, -1.0f);
    }
    return Vec2(1.0f, 0.0f);
}

std::uint32_t packSpriteColor(const Vec4& color) {
    const auto channel = [](const float value) {
        return static_cast<std::uint32_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return channel(color.x) | (channel(color.y) << 8u) | (channel(color.z) << 16u) | (channel(color.w) << 24u);
}

void writeSpriteQuad(SpritePassVertex* vertices, std::uint32_t* indices, const Sprite& sprite,
                     const std::uint32_t secondaryMask, const bool maskPass,
                     const std::uint32_t baseVertex) {
    const float x0 = -sprite.pivot.x * sprite.size.x;
    const float x1 = (1.0f - sprite.pivot.x) * sprite.size.x;
    const float y0 = -sprite.pivot.y * sprite.size.y;
    const float y1 = (1.0f - sprite.pivot.y) * sprite.size.y;
    Vec3 corners[4];
    if (sprite.customGeometry) {
        for (std::size_t corner = 0; corner < 4; ++corner) {
            corners[corner] = sprite.vertices[corner];
        }
    } else {
        corners[0] = transformPoint(sprite.world, Vec3{x0, y0, 0.0f});
        corners[1] = transformPoint(sprite.world, Vec3{x1, y0, 0.0f});
        corners[2] = transformPoint(sprite.world, Vec3{x1, y1, 0.0f});
        corners[3] = transformPoint(sprite.world, Vec3{x0, y1, 0.0f});
    }
    const float u0 = sprite.uvRect.x;
    const float v0 = sprite.uvRect.y;
    const float u1 = sprite.uvRect.z;
    const float v1 = sprite.uvRect.w;
    const float uvs[4][2] = {{u0, v1}, {u1, v1}, {u1, v0}, {u0, v0}};
    const std::uint32_t color = packSpriteColor(sprite.color);
    const float clip = maskPass || sprite.alphaClip ? 1.0f : 0.0f;
    const float cutoff = maskPass ? sprite.maskCutoff : sprite.alphaCutoff;
    for (int corner = 0; corner < 4; ++corner) {
        SpritePassVertex& vertex = vertices[corner];
        vertex.x = corners[corner].x;
        vertex.y = corners[corner].y;
        vertex.z = corners[corner].z;
        vertex.u = uvs[corner][0];
        vertex.v = uvs[corner][1];
        vertex.color = color;
        vertex.alphaCutoff = cutoff;
        vertex.alphaClip = clip;
        vertex.softDistance = sprite.softDistance;
        vertex.secondaryMask = static_cast<float>(secondaryMask);
    }
    indices[0] = baseVertex;
    indices[1] = baseVertex + 1U;
    indices[2] = baseVertex + 2U;
    indices[3] = baseVertex;
    indices[4] = baseVertex + 2U;
    indices[5] = baseVertex + 3U;
}

constexpr uint32_t kForwardInstanceFloats = 20u;
constexpr uint16_t kForwardInstanceStride = static_cast<uint16_t>(sizeof(float) * kForwardInstanceFloats);
constexpr uint16_t kShadowInstanceStride = static_cast<uint16_t>(sizeof(float) * 16);
constexpr uint32_t kLightmapShChannelCount = 3u;
constexpr uint32_t kFallbackMaxTextureSize = 16384u;
constexpr uint32_t kMaxTextureUploadWidth = 65535u / sizeof(uint32_t);
constexpr bgfx::ViewId kFogVBufferBlitView = 4090;
constexpr bgfx::ViewId kClusterStatsBlitView = 4093;
constexpr bgfx::ViewId kVtFeedbackBlitView = 4092;
constexpr bgfx::ViewId kProbeCaptureBlitView = 4091;
constexpr bgfx::ViewId kProbeConvolveView = 4092;
constexpr uint32_t kProbeCaptureFaceSize = 256;
constexpr uint32_t kProbeConvolveWidth = 1024;
constexpr uint32_t kProbeConvolveHeight = 512;
constexpr uint32_t kProbeConvolveMipCount = 7;

float probeMipPerceptualRoughness(uint32_t mip, uint32_t maxMip) {
    const float level = maxMip > 0 ? (static_cast<float>(mip) / static_cast<float>(maxMip)) * 6.0f : 0.0f;
    const float x = std::clamp(level / 6.0f, 0.0f, 1.0f);
    const float root = std::sqrt(std::max(0.0f, 2.89f / 1.96f - (2.8f / 1.96f) * x));
    return std::clamp(1.7f / 1.4f - root, 0.0f, 1.0f);
}
constexpr uint32_t kVtFeedbackInterval = 8;
constexpr uint32_t kVtFeedbackReadbackDelay = 2;

float halfToFloat(uint16_t value) {
    const int exponent = static_cast<int>((value >> 10) & 0x1f);
    const uint32_t mantissa = value & 0x3ffu;
    float result = 0.0f;
    if (exponent == 0) {
        result = std::ldexp(static_cast<float>(mantissa), -24);
    } else if (exponent == 0x1f) {
        result = mantissa == 0 ? std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
    } else {
        result = std::ldexp(static_cast<float>(1024u + mantissa), exponent - 25);
    }
    return (value & 0x8000u) != 0 ? -result : result;
}

uint32_t packClearColor(const Vec3& color) {
    const auto channel = [](float value) {
        return static_cast<uint32_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return (channel(color.x) << 24u) | (channel(color.y) << 16u) | (channel(color.z) << 8u) | 0xffu;
}

float dot4(const Vec4& lhs, const Vec4& rhs) {
    return lhs.x * rhs.x + lhs.y * rhs.y + lhs.z * rhs.z + lhs.w * rhs.w;
}

Vec3 evaluateEnvironmentSH9(const gfx::generated::EnvironmentUniforms& environment, const Vec3& normal) {
    const Vec4 vA(normal.x, normal.y, normal.z, 1.0f);
    Vec3 result(dot4(environment.shAr, vA), dot4(environment.shAg, vA), dot4(environment.shAb, vA));
    const Vec4 vB(normal.x * normal.y, normal.y * normal.z, normal.z * normal.z, normal.z * normal.x);
    result = result + Vec3(dot4(environment.shBr, vB), dot4(environment.shBg, vB), dot4(environment.shBb, vB));
    const float vC = normal.x * normal.x - normal.y * normal.y;
    result = result + Vec3(environment.shCr.x * vC, environment.shCr.y * vC, environment.shCr.z * vC);
    return Vec3(std::max(result.x, 0.0f), std::max(result.y, 0.0f), std::max(result.z, 0.0f));
}

float evaluateFogLightingPhase(float anisotropy, float cosTheta) {
    const float g = std::clamp(anisotropy, -0.99f, 0.99f);
    const float g2 = g * g;
    constexpr float kInvEightPi = 1.0f / (8.0f * 3.14159265358979323846f);
    const float constant = 3.0f * kInvEightPi * (1.0f - g2) / (2.0f + g2);
    const float symmetric = 1.0f + cosTheta * cosTheta;
    const float x = std::max(1.0f + g2 - 2.0f * g * cosTheta, 1.0e-4f);
    return constant * symmetric * std::pow(x, -1.5f);
}

Vec3 evaluateWaterScatteringColor(const WaterSettings& water, const gfx::generated::EnvironmentUniforms& environment,
                                  const Vec4& lightColor, const Vec4& lightDirection) {
    constexpr float kInvFourPi = 0.07957747154594767f;
    const Vec3 ambient = evaluateEnvironmentSH9(environment, Vec3(0.0f, 1.0f, 0.0f));
    const float intensity = std::max(lightDirection.w, 0.0f);
    const Vec3 directional(lightColor.x * intensity * kInvFourPi, lightColor.y * intensity * kInvFourPi,
                           lightColor.z * intensity * kInvFourPi);
    const Vec3 radiance(ambient.x + directional.x, ambient.y + directional.y, ambient.z + directional.z);
    return Vec3(std::max(radiance.x, 0.0f) * water.scatteringColor.x,
                std::max(radiance.y, 0.0f) * water.scatteringColor.y,
                std::max(radiance.z, 0.0f) * water.scatteringColor.z);
}

bool equivalentPath(const std::filesystem::path& left, const std::filesystem::path& right) {
    std::error_code error;
    std::filesystem::path normalizedLeft = std::filesystem::weakly_canonical(left, error);
    if (error) {
        normalizedLeft = std::filesystem::absolute(left, error).lexically_normal();
    }
    error.clear();
    std::filesystem::path normalizedRight = std::filesystem::weakly_canonical(right, error);
    if (error) {
        normalizedRight = std::filesystem::absolute(right, error).lexically_normal();
    }
    return normalizedLeft == normalizedRight;
}

::vfx::Mat4 toVfxMatrix(const Mat4& source) {
    ::vfx::Mat4 result;
    for (std::size_t index = 0; index < 16; ++index) {
        result.m[index] = source[index];
    }
    return result;
}

::vfx::Vec3 toVfxVec3(const Vec3& source) {
    return ::vfx::Vec3{source.x, source.y, source.z};
}

Bounds toRenderBounds(const ::vfx::Bounds& source) {
    if (!source.valid) {
        return {};
    }
    Bounds result;
    result.expand(Vec3{source.min.x, source.min.y, source.min.z});
    result.expand(Vec3{source.max.x, source.max.y, source.max.z});
    return result;
}

::vfx::PropertyValue toVfxProperty(const VfxPropertyValue& source) {
    ::vfx::PropertyValue result;
    switch (source.kind) {
    case VfxPropertyKind::Float:
        result.type = ::vfx::PropertyType::Float;
        break;
    case VfxPropertyKind::Vector2:
        result.type = ::vfx::PropertyType::Vector2;
        break;
    case VfxPropertyKind::Vector3:
        result.type = ::vfx::PropertyType::Vector3;
        break;
    case VfxPropertyKind::Vector4:
        result.type = ::vfx::PropertyType::Vector4;
        break;
    case VfxPropertyKind::Color:
        result.type = ::vfx::PropertyType::Color;
        break;
    }
    result.f = source.values;
    return result;
}

bool sameVfxProperties(const VfxInstance& left, const VfxInstance& right) {
    if (left.properties.size() != right.properties.size()) {
        return false;
    }
    for (std::size_t i = 0; i < left.properties.size(); ++i) {
        const VfxPropertyValue& a = left.properties[i];
        const VfxPropertyValue& b = right.properties[i];
        if (a.name != b.name || a.kind != b.kind || a.values != b.values) {
            return false;
        }
    }
    return true;
}

ForwardRenderer::ClusterStats summarizeClusterOffsets(const std::vector<uint32_t>& offsets) {
    ForwardRenderer::ClusterStats stats;
    if (offsets.size() < kLightCategoryCount) {
        return stats;
    }
    stats.valid = true;
    stats.clusters = static_cast<uint32_t>(offsets.size() / kLightCategoryCount);
    for (uint32_t cluster = 0; cluster < stats.clusters; ++cluster) {
        const uint32_t count = unpackClusterCount(offsets[cluster]);
        stats.activeClusters += count > 0 ? 1u : 0u;
        stats.maxLights = std::max(stats.maxLights, count);
    }
    return stats;
}

uint32_t backendMaxTextureSize() {
    const bgfx::Caps* caps = bgfx::getCaps();
    return caps != nullptr && caps->limits.maxTextureSize != 0 ? caps->limits.maxTextureSize : kFallbackMaxTextureSize;
}

Vec4 lightListCapacityParams(uint32_t capacity) {
    const float listCapacity = static_cast<float>(capacity);
    return Vec4(static_cast<float>(lightListStrideFor(capacity)), listCapacity, listCapacity, listCapacity);
}

struct ObjectLightmapUniforms {
    Vec4 st{1.0f, 1.0f, 0.0f, 0.0f};
    Vec4 params{0.0f, 0.0f, 0.0f, 0.0f};
};

ObjectLightmapUniforms objectLightmapUniforms(const RenderScene& scene, uint32_t objectIndex) {
    ObjectLightmapUniforms uniforms;
    if (objectIndex >= scene.objects.size()) {
        return uniforms;
    }
    const RenderObject& object = scene.objects[objectIndex];
    if (!object.hasLightmap() || object.lightmapAtlas >= scene.lightmapAtlases.size()) {
        return uniforms;
    }
    uniforms.st = object.lightmapST;
    uniforms.params = Vec4(1.0f, static_cast<float>(object.lightmapAtlas * kLightmapShChannelCount), 0.0f, 0.0f);
    return uniforms;
}

uint64_t transparentDepth(float distance) {
    const float clamped = std::clamp(distance, 0.0f, 100000.0f);
    return static_cast<uint64_t>(clamped * 100.0f);
}

uint64_t forwardState(const asset::Material& material, bool transparent, bool depthPrepass) {
    if (transparent) {
        return material.doubleSided ? (BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_LEQUAL |
                                       BGFX_STATE_BLEND_ALPHA | BGFX_STATE_MSAA)
                                    : gfx::state::kTransparent;
    }
    if (depthPrepass) {
        return material.doubleSided ? gfx::state::kForwardOpaqueNoCull : gfx::state::kForwardOpaque;
    }
    if (material.alphaMode == asset::AlphaMode::Mask) {
        return material.doubleSided ? (gfx::state::kAlphaTest & ~BGFX_STATE_CULL_CW) : gfx::state::kAlphaTest;
    }
    return material.doubleSided ? gfx::state::kOpaqueNoCull : gfx::state::kOpaque;
}

uint64_t preRefractionState(const asset::Material& material) {
    const uint64_t base = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_LEQUAL |
                          BGFX_STATE_CULL_CW |
                          BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA,
                                                         BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA) |
                          BGFX_STATE_MSAA;
    return material.doubleSided ? (base & ~BGFX_STATE_CULL_CW) : base;
}

uint64_t preRefractionBehindState(const asset::Material& material) {
    const uint64_t base = (preRefractionState(material) & ~BGFX_STATE_DEPTH_TEST_MASK) | BGFX_STATE_DEPTH_TEST_GREATER;
    return base;
}

uint64_t distortionState(const asset::Material& material) {
    uint64_t state = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_MSAA;
    state |= material.distortionDepthTest ? BGFX_STATE_DEPTH_TEST_LEQUAL : BGFX_STATE_DEPTH_TEST_ALWAYS;
    if (!material.doubleSided) {
        state |= BGFX_STATE_CULL_CW;
    }
    switch (material.distortionBlendMode) {
    case 1:
        state |= BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_DST_COLOR, BGFX_STATE_BLEND_ZERO,
                                                BGFX_STATE_BLEND_DST_ALPHA, BGFX_STATE_BLEND_ZERO);
        break;
    case 2:
        state |= BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_ZERO, BGFX_STATE_BLEND_ONE,
                                                BGFX_STATE_BLEND_ZERO);
        break;
    case 0:
    default:
        state |= BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_ONE,
                                                BGFX_STATE_BLEND_ONE);
        break;
    }
    return state;
}

constexpr uint32_t kDistortionStencilBit = 0x04;
constexpr uint32_t kDistortionStencilWrite = BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_REF(kDistortionStencilBit) |
                                             BGFX_STENCIL_FUNC_RMASK(kDistortionStencilBit) |
                                             BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP |
                                             BGFX_STENCIL_OP_PASS_Z_REPLACE;
constexpr uint32_t kDistortionStencilTest = BGFX_STENCIL_TEST_EQUAL | BGFX_STENCIL_FUNC_REF(kDistortionStencilBit) |
                                            BGFX_STENCIL_FUNC_RMASK(kDistortionStencilBit) |
                                            BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP |
                                            BGFX_STENCIL_OP_PASS_Z_ZERO;

constexpr uint32_t kRefractiveStencilBit = 0x01;
constexpr uint32_t kRefractiveStencilWrite = BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_REF(kRefractiveStencilBit) |
                                             BGFX_STENCIL_FUNC_RMASK(kRefractiveStencilBit) |
                                             BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP |
                                             BGFX_STENCIL_OP_PASS_Z_REPLACE;
constexpr uint32_t kRefractiveStencilTest = BGFX_STENCIL_TEST_EQUAL | BGFX_STENCIL_FUNC_REF(kRefractiveStencilBit) |
                                            BGFX_STENCIL_FUNC_RMASK(kRefractiveStencilBit) |
                                            BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP |
                                            BGFX_STENCIL_OP_PASS_Z_KEEP;
constexpr uint32_t kNonRefractiveStencilTest =
    BGFX_STENCIL_TEST_NOTEQUAL | BGFX_STENCIL_FUNC_REF(kRefractiveStencilBit) |
    BGFX_STENCIL_FUNC_RMASK(kRefractiveStencilBit) | BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP |
    BGFX_STENCIL_OP_PASS_Z_KEEP;

bool isRefractiveMaterial(const asset::Material& material) {
    return (material.features & asset::MaterialFeatureTransmission) != 0;
}

uint64_t bakedGIState(const asset::Material& material) {
    const uint64_t base = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | BGFX_STATE_MSAA;
    return material.doubleSided ? base : (base | BGFX_STATE_CULL_CW);
}

uint64_t prepassState(const asset::Material& material) {
    return material.doubleSided ? gfx::state::kPrepassNoCull : gfx::state::kPrepass;
}

uint64_t prepassDepthState(const asset::Material& material) {
    return material.doubleSided ? (gfx::state::kDepthOnly & ~BGFX_STATE_CULL_CW) : gfx::state::kDepthOnly;
}

uint64_t gbufferState(const asset::Material& material) {
    return material.doubleSided ? gfx::state::kGBufferNoCull : gfx::state::kGBuffer;
}

uint32_t litVariantStencilWrite(uint32_t variant) {
    const uint32_t ref = litVariantStencilRef(variant);
    return BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_REF(ref) | BGFX_STENCIL_FUNC_RMASK(kLitVariantStencilMask) |
           BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_REPLACE;
}

uint32_t litVariantStencilTest(uint32_t variant) {
    const uint32_t ref = litVariantStencilRef(variant);
    return BGFX_STENCIL_TEST_EQUAL | BGFX_STENCIL_FUNC_REF(ref) | BGFX_STENCIL_FUNC_RMASK(kLitVariantStencilMask) |
           BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_KEEP;
}

uint64_t motionVectorState(const asset::Material& material) {
    return material.doubleSided ? gfx::state::kMotionVectorsNoCull : gfx::state::kMotionVectors;
}

uint64_t transparentMotionVectorState(const asset::Material& material) {
    return material.doubleSided ? (gfx::state::kTransparentMotionVectors & ~BGFX_STATE_CULL_CW)
                                : gfx::state::kTransparentMotionVectors;
}

uint64_t transparentBackfaceState(const asset::Material& material) {
    if (material.doubleSided) {
        return gfx::state::kTransparent & ~BGFX_STATE_CULL_CW;
    }
    return (gfx::state::kTransparent & ~BGFX_STATE_CULL_CW) | BGFX_STATE_CULL_CCW;
}

uint64_t shadowState(const asset::Material& material) {
    return material.doubleSided ? (gfx::state::kShadowCaster & ~BGFX_STATE_CULL_CW) : gfx::state::kShadowCaster;
}

uint64_t debugMaterialState(const asset::Material& material) {
    return material.doubleSided ? gfx::state::kDebugMaterialNoCull : gfx::state::kDebugMaterial;
}

bool isMaterialDebug(DebugDisplayMode mode) {
    return mode == DebugDisplayMode::Albedo || mode == DebugDisplayMode::Roughness;
}

bool isGbufferDebug(DebugDisplayMode mode) {
    return mode == DebugDisplayMode::Albedo || mode == DebugDisplayMode::Roughness ||
           mode == DebugDisplayMode::Metallic || mode == DebugDisplayMode::AmbientOcclusion ||
           mode == DebugDisplayMode::Emissive;
}

bool isVolumetricFogDebug(DebugDisplayMode mode) {
    return mode == DebugDisplayMode::VolumetricFog || mode == DebugDisplayMode::VolumetricFogDensity ||
           mode == DebugDisplayMode::VolumetricFogExtinction ||
           mode == DebugDisplayMode::VolumetricFogLightCount;
}

float volumetricFogDebugChannel(DebugDisplayMode mode) {
    switch (mode) {
    case DebugDisplayMode::VolumetricFogDensity:
        return 1.0f;
    case DebugDisplayMode::VolumetricFogExtinction:
        return 2.0f;
    case DebugDisplayMode::VolumetricFogLightCount:
        return 3.0f;
    default:
        return 0.0f;
    }
}

float gbufferDebugMode(DebugDisplayMode mode) {
    switch (mode) {
    case DebugDisplayMode::Albedo:
        return 0.0f;
    case DebugDisplayMode::Roughness:
        return 1.0f;
    case DebugDisplayMode::Metallic:
        return 2.0f;
    case DebugDisplayMode::AmbientOcclusion:
        return 3.0f;
    case DebugDisplayMode::Emissive:
        return 4.0f;
    default:
        return 0.0f;
    }
}

bool framebufferFormatSupported(gfx::TextureFormat format) {
    const bgfx::Caps* caps = bgfx::getCaps();
    if (caps == nullptr) {
        return false;
    }
    const bgfx::TextureFormat::Enum native = gfx::toBgfx(format);
    return native != bgfx::TextureFormat::Count && (caps->formats[native] & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER) != 0;
}

bool textureImageWriteSupported(gfx::TextureFormat format) {
    const bgfx::Caps* caps = bgfx::getCaps();
    if (caps == nullptr) {
        return false;
    }
    const bgfx::TextureFormat::Enum native = gfx::toBgfx(format);
    return native != bgfx::TextureFormat::Count && (caps->formats[native] & BGFX_CAPS_FORMAT_TEXTURE_IMAGE_WRITE) != 0;
}

bool texture3DSupported(gfx::TextureFormat format) {
    const bgfx::Caps* caps = bgfx::getCaps();
    if (caps == nullptr) {
        return false;
    }
    const bgfx::TextureFormat::Enum native = gfx::toBgfx(format);
    return native != bgfx::TextureFormat::Count && (caps->formats[native] & BGFX_CAPS_FORMAT_TEXTURE_3D) != 0;
}

gfx::TextureHandle createSolidTexture(gfx::ResourceManager& resources, uint8_t red, uint8_t green, uint8_t blue,
                                      uint8_t alpha, const char* name) {
    const std::array<uint8_t, 4> pixel = {red, green, blue, alpha};
    gfx::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = gfx::TextureFormat::RGBA8;
    desc.data = pixel.data();
    desc.dataSize = static_cast<uint32_t>(pixel.size());
    desc.flags = BGFX_SAMPLER_UVW_CLAMP;
    desc.name = name;
    return resources.createTexture(desc);
}

Camera fallbackCamera(const RenderScene& scene, float aspect) {
    const Bounds& bounds = scene.bounds;
    const Vec3 center = bounds.valid() ? (bounds.min + bounds.max) * 0.5f : Vec3(0.0f, 0.0f, 0.0f);
    const float radius = bounds.valid() ? std::max(length(bounds.max - bounds.min) * 0.5f, 0.1f) : 1.0f;
    const float fov = 0.78539816339f;
    const float distance = radius / std::tan(fov * 0.5f) * 1.15f;
    const Vec3 position = center + Vec3(0.0f, 0.0f, distance);
    const Mat4 view = lookAtRH(position, center, Vec3(0.0f, 1.0f, 0.0f));

    Camera camera;
    camera.world = inverse(view);
    camera.yfov = fov;
    camera.aspect = aspect;
    camera.nearClip = std::max(radius * 0.01f, 0.01f);
    camera.farClip = radius * 20.0f + distance;
    return camera;
}

} // namespace

bool ForwardRenderer::shadowsActive() const {
    return m_shadowsEnabled && m_frameSettings.isEnabled(FrameSettingsField::ShadowMaps) &&
           m_shadowManager.atlasReady();
}

bool ForwardRenderer::contactShadowsActive() const {
    return shadowsActive() && m_shadowSettings.contactShadows.enabled &&
           m_frameSettings.resolveMsaaSamples(m_pipelineSettings) == MSAASamples::None &&
           m_frameSettings.isEnabled(FrameSettingsField::ContactShadows) && m_pipelineSettings.supportContactShadows;
}

bool ForwardRenderer::motionVectorsActive() const {
    return m_frameSettings.isEnabled(FrameSettingsField::MotionVectors);
}

bool ForwardRenderer::objectMotionVectorsActive() const {
    return motionVectorsActive() && m_frameSettings.isEnabled(FrameSettingsField::ObjectMotionVectors);
}

bool ForwardRenderer::transparentMotionVectorsActive() const {
    return motionVectorsActive() && m_frameSettings.isEnabled(FrameSettingsField::TransparentObjects) &&
           !m_transparentMotionVectorDrawList.empty();
}

bool ForwardRenderer::transparentBackfaceActive() const {
    return m_pipelineSettings.supportTransparentBackface &&
           m_frameSettings.isEnabled(FrameSettingsField::TransparentObjects) && !m_transparentBackfaceDrawList.empty();
}

bool ForwardRenderer::transparentDepthPrepassActive() const {
    return m_pipelineSettings.supportTransparentDepthPrepass &&
           m_frameSettings.isEnabled(FrameSettingsField::TransparentPrepass) &&
           m_frameSettings.isEnabled(FrameSettingsField::TransparentObjects) &&
           !m_transparentDepthPrepassDrawList.empty();
}

bool ForwardRenderer::distortionActive() {
    return m_pipelineSettings.supportDistortion && m_frameSettings.isEnabled(FrameSettingsField::Distortion) &&
           m_frameSettings.isEnabled(FrameSettingsField::TransparentObjects) &&
           selectDepthFormat() == gfx::TextureFormat::D24S8 && !m_distortionDrawList.empty() &&
           m_fullscreenVertexBuffer.valid() && m_bakedIndirectSampler.valid() &&
           m_refractionSourceDepthSampler.valid() && m_refractionPreColorSampler.valid() &&
           m_bakedGICompositeModeUniform.valid() && m_materialSystem.samplers().distortionMap.valid() &&
           m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGIForwardComposite, 0, 0}).valid();
}

bool ForwardRenderer::roughDistortionActive() {
    return distortionActive() && m_frameSettings.isEnabled(FrameSettingsField::RoughDistortion);
}

bool ForwardRenderer::refractionRoughnessActive() {
    return m_pipelineSettings.supportRefractionRoughness && transparentRefractionActive();
}

bool ForwardRenderer::perPixelRefractionSortingActive() {
    return m_pipelineSettings.supportPerPixelRefractionSorting && m_pipelineSettings.supportTransparentDepthPrepass &&
           m_frameSettings.isEnabled(FrameSettingsField::TransparentPrepass) &&
           selectDepthFormat() == gfx::TextureFormat::D24S8 && transparentRefractionActive() &&
           m_transparentRefractionHasRefractive && !m_transparentPreRefractionDepthPrepassDrawList.empty() &&
           !m_transparentRefractionDepthPrepassDrawList.empty();
}

bool ForwardRenderer::transparentRefractionActive() {
    return m_pipelineSettings.supportTransparentRefraction &&
           m_frameSettings.isEnabled(FrameSettingsField::Refraction) &&
           m_frameSettings.isEnabled(FrameSettingsField::TransparentObjects) && m_fullscreenVertexBuffer.valid() &&
           m_shadowCopySampler.valid() && m_shadowCopyParamsUniform.valid() && m_bakedIndirectSampler.valid() &&
           m_bakedGICompositeModeUniform.valid() &&
           m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowCopyDepth, 0, 0}).valid() &&
           m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGIForwardComposite, 0, 0}).valid() &&
           !transparentBackfaceActive() && !m_transparentPreRefractionDrawList.empty() &&
           !m_transparentRefractionDrawList.empty();
}

const char* ForwardRenderer::deferredUnavailableReason() const {
    if (m_frameSettings.litShaderMode() != LitShaderMode::Deferred) {
        return "lit shader mode is forward";
    }
    if (m_pipelineSettings.supportedLitShaderMode == SupportedLitShaderMode::ForwardOnly) {
        return "pipeline supports forward only";
    }
    if (m_frameSettings.resolveMsaaSamples(m_pipelineSettings) != MSAASamples::None) {
        return "MSAA is not supported in deferred v1";
    }

    const bgfx::Caps* caps = bgfx::getCaps();
    if (caps == nullptr) {
        return "bgfx capabilities are unavailable";
    }
    if (caps->limits.maxFBAttachments < 6) {
        return "backend supports fewer than six framebuffer attachments";
    }
    if (selectDepthFormat() != gfx::TextureFormat::D24S8) {
        return "D24S8 depth-stencil is unavailable";
    }

    constexpr std::array<gfx::TextureFormat, 5> kGBufferFormats = {
        gfx::TextureFormat::RGBA8,   gfx::TextureFormat::RGBA8,   gfx::TextureFormat::RGBA8,
        gfx::TextureFormat::RGBA16F, gfx::TextureFormat::RGBA32F,
    };
    for (gfx::TextureFormat format : kGBufferFormats) {
        if (!framebufferFormatSupported(format)) {
            return "one or more GBuffer formats are not framebuffer-capable";
        }
    }
    return nullptr;
}

bool ForwardRenderer::ensureGBufferTextures(uint16_t renderWidth, uint16_t renderHeight) {
    if (m_resources == nullptr || renderWidth == 0 || renderHeight == 0) {
        return false;
    }
    m_deferredLightLayersActive = m_pipelineSettings.supportLightLayers;
    if (m_gbufferWidth == renderWidth && m_gbufferHeight == renderHeight &&
        std::all_of(m_gbufferTextures.begin(), m_gbufferTextures.end(),
                    [](gfx::TextureHandle texture) { return texture.valid(); })) {
        return true;
    }

    releaseGBufferTextures();
    constexpr std::array<gfx::TextureFormat, 5> kFormats = {
        gfx::TextureFormat::RGBA8,   gfx::TextureFormat::RGBA8,   gfx::TextureFormat::RGBA8,
        gfx::TextureFormat::RGBA16F, gfx::TextureFormat::RGBA32F,
    };
    constexpr std::array<const char*, 5> kNames = {
        "gbuffer.baseColor", "gbuffer.material", "gbuffer.normal", "gbuffer.emissive", "gbuffer.advanced",
    };
    for (std::size_t index = 0; index < m_gbufferTextures.size(); ++index) {
        gfx::TextureDesc desc;
        desc.width = renderWidth;
        desc.height = renderHeight;
        desc.format = kFormats[index];
        desc.renderTarget = true;
        desc.computeWrite = index == 1;
        desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        desc.name = kNames[index];
        m_gbufferTextures[index] = m_resources->createTexture(desc);
        if (!m_gbufferTextures[index].valid()) {
            HBG_LOGE("forward renderer: failed to create GBuffer target '{}'", kNames[index]);
            releaseGBufferTextures();
            return false;
        }
    }
    m_deferredLightLayersActive = m_pipelineSettings.supportLightLayers;
    m_gbufferWidth = renderWidth;
    m_gbufferHeight = renderHeight;
    return true;
}

void ForwardRenderer::releaseGBufferTextures() {
    if (m_resources != nullptr) {
        for (gfx::TextureHandle& texture : m_gbufferTextures) {
            if (texture.valid()) {
                m_resources->destroyTexture(texture);
            }
            texture = {};
        }
    } else {
        m_gbufferTextures.fill({});
    }
    m_deferredLightLayersActive = false;
    m_gbufferWidth = 0;
    m_gbufferHeight = 0;
}

bool ForwardRenderer::ensureDecalTextures(uint16_t renderWidth, uint16_t renderHeight) {
    if (m_resources == nullptr || renderWidth == 0 || renderHeight == 0) {
        return false;
    }
    if (m_decalWidth == renderWidth && m_decalHeight == renderHeight &&
        std::all_of(m_decalTextures.begin(), m_decalTextures.end(),
                    [](gfx::TextureHandle texture) { return texture.valid(); })) {
        return true;
    }

    releaseDecalTextures();
    constexpr std::array<const char*, 4> kNames = {
        "decal.dbuffer0",
        "decal.dbuffer1",
        "decal.dbuffer2",
        "decal.dbuffer3",
    };
    for (std::size_t index = 0; index < m_decalTextures.size(); ++index) {
        gfx::TextureDesc desc;
        desc.width = renderWidth;
        desc.height = renderHeight;
        desc.format = gfx::TextureFormat::RGBA8;
        desc.renderTarget = true;
        desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        desc.name = kNames[index];
        m_decalTextures[index] = m_resources->createTexture(desc);
        if (!m_decalTextures[index].valid()) {
            HBG_LOGE("forward renderer: failed to create DBuffer target '{}'", kNames[index]);
            releaseDecalTextures();
            return false;
        }
    }
    m_decalWidth = renderWidth;
    m_decalHeight = renderHeight;
    return true;
}

void ForwardRenderer::releaseDecalTextures() {
    if (m_resources != nullptr) {
        for (gfx::TextureHandle& texture : m_decalTextures) {
            if (texture.valid()) {
                m_resources->destroyTexture(texture);
            }
            texture = {};
        }
    } else {
        m_decalTextures.fill({});
    }
    m_decalWidth = 0;
    m_decalHeight = 0;
}

gfx::TextureFormat ForwardRenderer::selectHdrFormat() const {
    const gfx::TextureFormat requested = m_pipelineSettings.colorBufferFormat == ColorBufferFormat::R16G16B16A16F
                                             ? gfx::TextureFormat::RGBA16F
                                             : gfx::TextureFormat::RG11B10F;
    if (framebufferFormatSupported(requested)) {
        return requested;
    }
    const gfx::TextureFormat fallback =
        requested == gfx::TextureFormat::RG11B10F ? gfx::TextureFormat::RGBA16F : gfx::TextureFormat::RG11B10F;
    if (!m_formatWarningLogged) {
        HBG_LOGW("pipeline color buffer format {} is not framebuffer-capable; using {}",
                 gfx::textureFormatName(requested), gfx::textureFormatName(fallback));
        m_formatWarningLogged = true;
    }
    return fallback;
}

gfx::TextureFormat ForwardRenderer::selectDepthFormat() const {
    gfx::TextureFormat requested = gfx::TextureFormat::D24S8;
    switch (m_pipelineSettings.depthBufferFormat) {
    case DepthBufferFormat::Auto:
    case DepthBufferFormat::D24S8:
        requested = gfx::TextureFormat::D24S8;
        break;
    case DepthBufferFormat::D32F:
        requested = gfx::TextureFormat::D32F;
        break;
    case DepthBufferFormat::D16:
        requested = gfx::TextureFormat::D16;
        break;
    }
    if (framebufferFormatSupported(requested)) {
        return requested;
    }
    constexpr std::array<gfx::TextureFormat, 3> kFallbacks = {
        gfx::TextureFormat::D24S8,
        gfx::TextureFormat::D32F,
        gfx::TextureFormat::D16,
    };
    for (gfx::TextureFormat format : kFallbacks) {
        if (framebufferFormatSupported(format)) {
            if (!m_formatWarningLogged) {
                HBG_LOGW("pipeline depth buffer format {} is not framebuffer-capable; using {}",
                         gfx::textureFormatName(requested), gfx::textureFormatName(format));
                m_formatWarningLogged = true;
            }
            return format;
        }
    }
    return requested;
}

gfx::TextureFormat ForwardRenderer::selectNormalFormat() const {
    if (framebufferFormatSupported(gfx::TextureFormat::RGBA8)) {
        return gfx::TextureFormat::RGBA8;
    }
    HBG_LOGW("RGBA8 normal buffer is not framebuffer-capable; using RGBA16F");
    return gfx::TextureFormat::RGBA16F;
}

gfx::TextureFormat ForwardRenderer::selectMotionVectorFormat() const {
    if (framebufferFormatSupported(gfx::TextureFormat::RG16F)) {
        return gfx::TextureFormat::RG16F;
    }
    HBG_LOGW("RG16F motion-vector buffer is not framebuffer-capable; using RGBA16F");
    return gfx::TextureFormat::RGBA16F;
}

gfx::TextureFormat ForwardRenderer::selectDepthPyramidFormat() {
    if (framebufferFormatSupported(gfx::TextureFormat::R32F)) {
        return gfx::TextureFormat::R32F;
    }
    if (!m_depthPyramidFormatWarningLogged) {
        HBG_LOGW("R32F depth pyramid is not framebuffer-capable; using RGBA32F");
        m_depthPyramidFormatWarningLogged = true;
    }
    return gfx::TextureFormat::RGBA32F;
}

bool ForwardRenderer::depthPyramidComputeSupported() {
    if (!m_pipelineSettings.supportDepthPyramidCompute) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    if (caps == nullptr || (caps->supported & BGFX_CAPS_COMPUTE) == 0 || (caps->supported & BGFX_CAPS_IMAGE_RW) == 0) {
        return false;
    }
    if (!framebufferFormatSupported(gfx::TextureFormat::R32F) ||
        !textureImageWriteSupported(gfx::TextureFormat::R32F)) {
        return false;
    }
    return m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DepthPyramidCompute, 0, 0}).valid();
}

bool ForwardRenderer::depthPyramidMaxComputeSupported() {
    if (!m_pipelineSettings.supportGpuDrivenGeometry) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    if (caps == nullptr || (caps->supported & BGFX_CAPS_COMPUTE) == 0 || (caps->supported & BGFX_CAPS_IMAGE_RW) == 0) {
        return false;
    }
    if (!framebufferFormatSupported(gfx::TextureFormat::R32F) ||
        !textureImageWriteSupported(gfx::TextureFormat::R32F)) {
        return false;
    }
    return m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DepthPyramidMaxCompute, 0, 0}).valid();
}

gfx::TextureFormat ForwardRenderer::selectSsaoFormat() const {
    if (framebufferFormatSupported(gfx::TextureFormat::R8)) {
        return gfx::TextureFormat::R8;
    }
    HBG_LOGW("R8 SSAO target is not framebuffer-capable; using RGBA8");
    return gfx::TextureFormat::RGBA8;
}

void ForwardRenderer::syncTaaJitter() {
    const TaaSettings& taa = m_postProcessChain.settings().taa;
    m_viewState.setJitterScale(taa.jitterScale);
    m_jitterEnabled = taa.enabled;
}

void ForwardRenderer::setGpuLightListEnabled(bool enabled) {
    if (m_gpuLightListEnabled == enabled) {
        return;
    }
    m_gpuLightListEnabled = enabled;
    m_pipelineSettings.supportGpuLightList = enabled;
    m_gpuLightListWarningLogged = false;
}

void ForwardRenderer::setGpuLightListBufferEnabled(bool enabled) {
    if (m_gpuLightListBufferEnabled == enabled) {
        return;
    }
    m_gpuLightListBufferEnabled = enabled;
    m_pipelineSettings.supportGpuLightListBuffers = enabled;
    m_gpuLightListWarningLogged = false;
}

void ForwardRenderer::setGpuDrivenGeometryEnabled(bool enabled) {
    if (m_pipelineSettings.supportGpuDrivenGeometry == enabled) {
        return;
    }
    m_pipelineSettings.supportGpuDrivenGeometry = enabled;
    m_gpuDrivenRequested = enabled;
    m_gpuDrivenWarningLogged = false;
    releaseGpuDrivenDrawData(m_gpuDrivenForward);
    releaseGpuDrivenDrawData(m_gpuDrivenGbuffer);
    releaseGpuDrivenDrawData(m_gpuDrivenTransparent);
    releaseGpuDrivenDrawData(m_gpuDrivenPrepass);
    releaseGpuDrivenDrawData(m_gpuDrivenPrepassSecond);
    releaseGpuDrivenHiZTextures();
    m_depthPyramidMaxComputeActive = false;
}

void ForwardRenderer::setGpuSkinningEnabled(bool enabled) {
    if (m_gpuSkinningEnabled == enabled) {
        return;
    }
    m_gpuSkinningEnabled = enabled;
    m_pipelineSettings.supportGpuSkinning = enabled;
    m_gpuSkinningWarningLogged = false;
}

ForwardRenderer::ForwardRenderer() = default;

ForwardRenderer::~ForwardRenderer() {
    releaseVfx();
}

void ForwardRenderer::setSettings(const PipelineSettings& pipelineSettings, const FrameSettings& frameSettings) {
    m_pipelineSettings = pipelineSettings;
    if (!m_pipelineSettings.supportVFX && m_vfxInitialized) {
        releaseVfx();
    }
    m_pipelineSettings.lightListCapacity = sanitizeLightListCapacity(m_pipelineSettings.lightListCapacity);
    m_cookieAtlas.configure(m_pipelineSettings.cookieAtlasSize, m_pipelineSettings.supportCookieAtlas);
    m_lightListCapacity = m_pipelineSettings.lightListCapacity;
    m_lightListTextureCapacity = m_lightListCapacity;
    m_lightListEffectiveCapacity = m_lightListCapacity;
    m_lightListCapacityWarningLogged = false;
    m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(kRenderingLayersMask), 0.0f, 0.0f, 0.0f);
    m_objectUniforms.lightmapST = Vec4(1.0f, 1.0f, 0.0f, 0.0f);
    m_objectUniforms.lightmapParams = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    m_defaultFrameSettings = frameSettings;
    m_defaultFrameSettings.sanitize(m_pipelineSettings);
    m_frameSettings = m_defaultFrameSettings;
    m_frameSettingsInitialized = false;
    m_frameSettingsCameraValid = false;
    setGpuLightListEnabled(m_pipelineSettings.supportGpuLightList);
    setGpuLightListBufferEnabled(m_pipelineSettings.supportGpuLightListBuffers);
    setGpuSkinningEnabled(m_pipelineSettings.supportGpuSkinning);
    m_litVariantsEnabled = m_pipelineSettings.supportLitVariants;
    m_litVariantTilesEnabled = m_pipelineSettings.supportLitVariants && m_pipelineSettings.supportLitVariantTiles;
    m_litVariantsActive = false;
    m_litVariantTileActive = false;
    m_litVariantsWarningLogged = false;
    m_litVariantImsWarningLogged = false;
    m_litVariantTileWarningLogged = false;
    m_postProcessChain.setSettings(m_postProcessSettings, m_pipelineSettings, m_frameSettings);
    syncTaaJitter();
    m_formatWarningLogged = false;
    m_deferredFallbackLogged = false;
    m_decalFallbackLogged = false;
    m_areaEvsmBlurWarningLogged = false;
    HBG_LOGI("frame settings: lit={} shadows={} opaque={} transparent={} postprocess={} motionVectors={} "
             "transparentPrepass={} lightLayers={}",
             m_frameSettings.litShaderMode() == LitShaderMode::Deferred ? "deferred" : "forward",
             m_frameSettings.isEnabled(FrameSettingsField::ShadowMaps),
             m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects),
             m_frameSettings.isEnabled(FrameSettingsField::TransparentObjects),
             m_frameSettings.isEnabled(FrameSettingsField::Postprocess),
             m_frameSettings.isEnabled(FrameSettingsField::MotionVectors),
             m_pipelineSettings.supportTransparentDepthPrepass &&
                     m_frameSettings.isEnabled(FrameSettingsField::TransparentPrepass)
                 ? "true"
                 : "false",
             m_pipelineSettings.supportLightLayers ? "true" : "false");
}

bool ForwardRenderer::setShadowSettings(const ShadowSettings& settings) {
    m_shadowSettings = settings;
    sanitizeShadowSettings(m_shadowSettings);
    updateContactShadowUniforms();
    if (!m_valid) {
        return true;
    }
    return m_shadowManager.setSettings(m_shadowSettings);
}

void ForwardRenderer::updateContactShadowUniforms() {
    const ContactShadowSettings& contact = m_shadowSettings.contactShadows;
    m_contactUniforms.params =
        Vec4(contact.length, contact.distanceScaleFactor, contact.minDistance, contact.maxDistance);
    m_contactUniforms.params2 =
        Vec4(contact.fadeDistance, contact.fadeInDistance, contact.rayBias, contact.thicknessScale);
    m_contactUniforms.params3 = Vec4(static_cast<float>(contact.sampleCount), contact.opacity,
                                     contact.directionalOnly ? 1.0f : 0.0f, contact.halfResolution ? 1.0f : 0.0f);
    m_contactUniforms.params4 = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
}

void ForwardRenderer::setPostProcessSettings(const PostProcessSettings& settings) {
    m_defaultPostProcessSettings = settings;
    sanitizePostProcessSettings(m_defaultPostProcessSettings);
    m_postProcessSettings = m_defaultPostProcessSettings;
    rebuildVolumeDefaults();
    m_postProcessChain.setSettings(m_postProcessSettings, m_pipelineSettings, m_frameSettings);
    syncTaaJitter();
}

void ForwardRenderer::setPostProcessProfile(const PostProcessProfile& profile) {
    setPostProcessSettings(profile.settings);
    m_postProcessChain.setProfile(profile, m_pipelineSettings, m_frameSettings);
    syncTaaJitter();
}

void ForwardRenderer::setVolumes(const std::vector<RenderVolume>& volumes, uint32_t layerMask) {
    m_volumeManager.setVolumes(volumes);
    m_volumeLayerMask = layerMask;
    invalidateVolumeHashes();
}

void ForwardRenderer::setVolumesEnabled(bool enabled) {
    m_volumesEnabled = enabled;
    invalidateVolumeHashes();
}

void ForwardRenderer::setVolumeTrigger(const Vec3& trigger) {
    m_volumeTrigger = trigger;
    m_hasVolumeTrigger = true;
    invalidateVolumeHashes();
}

void ForwardRenderer::clearVolumeTrigger() {
    m_hasVolumeTrigger = false;
    invalidateVolumeHashes();
}

void ForwardRenderer::setVolumeDefaultProfiles(VolumeDefaultProfiles profiles) {
    m_volumeManager.setDefaultProfiles(std::move(profiles));
    rebuildVolumeDefaults();
}

void ForwardRenderer::setCameraIndex(uint32_t index) {
    if (m_cameraIndex == index) {
        return;
    }
    m_cameraIndex = index;
    cameraVolumeState();
}

ForwardRenderer::CameraVolumeState& ForwardRenderer::cameraVolumeState() {
    const auto it = m_cameraVolumeStates.find(m_cameraIndex);
    if (it != m_cameraVolumeStates.end()) {
        return *it->second;
    }

    auto state = std::make_unique<CameraVolumeState>();
    initializeCameraVolumeState(*state);
    CameraVolumeState* raw = state.get();
    m_cameraVolumeStates.emplace(m_cameraIndex, std::move(state));
    return *raw;
}

void ForwardRenderer::initializeCameraVolumeState(CameraVolumeState& state) {
    state.stack.setDefaultSettings(m_defaultPostProcessSettings);
    m_volumeManager.applyDefaultProfiles(state.stack);
    state.hash = 0;
    state.hasHash = false;
}

void ForwardRenderer::rebuildVolumeDefaults() {
    for (auto& entry : m_cameraVolumeStates) {
        if (entry.second != nullptr) {
            initializeCameraVolumeState(*entry.second);
        }
    }
}

void ForwardRenderer::invalidateVolumeHashes() {
    for (auto& entry : m_cameraVolumeStates) {
        if (entry.second != nullptr) {
            entry.second->hasHash = false;
        }
    }
}

void ForwardRenderer::updateVolumes() {
    CameraVolumeState& state = cameraVolumeState();
    VolumeStack& stack = state.stack;

    const Mat4& world = m_camera.world;
    const Vec3 cameraPosition(world[12], world[13], world[14]);
    const Vec3 trigger = m_hasVolumeTrigger ? m_volumeTrigger : cameraPosition;

    if (!m_volumesEnabled) {
        stack.resetToDefault();
        stack.requiresReset = false;
    } else {
        m_volumeManager.update(stack, trigger, m_volumeLayerMask, false);
    }

    const uint64_t hash = stack.hash();
    if (state.hasHash && hash == state.hash) {
        return;
    }

    state.hash = hash;
    state.hasHash = true;
    stack.bake(m_postProcessSettings);
    sanitizePostProcessSettings(m_postProcessSettings);
    m_postProcessChain.setSettings(m_postProcessSettings, m_pipelineSettings, m_frameSettings);
    syncTaaJitter();
}

void ForwardRenderer::setSsaoSettings(const SsaoSettings& settings) {
    const bool temporalChanged = m_ssaoSettings.temporalAccumulation != settings.temporalAccumulation;
    m_ssaoSettings = settings;
    sanitizeSsaoSettings(m_ssaoSettings);
    if (temporalChanged || !m_ssaoSettings.temporalAccumulation) {
        releaseSsaoHistory();
        m_ssaoTemporalFallbackLogged = false;
    }
}

void ForwardRenderer::setSsrSettings(const SsrSettings& settings) {
    const bool temporalChanged = m_ssrSettings.temporalAccumulation != settings.temporalAccumulation;
    m_ssrSettings = settings;
    sanitizeSsrSettings(m_ssrSettings);
    if (temporalChanged || !m_ssrSettings.temporalAccumulation) {
        releaseSsrHistory();
    }
}

void ForwardRenderer::setSsgiSettings(const SsgiSettings& settings) {
    const bool temporalChanged = m_ssgiSettings.temporalAccumulation != settings.temporalAccumulation;
    m_ssgiSettings = settings;
    sanitizeSsgiSettings(m_ssgiSettings);
    if (temporalChanged || !m_ssgiSettings.temporalAccumulation) {
        releaseSsgiHistory();
    }
}

void ForwardRenderer::setVolumetricFogSettings(const VolumetricFogSettings& settings) {
    m_volumetricFogSettings = settings;
    sanitizeVolumetricFogSettings(m_volumetricFogSettings);
    m_volumetricFogLogged = false;
    releaseVolumetricFogHistory();
    releaseVolumetricFogVBuffer();
    m_volumetricFogActive = false;
    m_volumetricFogSteps = 0;
    m_volumetricFogWidth = 0;
    m_volumetricFogHeight = 0;
    m_volumetricFogTemporalActive = false;
    m_volumetricFogPunctualLights = 0;
    m_volumetricFogLocalVolumes = 0;
    m_volumetricFogLocalMasks = 0;
}

void ForwardRenderer::setRenderScale(float scale) {
    const float sanitized = std::clamp(scale, 0.1f, 1.0f);
    if (sanitized == m_renderScale) {
        return;
    }
    HBG_LOGI("forward renderer render scale: {:.3f} -> {:.3f}", m_renderScale, sanitized);
    const bool preserveTaaHistory = m_renderScale < 1.0f && sanitized < 1.0f && m_postProcessChain.taaActive() &&
                                    m_postProcessChain.settings().taa.upscale;
    m_renderScale = sanitized;
    m_graphMaterialSystem.setGlobalMipBias(std::log2(sanitized));
    if (preserveTaaHistory) {
        HBG_LOGI("dynamic resolution: preserving TAAU history across scale change");
        m_postProcessChain.resetHistoryPreservingTaa();
        m_preserveHistoryOnScaleChange = true;
    } else {
        m_viewState.resetHistory();
        m_postProcessChain.resetHistory();
        m_preserveHistoryOnScaleChange = false;
    }
    releaseSsaoHistory();
    releaseSsrHistory();
    releaseSsgiHistory();
    releaseVolumetricFogHistory();
}

void ForwardRenderer::resetHistory() {
    m_viewState.resetHistory();
    m_postProcessChain.resetHistory();
    m_preserveHistoryOnScaleChange = false;
    releaseSsaoHistory();
    releaseSsrHistory();
    releaseSsgiHistory();
    releaseVolumetricFogHistory();
}

void ForwardRenderer::setHdrOutput(bool enabled, float paperWhiteNits, float maxLuminanceNits,
                                   gfx::TextureHandle overlay) {
    const bool sanitizedEnabled = enabled;
    const float sanitizedPaperWhite =
        std::isfinite(paperWhiteNits) && paperWhiteNits > 0.0f ? paperWhiteNits : 203.0f;
    const float sanitizedMax =
        std::isfinite(maxLuminanceNits) && maxLuminanceNits >= sanitizedPaperWhite
            ? maxLuminanceNits
            : std::max(sanitizedPaperWhite, 1000.0f);
    if (m_hdrOutputEnabled == sanitizedEnabled && m_hdrPaperWhiteNits == sanitizedPaperWhite &&
        m_hdrMaxLuminanceNits == sanitizedMax && m_hdrOverlay == overlay) {
        return;
    }
    if (m_hdrOutputEnabled != sanitizedEnabled) {
        m_postProcessChain.resetHistory();
    }
    m_hdrOutputEnabled = sanitizedEnabled;
    m_hdrPaperWhiteNits = sanitizedPaperWhite;
    m_hdrMaxLuminanceNits = sanitizedMax;
    m_hdrOverlay = overlay;
}

bool ForwardRenderer::init(gfx::ResourceManager& resources, RenderScene& scene, uint16_t width, uint16_t height) {
    m_resources = &resources;
    m_width = width;
    m_height = height;
    m_postProcessWallTotalMs = 0.0;
    m_postProcessWallFrames = 0;
    setSettings(PipelineSettings::defaults(), FrameSettings::defaults(FrameSettingsRenderType::Camera));

    if (!m_materialSystem.init(resources, scene)) {
        HBG_LOGE("forward renderer: material system initialization failed");
        return false;
    }
    std::string graphMaterialError;
    if (!m_graphMaterialSystem.init(resources, scene, &graphMaterialError)) {
        HBG_LOGW("forward renderer: graph materials disabled: {}", graphMaterialError);
    }
    m_materialSamplers = m_materialSystem.samplers();
    m_lightmapSampler = resources.createUniform({"s_lightmapSH", gfx::UniformType::Sampler, 1});
    m_vtPageTableSampler = resources.createUniform({"s_vtPageTable", gfx::UniformType::Sampler, 1});

    std::string lightmapError;
    if (!m_lightmapSet.load(resources, scene, &lightmapError)) {
        HBG_LOGW("lightmap: SH array upload failed: {}", lightmapError);
    } else if (m_lightmapSet.valid()) {
        HBG_LOGI("lightmap: SH array ready atlases={} layers={} size={}", m_lightmapSet.atlasCount(),
                 m_lightmapSet.layerCount(), m_lightmapSet.atlases().front().size);
    }

    if (!ensureLocalFogMaskTextures(resources, scene)) {
        HBG_LOGW("local fog: mask texture upload failed; masked volumes will use constant density");
    }

    if (!m_shaderLibrary.init(resources, HBG_SHADER_ROOT)) {
        HBG_LOGE("forward renderer: shader library initialization failed (root='{}')", HBG_SHADER_ROOT);
        return false;
    }
    if (!m_globalBinder.init(resources) || !m_passBinder.init(resources) || !m_clusterBinder.init(resources) ||
        !m_ssaoBinder.init(resources) || !m_ssrBinder.init(resources) || !m_ssgiBinder.init(resources) ||
        !m_decalBinder.init(resources) || !m_materialBinder.init(resources) || !m_objectBinder.init(resources) ||
        !m_prepassBinder.init(resources) || !m_environmentBinder.init(resources) || !m_probeBinder.init(resources) ||
        !m_debugBinder.init(resources) || !m_fogBinder.init(resources) || !m_contactBinder.init(resources) ||
        !m_virtualTextureBinder.init(resources)) {
        HBG_LOGE("forward renderer: uniform block initialization failed");
        return false;
    }
    sanitizeShadowSettings(m_shadowSettings);
    if (!m_shadowManager.init(resources, m_shadowSettings)) {
        HBG_LOGW("forward renderer: shadow atlas initialization failed; shadows disabled");
        m_shadowsEnabled = false;
    }

    gfx::TextureDesc lightDataDesc;
    lightDataDesc.width = static_cast<uint16_t>(kLightDataTextureWidth);
    lightDataDesc.height = static_cast<uint16_t>(kLightDataTextureRows);
    lightDataDesc.format = gfx::TextureFormat::RGBA32F;
    lightDataDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    lightDataDesc.name = "lighting.lightData";
    m_lightDataTexture = resources.createTexture(lightDataDesc);

    gfx::TextureDesc lightScreenBoundsDesc;
    lightScreenBoundsDesc.width = static_cast<uint16_t>(kMaxGpuLights * 2u);
    lightScreenBoundsDesc.height = 1;
    lightScreenBoundsDesc.format = gfx::TextureFormat::RGBA32F;
    lightScreenBoundsDesc.computeWrite = true;
    lightScreenBoundsDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    lightScreenBoundsDesc.name = "lighting.lightScreenBounds";
    m_lightScreenBoundsTexture = resources.createTexture(lightScreenBoundsDesc);

    gfx::TextureDesc lightViewRowsDesc;
    lightViewRowsDesc.width = 6;
    lightViewRowsDesc.height = 1;
    lightViewRowsDesc.format = gfx::TextureFormat::RGBA32F;
    lightViewRowsDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    lightViewRowsDesc.name = "lighting.lightViewRows";
    m_lightViewRowsTexture = resources.createTexture(lightViewRowsDesc);

    m_lightDataSampler = resources.createUniform({"s_lightData", gfx::UniformType::Sampler, 1});
    m_lightListSampler = resources.createUniform({"s_lightList", gfx::UniformType::Sampler, 1});
    m_lightScreenBoundsSampler = resources.createUniform({"s_lightScreenBounds", gfx::UniformType::Sampler, 1});
    m_lightBigTileSampler = resources.createUniform({"s_lightBigTileList", gfx::UniformType::Sampler, 1});
    m_lightViewRowsSampler = resources.createUniform({"s_lightViewRows", gfx::UniformType::Sampler, 1});
    m_shadowSampler = resources.createUniform({"s_shadowMap", gfx::UniformType::Sampler, 1});
    m_shadowPunctualSampler = resources.createUniform({"s_shadowMapPunctual", gfx::UniformType::Sampler, 1});
    m_shadowPointSampler = resources.createUniform({"s_shadowMapPoint", gfx::UniformType::Sampler, 1});
    m_shadowPointPunctualSampler = resources.createUniform({"s_shadowMapPointPunctual", gfx::UniformType::Sampler, 1});
    m_shadowCopySampler = resources.createUniform({"s_shadowCachedAtlas", gfx::UniformType::Sampler, 1});
    m_shadowCopyParamsUniform = resources.createUniform({"u_shadowCopyParams", gfx::UniformType::Vec4, 1});
    m_shadowMomentSlotUniform = resources.createUniform({"u_shadowMomentSlot", gfx::UniformType::Vec4, 1});
    m_shadowMomentParamsUniform = resources.createUniform({"u_shadowMomentParams", gfx::UniformType::Vec4, 1});
    m_skinParamsUniform = resources.createUniform({"u_skin_params", gfx::UniformType::Vec4, 1});
    m_deformBoundsParamsUniform = resources.createUniform({"u_bounds_params", gfx::UniformType::Vec4, 1});
    m_gpuDrivenParamsUniform = resources.createUniform({"u_gpuDrivenParams", gfx::UniformType::Vec4, 1});
    m_gpuDrivenCullModeUniform = resources.createUniform({"u_gpuDrivenCullMode", gfx::UniformType::Vec4, 1});
    m_gpuSortParamsUniform = resources.createUniform({"u_gpuSortParams", gfx::UniformType::Vec4, 1});
    m_bindlessMaterialUniform = resources.createUniform({"u_bindlessMaterialData", gfx::UniformType::Vec4, 32 * 12});
    m_shadowMomentDepthSampler = resources.createUniform({"s_shadowDepth", gfx::UniformType::Sampler, 1});
    m_shadowMomentSampler = resources.createUniform({"s_shadowMoment", gfx::UniformType::Sampler, 1});
    gfx::TextureDesc shadowMomentSatFallback;
    shadowMomentSatFallback.format = gfx::TextureFormat::RGBA32U;
    shadowMomentSatFallback.computeWrite = true;
    shadowMomentSatFallback.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    shadowMomentSatFallback.name = "shadow.momentSatFallback";
    m_shadowMomentSatFallback = resources.createTexture(shadowMomentSatFallback);
    m_depthSourceSampler = resources.createUniform({"s_depthSource", gfx::UniformType::Sampler, 1});
    for (std::size_t index = 0; index < m_spriteSecondarySamplers.size(); ++index) {
        const std::string name = "s_secondary" + std::to_string(index);
        m_spriteSecondarySamplers[index] = resources.createUniform({name.c_str(), gfx::UniformType::Sampler, 1});
    }
    m_planarColorUniform = resources.createUniform({"u_planarColor", gfx::UniformType::Vec4, 1});
    m_planarParamsUniform = resources.createUniform({"u_planarParams", gfx::UniformType::Vec4, 1});
    m_planarPointUniform = resources.createUniform({"u_planarPoint", gfx::UniformType::Vec4, 1});
    m_planarPositionUniform = resources.createUniform({"u_planarPosition", gfx::UniformType::Vec4, 1});
    m_planarNormalParamsUniform = resources.createUniform({"u_planarNormal", gfx::UniformType::Vec4, 1});
    m_planarNormalSampler = resources.createUniform({"s_planarNormal", gfx::UniformType::Sampler, 1});
    m_planarCookieUniform = resources.createUniform({"u_planarCookie", gfx::UniformType::Vec4, 1});
    m_planarCookieParamsUniform = resources.createUniform({"u_planarCookieParams", gfx::UniformType::Vec4, 1});
    m_planarCookieSampler = resources.createUniform({"s_planarCookie", gfx::UniformType::Sampler, 1});
    m_planarShadowParamsUniform = resources.createUniform({"u_planarShadow", gfx::UniformType::Vec4, 1});
    m_planarShadowSampler = resources.createUniform({"s_planarShadow", gfx::UniformType::Sampler, 1});
    m_planarModelUniform = resources.createUniform({"u_planarModel", gfx::UniformType::Mat4, 1});
    m_planarWorldToLightUniform = resources.createUniform({"u_planarWorldToLight", gfx::UniformType::Mat4, 1});
    for (std::size_t index = 0; index < m_planarStyleSamplers.size(); ++index) {
        const std::string samplerName = "s_planarStyle" + std::to_string(index);
        const std::string uniformName = "u_planarStyle" + std::to_string(index);
        m_planarStyleSamplers[index] = resources.createUniform({samplerName.c_str(), gfx::UniformType::Sampler, 1});
        m_planarStyleUniforms[index] = resources.createUniform({uniformName.c_str(), gfx::UniformType::Vec4, 1});
    }
    m_contactShadowSampler = resources.createUniform({"s_contactShadow", gfx::UniformType::Sampler, 1});
    m_normalSampler = resources.createUniform({"s_normalBuffer", gfx::UniformType::Sampler, 1});
    m_motionVectorSampler = resources.createUniform({"s_motionVectors", gfx::UniformType::Sampler, 1});
    m_depthPyramidSampler = resources.createUniform({"s_depthPyramid", gfx::UniformType::Sampler, 1});
    m_depthDebugSampler = resources.createUniform({"s_depthDebug", gfx::UniformType::Sampler, 1});
    m_shadowAtlasSampler = resources.createUniform({"s_shadowAtlas", gfx::UniformType::Sampler, 1});
    m_fogSourceSampler = resources.createUniform({"s_fogSource", gfx::UniformType::Sampler, 1});
    m_fogHistorySampler = resources.createUniform({"s_fogHistory", gfx::UniformType::Sampler, 1});
    m_fogVBufferSampler = resources.createUniform({"s_fogVBufferLighting", gfx::UniformType::Sampler, 1});
    m_fogVBufferDensitySampler = resources.createUniform({"s_fogVBufferDensity", gfx::UniformType::Sampler, 1});
    m_fogVBufferLightCountSampler =
        resources.createUniform({"s_fogVBufferLightCount", gfx::UniformType::Sampler, 1});
    m_fogVBufferHistorySampler = resources.createUniform({"s_fogVBufferHistory", gfx::UniformType::Sampler, 1});
    m_fogVBufferSurfaceSampler = resources.createUniform({"s_fogVBufferSurface", gfx::UniformType::Sampler, 1});
    m_fogVBufferSurfaceHistorySampler =
        resources.createUniform({"s_fogVBufferSurfaceHistory", gfx::UniformType::Sampler, 1});
    m_fogLowResSampler = resources.createUniform({"s_fogLowRes", gfx::UniformType::Sampler, 1});
    constexpr std::array<const char*, kMaxLocalFogMasks> kFogMaskSamplerNames = {
        "s_fogMask0",
        "s_fogMask1",
        "s_fogMask2",
        "s_fogMask3",
    };
    for (std::size_t index = 0; index < m_fogMaskSamplers.size(); ++index) {
        m_fogMaskSamplers[index] = resources.createUniform({kFogMaskSamplerNames[index], gfx::UniformType::Sampler, 1});
    }
    m_environmentSampler = resources.createUniform({"s_environmentMap", gfx::UniformType::Sampler, 1});
    m_probeArraySampler = resources.createUniform({"s_probeMaps", gfx::UniformType::Sampler, 1});
    m_probeCaptureAtlasSampler = resources.createUniform({"s_probeCaptureAtlas", gfx::UniformType::Sampler, 1});
    m_probeConvolveParams = resources.createUniform({"u_probeConvolveParams", gfx::UniformType::Vec4, 1});
    m_probeConvolveInfo = resources.createUniform({"u_probeConvolveInfo", gfx::UniformType::Vec4, 1});
    m_cookieAtlasSampler = resources.createUniform({"s_cookieAtlas", gfx::UniformType::Sampler, 1});
    m_ssaoSampler = resources.createUniform({"s_ssao", gfx::UniformType::Sampler, 1});
    m_bakedIndirectSampler = resources.createUniform({"s_bakedIndirect", gfx::UniformType::Sampler, 1});
    m_refractionSourceDepthSampler = resources.createUniform({"s_refractionSourceDepth", gfx::UniformType::Sampler, 1});
    m_refractionPreColorSampler = resources.createUniform({"s_refractionPreColor", gfx::UniformType::Sampler, 1});
    m_bakedGICompositeModeUniform = resources.createUniform({"u_bakedGICompositeMode", gfx::UniformType::Vec4, 1});
    m_waterParamsUniform = resources.createUniform({"u_waterParams", gfx::UniformType::Vec4, 1});
    m_waterExtinctionUniform = resources.createUniform({"u_waterExtinction", gfx::UniformType::Vec4, 1});
    m_waterScatteringUniform = resources.createUniform({"u_waterScattering", gfx::UniformType::Vec4, 1});
    m_waterSurfaceUniform = resources.createUniform({"u_waterSurface", gfx::UniformType::Vec4, 1});
    m_waterSurfaceColorUniform = resources.createUniform({"u_waterSurfaceColor", gfx::UniformType::Vec4, 1});
    m_waterSurfaceWaveUniform = resources.createUniform({"u_waterSurfaceWave", gfx::UniformType::Vec4, 1});
    m_waterSurfaceRefractionUniform = resources.createUniform({"u_waterSurfaceRefraction", gfx::UniformType::Vec4, 1});
    m_waterSurfaceFadeUniform = resources.createUniform({"u_waterSurfaceFade", gfx::UniformType::Vec4, 1});
    m_waterWindUniform = resources.createUniform({"u_waterWind", gfx::UniformType::Vec4, 1});
    m_waterCausticsUniform = resources.createUniform({"u_waterCaustics", gfx::UniformType::Vec4, 1});
    m_waterFoamUniform = resources.createUniform({"u_waterFoam", gfx::UniformType::Vec4, 1});
    m_waterFoamColorUniform = resources.createUniform({"u_waterFoamColor", gfx::UniformType::Vec4, 1});
    m_waterFoam2Uniform = resources.createUniform({"u_waterFoam2", gfx::UniformType::Vec4, 1});
    m_waterFoamSampler = resources.createUniform({"s_waterFoamTexture", gfx::UniformType::Sampler, 1});
    m_waterFoamMaskUniform = resources.createUniform({"u_waterFoamMask", gfx::UniformType::Vec4, 1});
    m_waterFoamMaskSampler =
        resources.createUniform({"s_waterFoamMaskTexture", gfx::UniformType::Sampler, 1});
    m_waterMaskUniform = resources.createUniform({"u_waterMask", gfx::UniformType::Vec4, 1});
    m_waterMaskRemapUniform = resources.createUniform({"u_waterMaskRemap", gfx::UniformType::Vec4, 1});
    m_waterMaskSampler = resources.createUniform({"s_waterMaskTexture", gfx::UniformType::Sampler, 1});
    m_waterLargeCurrentUniform = resources.createUniform({"u_waterLargeCurrent", gfx::UniformType::Vec4, 1});
    m_waterLargeCurrentParamsUniform =
        resources.createUniform({"u_waterLargeCurrentParams", gfx::UniformType::Vec4, 1});
    m_waterLargeCurrentSampler =
        resources.createUniform({"s_waterLargeCurrentTexture", gfx::UniformType::Sampler, 1});
    m_waterRipplesCurrentUniform =
        resources.createUniform({"u_waterRipplesCurrent", gfx::UniformType::Vec4, 1});
    m_waterRipplesCurrentParamsUniform =
        resources.createUniform({"u_waterRipplesCurrentParams", gfx::UniformType::Vec4, 1});
    m_waterRipplesCurrentSampler =
        resources.createUniform({"s_waterRipplesCurrentTexture", gfx::UniformType::Sampler, 1});
    m_waterCurrentUniform = resources.createUniform({"u_waterCurrent", gfx::UniformType::Vec4, 1});
    m_waterCurrentDecalUniform =
        resources.createUniform({"u_waterCurrentDecal", gfx::UniformType::Mat4, 1});
    m_waterBandsUniform = resources.createUniform({"u_waterBands", gfx::UniformType::Vec4, 1});
    m_waterBandFadeUniform = resources.createUniform({"u_waterBandFade", gfx::UniformType::Vec4, 1});
    m_waterBandFade2Uniform = resources.createUniform({"u_waterBandFade2", gfx::UniformType::Vec4, 1});
    m_ssaoInputSampler = resources.createUniform({"s_ssaoInput", gfx::UniformType::Sampler, 1});
    m_ssaoHistorySampler = resources.createUniform({"s_ssaoHistory", gfx::UniformType::Sampler, 1});
    m_ssrSampler = resources.createUniform({"s_ssr", gfx::UniformType::Sampler, 1});
    m_ssrHistorySampler = resources.createUniform({"s_ssrHistory", gfx::UniformType::Sampler, 1});
    m_ssgiSampler = resources.createUniform({"s_ssgi", gfx::UniformType::Sampler, 1});
    m_ssgiRawSampler = resources.createUniform({"s_ssgiRaw", gfx::UniformType::Sampler, 1});
    m_ssgiHistorySampler = resources.createUniform({"s_ssgiHistory", gfx::UniformType::Sampler, 1});
    m_ssgiHistoryDepthSampler = resources.createUniform({"s_ssgiHistoryDepth", gfx::UniformType::Sampler, 1});
    m_ssgiHistoryNormalSampler = resources.createUniform({"s_ssgiHistoryNormal", gfx::UniformType::Sampler, 1});
    m_decalAlbedoSampler = resources.createUniform({"s_decalAlbedo", gfx::UniformType::Sampler, 1});
    m_decalNormalSampler = resources.createUniform({"s_decalNormal", gfx::UniformType::Sampler, 1});
    m_decalMaskSampler = resources.createUniform({"s_decalMask", gfx::UniformType::Sampler, 1});
    constexpr std::array<const char*, 4> kDecalSamplerNames = {
        "s_decal0",
        "s_decal1",
        "s_decal2",
        "s_decal3",
    };
    for (std::size_t index = 0; index < m_decalSamplers.size(); ++index) {
        m_decalSamplers[index] = resources.createUniform({kDecalSamplerNames[index], gfx::UniformType::Sampler, 1});
    }
    constexpr std::array<const char*, 5> kGBufferSamplerNames = {
        "s_gbuffer0", "s_gbuffer1", "s_gbuffer2", "s_gbuffer3", "s_gbuffer4",
    };
    for (std::size_t index = 0; index < m_gbufferSamplers.size(); ++index) {
        m_gbufferSamplers[index] = resources.createUniform({kGBufferSamplerNames[index], gfx::UniformType::Sampler, 1});
    }
    constexpr std::array<float, 4> kBlackPixel = {0.0f, 0.0f, 0.0f, 1.0f};
    gfx::TextureDesc environmentFallbackDesc;
    environmentFallbackDesc.width = 1;
    environmentFallbackDesc.height = 1;
    environmentFallbackDesc.format = gfx::TextureFormat::RGBA32F;
    environmentFallbackDesc.flags = BGFX_SAMPLER_UVW_CLAMP;
    environmentFallbackDesc.data = kBlackPixel.data();
    environmentFallbackDesc.dataSize = static_cast<uint32_t>(sizeof(kBlackPixel));
    environmentFallbackDesc.name = "sky.fallback";
    m_environmentFallback = resources.createTexture(environmentFallbackDesc);

    constexpr std::array<float, 4> kWhiteFloatPixel = {1.0f, 1.0f, 1.0f, 1.0f};
    gfx::TextureDesc probeArrayFallbackDesc;
    probeArrayFallbackDesc.width = 1;
    probeArrayFallbackDesc.height = 1;
    probeArrayFallbackDesc.layers = 1;
    probeArrayFallbackDesc.format = gfx::TextureFormat::RGBA32F;
    probeArrayFallbackDesc.flags = BGFX_SAMPLER_UVW_CLAMP;
    probeArrayFallbackDesc.data = kWhiteFloatPixel.data();
    probeArrayFallbackDesc.dataSize = static_cast<uint32_t>(sizeof(kWhiteFloatPixel));
    probeArrayFallbackDesc.name = "probe.fallbackArray";
    m_probeArrayFallback = resources.createTexture(probeArrayFallbackDesc);
    m_cookieAtlasFallback = createSolidTexture(resources, 255, 255, 255, 255, "cookieAtlas.fallback");

    std::string probeError;
    if (!m_probeManager.load(resources, scene.probes, scene.images, &probeError)) {
        HBG_LOGW("probes: static reflection probe upload failed: {}", probeError);
    }

    constexpr std::array<uint8_t, 4> kWhitePixel = {255, 255, 255, 255};
    gfx::TextureDesc ssaoFallbackDesc;
    ssaoFallbackDesc.width = 1;
    ssaoFallbackDesc.height = 1;
    ssaoFallbackDesc.format = gfx::TextureFormat::RGBA8;
    ssaoFallbackDesc.flags = BGFX_SAMPLER_UVW_CLAMP;
    ssaoFallbackDesc.data = kWhitePixel.data();
    ssaoFallbackDesc.dataSize = static_cast<uint32_t>(sizeof(kWhitePixel));
    ssaoFallbackDesc.name = "ssao.fallback";
    m_ssaoFallback = resources.createTexture(ssaoFallbackDesc);
    m_bakedIndirectFallback = createSolidTexture(resources, 0, 0, 0, 0, "bakedIndirect.fallback");
    m_contactShadowFallback = createSolidTexture(resources, 0, 0, 0, 0, "contactShadow.fallback");

    m_decalFallbackTextures[0] = createSolidTexture(resources, 255, 255, 255, 255, "decal.fallback.albedo");
    m_decalFallbackTextures[1] = createSolidTexture(resources, 128, 128, 255, 255, "decal.fallback.normal");
    m_decalFallbackTextures[2] = createSolidTexture(resources, 255, 255, 255, 255, "decal.fallback.mask");
    m_waterFoamFallback = createSolidTexture(resources, 255, 255, 255, 255, "water.foamTexture.fallback");
    m_waterFoamMaskFallback = createSolidTexture(resources, 255, 255, 255, 255, "water.foamMask.fallback");
    m_waterMaskFallback = createSolidTexture(resources, 255, 255, 255, 255, "water.mask.fallback");
    m_waterLargeCurrentFallback =
        createSolidTexture(resources, 128, 128, 128, 255, "water.largeCurrent.fallback");

    if (!m_lightDataTexture.valid() || !m_lightDataSampler.valid() || !m_lightmapSampler.valid() ||
        !m_lightListSampler.valid() || !m_lightScreenBoundsSampler.valid() || !m_lightBigTileSampler.valid() ||
        !m_lightViewRowsSampler.valid() || !m_lightViewRowsTexture.valid() || !m_shadowSampler.valid() ||
        !m_shadowPunctualSampler.valid() || !m_shadowPointSampler.valid() || !m_shadowPointPunctualSampler.valid() ||
        !m_shadowCopySampler.valid() || !m_shadowCopyParamsUniform.valid() || !m_shadowMomentSlotUniform.valid() ||
        !m_shadowMomentParamsUniform.valid() || !m_skinParamsUniform.valid() ||
        !m_deformBoundsParamsUniform.valid() || !m_gpuDrivenParamsUniform.valid() ||
        !m_gpuDrivenCullModeUniform.valid() || !m_gpuSortParamsUniform.valid() || !m_bindlessMaterialUniform.valid() ||
        !m_shadowMomentDepthSampler.valid() || !m_shadowMomentSampler.valid() || !m_shadowMomentSatFallback.valid() ||
        !m_depthSourceSampler.valid() ||
        !std::all_of(m_spriteSecondarySamplers.begin(), m_spriteSecondarySamplers.end(),
                     [](gfx::UniformHandle uniform) { return uniform.valid(); }) ||
        !m_normalSampler.valid() || !m_motionVectorSampler.valid() || !m_depthPyramidSampler.valid() ||
        !m_depthDebugSampler.valid() || !m_shadowAtlasSampler.valid() || !m_fogSourceSampler.valid() ||
        !m_fogHistorySampler.valid() || !m_fogVBufferSampler.valid() || !m_fogVBufferDensitySampler.valid() ||
        !m_fogVBufferLightCountSampler.valid() || !m_fogVBufferHistorySampler.valid() ||
        !m_fogVBufferSurfaceSampler.valid() || !m_fogVBufferSurfaceHistorySampler.valid() ||
        !m_fogLowResSampler.valid() ||
        !std::all_of(m_fogMaskSamplers.begin(), m_fogMaskSamplers.end(),
                     [](gfx::UniformHandle uniform) { return uniform.valid(); }) ||
        !m_environmentSampler.valid() || !m_environmentFallback.valid() || !m_probeArraySampler.valid() ||
        !m_probeArrayFallback.valid() || !m_cookieAtlasSampler.valid() || !m_cookieAtlasFallback.valid() ||
        !m_ssaoSampler.valid() || !m_ssaoInputSampler.valid() || !m_ssaoHistorySampler.valid() ||
        !m_ssaoFallback.valid() || !m_bakedIndirectSampler.valid() || !m_refractionSourceDepthSampler.valid() ||
        !m_refractionPreColorSampler.valid() || !m_bakedGICompositeModeUniform.valid() ||
        !m_waterParamsUniform.valid() || !m_waterExtinctionUniform.valid() || !m_waterScatteringUniform.valid() ||
        !m_waterSurfaceUniform.valid() || !m_waterSurfaceColorUniform.valid() || !m_waterSurfaceWaveUniform.valid() ||
        !m_waterSurfaceRefractionUniform.valid() || !m_waterSurfaceFadeUniform.valid() ||
        !m_waterWindUniform.valid() || !m_waterCausticsUniform.valid() || !m_waterFoamUniform.valid() ||
        !m_waterFoamColorUniform.valid() ||
        !m_waterFoam2Uniform.valid() || !m_waterFoamSampler.valid() || !m_waterFoamFallback.valid() ||
        !m_waterFoamMaskUniform.valid() || !m_waterFoamMaskSampler.valid() || !m_waterFoamMaskFallback.valid() ||
        !m_waterMaskUniform.valid() || !m_waterMaskRemapUniform.valid() || !m_waterMaskSampler.valid() ||
        !m_waterMaskFallback.valid() || !m_waterLargeCurrentUniform.valid() ||
        !m_waterLargeCurrentParamsUniform.valid() || !m_waterLargeCurrentSampler.valid() ||
        !m_waterLargeCurrentFallback.valid() || !m_waterRipplesCurrentUniform.valid() ||
        !m_waterRipplesCurrentParamsUniform.valid() || !m_waterRipplesCurrentSampler.valid() ||
        !m_waterCurrentUniform.valid() || !m_waterCurrentDecalUniform.valid() ||
        !m_waterBandsUniform.valid() || !m_waterBandFadeUniform.valid() || !m_waterBandFade2Uniform.valid() ||
        !m_bakedIndirectFallback.valid() || !m_contactShadowFallback.valid() ||
        !m_contactShadowSampler.valid() || !m_ssrSampler.valid() || !m_ssrHistorySampler.valid() ||
        !m_ssgiSampler.valid() || !m_ssgiRawSampler.valid() || !m_ssgiHistorySampler.valid() ||
        !m_ssgiHistoryDepthSampler.valid() || !m_ssgiHistoryNormalSampler.valid() || !m_decalAlbedoSampler.valid() ||
        !m_decalNormalSampler.valid() || !m_decalMaskSampler.valid() ||
        !std::all_of(m_decalSamplers.begin(), m_decalSamplers.end(),
                     [](gfx::UniformHandle uniform) { return uniform.valid(); }) ||
        !std::all_of(m_decalFallbackTextures.begin(), m_decalFallbackTextures.end(),
                     [](gfx::TextureHandle texture) { return texture.valid(); }) ||
        !std::all_of(m_gbufferSamplers.begin(), m_gbufferSamplers.end(),
                     [](gfx::UniformHandle uniform) { return uniform.valid(); })) {
        HBG_LOGE("forward renderer: failed to create light/shadow/prepass/environment/postprocess bindings");
        return false;
    }
    if (!m_lightScreenBoundsTexture.valid()) {
        HBG_LOGW("gpu light list: failed to create screen-bounds texture; the CPU list remains active");
    }

    gfx::VertexLayout fullscreenLayout;
    fullscreenLayout.position().end();
    gfx::BufferDesc fullscreenDesc;
    fullscreenDesc.type = gfx::BufferType::Vertex;
    fullscreenDesc.data = kFullscreenVertices;
    fullscreenDesc.size = sizeof(kFullscreenVertices);
    fullscreenDesc.count = 3;
    fullscreenDesc.layout = &fullscreenLayout;
    fullscreenDesc.name = "tonemap.fullscreen";
    m_fullscreenVertexBuffer = resources.createBuffer(fullscreenDesc);
    m_hdrSampler = resources.createUniform({"s_hdrColor", gfx::UniformType::Sampler, 1});
    if (!m_fullscreenVertexBuffer.valid() || !m_hdrSampler.valid()) {
        HBG_LOGE("forward renderer: failed to create tonemap resources");
        return false;
    }
    if (!m_postProcessChain.init(resources, m_shaderLibrary, width, height)) {
        HBG_LOGE("forward renderer: post-process chain initialization failed");
        return false;
    }
    m_postProcessChain.setSettings(m_postProcessSettings, m_pipelineSettings, m_frameSettings);

    sanitizeSsaoSettings(m_ssaoSettings);
    sanitizeSsrSettings(m_ssrSettings);
    sanitizeSsgiSettings(m_ssgiSettings);
    updateCamera(scene, width, height);
    ensureLightListTexture(m_viewState.renderWidth(), m_viewState.renderHeight());
    if (m_gpuLightListEnabled) {
        ensureLightBigTileTexture(m_viewState.renderWidth(), m_viewState.renderHeight());
    }
    ensureClusterLightListTextures(m_viewState.renderWidth(), m_viewState.renderHeight());
    if (m_gpuLightListEnabled && m_gpuLightListBufferEnabled) {
        ensureLightListBuffers(m_viewState.renderWidth(), m_viewState.renderHeight());
    }
    ensureLitVariantTileResources(m_viewState.renderWidth(), m_viewState.renderHeight());
    updateLights(scene);
    buildDrawLists(scene);
    m_valid = true;
    HBG_LOGI("forward renderer ready: {}x{}, opaque={} forwardOnly={} bakedGI={} transparent={} shadow={} prepass={} "
             "gbuffer={} motion={} wireframe={} draw items, render graph",
             width, height, m_opaqueDrawList.size(), m_forwardOpaqueDrawList.size(), m_bakedGIDrawList.size(),
             m_transparentDrawList.size(), m_shadowDrawList.size(), m_prepassDrawList.size(), m_gbufferDrawList.size(),
             m_motionVectorDrawList.size(), m_wireframeDrawList.size());
    return true;
}

bool ForwardRenderer::setSky(const std::string& path, float intensity, float rotationDegrees) {
    if (m_resources == nullptr) {
        return false;
    }
    if (path.empty()) {
        m_skyManager.shutdown(*m_resources);
        updateEnvironmentUniforms();
        return true;
    }

    std::string error;
    if (!m_skyManager.load(*m_resources, path, intensity, rotationDegrees, &error)) {
        HBG_LOGE("sky load failed: {}", error);
        updateEnvironmentUniforms();
        return false;
    }
    updateEnvironmentUniforms();
    return true;
}

bool ForwardRenderer::setPbrAtmosphereSky(const PbrAtmosphereSettings& settings, const Vec3& sunDirection,
                                          float intensity, float rotationDegrees) {
    if (m_resources == nullptr) {
        return false;
    }

    asset::ImageAsset image;
    std::string error;
    if (!renderPbrAtmosphereSky(settings, sunDirection, image, &error)) {
        HBG_LOGE("PBR atmosphere sky generation failed: {}", error);
        return false;
    }
    if (!m_skyManager.loadImage(*m_resources, image, intensity, rotationDegrees, "generated.pbrAtmosphere", &error)) {
        HBG_LOGE("PBR atmosphere sky upload failed: {}", error);
        updateEnvironmentUniforms();
        return false;
    }
    updateEnvironmentUniforms();
    return true;
}

void ForwardRenderer::resize(uint16_t width, uint16_t height) {
    if (width == 0 || height == 0) {
        return;
    }
    if (width != m_width || height != m_height) {
        HBG_LOGI("forward renderer resize: {}x{} -> {}x{}", m_width, m_height, width, height);
        if (m_resources != nullptr) {
            m_renderGraph.shutdown(*m_resources);
        }
        releaseGBufferTextures();
        releaseDecalTextures();
        m_viewState.resetHistory();
        m_preserveHistoryOnScaleChange = false;
        releaseSsaoHistory();
        releaseSsrHistory();
        releaseSsgiHistory();
        releaseVolumetricFogHistory();
        releaseGpuDrivenHiZTextures();
        if (!m_vtFeedbackReadbackPending) {
            releaseVirtualTextureFeedback();
        }
    }
    m_width = width;
    m_height = height;
    m_postProcessChain.resize(width, height);
}

void ForwardRenderer::setViewIdBase(const bgfx::ViewId viewBase,
                                    const bgfx::ViewId backbufferView) {
    if (m_viewIdBase == viewBase && m_backbufferViewId == backbufferView) {
        return;
    }
    m_viewIdBase = viewBase;
    m_backbufferViewId = backbufferView;
    m_viewIdBaseApplied = false;
}

void ForwardRenderer::updateCameraFrameSettings(const Camera& camera) {
    FrameSettingsHistory next;
    resolveFrameSettings(next, m_defaultFrameSettings, camera.frameSettings, camera.frameSettingsMask,
                         camera.hasCustomFrameSettings, m_pipelineSettings);

    const bool hadHistory = m_frameSettingsInitialized;
    const bool cameraChanged = !m_frameSettingsCameraValid || m_frameSettingsCameraIndex != m_cameraIndex;
    const bool settingsChanged =
        !hadHistory || next.cameraSettings != m_frameSettingsHistory.cameraSettings ||
        next.finalSettings != m_frameSettingsHistory.finalSettings ||
        next.cameraMask != m_frameSettingsHistory.cameraMask ||
        next.hasCameraOverride != m_frameSettingsHistory.hasCameraOverride;

    m_frameSettingsHistory = next;
    m_frameSettings = next.finalSettings;
    m_frameSettingsInitialized = true;
    m_frameSettingsCameraValid = true;
    m_frameSettingsCameraIndex = m_cameraIndex;

    if (!cameraChanged && !settingsChanged) {
        return;
    }

    m_postProcessChain.setSettings(m_postProcessSettings, m_pipelineSettings, m_frameSettings);
    if (hadHistory) {
        resetFrameSettingsHistory();
        HBG_LOGI("frame settings history reset: camera={} cameraChanged={} settingsChanged={}", m_cameraIndex,
                 cameraChanged ? "true" : "false", settingsChanged ? "true" : "false");
    }
    syncTaaJitter();
    HBG_LOGI("frame settings: camera={} name='{}' custom={} lit={} shadows={} opaque={} transparent={} "
             "postprocess={} motionVectors={} ssao={} ssr={} ssgi={} volumetrics={}",
             m_cameraIndex, camera.name, camera.hasCustomFrameSettings ? "true" : "false",
             m_frameSettings.litShaderMode() == LitShaderMode::Deferred ? "deferred" : "forward",
             m_frameSettings.isEnabled(FrameSettingsField::ShadowMaps),
             m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects),
             m_frameSettings.isEnabled(FrameSettingsField::TransparentObjects),
             m_frameSettings.isEnabled(FrameSettingsField::Postprocess),
             m_frameSettings.isEnabled(FrameSettingsField::MotionVectors),
             m_frameSettings.isEnabled(FrameSettingsField::SSAO),
             m_frameSettings.isEnabled(FrameSettingsField::SSR),
             m_frameSettings.isEnabled(FrameSettingsField::SSGI),
             m_frameSettings.isEnabled(FrameSettingsField::AtmosphericScattering) &&
                 m_frameSettings.isEnabled(FrameSettingsField::Volumetrics));
}

void ForwardRenderer::resetFrameSettingsHistory() {
    m_viewState.resetHistory();
    m_postProcessChain.resetHistory();
    releaseSsaoHistory();
    releaseSsrHistory();
    releaseSsgiHistory();
    releaseVolumetricFogHistory();
}

void ForwardRenderer::updateCamera(const RenderScene& scene, uint16_t width, uint16_t height) {
    const float aspect = height > 0 ? static_cast<float>(width) / static_cast<float>(height) : 1.7777778f;
    if (m_captureActive) {
        m_camera = m_captureCamera;
    } else if (scene.cameras.empty()) {
        m_camera = fallbackCamera(scene, aspect);
    } else {
        const std::size_t cameraIndex = std::min<std::size_t>(m_cameraIndex, scene.cameras.size() - 1);
        if (cameraIndex != m_cameraIndex && !m_cameraIndexWarningLogged) {
            HBG_LOGW("camera index {} is out of range ({} cameras); using {}", m_cameraIndex, scene.cameras.size(),
                     cameraIndex);
            m_cameraIndexWarningLogged = true;
        }
        m_camera = scene.cameras[cameraIndex];
    }
    m_debugUniforms.depthParams = Vec4(m_camera.nearClip, m_camera.farClip, 0.0f, 0.0f);
    m_debugUniforms.clusterParams = Vec4(static_cast<float>(m_debugLightClusterSlice), 0.0f, 0.0f, 0.0f);
    m_debugUniforms.lightmapParams = Vec4(1.0f, 0.0f, 0.0f, 0.0f);

    if (!m_captureActive) {
        updateCameraFrameSettings(m_camera);
    }

    // Volume blending runs before ViewState so a TAA change from a Volume applies the jitter this frame.
    updateVolumes();

    const bool homogeneousDepth = bgfx::getCaps() != nullptr && bgfx::getCaps()->homogeneousDepth;
    m_viewState.update(m_camera, width, height, m_renderScale, m_jitterEnabled, homogeneousDepth,
                       m_preserveHistoryOnScaleChange);
    m_preserveHistoryOnScaleChange = false;
    m_cameraPosition = m_viewState.cameraPosition();
    m_cameraForward = m_viewState.cameraForward();
    m_sceneHalfExtent = scene.bounds.valid() ? (scene.bounds.max - scene.bounds.min) * 0.5f : Vec3(0.0f, 0.0f, 0.0f);
    updateGlobalUniforms();
}

void ForwardRenderer::updateGlobalUniforms() {
    const ViewConstants& constants = m_viewState.constants();
    m_globalUniforms.view = constants.view;
    m_globalUniforms.invView = constants.invView;
    m_globalUniforms.proj = constants.proj;
    m_globalUniforms.invProj = constants.invProj;
    m_globalUniforms.viewProj = constants.viewProj;
    m_globalUniforms.invViewProj = constants.invViewProj;
    m_globalUniforms.nonJitteredViewProj = constants.nonJitteredViewProj;
    m_globalUniforms.nonJitteredInvViewProj = constants.nonJitteredInvViewProj;
    m_globalUniforms.prevViewProj = constants.prevViewProj;
    m_globalUniforms.prevInvViewProj = constants.prevInvViewProj;
    m_globalUniforms.screenSize = m_viewState.screenSize();
    m_globalUniforms.cameraPos =
        Vec4(constants.worldSpaceCameraPos.x, constants.worldSpaceCameraPos.y, constants.worldSpaceCameraPos.z, 1.0f);
    m_globalUniforms.prevCameraPos = Vec4(constants.prevWorldSpaceCameraPos.x, constants.prevWorldSpaceCameraPos.y,
                                          constants.prevWorldSpaceCameraPos.z, 1.0f);
    m_globalUniforms.taaJitter = m_viewState.taaJitter();
    m_globalUniforms.taaFrameInfo = m_viewState.taaFrameInfo();
    m_globalUniforms.rtScale = m_viewState.rtScale();
    m_globalUniforms.dynamicResolutionScale = m_viewState.dynamicResolutionScale();
    m_globalUniforms.frustumPlanes = constants.frustumPlanes;
}

void ForwardRenderer::updateLights(const RenderScene& scene) {
    m_lightBuilder.build(scene, m_cameraPosition, m_cameraForward, m_camera.farClip, contactShadowsActive(),
                         m_shadowSettings.contactShadows.directionalOnly, &m_shadowSettings, m_lightListCapacity,
                         m_pipelineSettings.supportLightLayers);

    uint64_t cookieSignature = 1469598103934665603ull;
    const auto& selectedLights = m_lightBuilder.selectedLights();
    std::vector<uint32_t> cookieOrder;
    cookieOrder.reserve(selectedLights.size());
    for (uint32_t index = 0; index < selectedLights.size(); ++index) {
        const Light* light = selectedLights[index];
        if (light == nullptr || light->cookieMode == LightCookieMode::None) {
            continue;
        }
        cookieOrder.push_back(index);
        const auto mix = [&cookieSignature](uint64_t value) {
            cookieSignature ^= value;
            cookieSignature *= 1099511628211ull;
        };
        mix(reinterpret_cast<uintptr_t>(light));
        mix(reinterpret_cast<uintptr_t>(light->cookieNative.data()));
        mix(light->cookieNativeWidth);
        mix(light->cookieNativeHeight);
        mix(light->cookieNative.size());
        mix(static_cast<uint64_t>(light->cookieMode));
    }
    std::stable_sort(cookieOrder.begin(), cookieOrder.end(), [&](uint32_t first, uint32_t second) {
        const uint32_t firstSize = m_cookieAtlas.requiredTileSize(*selectedLights[first]);
        const uint32_t secondSize = m_cookieAtlas.requiredTileSize(*selectedLights[second]);
        if (firstSize != secondSize) {
            return firstSize > secondSize;
        }
        return first < second;
    });
    m_cookieAtlas.beginFrame(cookieSignature);
    for (uint32_t index : cookieOrder) {
        uint32_t tileIndex = 0;
        Vec4 atlasScaleOffset;
        if (m_cookieAtlas.allocate(*selectedLights[index], &tileIndex, &atlasScaleOffset)) {
            m_lightBuilder.setCookieAtlas(index, tileIndex, atlasScaleOffset);
        }
    }

    const GpuLightData& lightData = m_lightBuilder.data();
    if (m_frameIndex == 0) {
        HBG_LOGI("cookie atlas: tiles={}/{} native={} size={} mips={} lights={}", m_cookieAtlas.tileCount(),
                 kCookieAtlasTileCapacity, m_cookieAtlas.nativeTileCount(), m_cookieAtlas.size(),
                 m_cookieAtlas.mipCount(), selectedLights.size());
    }

    m_passUniforms = {};
    m_passUniforms.lightmapParams2 = Vec4(1.0f, static_cast<float>(kLightmapShChannelCount), 0.0f, 0.0f);
    m_passUniforms.cookieAtlasParams =
        Vec4(static_cast<float>(m_cookieAtlas.size()),
             static_cast<float>(m_cookieAtlas.padding()) / static_cast<float>(m_cookieAtlas.size()),
             static_cast<float>(m_cookieAtlas.mipCount() - 1u), 0.0f);
    m_passUniforms.lightDirection = Vec4(lightData.primaryDirection.x, lightData.primaryDirection.y,
                                         lightData.primaryDirection.z, lightData.primaryIntensity);
    m_passUniforms.lightColor =
        Vec4(lightData.primaryColor.x, lightData.primaryColor.y, lightData.primaryColor.z, 0.0f);
    m_passUniforms.ambientColor = Vec4(m_ambientColor.x, m_ambientColor.y, m_ambientColor.z, 1.0f);
    m_passUniforms.lightCounts =
        Vec4(static_cast<float>(lightData.lightCount), static_cast<float>(lightData.directionalCount),
             static_cast<float>(lightData.punctualCount), static_cast<float>(lightData.shadowedCount));

    bool shadowValid = false;
    if (shadowsActive()) {
        shadowValid = m_shadowManager.update(scene, m_viewState.constants(), m_camera, m_lightBuilder);
    } else {
        m_shadowManager.invalidate();
    }

    if (shadowValid) {
        const ShadowRequest& shadow = m_shadowManager.requests().front();
        m_passUniforms.shadowMatrix = shadow.worldToShadow;
        m_passUniforms.shadowViewProj = shadow.viewProj;
        m_passUniforms.shadowCascadeSplits = m_shadowManager.cascadeSplits();
        m_passUniforms.shadowParams = Vec4(1.0f, 0.0f, m_shadowManager.directionalRequestCount() > 0 ? 1.0f : 0.0f,
                                           static_cast<float>(m_shadowManager.directionalRequestCount()));
    } else {
        m_passUniforms.shadowMatrix = Mat4::identity();
        m_passUniforms.shadowViewProj = Mat4::identity();
        m_passUniforms.shadowCascadeSplits = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        m_passUniforms.shadowParams = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    m_passUniforms.shadowParams.y = m_shadowSettings.microShadows ? m_shadowSettings.microShadowOpacity : 0.0f;
    m_passUniforms.lightCounts.w = shadowValid ? static_cast<float>(m_shadowManager.shadowedLightCount()) : 0.0f;
    if (m_frameIndex == 0) {
        HBG_LOGI("shadows: requests={} directional={} punctual={} area={} splits=({}, {}, {}, {})",
                 m_shadowManager.requests().size(), m_shadowManager.directionalRequestCount(),
                 m_shadowManager.punctualRequestCount(), m_shadowManager.areaRequestCount(),
                 m_passUniforms.shadowCascadeSplits.x, m_passUniforms.shadowCascadeSplits.y,
                 m_passUniforms.shadowCascadeSplits.z, m_passUniforms.shadowCascadeSplits.w);
        HBG_LOGI(
            "shadow cache: directional_active={} directional_cached={} directional_dirty={} "
            "directional_mixed={} directional_partial={} "
            "punctual_active={} punctual_cached={} area_active={} area_cached={} "
            "area_dynamic_atlas={} area_mixed={} area_dirty={}",
            m_shadowManager.directionalCacheActive() ? "true" : "false",
            m_shadowManager.cachedDirectionalRequestCount(), m_shadowManager.directionalCacheDirty() ? "true" : "false",
            m_shadowManager.directionalMixedCached() ? "true" : "false",
            m_shadowManager.directionalCacheMixed() ? "true" : "false",
            m_shadowManager.cacheActive() ? "true" : "false", m_shadowManager.cachedRequestCount(),
            m_shadowManager.areaCacheActive() ? "true" : "false", m_shadowManager.cachedAreaRequestCount(),
            m_shadowManager.areaCacheUsesDynamicAtlas() ? "true" : "false",
            m_shadowManager.areaCacheMixed() ? "true" : "false", m_shadowManager.areaCacheDirty() ? "true" : "false");
    }

    uploadLightData();
    uploadCookieAtlas();
    updateLightList();
    m_passUniforms.lightListParams2.w = m_shadowManager.areaRequestCount() > 0 ? 1.0f : 0.0f;
    updateEnvironmentUniforms();
}

void ForwardRenderer::updateEnvironmentUniforms() {
    const bool skyReflection = m_frameSettings.isEnabled(FrameSettingsField::SkyReflection);
    const bool probesEnabled = m_frameSettings.isEnabled(FrameSettingsField::ReflectionProbe);
    const float skyProxyRadius = skyReflection && m_skyManager.valid() ? std::max(m_sceneHalfExtent.x, 1.0e-4f) : 0.0f;
    if (!m_captureActive && !m_probeCaptureInFlight && m_resources != nullptr &&
        std::isfinite(m_cameraPosition.x) && std::isfinite(m_cameraPosition.y) &&
        std::isfinite(m_cameraPosition.z)) {
        m_probeManager.updateResidency(m_cameraPosition, *m_resources);
    }
    m_probeManager.select(m_cameraPosition, probesEnabled, skyReflection, skyProxyRadius);
    m_probeUniforms = m_probeManager.uniforms();

    m_environmentUniforms = {};
    if (!m_skyManager.valid()) {
        m_environmentUniforms.skyParams = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    m_environmentUniforms = m_skyManager.uniforms();
    m_environmentUniforms.skyParams.z = 1.0f;
    m_environmentUniforms.skyParams.w = skyReflection ? 1.0f : 0.0f;
}

void ForwardRenderer::bindProbeTextures(gfx::Encoder& encoder, bool bindCookies) const {
    const gfx::TextureHandle probeArray = m_probeManager.textureArray();
    encoder.setTexture(14, m_probeArraySampler, probeArray.valid() ? probeArray : m_probeArrayFallback,
                       BGFX_SAMPLER_V_CLAMP);
    if (bindCookies) {
        bindCookieAtlas(encoder);
    }
}

void ForwardRenderer::bindCookieAtlas(gfx::Encoder& encoder, uint8_t stage) const {
    const gfx::TextureHandle texture = m_cookieAtlasTexture.valid() ? m_cookieAtlasTexture : m_cookieAtlasFallback;
    const uint32_t flags = BGFX_SAMPLER_UVW_CLAMP | (m_cookieAtlas.native() ? 0u : BGFX_SAMPLER_POINT);
    encoder.setTexture(stage, m_cookieAtlasSampler, texture, flags);
}

gfx::ProgramHandle ForwardRenderer::lightListProgram(shader::PassId pass, uint64_t materialKey) {
    const uint64_t pipelineKey = m_gpuLightListBufferActive ? shader::kLightListBufferProgramKey : 0;
    return m_shaderLibrary.program(shader::ProgramKey{pass, materialKey, pipelineKey});
}

void ForwardRenderer::bindLightListTexture(gfx::Encoder& encoder, bool cluster) const {
    const gfx::TextureHandle texture = cluster && m_clusterTexture.valid() ? m_clusterTexture : m_lightListTexture;
    if (texture.valid()) {
        encoder.setTexture(7, m_lightListSampler, texture, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    }
}

void ForwardRenderer::bindLightList(gfx::Encoder& encoder, bool cluster) const {
    if (m_gpuLightListBufferActive) {
        const gfx::BufferHandle buffer =
            cluster && m_lightClusterBuffer.valid() ? m_lightClusterBuffer : m_activeLightListBuffer;
        if (buffer.valid()) {
            encoder.setStorageBuffer(7, buffer, bgfx::Access::Read);
        }
        return;
    }
    bindLightListTexture(encoder, cluster);
}

ForwardLightingContext ForwardRenderer::makeForwardLightingContext(const gfx::generated::ObjectUniforms& objectUniforms,
                                                                   gfx::TextureHandle contactShadow, bool cluster,
                                                                   bool contactShadows, bool useGpuLightList) const {
    ForwardLightingContext context;
    context.globalBinder = &m_globalBinder;
    context.passBinder = &m_passBinder;
    context.clusterBinder = &m_clusterBinder;
    context.environmentBinder = &m_environmentBinder;
    context.probeBinder = &m_probeBinder;
    context.objectBinder = &m_objectBinder;
    context.globalUniforms = m_globalUniforms;
    context.passUniforms = m_passUniforms;
    context.clusterUniforms = m_clusterUniforms;
    context.environmentUniforms = m_environmentUniforms;
    context.probeUniforms = m_probeUniforms;
    context.objectUniforms = objectUniforms;

    context.lightDataSampler = m_lightDataSampler;
    context.directionalShadowSampler = m_shadowSampler;
    context.lightListSampler = m_lightListSampler;
    context.punctualShadowSampler = m_shadowPunctualSampler;
    context.environmentSampler = m_environmentSampler;
    context.contactShadowSampler = m_contactShadowSampler;
    context.probeArraySampler = m_probeArraySampler;
    context.cookieAtlasSampler = m_cookieAtlasSampler;

    context.lightData = m_lightDataTexture;
    context.directionalShadow = directionalShadowSamplingTexture(m_shadowManager.activeDirectionalTexture());
    context.lightListBuffer = cluster && m_lightClusterBuffer.valid() ? m_lightClusterBuffer : m_activeLightListBuffer;
    context.lightListTexture = cluster && m_clusterTexture.valid() ? m_clusterTexture : m_lightListTexture;
    context.gpuLightList = useGpuLightList && m_gpuLightListBufferActive;
    context.shadowContext = m_shadowManager.contextBuffer();
    context.punctualShadow = m_shadowManager.activePunctualTexture();
    context.environment = m_skyManager.valid() ? m_skyManager.texture() : m_environmentFallback;
    context.environmentFallback = m_environmentFallback;
    context.environmentFlags = m_skyManager.valid() ? BGFX_SAMPLER_V_CLAMP : BGFX_SAMPLER_UVW_CLAMP;
    context.contactShadow = contactShadow;
    context.contactShadowFallback = m_contactShadowFallback;
    context.bindContactShadow = contactShadows;
    context.probeArray = m_probeManager.textureArray();
    context.probeFallback = m_probeArrayFallback;
    context.cookieAtlas = m_cookieAtlasTexture.valid() ? m_cookieAtlasTexture : m_cookieAtlasFallback;
    context.cookieFallback = m_cookieAtlasFallback;
    context.cookieFlags = BGFX_SAMPLER_UVW_CLAMP | (m_cookieAtlas.native() ? 0u : BGFX_SAMPLER_POINT);
    context.directionalShadowFlags = directionalShadowSamplingFlags();
    return context;
}

void ForwardRenderer::updatePostProcessUniforms() {
    const bool postProcessEnabled = m_frameSettings.isEnabled(FrameSettingsField::Postprocess);
    const bool exposureEnabled = postProcessEnabled && m_frameSettings.isEnabled(FrameSettingsField::ExposureControl);
    const bool tonemappingEnabled = postProcessEnabled && m_frameSettings.isEnabled(FrameSettingsField::Tonemapping);
    const PostProcessSettings& settings = m_postProcessSettings;

    float exposureMode = 2.0f;
    float fixedExposure = 1.0f;
    if (exposureEnabled) {
        if (m_postProcessChain.exposureApplied()) {
            exposureMode = 2.0f;
        } else if (settings.exposureMode != ExposureMode::Fixed) {
            exposureMode = 1.0f;
        } else {
            exposureMode = 0.0f;
            fixedExposure = fixedExposureMultiplier(settings);
        }
    }

    const TonemappingMode tonemapping = tonemappingEnabled ? settings.tonemapping : TonemappingMode::None;
    m_postProcessUniforms.exposureParams = Vec4(
        exposureMode, fixedExposure, settings.compensation + settings.debugExposure, lensImperfectionExposureScale());
    m_postProcessUniforms.autoExposureParams = Vec4(settings.limitMin, settings.limitMax, 0.0f, 0.0f);
    m_postProcessUniforms.tonemapParams = Vec4(static_cast<float>(tonemapping), 0.0f, 0.0f, 0.0f);
    m_postProcessUniforms.frameParams = Vec4(
        postProcessEnabled ? 1.0f : 0.0f, settings.hasAdvancedEffects() ? 1.0f : 0.0f,
        m_postProcessChain.exposureApplied() ? 1.0f : 0.0f, m_postProcessChain.exposureHistoryValid() ? 1.0f : 0.0f);
    m_postProcessUniforms.screenParams =
        Vec4(static_cast<float>(m_viewState.renderWidth()), static_cast<float>(m_viewState.renderHeight()),
             static_cast<float>(m_width), static_cast<float>(m_height));
}

void ForwardRenderer::updateSsaoUniforms(bool enabled) {
    m_ssaoUniforms = {};
    m_ssaoUniforms.params =
        Vec4(m_ssaoSettings.radius, m_ssaoSettings.intensity, m_ssaoSettings.bias, m_ssaoSettings.thickness);
    m_ssaoUniforms.params2 = Vec4(m_ssaoSettings.falloff, static_cast<float>(m_ssaoSettings.stepCount),
                                  m_ssaoSettings.halfResolution ? 1.0f : 0.0f, enabled ? 1.0f : 0.0f);
}

void ForwardRenderer::updateSsrUniforms(bool enabled) {
    m_ssrUniforms = {};
    m_ssrUniforms.params = Vec4(m_ssrSettings.maxDistance, static_cast<float>(m_ssrSettings.maxSteps),
                                m_ssrSettings.thickness, m_ssrSettings.roughnessFade);
    m_ssrUniforms.params2 = Vec4(m_ssrSettings.edgeFade, m_ssrSettings.intensity, enabled ? 1.0f : 0.0f, 0.0f);
    m_ssrUniforms.params3 = Vec4(0.0f, m_ssrSettings.temporalWeight, 0.0f, 0.0f);
}

void ForwardRenderer::updateSsgiUniforms(bool enabled) {
    m_ssgiUniforms = {};
    m_ssgiUniforms.params =
        Vec4(m_ssgiSettings.intensity, m_ssgiSettings.maxDistance, static_cast<float>(m_ssgiSettings.maxSteps),
             static_cast<float>(m_ssgiSettings.rayCount));
    m_ssgiUniforms.params2 = Vec4(m_ssgiSettings.falloff, m_ssgiSettings.thickness,
                                  m_ssgiSettings.halfResolution ? 1.0f : 0.0f, enabled ? 1.0f : 0.0f);
    m_ssgiUniforms.params3 = Vec4(m_ssgiSettings.ambientBias, 0.0f, 0.0f, 0.0f);
    m_ssgiUniforms.params4 = Vec4(0.0f, 0.02f, 8.0f, 0.0f);
}

void ForwardRenderer::updateVolumetricFogUniforms(bool enabled, bool historyValid, bool temporalActive,
                                                  bool punctualLights, uint16_t fogWidth, uint16_t fogHeight) {
    m_fogUniforms = {};
    const float scaleHeight = std::max(m_volumetricFogSettings.scaleHeight(), 0.01f);
    m_fogUniforms.params = Vec4(m_volumetricFogSettings.baseHeight, 1.0f / scaleHeight,
                                m_volumetricFogSettings.extinction(), m_volumetricFogSettings.anisotropy);
    m_fogUniforms.params2 =
        Vec4(m_volumetricFogSettings.depthExtent, static_cast<float>(m_volumetricFogSettings.stepCount),
             enabled ? 1.0f : 0.0f, m_volumetricFogSettings.globalLightProbeDimmer);
    m_fogUniforms.albedo = Vec4(m_volumetricFogSettings.albedo.x, m_volumetricFogSettings.albedo.y,
                                m_volumetricFogSettings.albedo.z, 1.0f);
    m_fogUniforms.params3 = Vec4(m_volumetricFogSettings.directionalShadows ? 1.0f : 0.0f, punctualLights ? 1.0f : 0.0f,
                                 temporalActive ? 1.0f : 0.0f, m_volumetricFogSettings.punctualShadows ? 1.0f : 0.0f);
    const float historyWeight = (m_fogVBufferActive && m_volumetricFogSettings.vBufferTemporal)
                                    ? m_volumetricFogSettings.vBufferHistoryWeight
                                    : m_volumetricFogSettings.temporalHistoryWeight;
    m_fogUniforms.params4 = Vec4(static_cast<float>(fogWidth), static_cast<float>(fogHeight), historyWeight,
                                 historyValid ? 1.0f : 0.0f);
    m_fogUniforms.params5 = Vec4(static_cast<float>(m_volumetricFogSettings.maxPunctualLights),
                                 m_volumetricFogSettings.temporalJitter ? 1.0f : 0.0f, 0.0f,
                                 m_volumetricFogSettings.vBufferDepthDistribution == VBufferDepthDistribution::Log
                                     ? 1.0f
                                     : 0.0f);
    const bool vBufferFilteredActive = m_fogVBufferActive && m_fogVBufferLightingFilteringActive;
    const bool vBufferHistoryActive =
        vBufferFilteredActive && m_volumetricFogSettings.vBufferTemporal &&
        m_fogVBufferFilteredHistoryValid && m_viewState.historyValid();
    const float vBufferFlags = (m_fogVBufferActive ? 1.0f : 0.0f) + (vBufferFilteredActive ? 2.0f : 0.0f) +
                               (vBufferHistoryActive ? 4.0f : 0.0f);
    m_fogUniforms.vbuffer = Vec4(m_volumetricFogSettings.vBufferDepthExtent, vBufferFlags,
                                 m_volumetricFogSettings.vBufferMultipleScattering ? 1.0f : 0.0f,
                                 static_cast<float>(m_viewState.frameIndex()));
    m_fogUniforms.clouds = Vec4(m_volumetricFogSettings.cloudCoverage,
                                m_volumetricFogSettings.cloudExtinction,
                                m_volumetricFogSettings.cloudBaseHeight,
                                m_volumetricFogSettings.cloudTopHeight);
    m_fogUniforms.clouds2 = Vec4(m_volumetricFogSettings.cloudScale,
                                 m_volumetricFogSettings.cloudSpeed,
                                 m_volumetricFogSettings.clouds ? 1.0f : 0.0f, 0.0f);
    m_fogUniforms.cloudColor = Vec4(m_volumetricFogSettings.cloudColor.x,
                                    m_volumetricFogSettings.cloudColor.y,
                                    m_volumetricFogSettings.cloudColor.z, 0.0f);
    m_fogUniforms.lightingOptions = Vec4(m_volumetricFogSettings.areaLights ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
}

void ForwardRenderer::updateLocalFogUniforms(const RenderScene& scene, uint32_t& localVolumeCount) {
    localVolumeCount = 0;
    m_lastLocalFogVolumes.clear();
    const bool sceneVolumesEnabled = m_volumetricFogSettings.localVolumes;
    const bool vfxVolumesEnabled = m_volumetricFogSettings.vfxFog;
    if (!sceneVolumesEnabled && !vfxVolumesEnabled) {
        m_fogUniforms.params6 =
            Vec4(0.0f, static_cast<float>(m_localFogMaskCount), 0.0f,
                 static_cast<float>(kMaxLocalFogVolumes));
        return;
    }

    const auto appendVolume = [&](LocalFogVolume volume, int maskSlot) {
        if (!volume.enabled) {
            return true;
        }
        if (localVolumeCount >= kMaxLocalFogVolumes) {
            if (!m_localFogVolumeWarningLogged) {
                HBG_LOGW("local fog: only the first {} enabled scene/VFX volumes are uploaded",
                         kMaxLocalFogVolumes);
                m_localFogVolumeWarningLogged = true;
            }
            return false;
        }

        sanitizeLocalFogVolume(volume);
        m_lastLocalFogVolumes.push_back(volume);

        const Mat4 rotation = volume.rotationMatrix();
        const Vec3 right(rotation[0], rotation[1], rotation[2]);
        const Vec3 up(rotation[4], rotation[5], rotation[6]);
        const Vec3 halfSize(volume.size.x * 0.5f, volume.size.y * 0.5f, volume.size.z * 0.5f);
        const float maskIntensity = maskSlot >= 0 ? volume.maskIntensity : 0.0f;
        const float distanceFadeLength = volume.distanceFadeLength();

        m_fogUniforms.localObbRight[localVolumeCount] =
            Vec4(right.x, right.y, right.z, volume.shape == LocalFogShape::Sphere ? 1.0f : 0.0f);
        m_fogUniforms.localObbUp[localVolumeCount] = Vec4(up.x, up.y, up.z, static_cast<float>(maskSlot));
        m_fogUniforms.localObbExtents[localVolumeCount] = Vec4(halfSize.x, halfSize.y, halfSize.z, 0.0f);
        m_fogUniforms.localObbCenter[localVolumeCount] = Vec4(volume.center.x, volume.center.y, volume.center.z, 0.0f);
        const Vec3 scattering = volume.scattering();
        m_fogUniforms.localScattering[localVolumeCount] =
            Vec4(scattering.x, scattering.y, scattering.z, volume.extinction());
        m_fogUniforms.localFaceFadePos[localVolumeCount] =
            Vec4(1.0f / std::max(volume.positiveFade.x, 1.0e-4f), 1.0f / std::max(volume.positiveFade.y, 1.0e-4f),
                 1.0f / std::max(volume.positiveFade.z, 1.0e-4f), volume.invertFade ? 1.0f : 0.0f);
        m_fogUniforms.localFaceFadeNeg[localVolumeCount] =
            Vec4(1.0f / std::max(volume.negativeFade.x, 1.0e-4f), 1.0f / std::max(volume.negativeFade.y, 1.0e-4f),
                 1.0f / std::max(volume.negativeFade.z, 1.0e-4f),
                 volume.falloff == LocalFogFalloff::Exponential ? 1.0f : 0.0f);
        m_fogUniforms.localDistanceFade[localVolumeCount] =
            Vec4(1.0f / distanceFadeLength, volume.endTimesRcpDistanceFadeLength(), 0.0f, 0.0f);
        m_fogUniforms.localMaskTiling[localVolumeCount] =
            Vec4(volume.maskTiling.x, volume.maskTiling.y, maskIntensity,
                 static_cast<float>(static_cast<uint32_t>(volume.maskPlane)));
        m_fogUniforms.localMaskScroll[localVolumeCount] =
            Vec4(volume.maskScroll.x, volume.maskScroll.y, volume.maskInvert ? 1.0f : 0.0f, 0.0f);
        ++localVolumeCount;
        return true;
    };

    if (sceneVolumesEnabled) {
        for (std::size_t index = 0; index < scene.localFogVolumes.size(); ++index) {
            if (localVolumeCount >= kMaxLocalFogVolumes) {
                break;
            }
            const int maskSlot =
                index < m_localFogMaskSlots.size() ? m_localFogMaskSlots[index] : -1;
            if (!appendVolume(scene.localFogVolumes[index], maskSlot)) {
                break;
            }
        }
    }

    if (vfxVolumesEnabled) {
        for (const VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
            if (localVolumeCount >= kMaxLocalFogVolumes) {
                break;
            }
            if (runtime.effect == nullptr || runtime.instances.empty() || runtime.effect->isCulled()) {
                continue;
            }
            for (std::size_t index = 0; index < runtime.instances.size(); ++index) {
                if (localVolumeCount >= kMaxLocalFogVolumes) {
                    break;
                }
                const VfxInstance& instance = runtime.instances[index];
                if (!instance.enabled || !instance.fog.enabled ||
                    runtime.effect->isInstanceCulled(index)) {
                    continue;
                }
                const ::vfx::Bounds bounds = runtime.effect->instanceBounds(index);
                LocalFogVolume volume = makeVfxFogVolume(instance.fog, toRenderBounds(bounds));
                volume.name = instance.name + " fog";
                if (!appendVolume(std::move(volume), -1)) {
                    break;
                }
            }
        }
    }

    m_fogUniforms.params6 =
        Vec4(static_cast<float>(localVolumeCount), static_cast<float>(m_localFogMaskCount),
             localVolumeCount > 0 ? 1.0f : 0.0f, static_cast<float>(kMaxLocalFogVolumes));
}

bool ForwardRenderer::ensureLocalFogMaskTextures(gfx::ResourceManager& resources, const RenderScene& scene) {
    releaseLocalFogMaskTextures(resources);
    m_localFogMaskSlots.assign(scene.localFogVolumes.size(), -1);
    std::array<int, kMaxLocalFogMasks> slotImages{};
    slotImages.fill(-1);

    uint32_t maskCount = 0;
    for (std::size_t index = 0; index < scene.localFogVolumes.size(); ++index) {
        if (!scene.localFogVolumes[index].enabled) {
            continue;
        }
        const int imageIndex = scene.localFogVolumes[index].maskImage;
        if (imageIndex < 0) {
            continue;
        }
        if (static_cast<std::size_t>(imageIndex) >= scene.images.size()) {
            HBG_LOGW("local fog '{}': mask image index {} is invalid", scene.localFogVolumes[index].name, imageIndex);
            continue;
        }

        int slot = -1;
        for (uint32_t existing = 0; existing < maskCount; ++existing) {
            if (slotImages[existing] == imageIndex) {
                slot = static_cast<int>(existing);
                break;
            }
        }
        if (slot < 0) {
            if (maskCount >= kMaxLocalFogMasks) {
                if (!m_localFogVolumeWarningLogged) {
                    HBG_LOGW("local fog: only the first {} unique density masks are supported", kMaxLocalFogMasks);
                    m_localFogVolumeWarningLogged = true;
                }
                continue;
            }
            const asset::ImageAsset& image = scene.images[static_cast<std::size_t>(imageIndex)];
            gfx::TextureHandle texture = asset::TextureLoader::createTexture(
                resources, image, false, "localFog.mask." + std::to_string(maskCount));
            if (!texture.valid()) {
                HBG_LOGW("local fog '{}': failed to upload mask '{}'", scene.localFogVolumes[index].name, image.name);
                continue;
            }
            slot = static_cast<int>(maskCount);
            slotImages[maskCount] = imageIndex;
            m_fogMaskTextures[maskCount] = texture;
            ++maskCount;
        }
        m_localFogMaskSlots[index] = slot;
    }

    m_localFogMaskCount = maskCount;
    m_fogMaskFallback = createSolidTexture(resources, 255, 255, 255, 255, "localFog.mask.fallback");
    m_fogVBufferNormalFallback = createSolidTexture(resources, 255, 255, 7, 255, "volumetricFog.normal.fallback");
    if (!m_fogMaskFallback.valid() || !m_fogVBufferNormalFallback.valid()) {
        m_localFogMaskSlots.assign(scene.localFogVolumes.size(), -1);
        m_localFogMaskCount = 0;
        return false;
    }
    return true;
}

bool ForwardRenderer::ensureWaterFoamTexture(gfx::ResourceManager& resources, const RenderScene& scene) {
    const WaterSettings& water = scene.water;
    if (!water.surfaceActive() || !water.surfaceFoamActive() || water.surfaceFoamTextureImage < 0) {
        releaseWaterFoamTexture(resources);
        return true;
    }

    const int imageIndex = water.surfaceFoamTextureImage;
    if (static_cast<std::size_t>(imageIndex) >= scene.images.size()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("water foam: texture image index {} is invalid", imageIndex);
        }
        releaseWaterFoamTexture(resources);
        return false;
    }

    const std::size_t index = static_cast<std::size_t>(imageIndex);
    const uint64_t revision = index < scene.imageRevisions.size() ? scene.imageRevisions[index] : 0;
    if (m_waterFoamTexture.valid() && m_waterFoamImageIndex == imageIndex &&
        m_waterFoamImageRevision == revision) {
        return true;
    }

    releaseWaterFoamTexture(resources);
    m_waterFoamTexture =
        asset::TextureLoader::createTexture(resources, scene.images[index], false, "water.foamTexture");
    if (!m_waterFoamTexture.valid()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("water foam: failed to upload texture '{}'", scene.images[index].name);
        }
        return false;
    }
    m_waterFoamImageIndex = imageIndex;
    m_waterFoamImageRevision = revision;
    return true;
}

void ForwardRenderer::releaseWaterFoamTexture(gfx::ResourceManager& resources) {
    if (m_waterFoamTexture.valid()) {
        resources.destroyTexture(m_waterFoamTexture);
    }
    m_waterFoamTexture = {};
    m_waterFoamImageIndex = -1;
    m_waterFoamImageRevision = 0;
}

bool ForwardRenderer::ensureWaterFoamMaskTexture(gfx::ResourceManager& resources, const RenderScene& scene) {
    const WaterSettings& water = scene.water;
    if (!water.surfaceActive() || !water.surfaceFoamActive() || water.surfaceFoamMaskImage < 0) {
        releaseWaterFoamMaskTexture(resources);
        return true;
    }

    const int imageIndex = water.surfaceFoamMaskImage;
    if (static_cast<std::size_t>(imageIndex) >= scene.images.size()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("water foam mask: texture image index {} is invalid", imageIndex);
        }
        releaseWaterFoamMaskTexture(resources);
        return false;
    }

    const std::size_t index = static_cast<std::size_t>(imageIndex);
    const uint64_t revision = index < scene.imageRevisions.size() ? scene.imageRevisions[index] : 0;
    if (m_waterFoamMaskTexture.valid() && m_waterFoamMaskImageIndex == imageIndex &&
        m_waterFoamMaskImageRevision == revision) {
        return true;
    }

    releaseWaterFoamMaskTexture(resources);
    m_waterFoamMaskTexture =
        asset::TextureLoader::createTexture(resources, scene.images[index], false, "water.foamMask");
    if (!m_waterFoamMaskTexture.valid()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("water foam mask: failed to upload texture '{}'", scene.images[index].name);
        }
        return false;
    }
    m_waterFoamMaskImageIndex = imageIndex;
    m_waterFoamMaskImageRevision = revision;
    return true;
}

void ForwardRenderer::releaseWaterFoamMaskTexture(gfx::ResourceManager& resources) {
    if (m_waterFoamMaskTexture.valid()) {
        resources.destroyTexture(m_waterFoamMaskTexture);
    }
    m_waterFoamMaskTexture = {};
    m_waterFoamMaskImageIndex = -1;
    m_waterFoamMaskImageRevision = 0;
}

bool ForwardRenderer::ensureWaterMaskTexture(gfx::ResourceManager& resources, const RenderScene& scene) {
    const WaterSettings& water = scene.water;
    if (!water.surfaceActive() || water.surfaceWaterMaskImage < 0) {
        releaseWaterMaskTexture(resources);
        return true;
    }

    const int imageIndex = water.surfaceWaterMaskImage;
    if (static_cast<std::size_t>(imageIndex) >= scene.images.size()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("water mask: texture image index {} is invalid", imageIndex);
        }
        releaseWaterMaskTexture(resources);
        return false;
    }

    const std::size_t index = static_cast<std::size_t>(imageIndex);
    const uint64_t revision = index < scene.imageRevisions.size() ? scene.imageRevisions[index] : 0;
    if (m_waterMaskTexture.valid() && m_waterMaskImageIndex == imageIndex &&
        m_waterMaskImageRevision == revision) {
        return true;
    }

    releaseWaterMaskTexture(resources);
    m_waterMaskTexture = asset::TextureLoader::createTexture(resources, scene.images[index], false, "water.mask");
    if (!m_waterMaskTexture.valid()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("water mask: failed to upload texture '{}'", scene.images[index].name);
        }
        return false;
    }
    m_waterMaskImageIndex = imageIndex;
    m_waterMaskImageRevision = revision;
    return true;
}

void ForwardRenderer::releaseWaterMaskTexture(gfx::ResourceManager& resources) {
    if (m_waterMaskTexture.valid()) {
        resources.destroyTexture(m_waterMaskTexture);
    }
    m_waterMaskTexture = {};
    m_waterMaskImageIndex = -1;
    m_waterMaskImageRevision = 0;
}

bool ForwardRenderer::ensureWaterLargeCurrentTexture(gfx::ResourceManager& resources, const RenderScene& scene) {
    const WaterSettings& water = scene.water;
    if (!water.surfaceActive() || water.surfaceLargeCurrentMapImage < 0 ||
        water.surfaceLargeCurrentMapInfluence <= 0.0f) {
        releaseWaterLargeCurrentTexture(resources);
        return true;
    }

    const int imageIndex = water.surfaceLargeCurrentMapImage;
    if (static_cast<std::size_t>(imageIndex) >= scene.images.size()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("water large current: texture image index {} is invalid", imageIndex);
        }
        releaseWaterLargeCurrentTexture(resources);
        return false;
    }

    const std::size_t index = static_cast<std::size_t>(imageIndex);
    const uint64_t revision = index < scene.imageRevisions.size() ? scene.imageRevisions[index] : 0;
    if (m_waterLargeCurrentTexture.valid() && m_waterLargeCurrentImageIndex == imageIndex &&
        m_waterLargeCurrentImageRevision == revision) {
        return true;
    }

    releaseWaterLargeCurrentTexture(resources);
    m_waterLargeCurrentTexture = asset::TextureLoader::createTexture(
        resources, scene.images[index], false, "water.largeCurrent");
    if (!m_waterLargeCurrentTexture.valid()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("water large current: failed to upload texture '{}'", scene.images[index].name);
        }
        return false;
    }
    m_waterLargeCurrentImageIndex = imageIndex;
    m_waterLargeCurrentImageRevision = revision;
    return true;
}

void ForwardRenderer::releaseWaterLargeCurrentTexture(gfx::ResourceManager& resources) {
    if (m_waterLargeCurrentTexture.valid()) {
        resources.destroyTexture(m_waterLargeCurrentTexture);
    }
    m_waterLargeCurrentTexture = {};
    m_waterLargeCurrentImageIndex = -1;
    m_waterLargeCurrentImageRevision = 0;
}

bool ForwardRenderer::ensureWaterRipplesCurrentTexture(gfx::ResourceManager& resources, const RenderScene& scene) {
    const WaterSettings& water = scene.water;
    if (!water.surfaceActive() || water.surfaceRipplesCurrentMapImage < 0 ||
        water.surfaceRipplesCurrentMapInfluence <= 0.0f) {
        releaseWaterRipplesCurrentTexture(resources);
        return true;
    }

    const int imageIndex = water.surfaceRipplesCurrentMapImage;
    if (static_cast<std::size_t>(imageIndex) >= scene.images.size()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("water ripples current: texture image index {} is invalid", imageIndex);
        }
        releaseWaterRipplesCurrentTexture(resources);
        return false;
    }

    const std::size_t index = static_cast<std::size_t>(imageIndex);
    const uint64_t revision = index < scene.imageRevisions.size() ? scene.imageRevisions[index] : 0;
    if (m_waterRipplesCurrentTexture.valid() && m_waterRipplesCurrentImageIndex == imageIndex &&
        m_waterRipplesCurrentImageRevision == revision) {
        return true;
    }

    releaseWaterRipplesCurrentTexture(resources);
    m_waterRipplesCurrentTexture = asset::TextureLoader::createTexture(
        resources, scene.images[index], false, "water.ripplesCurrent");
    if (!m_waterRipplesCurrentTexture.valid()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("water ripples current: failed to upload texture '{}'", scene.images[index].name);
        }
        return false;
    }
    m_waterRipplesCurrentImageIndex = imageIndex;
    m_waterRipplesCurrentImageRevision = revision;
    return true;
}

void ForwardRenderer::releaseWaterRipplesCurrentTexture(gfx::ResourceManager& resources) {
    if (m_waterRipplesCurrentTexture.valid()) {
        resources.destroyTexture(m_waterRipplesCurrentTexture);
    }
    m_waterRipplesCurrentTexture = {};
    m_waterRipplesCurrentImageIndex = -1;
    m_waterRipplesCurrentImageRevision = 0;
}

void ForwardRenderer::releaseLocalFogMaskTextures(gfx::ResourceManager& resources) {
    for (gfx::TextureHandle& texture : m_fogMaskTextures) {
        if (texture.valid()) {
            resources.destroyTexture(texture);
        }
        texture = {};
    }
    if (m_fogMaskFallback.valid()) {
        resources.destroyTexture(m_fogMaskFallback);
        m_fogMaskFallback = {};
    }
    if (m_fogVBufferNormalFallback.valid()) {
        resources.destroyTexture(m_fogVBufferNormalFallback);
        m_fogVBufferNormalFallback = {};
    }
    m_localFogMaskSlots.clear();
    m_localFogMaskCount = 0;
}

bool ForwardRenderer::ensureVolumetricFogHistory(uint16_t fogWidth, uint16_t fogHeight) {
    if (m_resources == nullptr || fogWidth == 0 || fogHeight == 0) {
        return false;
    }
    if (m_fogHistoryTextures[0].valid() && m_fogHistoryTextures[1].valid() && m_fogHistoryWidth == fogWidth &&
        m_fogHistoryHeight == fogHeight) {
        return true;
    }

    releaseVolumetricFogHistory();
    gfx::TextureDesc desc;
    desc.width = fogWidth;
    desc.height = fogHeight;
    desc.format = gfx::TextureFormat::RGBA16F;
    desc.renderTarget = true;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP;
    for (uint32_t index = 0; index < m_fogHistoryTextures.size(); ++index) {
        desc.name = "atmosphere.volumetricFog.history." + std::to_string(index);
        m_fogHistoryTextures[index] = m_resources->createTexture(desc);
        if (!m_fogHistoryTextures[index].valid()) {
            HBG_LOGE("volumetric fog: failed to create history texture ({}x{})", fogWidth, fogHeight);
            releaseVolumetricFogHistory();
            return false;
        }
    }
    m_fogHistoryWidth = fogWidth;
    m_fogHistoryHeight = fogHeight;
    m_fogHistoryIndex = 0;
    m_fogHistoryFrame = 0;
    m_fogHistoryValid = false;
    return true;
}

void ForwardRenderer::releaseVolumetricFogHistory() {
    if (m_resources != nullptr) {
        for (gfx::TextureHandle& texture : m_fogHistoryTextures) {
            if (texture.valid()) {
                m_resources->destroyTexture(texture);
            }
            texture = {};
        }
    } else {
        for (gfx::TextureHandle& texture : m_fogHistoryTextures) {
            texture = {};
        }
    }
    m_fogHistoryWidth = 0;
    m_fogHistoryHeight = 0;
    m_fogHistoryIndex = 0;
    m_fogHistoryFrame = 0;
    m_fogHistoryValid = false;
}

bool ForwardRenderer::ensureVolumetricFogVBuffer() {
    if (m_resources == nullptr || !m_volumetricFogSettings.vBufferActive()) {
        releaseVolumetricFogVBuffer();
        return false;
    }
    if (!m_shaderLibrary.program(shader::ProgramKey{shader::PassId::FogVoxelization, 0, 0}).valid() ||
        !m_shaderLibrary.program(shader::ProgramKey{shader::PassId::VolumetricLighting, 0, 0}).valid()) {
        if (!m_fogVBufferWarningLogged) {
            HBG_LOGW("volumetric fog: VBuffer shader is unavailable; falling back");
            m_fogVBufferWarningLogged = true;
        }
        return false;
    }
    const uint32_t width = m_volumetricFogSettings.vBufferWidth;
    const uint32_t height = m_volumetricFogSettings.vBufferHeight;
    const uint32_t depth = m_volumetricFogSettings.vBufferDepth;
    const float depthExtent = m_volumetricFogSettings.vBufferDepthExtent;
    const bool depthLog = m_volumetricFogSettings.vBufferDepthDistribution == VBufferDepthDistribution::Log;
    const bool filteringActive =
        m_volumetricFogSettings.vBufferFiltering &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::VolumetricLightingFiltering, 0, 0}).valid();
    if (m_fogVBuffer.valid() && m_fogVBufferLighting.valid() && m_fogVBufferLightCount.valid() &&
        m_fogVBufferWidth == width && m_fogVBufferHeight == height && m_fogVBufferDepth == depth &&
        m_fogVBufferLightingFiltered.valid() && m_fogVBufferLightingFilteredHistory.valid() &&
        m_fogVBufferSurface.valid() && m_fogVBufferSurfaceHistory.valid()) {
        if (m_fogVBufferDepthExtent != depthExtent || m_fogVBufferDepthLog != depthLog ||
            m_fogVBufferTemporalEnabled != m_volumetricFogSettings.vBufferTemporal ||
            m_fogVBufferLightingFilteringActive != filteringActive) {
            m_fogVBufferFilteredHistoryValid = false;
        }
        m_fogVBufferDepthExtent = depthExtent;
        m_fogVBufferDepthLog = depthLog;
        m_fogVBufferTemporalEnabled = m_volumetricFogSettings.vBufferTemporal;
        m_fogVBufferLightingFilteringActive = filteringActive;
        return true;
    }
    if (m_fogVBufferWarningLogged && !m_fogVBuffer.valid()) {
        return false;
    }

    releaseVolumetricFogVBuffer();

    const bgfx::Caps* caps = bgfx::getCaps();
    const bool supported =
        caps != nullptr && (caps->supported & BGFX_CAPS_COMPUTE) != 0 &&
        (caps->supported & BGFX_CAPS_IMAGE_RW) != 0 && texture3DSupported(gfx::TextureFormat::RGBA16F) &&
        textureImageWriteSupported(gfx::TextureFormat::RGBA16F);
    if (!supported) {
        if (!m_fogVBufferWarningLogged) {
            HBG_LOGW("volumetric fog: VBuffer requires compute + RGBA16F 3D image writes; falling back");
            m_fogVBufferWarningLogged = true;
        }
        return false;
    }

    const uint32_t maxSize = caps->limits.maxTextureSize;
    if (width > maxSize || height > maxSize || depth > maxSize) {
        if (!m_fogVBufferWarningLogged) {
            HBG_LOGW("volumetric fog: VBuffer {}x{}x{} exceeds max texture size {}; falling back", width, height, depth,
                     maxSize);
            m_fogVBufferWarningLogged = true;
        }
        return false;
    }

    const uint64_t surfaceBytes = 2ull * width * height * 8ull;
    const uint64_t requiredBytes =
        m_volumetricFogSettings.vBufferBytes(m_volumetricFogSettings.vBufferTemporal) +
        m_volumetricFogSettings.vBufferVoxelCount() * 8ull +
        (m_volumetricFogSettings.vBufferFiltering ? m_volumetricFogSettings.vBufferVoxelCount() * 16ull : 0ull) +
        surfaceBytes;
    const uint64_t budgetBytes =
        static_cast<uint64_t>(std::max(m_volumetricFogSettings.vBufferBudgetMB, 0.0f) * 1024.0f * 1024.0f);
    if (requiredBytes > budgetBytes) {
        if (!m_fogVBufferWarningLogged) {
            HBG_LOGW("volumetric fog: VBuffer {}x{}x{} needs {:.2f} MiB, budget {:.2f} MiB; falling back", width, height,
                     depth, static_cast<double>(requiredBytes) / (1024.0 * 1024.0),
                     static_cast<double>(budgetBytes) / (1024.0 * 1024.0));
            m_fogVBufferWarningLogged = true;
        }
        return false;
    }

    gfx::TextureDesc desc;
    desc.width = static_cast<uint16_t>(width);
    desc.height = static_cast<uint16_t>(height);
    desc.depth = static_cast<uint16_t>(depth);
    desc.is3D = true;
    desc.format = gfx::TextureFormat::RGBA16F;
    desc.computeWrite = true;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    desc.name = "atmosphere.volumetricFog.vbuffer";
    m_fogVBuffer = m_resources->createTexture(desc);
    if (!m_fogVBuffer.valid()) {
        HBG_LOGE("volumetric fog: failed to create VBuffer {}x{}x{}", width, height, depth);
        m_fogVBufferWarningLogged = true;
        return false;
    }
    desc.name = "atmosphere.volumetricFog.vbuffer.lighting";
    m_fogVBufferLighting = m_resources->createTexture(desc);
    if (!m_fogVBufferLighting.valid()) {
        HBG_LOGE("volumetric fog: failed to create lighting VBuffer {}x{}x{}", width, height, depth);
        releaseVolumetricFogVBuffer();
        m_fogVBufferWarningLogged = true;
        return false;
    }
    desc.name = "atmosphere.volumetricFog.vbuffer.lightCount";
    m_fogVBufferLightCount = m_resources->createTexture(desc);
    if (!m_fogVBufferLightCount.valid()) {
        HBG_LOGE("volumetric fog: failed to create light-count VBuffer {}x{}x{}", width, height, depth);
        releaseVolumetricFogVBuffer();
        m_fogVBufferWarningLogged = true;
        return false;
    }
    desc.name = "atmosphere.volumetricFog.vbuffer.lighting.filtered";
    m_fogVBufferLightingFiltered = m_resources->createTexture(desc);
    if (!m_fogVBufferLightingFiltered.valid()) {
        HBG_LOGE("volumetric fog: failed to create filtered lighting VBuffer");
        releaseVolumetricFogVBuffer();
        m_fogVBufferWarningLogged = true;
        return false;
    }
    desc.name = "atmosphere.volumetricFog.vbuffer.lighting.filtered.history";
    m_fogVBufferLightingFilteredHistory = m_resources->createTexture(desc);
    if (!m_fogVBufferLightingFilteredHistory.valid()) {
        HBG_LOGE("volumetric fog: failed to create filtered lighting VBuffer history");
        releaseVolumetricFogVBuffer();
        m_fogVBufferWarningLogged = true;
        return false;
    }

    desc.depth = 1;
    desc.is3D = false;
    desc.name = "atmosphere.volumetricFog.vbuffer.surface";
    m_fogVBufferSurface = m_resources->createTexture(desc);
    if (!m_fogVBufferSurface.valid()) {
        HBG_LOGE("volumetric fog: failed to create VBuffer surface");
        releaseVolumetricFogVBuffer();
        m_fogVBufferWarningLogged = true;
        return false;
    }
    desc.name = "atmosphere.volumetricFog.vbuffer.surface.history";
    m_fogVBufferSurfaceHistory = m_resources->createTexture(desc);
    if (!m_fogVBufferSurfaceHistory.valid()) {
        HBG_LOGE("volumetric fog: failed to create VBuffer surface history");
        releaseVolumetricFogVBuffer();
        m_fogVBufferWarningLogged = true;
        return false;
    }
    m_fogVBufferLightingFilteringActive = filteringActive;
    m_fogVBufferFilteredHistoryValid = false;
    m_fogVBufferDepthExtent = depthExtent;
    m_fogVBufferDepthLog = depthLog;
    m_fogVBufferTemporalEnabled = m_volumetricFogSettings.vBufferTemporal;

    const gfx::Texture* texture = m_resources->texture(m_fogVBuffer);
    const gfx::Texture* lightingTexture = m_resources->texture(m_fogVBufferLighting);
    const gfx::Texture* lightCountTexture = m_resources->texture(m_fogVBufferLightCount);
    const gfx::Texture* filteredTexture = m_resources->texture(m_fogVBufferLightingFiltered);
    const gfx::Texture* filteredHistoryTexture = m_resources->texture(m_fogVBufferLightingFilteredHistory);
    const gfx::Texture* surfaceTexture = m_resources->texture(m_fogVBufferSurface);
    const gfx::Texture* surfaceHistoryTexture = m_resources->texture(m_fogVBufferSurfaceHistory);
    m_fogVBufferWidth = width;
    m_fogVBufferHeight = height;
    m_fogVBufferDepth = depth;
    m_fogVBufferBytes =
        (texture != nullptr ? texture->sizeBytes() : requiredBytes / 8u) +
        (lightingTexture != nullptr ? lightingTexture->sizeBytes() : requiredBytes / 8u) +
        (lightCountTexture != nullptr ? lightCountTexture->sizeBytes() : requiredBytes / 8u) +
        (filteredTexture != nullptr ? filteredTexture->sizeBytes() : 0u) +
        (filteredHistoryTexture != nullptr ? filteredHistoryTexture->sizeBytes() : 0u) +
        (surfaceTexture != nullptr ? surfaceTexture->sizeBytes() : 0u) +
        (surfaceHistoryTexture != nullptr ? surfaceHistoryTexture->sizeBytes() : 0u);
    m_fogVBufferActive = true;
    m_fogVBufferWarningLogged = false;
    HBG_LOGI("volumetric fog: VBuffer ready {}x{}x{} RGBA16F (storage={:.2f} MiB, required={:.2f} MiB, "
             "budget={:.2f} MiB, distribution={} max_lights={} filtering={} multiple_scattering={}, "
             "buffers=density+lighting+light-count+filtered+history+surface)",
             width, height, depth, static_cast<double>(m_fogVBufferBytes) / (1024.0 * 1024.0),
             static_cast<double>(requiredBytes) / (1024.0 * 1024.0),
             static_cast<double>(budgetBytes) / (1024.0 * 1024.0),
             vBufferDepthDistributionName(m_volumetricFogSettings.vBufferDepthDistribution),
             m_volumetricFogSettings.vBufferMaxLights,
             m_volumetricFogSettings.vBufferFiltering ? "true" : "false",
             m_volumetricFogSettings.vBufferMultipleScattering ? "true" : "false");
    return true;
}

void ForwardRenderer::releaseVolumetricFogVBuffer() {
    if (m_resources != nullptr && m_fogVBuffer.valid()) {
        m_resources->destroyTexture(m_fogVBuffer);
    }
    if (m_resources != nullptr && m_fogVBufferLighting.valid()) {
        m_resources->destroyTexture(m_fogVBufferLighting);
    }
    if (m_resources != nullptr && m_fogVBufferLightCount.valid()) {
        m_resources->destroyTexture(m_fogVBufferLightCount);
    }
    if (m_resources != nullptr && m_fogVBufferLightingFiltered.valid()) {
        m_resources->destroyTexture(m_fogVBufferLightingFiltered);
    }
    if (m_resources != nullptr && m_fogVBufferLightingFilteredHistory.valid()) {
        m_resources->destroyTexture(m_fogVBufferLightingFilteredHistory);
    }
    if (m_resources != nullptr && m_fogVBufferSurface.valid()) {
        m_resources->destroyTexture(m_fogVBufferSurface);
    }
    if (m_resources != nullptr && m_fogVBufferSurfaceHistory.valid()) {
        m_resources->destroyTexture(m_fogVBufferSurfaceHistory);
    }
    if (m_resources != nullptr && m_fogVBufferReadbackTexture.valid()) {
        m_resources->destroyTexture(m_fogVBufferReadbackTexture);
    }
    if (m_resources != nullptr && m_fogVBufferLightingReadbackTexture.valid()) {
        m_resources->destroyTexture(m_fogVBufferLightingReadbackTexture);
    }
    m_fogVBuffer = {};
    m_fogVBufferLighting = {};
    m_fogVBufferLightCount = {};
    m_fogVBufferLightingFiltered = {};
    m_fogVBufferLightingFilteredHistory = {};
    m_fogVBufferSurface = {};
    m_fogVBufferSurfaceHistory = {};
    m_fogVBufferReadbackTexture = {};
    m_fogVBufferLightingReadbackTexture = {};
    m_fogVBufferReadbackData.clear();
    m_fogVBufferLightingReadbackData.clear();
    m_fogVBufferReadbackPending = false;
    m_fogVBufferLightingReadbackPending = false;
    m_fogVBufferReadbackFrame = 0;
    m_fogVBufferLightingReadbackFrame = 0;
    m_fogVBufferWidth = 0;
    m_fogVBufferHeight = 0;
    m_fogVBufferDepth = 0;
    m_fogVBufferDepthExtent = 0.0f;
    m_fogVBufferDepthLog = false;
    m_fogVBufferTemporalEnabled = false;
    m_fogVBufferBytes = 0;
    m_fogVBufferActive = false;
    m_fogVBufferWarningLogged = false;
    m_fogVBufferVoxelizationLogged = false;
    m_fogVBufferLightingLogged = false;
    m_fogVBufferLightingFilteringActive = false;
    m_fogVBufferLightingFilteringLogged = false;
    m_fogVBufferFilteredHistoryValid = false;
    m_fogVBufferDebugLogged = false;
}

void ForwardRenderer::submitFogVBufferReadback(const RenderScene& scene) {
    if (!m_fogVBufferDebugRequested || m_fogVBufferDebugLogged || m_fogVBufferReadbackPending ||
        !m_fogVBufferActive || m_resources == nullptr || m_fogVBufferWidth == 0 || m_fogVBufferHeight == 0 ||
        m_fogVBufferDepth == 0) {
        return;
    }

    gfx::TextureDesc desc;
    desc.width = static_cast<uint16_t>(m_fogVBufferWidth);
    desc.height = static_cast<uint16_t>(m_fogVBufferHeight);
    desc.format = gfx::TextureFormat::RGBA16F;
    desc.flags = BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK | BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    desc.name = "atmosphere.volumetricFog.vbuffer.readback";
    if (!m_fogVBufferReadbackTexture.valid()) {
        m_fogVBufferReadbackTexture = m_resources->createTexture(desc);
        if (!m_fogVBufferReadbackTexture.valid()) {
            HBG_LOGE("volumetric fog: failed to create VBuffer readback texture");
            m_fogVBufferDebugLogged = true;
            return;
        }
    }
    desc.name = "atmosphere.volumetricFog.vbuffer.lighting.readback";
    if (!m_fogVBufferLightingReadbackTexture.valid()) {
        m_fogVBufferLightingReadbackTexture = m_resources->createTexture(desc);
        if (!m_fogVBufferLightingReadbackTexture.valid()) {
            HBG_LOGE("volumetric fog: failed to create lighting VBuffer readback texture");
            m_fogVBufferDebugLogged = true;
            return;
        }
    }

    const uint32_t slice = m_fogVBufferDebugSlice >= 0
                               ? std::min(static_cast<uint32_t>(m_fogVBufferDebugSlice), m_fogVBufferDepth - 1u)
                               : m_fogVBufferDepth / 2u;
    bgfx::TextureRegion destination{};
    destination.handle = m_resources->native(m_fogVBufferReadbackTexture);
    destination.width = desc.width;
    destination.height = desc.height;
    destination.depth = 1;
    bgfx::TextureRegion source{};
    source.handle = m_resources->native(m_fogVBuffer);
    source.z = static_cast<uint16_t>(slice);
    source.width = desc.width;
    source.height = desc.height;
    source.depth = 1;
    bgfx::blit(kFogVBufferBlitView, destination, source);

    m_fogVBufferReadbackData.assign(static_cast<std::size_t>(desc.width) * desc.height * 4u, 0u);
    m_fogVBufferReadbackFrame =
        bgfx::read({.handle = destination.handle, .width = desc.width, .height = desc.height},
                   m_fogVBufferReadbackData.data());
    m_fogVBufferReadbackPending = m_fogVBufferReadbackFrame != 0;

    bgfx::TextureRegion lightingDestination{};
    lightingDestination.handle = m_resources->native(m_fogVBufferLightingReadbackTexture);
    lightingDestination.width = desc.width;
    lightingDestination.height = desc.height;
    lightingDestination.depth = 1;
    bgfx::TextureRegion lightingSource{};
    lightingSource.handle = m_resources->native(m_fogVBufferLighting);
    lightingSource.z = static_cast<uint16_t>(slice);
    lightingSource.width = desc.width;
    lightingSource.height = desc.height;
    lightingSource.depth = 1;
    bgfx::blit(kFogVBufferBlitView, lightingDestination, lightingSource);
    bgfx::touch(kFogVBufferBlitView);
    m_fogVBufferLightingReadbackData.assign(static_cast<std::size_t>(desc.width) * desc.height * 4u, 0u);
    m_fogVBufferLightingReadbackFrame =
        bgfx::read({.handle = lightingDestination.handle, .width = desc.width, .height = desc.height},
                   m_fogVBufferLightingReadbackData.data());
    m_fogVBufferLightingReadbackPending = m_fogVBufferLightingReadbackFrame != 0;

    const uint32_t centerX = m_fogVBufferWidth / 2u;
    const uint32_t centerY = m_fogVBufferHeight / 2u;
    const Vec2 uv((static_cast<float>(centerX) + 0.5f) / static_cast<float>(m_fogVBufferWidth),
                  (static_cast<float>(centerY) + 0.5f) / static_cast<float>(m_fogVBufferHeight));
    const Vec3 cameraPosition(m_globalUniforms.cameraPos.x, m_globalUniforms.cameraPos.y,
                              m_globalUniforms.cameraPos.z);
    const Vec3 farPosition = reconstructWorldPosition(m_globalUniforms.invViewProj, uv, 1.0f);
    const Vec3 rayDirection = normalize(farPosition - cameraPosition);
    m_fogVBufferDebugDistance =
        vBufferSliceDistance(slice, m_fogVBufferDepth, m_volumetricFogSettings.vBufferDepthExtent,
                             m_volumetricFogSettings.vBufferDepthDistribution);
    const Vec3 worldPosition = cameraPosition + rayDirection * m_fogVBufferDebugDistance;
    const FogVBufferSample cpu = evaluateFogVBufferDensity(
        m_volumetricFogSettings, m_lastLocalFogVolumes.data(), m_lastLocalFogVolumes.size(), worldPosition,
        m_fogVBufferDebugDistance, scene.images.data(), scene.images.size());
    m_fogVBufferDebugCpu = Vec4(cpu.scattering.x, cpu.scattering.y, cpu.scattering.z, cpu.extinction);

    const float anisotropy = std::clamp(m_volumetricFogSettings.anisotropy, -0.99f, 0.99f);
    const Vec3 lightDirection(m_passUniforms.lightDirection.x, m_passUniforms.lightDirection.y,
                              m_passUniforms.lightDirection.z);
    const float lightIntensity = std::max(m_passUniforms.lightDirection.w, 0.0f);
    const Vec3 directionalRadiance(m_passUniforms.lightColor.x * lightIntensity,
                                   m_passUniforms.lightColor.y * lightIntensity,
                                   m_passUniforms.lightColor.z * lightIntensity);
    const float cosLight = dot(normalize(lightDirection), rayDirection);
    float phase = evaluateFogLightingPhase(anisotropy, cosLight);
    if (m_volumetricFogSettings.vBufferMultipleScattering) {
        const Vec3 albedo = m_volumetricFogSettings.albedo;
        const float multiScatterWeight = 0.25f * (albedo.x + albedo.y + albedo.z) / 3.0f;
        phase += evaluateFogLightingPhase(-anisotropy * 0.5f, cosLight) * multiScatterWeight;
    }
    const Vec3 ambient = evaluateEnvironmentSH9(m_environmentUniforms, rayDirection) *
                         std::max(m_volumetricFogSettings.globalLightProbeDimmer, 0.0f);
    Vec3 radiance = directionalRadiance * phase + ambient;

    const GpuLightData& lightData = m_lightBuilder.data();
    if (m_volumetricFogSettings.punctualLights) {
        const uint32_t localCount =
            lightData.lightCount > lightData.directionalCount
                ? lightData.lightCount - lightData.directionalCount
                : 0u;
        const uint32_t punctualCount =
            std::min(localCount, m_volumetricFogSettings.maxPunctualLights);
        for (uint32_t offset = 0; offset < punctualCount; ++offset) {
            const std::size_t base =
                static_cast<std::size_t>(lightData.directionalCount + offset) * kGpuLightTexels;
            const Vec4 positionRange = lightData.texels[base + 0];
            const Vec4 colorIntensity = lightData.texels[base + 1];
            const Vec4 directionCone = lightData.texels[base + 2];
            const Vec4 shadowFlags = lightData.texels[base + 3];
            const int lightType = static_cast<int>(shadowFlags.w + 0.5f) & 7;
            if (lightType == 3 || lightType == 4) {
                if (!m_volumetricFogSettings.areaLights) {
                    continue;
                }

                const Vec4 rightHalfWidth = lightData.texels[base + 8];
                const Vec4 upHalfHeight = lightData.texels[base + 9];
                const FogAreaLightSample area = sampleFogAreaLight(
                    Vec3(positionRange.x, positionRange.y, positionRange.z),
                    Vec3(rightHalfWidth.x, rightHalfWidth.y, rightHalfWidth.z), rightHalfWidth.w,
                    Vec3(upHalfHeight.x, upHalfHeight.y, upHalfHeight.z), upHalfHeight.w,
                    lightType == 4, positionRange.w, worldPosition);
                if (area.attenuation <= 0.0f) {
                    continue;
                }

                const float areaPhase = evaluateFogLightingPhase(anisotropy, dot(area.direction, rayDirection));
                radiance = radiance + Vec3(colorIntensity.x, colorIntensity.y, colorIntensity.z) *
                                          (colorIntensity.w * area.attenuation * areaPhase);
                continue;
            }
            if (lightType != 1 && lightType != 2) {
                continue;
            }

            const Vec3 toLight = Vec3(positionRange.x, positionRange.y, positionRange.z) - worldPosition;
            const float distanceSq = std::max(dot(toLight, toLight), 1.0e-4f);
            const Vec3 pointDirection = toLight * (1.0f / std::sqrt(distanceSq));
            const float rangeSq = std::max(positionRange.w * positionRange.w, 1.0e-4f);
            const float distanceRatioSq = distanceSq / rangeSq;
            const float window = std::max(1.0f - distanceRatioSq * distanceRatioSq, 0.0f);
            float attenuation = (window * window) / distanceSq;
            if (lightType == 2) {
                const Vec3 coneDirection = normalize(Vec3(directionCone.x, directionCone.y, directionCone.z));
                const float cosTheta = dot(coneDirection,
                                           Vec3(-pointDirection.x, -pointDirection.y, -pointDirection.z));
                const float denominator = std::max(shadowFlags.y - directionCone.w, 1.0e-4f);
                const float spot = std::clamp((cosTheta - directionCone.w) / denominator, 0.0f, 1.0f);
                attenuation *= spot * spot * (3.0f - 2.0f * spot);
            }

            const float pointCos = dot(pointDirection, rayDirection);
            float pointPhase = evaluateFogLightingPhase(anisotropy, pointCos);
            if (m_volumetricFogSettings.vBufferMultipleScattering) {
                const Vec3 albedo = m_volumetricFogSettings.albedo;
                const float multiScatterWeight = 0.25f * (albedo.x + albedo.y + albedo.z) / 3.0f;
                pointPhase += evaluateFogLightingPhase(-anisotropy * 0.5f, pointCos) * multiScatterWeight;
            }
            const Vec3 pointRadiance(colorIntensity.x, colorIntensity.y, colorIntensity.z);
            radiance = radiance + pointRadiance * (colorIntensity.w * attenuation * pointPhase);
        }
    }

    const Vec3 inScattering(cpu.scattering.x * radiance.x, cpu.scattering.y * radiance.y,
                            cpu.scattering.z * radiance.z);
    m_fogVBufferLightingDebugCpu = Vec4(inScattering.x, inScattering.y, inScattering.z, cpu.extinction);
    m_fogVBufferLightingDebugComparable =
        !m_volumetricFogSettings.directionalShadows && !m_volumetricFogSettings.punctualShadows;

    if (!m_fogVBufferReadbackPending || !m_fogVBufferLightingReadbackPending) {
        HBG_LOGW("volumetric fog: VBuffer readback request failed");
        m_fogVBufferDebugLogged = true;
    }
}

void ForwardRenderer::pollFogVBufferReadback() {
    const bool densityPending = m_fogVBufferReadbackPending;
    const bool lightingPending = m_fogVBufferLightingReadbackPending;
    if ((!densityPending && !lightingPending) ||
        m_frameIndex < std::max(m_fogVBufferReadbackFrame, m_fogVBufferLightingReadbackFrame) + 1u) {
        return;
    }
    m_fogVBufferReadbackPending = false;
    m_fogVBufferLightingReadbackPending = false;
    m_fogVBufferDebugLogged = true;
    if (m_fogVBufferReadbackData.empty() || m_fogVBufferWidth == 0 || m_fogVBufferHeight == 0) {
        return;
    }
    const uint32_t centerX = m_fogVBufferWidth / 2u;
    const uint32_t centerY = m_fogVBufferHeight / 2u;
    const std::size_t base =
        (static_cast<std::size_t>(centerY) * m_fogVBufferWidth + centerX) * 4u;
    const Vec4 gpu(halfToFloat(m_fogVBufferReadbackData[base + 0]), halfToFloat(m_fogVBufferReadbackData[base + 1]),
                   halfToFloat(m_fogVBufferReadbackData[base + 2]), halfToFloat(m_fogVBufferReadbackData[base + 3]));
    const float deltaR = std::abs(gpu.x - m_fogVBufferDebugCpu.x);
    const float deltaG = std::abs(gpu.y - m_fogVBufferDebugCpu.y);
    const float deltaB = std::abs(gpu.z - m_fogVBufferDebugCpu.z);
    const float deltaA = std::abs(gpu.w - m_fogVBufferDebugCpu.w);
    const float maxDelta = std::max(std::max(deltaR, deltaG), std::max(deltaB, deltaA));
    HBG_LOGI("volumetric fog: VBuffer debug gpu=({:.6f},{:.6f},{:.6f},{:.6f}) cpu=({:.6f},{:.6f},{:.6f},{:.6f}) "
             "slice_distance={:.3f} max_delta={:.6f}",
             gpu.x, gpu.y, gpu.z, gpu.w, m_fogVBufferDebugCpu.x, m_fogVBufferDebugCpu.y, m_fogVBufferDebugCpu.z,
             m_fogVBufferDebugCpu.w, m_fogVBufferDebugDistance, maxDelta);
    if (maxDelta > 0.01f) {
        HBG_LOGW("volumetric fog: VBuffer GPU/CPU density mismatch max_delta={:.6f}", maxDelta);
    }

    if (!m_fogVBufferLightingReadbackData.empty() && m_fogVBufferLightingDebugComparable) {
        const Vec4 lightingGpu(halfToFloat(m_fogVBufferLightingReadbackData[base + 0]),
                               halfToFloat(m_fogVBufferLightingReadbackData[base + 1]),
                               halfToFloat(m_fogVBufferLightingReadbackData[base + 2]),
                               halfToFloat(m_fogVBufferLightingReadbackData[base + 3]));
        const float lightingDeltaR = std::abs(lightingGpu.x - m_fogVBufferLightingDebugCpu.x);
        const float lightingDeltaG = std::abs(lightingGpu.y - m_fogVBufferLightingDebugCpu.y);
        const float lightingDeltaB = std::abs(lightingGpu.z - m_fogVBufferLightingDebugCpu.z);
        const float lightingDeltaA = std::abs(lightingGpu.w - m_fogVBufferLightingDebugCpu.w);
        const float lightingMaxDelta =
            std::max(std::max(lightingDeltaR, lightingDeltaG), std::max(lightingDeltaB, lightingDeltaA));
        HBG_LOGI("volumetric fog: VBuffer lighting debug gpu=({:.6f},{:.6f},{:.6f},{:.6f}) "
                 "cpu=({:.6f},{:.6f},{:.6f},{:.6f}) max_delta={:.6f}",
                 lightingGpu.x, lightingGpu.y, lightingGpu.z, lightingGpu.w, m_fogVBufferLightingDebugCpu.x,
                 m_fogVBufferLightingDebugCpu.y, m_fogVBufferLightingDebugCpu.z, m_fogVBufferLightingDebugCpu.w,
                 lightingMaxDelta);
        if (lightingMaxDelta > 0.01f) {
            HBG_LOGW("volumetric fog: VBuffer GPU/CPU lighting mismatch max_delta={:.6f}", lightingMaxDelta);
        }
    } else if (!m_fogVBufferLightingDebugComparable) {
        HBG_LOGI("volumetric fog: VBuffer lighting debug CPU compare skipped (shadows active)");
    }
}



bool ForwardRenderer::ensureSsaoHistory(uint16_t width, uint16_t height) {
    if (m_resources == nullptr || width == 0 || height == 0) {
        return false;
    }
    if (m_ssaoHistoryTextures[0].valid() && m_ssaoHistoryTextures[1].valid() && m_ssaoHistoryWidth == width &&
        m_ssaoHistoryHeight == height) {
        return true;
    }

    releaseSsaoHistory();
    gfx::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = gfx::TextureFormat::RGBA8;
    desc.renderTarget = true;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    for (uint32_t index = 0; index < m_ssaoHistoryTextures.size(); ++index) {
        desc.name = "ssao.history." + std::to_string(index);
        m_ssaoHistoryTextures[index] = m_resources->createTexture(desc);
        if (!m_ssaoHistoryTextures[index].valid()) {
            HBG_LOGE("ssao: failed to create history texture ({}x{})", width, height);
            releaseSsaoHistory();
            return false;
        }
    }
    m_ssaoHistoryWidth = width;
    m_ssaoHistoryHeight = height;
    m_ssaoHistoryIndex = 0;
    m_ssaoHistoryFrame = 0;
    m_ssaoHistoryValid = false;
    HBG_LOGI("ssao: history created {}x{} RGBA8", width, height);
    return true;
}

void ForwardRenderer::releaseSsaoHistory() {
    if (m_resources != nullptr) {
        for (gfx::TextureHandle& texture : m_ssaoHistoryTextures) {
            if (texture.valid()) {
                m_resources->destroyTexture(texture);
            }
            texture = {};
        }
    } else {
        for (gfx::TextureHandle& texture : m_ssaoHistoryTextures) {
            texture = {};
        }
    }
    m_ssaoHistoryWidth = 0;
    m_ssaoHistoryHeight = 0;
    m_ssaoHistoryIndex = 0;
    m_ssaoHistoryFrame = 0;
    m_ssaoHistoryValid = false;
}

bool ForwardRenderer::ensureSsrHistory(uint16_t width, uint16_t height) {
    if (m_resources == nullptr || width == 0 || height == 0) {
        return false;
    }
    if (m_ssrHistoryTextures[0].valid() && m_ssrHistoryTextures[1].valid() && m_ssrHistoryWidth == width &&
        m_ssrHistoryHeight == height) {
        return true;
    }

    releaseSsrHistory();
    gfx::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = gfx::TextureFormat::RGBA16F;
    desc.renderTarget = true;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    for (uint32_t index = 0; index < m_ssrHistoryTextures.size(); ++index) {
        desc.name = "ssr.history." + std::to_string(index);
        m_ssrHistoryTextures[index] = m_resources->createTexture(desc);
        if (!m_ssrHistoryTextures[index].valid()) {
            HBG_LOGE("ssr: failed to create history texture ({}x{})", width, height);
            releaseSsrHistory();
            return false;
        }
    }
    m_ssrHistoryWidth = width;
    m_ssrHistoryHeight = height;
    m_ssrHistoryIndex = 0;
    m_ssrHistoryFrame = 0;
    m_ssrHistoryValid = false;
    HBG_LOGI("ssr: history created {}x{} {}", width, height, gfx::textureFormatName(desc.format));
    return true;
}

void ForwardRenderer::releaseSsrHistory() {
    if (m_resources != nullptr) {
        for (gfx::TextureHandle& texture : m_ssrHistoryTextures) {
            if (texture.valid()) {
                m_resources->destroyTexture(texture);
            }
            texture = {};
        }
    } else {
        for (gfx::TextureHandle& texture : m_ssrHistoryTextures) {
            texture = {};
        }
    }
    m_ssrHistoryWidth = 0;
    m_ssrHistoryHeight = 0;
    m_ssrHistoryIndex = 0;
    m_ssrHistoryFrame = 0;
    m_ssrHistoryValid = false;
}

bool ForwardRenderer::ensureSsgiHistory(uint16_t width, uint16_t height) {
    if (m_resources == nullptr || width == 0 || height == 0) {
        return false;
    }
    if (m_ssgiHistoryTextures[0].valid() && m_ssgiHistoryTextures[1].valid() && m_ssgiHistoryDepthTextures[0].valid() &&
        m_ssgiHistoryDepthTextures[1].valid() && m_ssgiHistoryNormalTextures[0].valid() &&
        m_ssgiHistoryNormalTextures[1].valid() && m_ssgiHistoryWidth == width && m_ssgiHistoryHeight == height) {
        return true;
    }

    releaseSsgiHistory();
    gfx::TextureDesc colorDesc;
    colorDesc.width = width;
    colorDesc.height = height;
    colorDesc.format = gfx::TextureFormat::RGBA16F;
    colorDesc.renderTarget = true;
    colorDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;

    gfx::TextureDesc depthDesc = colorDesc;
    depthDesc.format = gfx::TextureFormat::R32F;

    gfx::TextureDesc normalDesc = colorDesc;
    normalDesc.format = gfx::TextureFormat::RGBA8;

    for (uint32_t index = 0; index < m_ssgiHistoryTextures.size(); ++index) {
        colorDesc.name = "ssgi.history." + std::to_string(index);
        m_ssgiHistoryTextures[index] = m_resources->createTexture(colorDesc);
        depthDesc.name = "ssgi.historyDepth." + std::to_string(index);
        m_ssgiHistoryDepthTextures[index] = m_resources->createTexture(depthDesc);
        normalDesc.name = "ssgi.historyNormal." + std::to_string(index);
        m_ssgiHistoryNormalTextures[index] = m_resources->createTexture(normalDesc);
        if (!m_ssgiHistoryTextures[index].valid() || !m_ssgiHistoryDepthTextures[index].valid() ||
            !m_ssgiHistoryNormalTextures[index].valid()) {
            HBG_LOGE("ssgi: failed to create history textures ({}x{})", width, height);
            releaseSsgiHistory();
            return false;
        }
    }
    m_ssgiHistoryWidth = width;
    m_ssgiHistoryHeight = height;
    m_ssgiHistoryIndex = 0;
    m_ssgiHistoryFrame = 0;
    m_ssgiHistoryValid = false;
    HBG_LOGI("ssgi: history created {}x{} {} + R32F + RGBA8", width, height, gfx::textureFormatName(colorDesc.format));
    return true;
}

void ForwardRenderer::releaseSsgiHistory() {
    if (m_resources != nullptr) {
        for (gfx::TextureHandle& texture : m_ssgiHistoryTextures) {
            if (texture.valid()) {
                m_resources->destroyTexture(texture);
            }
            texture = {};
        }
        for (gfx::TextureHandle& texture : m_ssgiHistoryDepthTextures) {
            if (texture.valid()) {
                m_resources->destroyTexture(texture);
            }
            texture = {};
        }
        for (gfx::TextureHandle& texture : m_ssgiHistoryNormalTextures) {
            if (texture.valid()) {
                m_resources->destroyTexture(texture);
            }
            texture = {};
        }
    } else {
        for (gfx::TextureHandle& texture : m_ssgiHistoryTextures) {
            texture = {};
        }
        for (gfx::TextureHandle& texture : m_ssgiHistoryDepthTextures) {
            texture = {};
        }
        for (gfx::TextureHandle& texture : m_ssgiHistoryNormalTextures) {
            texture = {};
        }
    }
    m_ssgiHistoryWidth = 0;
    m_ssgiHistoryHeight = 0;
    m_ssgiHistoryIndex = 0;
    m_ssgiHistoryFrame = 0;
    m_ssgiHistoryValid = false;
}

bool ForwardRenderer::ensureLightDataTexture() {
    if (m_resources == nullptr) {
        return false;
    }
    const gfx::Texture* texture = m_resources->texture(m_lightDataTexture);
    if (texture != nullptr && texture->desc().width == kLightDataTextureWidth &&
        texture->desc().height == kLightDataTextureRows) {
        return true;
    }
    if (m_lightDataTexture.valid()) {
        m_resources->destroyTexture(m_lightDataTexture);
        m_lightDataTexture = {};
    }
    gfx::TextureDesc desc;
    desc.width = static_cast<uint16_t>(kLightDataTextureWidth);
    desc.height = static_cast<uint16_t>(kLightDataTextureRows);
    desc.format = gfx::TextureFormat::RGBA32F;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    desc.name = "lighting.lightData";
    m_lightDataTexture = m_resources->createTexture(desc);
    if (!m_lightDataTexture.valid()) {
        HBG_LOGE("forward renderer: failed to create light-data texture ({}x{})", kLightDataTextureWidth,
                 kLightDataTextureRows);
        return false;
    }
    return true;
}

bool ForwardRenderer::ensureCookieAtlasTexture() {
    if (m_resources == nullptr) {
        return false;
    }
    const gfx::Texture* current = m_resources->texture(m_cookieAtlasTexture);
    if (current != nullptr && current->desc().width == m_cookieAtlas.size() &&
        current->desc().height == m_cookieAtlas.size() && current->desc().mipCount == m_cookieAtlas.mipCount()) {
        return true;
    }
    if (m_cookieAtlasTexture.valid()) {
        m_resources->destroyTexture(m_cookieAtlasTexture);
        m_cookieAtlasTexture = {};
    }
    m_cookieAtlasUploaded = false;

    gfx::TextureDesc desc;
    desc.width = static_cast<uint16_t>(m_cookieAtlas.size());
    desc.height = static_cast<uint16_t>(m_cookieAtlas.size());
    desc.mipCount = static_cast<uint8_t>(m_cookieAtlas.mipCount());
    desc.format = gfx::TextureFormat::RGBA8;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP;
    desc.name = "lighting.cookieAtlas";
    m_cookieAtlasTexture = m_resources->createTexture(desc);
    if (!m_cookieAtlasTexture.valid()) {
        HBG_LOGE("forward renderer: failed to create cookie atlas texture ({}x{}, mips={})", desc.width, desc.height,
                 desc.mipCount);
        return false;
    }
    return true;
}

void ForwardRenderer::uploadCookieAtlas() {
    if (!ensureCookieAtlasTexture()) {
        return;
    }
    if (m_cookieAtlasUploaded && m_cookieAtlasUploadHash == m_cookieAtlas.contentHash()) {
        m_cookieAtlas.clearDirty();
        return;
    }
    for (uint32_t mip = 0; mip < m_cookieAtlas.mipCount(); ++mip) {
        const uint32_t mipSize = std::max(1u, m_cookieAtlas.size() >> mip);
        const std::vector<uint8_t>& data = m_cookieAtlas.mipData(mip);
        if (data.size() != static_cast<std::size_t>(mipSize) * mipSize * 4u) {
            HBG_LOGE("forward renderer: cookie atlas mip {} has an invalid size", mip);
            return;
        }
        if (!m_resources->updateTexture(m_cookieAtlasTexture, data.data(), static_cast<uint32_t>(data.size()),
                                        static_cast<uint16_t>(mipSize), static_cast<uint16_t>(mipSize),
                                        static_cast<uint16_t>(mipSize * 4u), 0, static_cast<uint8_t>(mip))) {
            HBG_LOGE("forward renderer: failed to upload cookie atlas mip {}", mip);
            return;
        }
    }
    m_cookieAtlasUploadHash = m_cookieAtlas.contentHash();
    m_cookieAtlasUploaded = true;
    m_cookieAtlas.clearDirty();
}

void ForwardRenderer::uploadLightData() {
    if (!ensureLightDataTexture()) {
        return;
    }
    const GpuLightData& lightData = m_lightBuilder.data();
    const std::size_t textureTexels = static_cast<std::size_t>(kLightDataTextureRows) * kLightDataTextureWidth;
    if (m_lightDataUpload.size() != textureTexels) {
        m_lightDataUpload.assign(textureTexels, Vec4());
    }
    for (uint32_t row = 0; row < kMaxGpuLights; ++row) {
        const auto source = lightData.texels.begin() + static_cast<std::size_t>(row) * kGpuLightTexels;
        auto target = m_lightDataUpload.begin() + static_cast<std::size_t>(row) * kLightDataTextureWidth;
        std::copy_n(source, kGpuLightTexels, target);
    }
    const auto& ltc = ltcGgxTable();
    for (uint32_t index = 0; index < kLtcLutTexelCount; ++index) {
        const uint32_t row = index / kLtcLutSize;
        const uint32_t column = index - row * kLtcLutSize;
        m_lightDataUpload[static_cast<std::size_t>(kMaxGpuLights + row) * kLightDataTextureWidth + column] = ltc[index];
    }
    m_resources->updateTexture(
        m_lightDataTexture, m_lightDataUpload.data(), static_cast<uint32_t>(m_lightDataUpload.size() * sizeof(Vec4)),
        static_cast<uint16_t>(kLightDataTextureWidth), static_cast<uint16_t>(kLightDataTextureRows),
        static_cast<uint16_t>(kLightDataTextureWidth * sizeof(Vec4)));
}

bool ForwardRenderer::ensureLightListTexture(uint16_t renderWidth, uint16_t renderHeight) {
    if (m_resources == nullptr) {
        return false;
    }

    const uint32_t maxTextureSize = backendMaxTextureSize();
    const uint32_t capacity =
        LightListBuilder::textureCapacityFor(renderWidth, renderHeight, m_lightListCapacity, maxTextureSize);
    if (capacity != 0 && m_lightListTextureCapacity != 0 && capacity != m_lightListTextureCapacity) {
        HBG_LOGI("light list texture capacity: {} -> {} at {}x{} (maxTextureSize={})", m_lightListTextureCapacity,
                 capacity, renderWidth, renderHeight, maxTextureSize);
    }
    m_lightListTextureCapacity = capacity;
    if (capacity == 0) {
        releaseLightListTexture();
        return false;
    }

    const uint16_t width = LightListBuilder::textureWidthFor(renderWidth, capacity);
    const uint16_t height = LightListBuilder::textureHeightFor(renderHeight);
    if (width == 0 || height == 0 || width > maxTextureSize || width > kMaxTextureUploadWidth ||
        height > maxTextureSize) {
        releaseLightListTexture();
        return false;
    }
    const gfx::Texture* currentTexture = m_resources->texture(m_lightListTexture);
    if (currentTexture != nullptr && currentTexture->desc().width == width && currentTexture->desc().height == height) {
        return true;
    }

    releaseLightListTexture();
    gfx::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = gfx::TextureFormat::R32U;
    desc.computeWrite = true;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    desc.name = "lighting.lightList";
    m_lightListTexture = m_resources->createTexture(desc);
    if (!m_lightListTexture.valid()) {
        HBG_LOGE("forward renderer: failed to create light-list texture ({}x{})", width, height);
        m_lightListBuilder.clear();
        return false;
    }
    return true;
}

bool ForwardRenderer::ensureLightBigTileTexture(uint16_t renderWidth, uint16_t renderHeight) {
    if (m_resources == nullptr) {
        return false;
    }

    const uint32_t maxTextureSize = backendMaxTextureSize();
    const uint16_t width = LightListBuilder::bigTileTextureWidthFor(renderWidth, m_lightListTextureCapacity);
    const uint16_t height = LightListBuilder::bigTileTextureHeightFor(renderHeight);
    if (m_lightListTextureCapacity == 0 || width == 0 || height == 0 || width > maxTextureSize ||
        height > maxTextureSize) {
        releaseLightBigTileTexture();
        return false;
    }
    const gfx::Texture* currentTexture = m_resources->texture(m_lightBigTileTexture);
    if (currentTexture != nullptr && currentTexture->desc().width == width && currentTexture->desc().height == height) {
        return true;
    }

    releaseLightBigTileTexture();
    gfx::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = gfx::TextureFormat::R32U;
    desc.computeWrite = true;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    desc.name = "lighting.lightBigTileList";
    m_lightBigTileTexture = m_resources->createTexture(desc);
    if (!m_lightBigTileTexture.valid()) {
        HBG_LOGE("forward renderer: failed to create big-tile light-list texture ({}x{})", width, height);
        return false;
    }
    return true;
}

bool ForwardRenderer::ensureClusterLightListTextures(uint16_t renderWidth, uint16_t renderHeight) {
    if (m_resources == nullptr) {
        return false;
    }

    const uint32_t maxTextureSize = backendMaxTextureSize();
    const uint32_t capacity =
        LightListBuilder::clusterCapacityFor(renderWidth, renderHeight, m_lightListTextureCapacity);
    const uint32_t indexCapacity =
        LightListBuilder::clusterIndexCountFor(renderWidth, renderHeight, m_lightListTextureCapacity);
    const uint32_t clusterTileCount =
        static_cast<uint32_t>(LightListBuilder::tileCount(renderWidth, kClusterTileSize)) *
        LightListBuilder::tileCount(renderHeight, kClusterTileSize);
    const uint32_t offsetCount = clusterTileCount * kClusterSliceCount * kLightCategoryCount;
    const uint32_t combinedCount = offsetCount + indexCapacity + clusterTileCount;
    const uint16_t width = LightListBuilder::clusterIndexTextureWidthFor(combinedCount);
    const uint16_t height = LightListBuilder::clusterIndexTextureHeightFor(combinedCount);
    if (capacity == 0 || width == 0 || height == 0 || width > maxTextureSize || width > kMaxTextureUploadWidth ||
        height > maxTextureSize) {
        m_clusterCapacity = 0;
        m_clusterIndexCapacity = 0;
        m_clusterTextureWidth = 0;
        releaseClusterLightListTextures();
        return false;
    }
    m_clusterCapacity = capacity;
    m_clusterIndexCapacity = indexCapacity;
    m_clusterTextureWidth = width;

    const gfx::Texture* current = m_resources->texture(m_clusterTexture);
    if (current != nullptr && current->desc().width == width && current->desc().height == height) {
        return true;
    }

    releaseClusterLightListTextures();
    gfx::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = gfx::TextureFormat::R32U;
    desc.computeWrite = true;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    desc.name = "lighting.clusterLightList";
    m_clusterTexture = m_resources->createTexture(desc);

    if (!m_clusterTexture.valid()) {
        HBG_LOGE("forward renderer: failed to create cluster light-list texture ({}x{})", width, height);
        releaseClusterLightListTextures();
        m_lightListBuilder.clear();
        return false;
    }
    return true;
}

bool ForwardRenderer::ensureLightListBuffers(uint16_t renderWidth, uint16_t renderHeight) {
    if (m_resources == nullptr) {
        return false;
    }
    const uint16_t tileCountX = LightListBuilder::tileCount(renderWidth, kLightTileSize);
    const uint16_t tileCountY = LightListBuilder::tileCount(renderHeight, kLightTileSize);
    const uint16_t bigTileCountX = LightListBuilder::tileCount(renderWidth, kLightBigTileSize);
    const uint16_t bigTileCountY = LightListBuilder::tileCount(renderHeight, kLightBigTileSize);
    const uint16_t clusterTileCountX = LightListBuilder::tileCount(renderWidth, kClusterTileSize);
    const uint16_t clusterTileCountY = LightListBuilder::tileCount(renderHeight, kClusterTileSize);
    if (tileCountX == 0 || tileCountY == 0 || bigTileCountX == 0 || bigTileCountY == 0 || clusterTileCountX == 0 ||
        clusterTileCountY == 0) {
        releaseLightListBuffers();
        return false;
    }

    const uint32_t screenBoundsCount = kMaxGpuLights * 2u;
    const uint32_t listStride = lightListStrideFor(m_lightListCapacity);
    const uint32_t bigTileCount =
        static_cast<uint32_t>(bigTileCountX) * bigTileCountY * listStride * kLightCategoryCount;
    const uint32_t fptlCount = static_cast<uint32_t>(tileCountX) * tileCountY * listStride * kLightCategoryCount;
    m_litTileListBase = fptlCount;
    m_litTileListCount =
        m_litVariantTilesEnabled ? static_cast<uint32_t>(tileCountX) * tileCountY * kLitVariantCount : 0u;
    const uint32_t fptlStorageCount = fptlCount + m_litTileListCount;
    const uint32_t clusterCount = static_cast<uint32_t>(clusterTileCountX) * clusterTileCountY * kClusterSliceCount;
    const uint32_t clusterCapacity =
        LightListBuilder::clusterCapacityFor(renderWidth, renderHeight, m_lightListCapacity);
    const uint32_t clusterIndexCapacity =
        LightListBuilder::clusterIndexCountFor(renderWidth, renderHeight, m_lightListCapacity);
    const uint32_t clusterOffsetCount = clusterCount * kLightCategoryCount;
    const uint32_t clusterFlagCount = static_cast<uint32_t>(clusterTileCountX) * clusterTileCountY;
    const uint32_t clusterCombinedCount = clusterOffsetCount + clusterIndexCapacity + clusterFlagCount;
    if (clusterCapacity == 0 || clusterIndexCapacity == 0) {
        releaseLightListBuffers();
        return false;
    }

    const auto needsRecreate = [this](gfx::BufferHandle handle, uint32_t count) {
        const gfx::Buffer* buffer = m_resources->buffer(handle);
        return buffer == nullptr || !buffer->valid() || buffer->count() != count;
    };
    const bool indirectReady = !m_pipelineSettings.supportGpuLightListIndirect || m_lightIndirectArgsBuffer.valid();
    const bool litIndirectReady = !m_litVariantTilesEnabled || m_litIndirectArgsBuffer.valid();
    if (!needsRecreate(m_lightScreenBoundsBuffer, screenBoundsCount) &&
        !needsRecreate(m_lightBigTileBuffer, bigTileCount) && !needsRecreate(m_lightFptlBuffer, fptlStorageCount) &&
        !needsRecreate(m_lightClusterBuffer, clusterCombinedCount) && indirectReady && litIndirectReady) {
        m_clusterCapacity = clusterCapacity;
        m_clusterIndexCapacity = clusterIndexCapacity;
        return true;
    }

    releaseLightListBuffers();

    gfx::VertexLayout boundsLayout;
    boundsLayout.add(bgfx::Attrib::TexCoord0, 4, bgfx::AttribType::Float).end();

    gfx::BufferDesc boundsDesc;
    boundsDesc.type = gfx::BufferType::StorageVertex;
    boundsDesc.count = screenBoundsCount;
    boundsDesc.layout = &boundsLayout;
    boundsDesc.flags = BGFX_BUFFER_COMPUTE_READ_WRITE;
    boundsDesc.name = "lighting.lightScreenBoundsBuffer";
    m_lightScreenBoundsBuffer = m_resources->createBuffer(boundsDesc);

    gfx::BufferDesc bigDesc;
    bigDesc.type = gfx::BufferType::Storage;
    bigDesc.count = bigTileCount;
    bigDesc.flags = BGFX_BUFFER_COMPUTE_READ_WRITE;
    bigDesc.name = "lighting.lightBigTileBuffer";
    m_lightBigTileBuffer = m_resources->createBuffer(bigDesc);

    gfx::BufferDesc fptlDesc;
    fptlDesc.type = gfx::BufferType::Storage;
    fptlDesc.count = fptlStorageCount;
    fptlDesc.flags = BGFX_BUFFER_COMPUTE_READ_WRITE;
    fptlDesc.name = "lighting.lightFptlBuffer";
    m_lightFptlBuffer = m_resources->createBuffer(fptlDesc);

    gfx::BufferDesc clusterOffsetDesc;
    clusterOffsetDesc.type = gfx::BufferType::Storage;
    clusterOffsetDesc.count = clusterCombinedCount;
    clusterOffsetDesc.flags = BGFX_BUFFER_COMPUTE_READ_WRITE;
    clusterOffsetDesc.name = "lighting.lightClusterBuffer";
    m_lightClusterBuffer = m_resources->createBuffer(clusterOffsetDesc);

    if (m_pipelineSettings.supportGpuLightListIndirect) {
        gfx::BufferDesc indirectDesc;
        indirectDesc.type = gfx::BufferType::Indirect;
        indirectDesc.count = 1;
        indirectDesc.name = "lighting.lightIndirectArgs";
        m_lightIndirectArgsBuffer = m_resources->createBuffer(indirectDesc);
    }
    if (m_litVariantTilesEnabled) {
        gfx::BufferDesc litIndirectDesc;
        litIndirectDesc.type = gfx::BufferType::Indirect;
        litIndirectDesc.count = kLitVariantCount;
        litIndirectDesc.name = "lighting.litVariantIndirectArgs";
        m_litIndirectArgsBuffer = m_resources->createBuffer(litIndirectDesc);
    }

    if (!m_lightScreenBoundsBuffer.valid() || !m_lightBigTileBuffer.valid() || !m_lightFptlBuffer.valid() ||
        !m_lightClusterBuffer.valid() || (m_litVariantTilesEnabled && !m_litIndirectArgsBuffer.valid())) {
        HBG_LOGE("gpu light list: failed to create storage buffers");
        releaseLightListBuffers();
        return false;
    }
    m_clusterCapacity = clusterCapacity;
    m_clusterIndexCapacity = clusterIndexCapacity;
    const uint64_t boundsBytes = static_cast<uint64_t>(screenBoundsCount) * sizeof(Vec4);
    const uint64_t bigBytes = static_cast<uint64_t>(bigTileCount) * sizeof(uint32_t);
    const uint64_t fptlBytes = static_cast<uint64_t>(fptlStorageCount) * sizeof(uint32_t);
    const uint64_t clusterOffsetBytes = static_cast<uint64_t>(clusterOffsetCount) * sizeof(uint32_t);
    const uint64_t clusterIndexBytes = static_cast<uint64_t>(clusterIndexCapacity) * sizeof(uint32_t);
    HBG_LOGI("light list buffers: capacity={} cluster_capacity={} stride={} bounds={} vec4 ({} B), "
             "big={} uints ({} B), fptl={} uints ({} B), cluster_offsets={} uints ({} B), "
             "cluster_indices={} uints ({} B), total={} B",
             m_lightListCapacity, clusterCapacity, listStride, screenBoundsCount, boundsBytes, bigTileCount, bigBytes,
             fptlCount, fptlBytes, clusterOffsetCount, clusterOffsetBytes, clusterIndexCapacity, clusterIndexBytes,
             boundsBytes + bigBytes + fptlBytes + clusterOffsetBytes + clusterIndexBytes);
    return true;
}

void ForwardRenderer::releaseLightListBuffers() {
    if (m_resources != nullptr) {
        if (m_lightScreenBoundsBuffer.valid()) {
            m_resources->destroyBuffer(m_lightScreenBoundsBuffer);
        }
        if (m_lightBigTileBuffer.valid()) {
            m_resources->destroyBuffer(m_lightBigTileBuffer);
        }
        if (m_lightFptlBuffer.valid()) {
            m_resources->destroyBuffer(m_lightFptlBuffer);
        }
        if (m_lightClusterBuffer.valid()) {
            m_resources->destroyBuffer(m_lightClusterBuffer);
        }
        if (m_lightIndirectArgsBuffer.valid()) {
            m_resources->destroyBuffer(m_lightIndirectArgsBuffer);
        }
        if (m_litIndirectArgsBuffer.valid()) {
            m_resources->destroyBuffer(m_litIndirectArgsBuffer);
        }
    }
    m_lightScreenBoundsBuffer = {};
    m_lightBigTileBuffer = {};
    m_lightFptlBuffer = {};
    m_lightClusterBuffer = {};
    m_lightIndirectArgsBuffer = {};
    m_litIndirectArgsBuffer = {};
    m_activeLightListBuffer = {};
}

bool ForwardRenderer::ensureLitVariantTileResources(uint16_t renderWidth, uint16_t renderHeight) {
    if (!m_litVariantTilesEnabled || m_resources == nullptr) {
        releaseLitVariantTileResources();
        return false;
    }

    const uint16_t width = LightListBuilder::tileCount(renderWidth, kLightTileSize);
    const uint16_t height = LightListBuilder::tileCount(renderHeight, kLightTileSize);
    if (width == 0 || height == 0) {
        releaseLitVariantTileResources();
        return false;
    }
    const gfx::Texture* current = m_resources->texture(m_litTileFeatureFlagsTexture);
    if (current != nullptr && current->valid() && current->desc().width == width && current->desc().height == height) {
        m_litTileWidth = width;
        m_litTileHeight = height;
        return true;
    }

    releaseLitVariantTileResources();
    gfx::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = gfx::TextureFormat::R32U;
    desc.computeWrite = true;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    desc.name = "lighting.litTileFeatureFlags";
    m_litTileFeatureFlagsTexture = m_resources->createTexture(desc);
    if (!m_litTileFeatureFlagsTexture.valid()) {
        HBG_LOGE("lit variants: failed to create tile feature flags texture ({}x{})", width, height);
        releaseLitVariantTileResources();
        return false;
    }
    m_litTileWidth = width;
    m_litTileHeight = height;
    return true;
}

void ForwardRenderer::releaseLitVariantTileResources() {
    if (m_resources != nullptr && m_litTileFeatureFlagsTexture.valid()) {
        m_resources->destroyTexture(m_litTileFeatureFlagsTexture);
    }
    m_litTileFeatureFlagsTexture = {};
    m_litTileWidth = 0;
    m_litTileHeight = 0;
}

bool ForwardRenderer::ensureShadowGpuBuffers(uint32_t requestCount, uint32_t casterCount, uint32_t batchCount) {
    if (m_resources == nullptr || requestCount == 0 || casterCount == 0 || batchCount == 0) {
        releaseShadowGpuBuffers();
        return false;
    }

    const uint32_t requestElements = requestCount * 6u;
    const uint32_t casterElements = casterCount * 7u;
    const uint32_t batchElements = 4u + batchCount * 4u;
    const uint32_t recordCount = requestCount * batchCount;
    const uint32_t instanceCount = requestCount * casterCount;
    const uint32_t statsElements = recordCount * 2u;

    const auto matches = [this](gfx::BufferHandle handle, uint32_t count) {
        const gfx::Buffer* buffer = m_resources->buffer(handle);
        return buffer != nullptr && buffer->valid() && buffer->count() == count;
    };
    if (matches(m_shadowRequestBuffer, requestElements) && matches(m_shadowCasterBuffer, casterElements) &&
        matches(m_shadowBatchBuffer, batchElements) && matches(m_shadowInstanceBuffer, instanceCount) &&
        matches(m_shadowIndirectBuffer, recordCount) && matches(m_shadowStatsBuffer, statsElements)) {
        return true;
    }

    releaseShadowGpuBuffers();

    gfx::VertexLayout dataLayout;
    dataLayout.add(bgfx::Attrib::TexCoord0, 4, bgfx::AttribType::Float).end();

    gfx::BufferDesc requestDesc;
    requestDesc.type = gfx::BufferType::StorageVertex;
    requestDesc.count = requestElements;
    requestDesc.layout = &dataLayout;
    requestDesc.flags = BGFX_BUFFER_COMPUTE_READ;
    requestDesc.name = "shadow.requests";
    m_shadowRequestBuffer = m_resources->createBuffer(requestDesc);

    gfx::BufferDesc casterDesc;
    casterDesc.type = gfx::BufferType::StorageVertex;
    casterDesc.count = casterElements;
    casterDesc.layout = &dataLayout;
    casterDesc.flags = BGFX_BUFFER_COMPUTE_READ;
    casterDesc.name = "shadow.casters";
    m_shadowCasterBuffer = m_resources->createBuffer(casterDesc);

    gfx::BufferDesc batchDesc;
    batchDesc.type = gfx::BufferType::Storage;
    batchDesc.count = batchElements;
    batchDesc.flags = BGFX_BUFFER_COMPUTE_READ;
    batchDesc.name = "shadow.batches";
    m_shadowBatchBuffer = m_resources->createBuffer(batchDesc);

    gfx::VertexLayout instanceLayout;
    instanceLayout.add(bgfx::Attrib::TexCoord0, 4, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord1, 4, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord2, 4, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord3, 4, bgfx::AttribType::Float)
        .end();
    gfx::BufferDesc instanceDesc;
    instanceDesc.type = gfx::BufferType::StorageVertex;
    instanceDesc.count = instanceCount;
    instanceDesc.layout = &instanceLayout;
    instanceDesc.flags = BGFX_BUFFER_COMPUTE_READ_WRITE;
    instanceDesc.name = "shadow.instances";
    m_shadowInstanceBuffer = m_resources->createBuffer(instanceDesc);

    gfx::BufferDesc indirectDesc;
    indirectDesc.type = gfx::BufferType::Indirect;
    indirectDesc.count = recordCount;
    indirectDesc.name = "shadow.indirectArgs";
    m_shadowIndirectBuffer = m_resources->createBuffer(indirectDesc);

    gfx::BufferDesc statsDesc;
    statsDesc.type = gfx::BufferType::Storage;
    statsDesc.count = statsElements;
    statsDesc.flags = BGFX_BUFFER_COMPUTE_READ_WRITE;
    statsDesc.name = "shadow.cullStats";
    m_shadowStatsBuffer = m_resources->createBuffer(statsDesc);

    if (!m_shadowRequestBuffer.valid() || !m_shadowCasterBuffer.valid() || !m_shadowBatchBuffer.valid() ||
        !m_shadowInstanceBuffer.valid() || !m_shadowIndirectBuffer.valid() || !m_shadowStatsBuffer.valid()) {
        HBG_LOGE("gpu shadow: failed to create GPU culling buffers");
        releaseShadowGpuBuffers();
        return false;
    }
    return true;
}

void ForwardRenderer::releaseShadowGpuBuffers() {
    if (m_resources != nullptr) {
        for (gfx::BufferHandle* handle : {&m_shadowRequestBuffer, &m_shadowCasterBuffer, &m_shadowBatchBuffer,
                                          &m_shadowInstanceBuffer, &m_shadowIndirectBuffer, &m_shadowStatsBuffer}) {
            if (handle->valid()) {
                m_resources->destroyBuffer(*handle);
            }
            *handle = {};
        }
    } else {
        m_shadowRequestBuffer = {};
        m_shadowCasterBuffer = {};
        m_shadowBatchBuffer = {};
        m_shadowInstanceBuffer = {};
        m_shadowIndirectBuffer = {};
        m_shadowStatsBuffer = {};
    }
    m_shadowGpuRequestCount = 0;
    m_shadowGpuCasterCount = 0;
    m_shadowGpuBatchCount = 0;
    m_shadowGpuCullingActive = false;
    m_shadowGpuIndirectActive = false;
}

void ForwardRenderer::releaseGpuDrivenDrawData(GpuDrivenDrawData& data) {
    if (m_resources != nullptr) {
        for (gfx::BufferHandle* handle : {&data.input, &data.visible, &data.batches, &data.indirect, &data.drawRecords,
                                          &data.sortedVisible, &data.sortedIndirect, &data.count}) {
            if (handle->valid()) {
                m_resources->destroyBuffer(*handle);
            }
            *handle = {};
        }
    } else {
        data.input = {};
        data.visible = {};
        data.batches = {};
        data.indirect = {};
        data.drawRecords = {};
        data.sortedVisible = {};
        data.sortedIndirect = {};
        data.count = {};
    }
    data.itemCount = 0;
    data.batchCount = 0;
    data.recordCount = 0;
    data.perItemBatches = false;
    data.bindless = false;
    data.sorted = false;
    data.materialVariant = 0;
    data.active = false;
}

void ForwardRenderer::releaseGpuDrivenHiZTextures() {
    for (gfx::TextureHandle& texture : m_hiZPyramidTextures) {
        if (texture.valid()) {
            if (m_resources != nullptr) {
                m_resources->destroyTexture(texture);
            }
            texture = {};
        }
    }
    m_hiZPyramidWidth = 0;
    m_hiZPyramidHeight = 0;
    m_hiZPyramidMipCount = 0;
    m_hiZPyramidIndex = 0;
    m_hiZHistoryValid = false;
    m_gpuDrivenPrepassActive = false;
}

bool ForwardRenderer::ensureGpuDrivenHiZTextures(uint16_t width, uint16_t height, uint8_t mipCount) {
    if (m_resources == nullptr || width == 0 || height == 0 || mipCount == 0) {
        return false;
    }
    if (m_hiZPyramidWidth == width && m_hiZPyramidHeight == height && m_hiZPyramidMipCount == mipCount &&
        m_hiZPyramidTextures[0].valid() && m_hiZPyramidTextures[1].valid()) {
        return true;
    }

    releaseGpuDrivenHiZTextures();
    for (uint32_t index = 0; index < m_hiZPyramidTextures.size(); ++index) {
        gfx::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = gfx::TextureFormat::R32F;
        desc.mipCount = mipCount;
        desc.renderTarget = true;
        desc.computeWrite = true;
        desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        desc.name = "prepass.hiZDepthPyramid" + std::to_string(index);
        m_hiZPyramidTextures[index] = m_resources->createTexture(desc);
    }
    if (!m_hiZPyramidTextures[0].valid() || !m_hiZPyramidTextures[1].valid()) {
        releaseGpuDrivenHiZTextures();
        return false;
    }
    m_hiZPyramidWidth = width;
    m_hiZPyramidHeight = height;
    m_hiZPyramidMipCount = mipCount;
    m_hiZPyramidIndex = 0;
    m_hiZHistoryValid = false;
    return true;
}

bool ForwardRenderer::ensureGpuDrivenDrawData(GpuDrivenDrawData& data, const DrawList& list, const char* prefix,
                                              bool perItemBatches, bool bindless, bool sorted) {
    if (m_resources == nullptr || list.empty() || list.batches().empty()) {
        releaseGpuDrivenDrawData(data);
        return false;
    }
    const uint32_t itemCount = static_cast<uint32_t>(list.size());
    const uint32_t batchCount =
        bindless ? 1u : (perItemBatches ? itemCount : static_cast<uint32_t>(list.batches().size()));
    const uint32_t recordCount = bindless ? itemCount : batchCount;
    const uint32_t countCount = bindless ? 1u : batchCount;
    if (data.active && data.itemCount == itemCount && data.batchCount == batchCount &&
        data.recordCount == recordCount && data.perItemBatches == perItemBatches && data.bindless == bindless &&
        data.sorted == sorted && data.input.valid() && data.visible.valid() && data.batches.valid() &&
        data.indirect.valid() && data.drawRecords.valid() && data.count.valid() &&
        (!sorted || (data.sortedVisible.valid() && data.sortedIndirect.valid()))) {
        return true;
    }

    releaseGpuDrivenDrawData(data);

    gfx::VertexLayout inputLayout;
    for (uint8_t attribute = 0; attribute < 9; ++attribute) {
        inputLayout.add(static_cast<bgfx::Attrib::Enum>(bgfx::Attrib::TexCoord0 + attribute), 4,
                        bgfx::AttribType::Float);
    }
    inputLayout.end();

    gfx::VertexLayout outputLayout;
    for (uint8_t attribute = 0; attribute < 5; ++attribute) {
        outputLayout.add(static_cast<bgfx::Attrib::Enum>(bgfx::Attrib::TexCoord0 + attribute), 4,
                         bgfx::AttribType::Float);
    }
    outputLayout.end();

    gfx::BufferDesc inputDesc;
    inputDesc.type = gfx::BufferType::StorageVertex;
    inputDesc.count = itemCount;
    inputDesc.layout = &inputLayout;
    inputDesc.flags = BGFX_BUFFER_COMPUTE_READ;
    inputDesc.name = std::string(prefix) + ".input";
    data.input = m_resources->createBuffer(inputDesc);

    gfx::BufferDesc outputDesc;
    outputDesc.type = gfx::BufferType::StorageVertex;
    outputDesc.count = itemCount;
    outputDesc.layout = &outputLayout;
    outputDesc.flags = BGFX_BUFFER_COMPUTE_READ | BGFX_BUFFER_COMPUTE_WRITE;
    outputDesc.name = std::string(prefix) + ".visible";
    data.visible = m_resources->createBuffer(outputDesc);

    gfx::BufferDesc batchDesc;
    batchDesc.type = gfx::BufferType::Storage;
    batchDesc.count = batchCount * 8u;
    batchDesc.flags = BGFX_BUFFER_COMPUTE_READ;
    batchDesc.name = std::string(prefix) + ".batches";
    data.batches = m_resources->createBuffer(batchDesc);

    gfx::BufferDesc indirectDesc;
    indirectDesc.type = gfx::BufferType::Indirect;
    indirectDesc.count = recordCount;
    indirectDesc.name = std::string(prefix) + ".indirect";
    data.indirect = m_resources->createBuffer(indirectDesc);

    gfx::BufferDesc drawRecordsDesc;
    drawRecordsDesc.type = gfx::BufferType::Storage;
    drawRecordsDesc.count = itemCount * 4u;
    drawRecordsDesc.flags = BGFX_BUFFER_COMPUTE_READ | BGFX_BUFFER_COMPUTE_WRITE;
    drawRecordsDesc.name = std::string(prefix) + ".drawRecords";
    data.drawRecords = m_resources->createBuffer(drawRecordsDesc);

    if (sorted) {
        gfx::BufferDesc sortedVisibleDesc;
        sortedVisibleDesc.type = gfx::BufferType::StorageVertex;
        sortedVisibleDesc.count = itemCount;
        sortedVisibleDesc.layout = &outputLayout;
        sortedVisibleDesc.flags = BGFX_BUFFER_COMPUTE_WRITE;
        sortedVisibleDesc.name = std::string(prefix) + ".sorted.visible";
        data.sortedVisible = m_resources->createBuffer(sortedVisibleDesc);

        gfx::BufferDesc sortedIndirectDesc;
        sortedIndirectDesc.type = gfx::BufferType::Indirect;
        sortedIndirectDesc.count = recordCount;
        sortedIndirectDesc.name = std::string(prefix) + ".sorted.indirect";
        data.sortedIndirect = m_resources->createBuffer(sortedIndirectDesc);
    }

    std::vector<uint32_t> countData(static_cast<std::size_t>(countCount) * 4u, 0u);
    gfx::BufferDesc countDesc;
    countDesc.type = gfx::BufferType::Index;
    countDesc.data = countData.data();
    countDesc.size = static_cast<uint32_t>(countData.size() * sizeof(uint32_t));
    countDesc.count = static_cast<uint32_t>(countData.size());
    countDesc.flags = BGFX_BUFFER_INDEX32 | BGFX_BUFFER_DRAW_INDIRECT | BGFX_BUFFER_COMPUTE_READ;
    countDesc.name = std::string(prefix) + ".count";
    data.count = m_resources->createBuffer(countDesc);

    if (!data.input.valid() || !data.visible.valid() || !data.batches.valid() || !data.indirect.valid() ||
        !data.drawRecords.valid() || !data.count.valid() ||
        (sorted && (!data.sortedVisible.valid() || !data.sortedIndirect.valid()))) {
        HBG_LOGE("gpu-driven geometry: failed to create {} buffers", prefix);
        releaseGpuDrivenDrawData(data);
        return false;
    }

    data.itemCount = itemCount;
    data.batchCount = batchCount;
    data.recordCount = recordCount;
    data.perItemBatches = perItemBatches;
    data.bindless = bindless;
    data.sorted = sorted;
    data.active = true;
    return true;
}

bool ForwardRenderer::updateGpuDrivenData(const RenderScene& scene, bool deferred, bool depthPrepass) {
    m_gpuDrivenCullingPasses = 0;
    m_gpuDrivenTransparentSortActive = false;
    const bgfx::Caps* caps = bgfx::getCaps();
    m_gpuDrivenIndirectCountSupported = caps != nullptr && (caps->supported & BGFX_CAPS_DRAW_INDIRECT_COUNT) != 0;
    if (!m_pipelineSettings.supportGpuDrivenGeometry || !depthPrepass || !m_depthPyramidMaxComputeActive ||
        caps == nullptr || (caps->supported & BGFX_CAPS_COMPUTE) == 0 ||
        (caps->supported & BGFX_CAPS_DRAW_INDIRECT) == 0 || !m_gpuDrivenParamsUniform.valid() ||
        !m_gpuDrivenCullModeUniform.valid() ||
        !m_shaderLibrary.program(shader::ProgramKey{shader::PassId::GpuDrivenCull, 0, 0}).valid()) {
        releaseGpuDrivenDrawData(m_gpuDrivenForward);
        releaseGpuDrivenDrawData(m_gpuDrivenGbuffer);
        releaseGpuDrivenDrawData(m_gpuDrivenTransparent);
        releaseGpuDrivenDrawData(m_gpuDrivenPrepass);
        releaseGpuDrivenDrawData(m_gpuDrivenPrepassSecond);
        if (m_gpuDrivenRequested && !m_gpuDrivenWarningLogged) {
            HBG_LOGW("gpu-driven geometry: compute/indirect path is unavailable; using CPU draw lists");
            m_gpuDrivenWarningLogged = true;
        }
        return false;
    }

    (void)m_materialSystem.ensureBindlessResources(scene);
    const DrawList& forwardList = deferred ? m_forwardOpaqueDrawList : m_opaqueDrawList;
    const bool forwardEligible = !m_advancedMaterialActive && !m_pipelineSettings.supportLightLayers &&
                                 !forwardList.empty() && !forwardList.batches().empty();

    const bool decalsRequested = deferred && m_pipelineSettings.supportDecals &&
                                 m_frameSettings.isEnabled(FrameSettingsField::Decals) && !scene.decals.empty();
    const bool gbufferEligible =
        deferred && !m_deferredLightLayersActive && !decalsRequested && !m_gbufferDrawList.empty() &&
        !m_gbufferDrawList.batches().empty() &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::GBufferInstanced, 0, 0}).valid();
    const bool transparentEligible = !m_advancedMaterialActive && !m_pipelineSettings.supportLightLayers &&
                                     !transparentRefractionActive() && !m_transparentDrawList.empty() &&
                                     !m_transparentDrawList.batches().empty();
    constexpr uint64_t kBindlessMaterialVariantMask = shader::MaterialVariantNormalMap | shader::MaterialVariantMaskMap;
    bool transparentBindlessEligible =
        transparentEligible && !transparentBackfaceActive() && m_materialSystem.bindlessReady() &&
        m_bindlessMaterialUniform.valid() && m_materialSystem.materials().size() <= 32u &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::GpuDrivenTransparentSort, 0, 0}).valid();
    uint32_t transparentVariant = 0;
    if (transparentBindlessEligible) {
        constexpr uint64_t kTransparentMaterialVariantMask =
            shader::MaterialVariantNormalMap | shader::MaterialVariantMaskMap | shader::MaterialVariantTransparent;
        for (const DrawItem& item : m_transparentDrawList.items()) {
            if (item.lightmapAtlas != UINT32_MAX || item.meshIndex >= m_materialSystem.meshes().size() ||
                item.materialIndex >= m_materialSystem.materials().size() ||
                item.materialIndex >= scene.materials.size() || m_graphMaterialSystem.hasMaterial(item.materialIndex)) {
                transparentBindlessEligible = false;
                break;
            }
            const GpuMesh& mesh = m_materialSystem.meshes()[item.meshIndex];
            const GpuMaterial& material = m_materialSystem.materials()[item.materialIndex];
            const asset::Material& sourceMaterial = scene.materials[item.materialIndex];
            if (!mesh.bindlessEligible || (material.variantKey & ~kTransparentMaterialVariantMask) != 0 ||
                (material.variantKey & shader::MaterialVariantTransparent) == 0 || material.features != 0 ||
                sourceMaterial.type != asset::MaterialType::Lit ||
                sourceMaterial.alphaMode != asset::AlphaMode::Blend || sourceMaterial.doubleSided) {
                transparentBindlessEligible = false;
                break;
            }
            transparentVariant |= static_cast<uint32_t>(material.variantKey & kBindlessMaterialVariantMask);
        }
        if (transparentBindlessEligible &&
            !lightListProgram(shader::PassId::BindlessForwardInstanced, transparentVariant).valid()) {
            transparentBindlessEligible = false;
        }
    }
    bool prepassGraphMaterial = false;
    for (const DrawItem& item : m_prepassDrawList.items()) {
        if (m_graphMaterialSystem.hasMaterial(item.materialIndex)) {
            prepassGraphMaterial = true;
            break;
        }
    }
    const bool prepassEligible =
        depthPrepass && !m_prepassDrawList.empty() && !m_prepassDrawList.batches().empty() && !prepassGraphMaterial;

    bool bindlessForwardEligible = forwardEligible && m_materialSystem.bindlessReady() &&
                                   m_bindlessMaterialUniform.valid() && m_materialSystem.materials().size() <= 32u;
    uint32_t bindlessVariant = 0;
    if (bindlessForwardEligible) {
        for (const DrawItem& item : forwardList.items()) {
            if (item.transparent || item.lightmapAtlas != UINT32_MAX ||
                item.meshIndex >= m_materialSystem.meshes().size() ||
                item.materialIndex >= m_materialSystem.materials().size() ||
                item.materialIndex >= scene.materials.size() || m_graphMaterialSystem.hasMaterial(item.materialIndex)) {
                bindlessForwardEligible = false;
                break;
            }
            const GpuMesh& mesh = m_materialSystem.meshes()[item.meshIndex];
            const GpuMaterial& material = m_materialSystem.materials()[item.materialIndex];
            const asset::Material& sourceMaterial = scene.materials[item.materialIndex];
            if (!mesh.bindlessEligible || (material.variantKey & ~kBindlessMaterialVariantMask) != 0 ||
                material.features != 0 || sourceMaterial.type != asset::MaterialType::Lit ||
                sourceMaterial.alphaMode != asset::AlphaMode::Opaque || sourceMaterial.doubleSided) {
                bindlessForwardEligible = false;
                break;
            }
            bindlessVariant |= static_cast<uint32_t>(material.variantKey & kBindlessMaterialVariantMask);
        }
        if (bindlessForwardEligible &&
            !lightListProgram(shader::PassId::BindlessForwardInstanced, bindlessVariant).valid()) {
            bindlessForwardEligible = false;
        }
    }

    if (!forwardEligible) {
        releaseGpuDrivenDrawData(m_gpuDrivenForward);
    } else if (!ensureGpuDrivenDrawData(m_gpuDrivenForward, forwardList, "gpuDriven.forward", false,
                                        bindlessForwardEligible)) {
        releaseGpuDrivenDrawData(m_gpuDrivenForward);
        if (bindlessForwardEligible) {
            bindlessForwardEligible = false;
            if (!ensureGpuDrivenDrawData(m_gpuDrivenForward, forwardList, "gpuDriven.forward")) {
                releaseGpuDrivenDrawData(m_gpuDrivenForward);
            }
        }
    }
    m_gpuDrivenForward.materialVariant = m_gpuDrivenForward.active && m_gpuDrivenForward.bindless ? bindlessVariant : 0;
    if (!gbufferEligible) {
        releaseGpuDrivenDrawData(m_gpuDrivenGbuffer);
    } else if (!ensureGpuDrivenDrawData(m_gpuDrivenGbuffer, m_gbufferDrawList, "gpuDriven.gbuffer")) {
        releaseGpuDrivenDrawData(m_gpuDrivenGbuffer);
    }
    if (!transparentEligible) {
        releaseGpuDrivenDrawData(m_gpuDrivenTransparent);
    } else if (!ensureGpuDrivenDrawData(m_gpuDrivenTransparent, m_transparentDrawList, "gpuDriven.transparent", true,
                                        transparentBindlessEligible, transparentBindlessEligible)) {
        if (transparentBindlessEligible) {
            transparentBindlessEligible = false;
            if (!ensureGpuDrivenDrawData(m_gpuDrivenTransparent, m_transparentDrawList, "gpuDriven.transparent",
                                         true)) {
                releaseGpuDrivenDrawData(m_gpuDrivenTransparent);
            }
        } else {
            releaseGpuDrivenDrawData(m_gpuDrivenTransparent);
        }
    }
    m_gpuDrivenTransparent.materialVariant =
        m_gpuDrivenTransparent.active && m_gpuDrivenTransparent.bindless ? transparentVariant : 0;
    if (!prepassEligible ||
        !ensureGpuDrivenDrawData(m_gpuDrivenPrepass, m_prepassDrawList, "gpuDriven.prepass", true) ||
        !ensureGpuDrivenDrawData(m_gpuDrivenPrepassSecond, m_prepassDrawList, "gpuDriven.prepass.second", true)) {
        releaseGpuDrivenDrawData(m_gpuDrivenPrepass);
        releaseGpuDrivenDrawData(m_gpuDrivenPrepassSecond);
    }

    const auto upload = [this, &scene](GpuDrivenDrawData& data, const DrawList& list) {
        if (!data.active) {
            return false;
        }
        std::vector<Vec4> inputData(static_cast<std::size_t>(data.itemCount) * 9u);
        std::vector<uint32_t> batchData(static_cast<std::size_t>(data.batchCount) * 8u, 0u);
        const std::vector<DrawItem>& items = list.items();
        for (uint32_t itemIndex = 0; itemIndex < data.itemCount; ++itemIndex) {
            const DrawItem& item = items[itemIndex];
            const std::size_t base = static_cast<std::size_t>(itemIndex) * 9u;
            inputData[base + 0u] = Vec4(item.world[0], item.world[1], item.world[2], item.world[3]);
            inputData[base + 1u] = Vec4(item.world[4], item.world[5], item.world[6], item.world[7]);
            inputData[base + 2u] = Vec4(item.world[8], item.world[9], item.world[10], item.world[11]);
            inputData[base + 3u] = Vec4(item.world[12], item.world[13], item.world[14], item.world[15]);
            const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
            inputData[base + 4u] = lightmap.st;
            const bool valid = item.worldBounds.valid();
            const Vec3 center =
                valid ? item.worldBounds.center() : Vec3(item.world[12], item.world[13], item.world[14]);
            const Vec3 extents = valid ? item.worldBounds.extents() : Vec3(0.0f, 0.0f, 0.0f);
            inputData[base + 5u] = Vec4(center.x, center.y, center.z, 0.0f);
            inputData[base + 6u] = Vec4(extents.x, extents.y, extents.z, 0.0f);
            inputData[base + 7u] = Vec4(valid ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
            uint32_t materialIndex = 0;
            uint32_t indexOffset = item.indexOffset;
            uint32_t indexCount = item.indexCount;
            uint32_t vertexBase = 0;
            if (data.bindless && item.meshIndex < m_materialSystem.meshes().size()) {
                const GpuMesh& mesh = m_materialSystem.meshes()[item.meshIndex];
                materialIndex = item.materialIndex;
                indexOffset = mesh.bindlessIndexBase + item.indexOffset;
                vertexBase = mesh.bindlessVertexBase;
            }
            std::memcpy(&inputData[base + 7u].y, &materialIndex, sizeof(materialIndex));
            std::memcpy(&inputData[base + 7u].z, &indexOffset, sizeof(indexOffset));
            std::memcpy(&inputData[base + 7u].w, &indexCount, sizeof(indexCount));
            std::memcpy(&inputData[base + 8u].x, &vertexBase, sizeof(vertexBase));
            if (data.sorted) {
                const auto bias16 = [](int value) {
                    return static_cast<uint32_t>(std::clamp(value + 32768, 0, 65535));
                };
                const DrawSortKey& sortKey = item.sortKey;
                const uint32_t layer = bias16(sortKey.sortingLayer);
                const uint32_t queue = bias16(sortKey.renderQueue);
                const uint32_t priority = 65535u - bias16(sortKey.rendererPriority);
                const uint32_t order = bias16(sortKey.sortingOrder);
                uint32_t distanceBits = 0;
                std::memcpy(&distanceBits, &sortKey.distance, sizeof(distanceBits));
                const uint32_t key0 = (layer << 16) | queue;
                const uint32_t key1 = (priority << 16) | order;
                const uint32_t key2 = ~distanceBits;
                std::memcpy(&inputData[base + 8u].y, &key0, sizeof(key0));
                std::memcpy(&inputData[base + 8u].z, &key1, sizeof(key1));
                std::memcpy(&inputData[base + 8u].w, &key2, sizeof(key2));
            }
        }
        if (data.bindless) {
            batchData[0] = 0u;
            batchData[1] = data.itemCount;
            batchData[2] = 0u;
            batchData[3] = 0u;
            batchData[4] = 0u;
            batchData[5] = 1u;
        } else if (data.perItemBatches) {
            for (uint32_t itemIndex = 0; itemIndex < data.itemCount; ++itemIndex) {
                const DrawItem& item = items[itemIndex];
                const std::size_t base = static_cast<std::size_t>(itemIndex) * 8u;
                batchData[base + 0u] = itemIndex;
                batchData[base + 1u] = 1u;
                batchData[base + 2u] = item.indexOffset;
                batchData[base + 3u] = item.indexCount;
            }
        } else {
            const std::vector<DrawBatch>& batches = list.batches();
            for (uint32_t batchIndex = 0; batchIndex < data.batchCount; ++batchIndex) {
                const DrawBatch& batch = batches[batchIndex];
                const std::size_t base = static_cast<std::size_t>(batchIndex) * 8u;
                const DrawItem& first = items[batch.firstItem];
                batchData[base + 0u] = batch.firstItem;
                batchData[base + 1u] = batch.itemCount;
                batchData[base + 2u] = first.indexOffset;
                batchData[base + 3u] = first.indexCount;
            }
        }
        return m_resources->updateBuffer(data.input, inputData.data(),
                                         static_cast<uint32_t>(inputData.size() * sizeof(Vec4))) &&
               m_resources->updateBuffer(data.batches, batchData.data(),
                                         static_cast<uint32_t>(batchData.size() * sizeof(uint32_t)));
    };

    const bool forwardReady = upload(m_gpuDrivenForward, forwardList);
    const bool gbufferReady = gbufferEligible && upload(m_gpuDrivenGbuffer, m_gbufferDrawList);
    const bool transparentReady = transparentEligible && upload(m_gpuDrivenTransparent, m_transparentDrawList);
    const bool prepassReady = m_gpuDrivenPrepass.active && upload(m_gpuDrivenPrepass, m_prepassDrawList);
    const bool prepassSecondReady =
        m_gpuDrivenPrepassSecond.active && upload(m_gpuDrivenPrepassSecond, m_prepassDrawList);
    if (!forwardReady) {
        releaseGpuDrivenDrawData(m_gpuDrivenForward);
    }
    if (!gbufferReady) {
        releaseGpuDrivenDrawData(m_gpuDrivenGbuffer);
    }
    if (!transparentReady) {
        releaseGpuDrivenDrawData(m_gpuDrivenTransparent);
    }
    if (!prepassReady || !prepassSecondReady) {
        releaseGpuDrivenDrawData(m_gpuDrivenPrepass);
        releaseGpuDrivenDrawData(m_gpuDrivenPrepassSecond);
    }
    if ((!m_gpuDrivenForward.active && !m_gpuDrivenGbuffer.active && !m_gpuDrivenTransparent.active &&
         !m_gpuDrivenPrepass.active) &&
        !m_gpuDrivenWarningLogged) {
        HBG_LOGW("gpu-driven geometry: no eligible draw list; using CPU draw lists");
        m_gpuDrivenWarningLogged = true;
    }
    return m_gpuDrivenForward.active || m_gpuDrivenGbuffer.active || m_gpuDrivenTransparent.active ||
           m_gpuDrivenPrepass.active;
}

bool ForwardRenderer::updateShadowGpuData(const RenderScene& scene) {
    (void)scene;
    m_shadowGpuCullingActive = false;
    m_shadowGpuIndirectActive = false;
    m_shadowGpuCullDispatches = 0;
    m_shadowIndirectDraws = 0;

    if (!m_pipelineSettings.supportGpuShadowCulling || !m_pipelineSettings.supportGpuShadowIndirect ||
        !m_shadowsEnabled || !shadowsActive() || !m_shadowManager.valid() || m_shadowDrawList.empty() ||
        m_shadowManager.directionalMixedCached()) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    if (caps == nullptr || (caps->supported & BGFX_CAPS_COMPUTE) == 0 ||
        (caps->supported & BGFX_CAPS_DRAW_INDIRECT) == 0) {
        return false;
    }
    const gfx::ProgramHandle cullProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowCull, 0, 0});
    if (!cullProgram.valid()) {
        if (!m_shadowGpuWarningLogged) {
            HBG_LOGW("gpu shadow: culling program is unavailable; using CPU shadow culling");
            m_shadowGpuWarningLogged = true;
        }
        return false;
    }

    const std::vector<ShadowRequest>& requests = m_shadowManager.requests();
    const std::vector<DrawBatch>& batches = m_shadowDrawList.batches();
    const uint32_t requestCount = static_cast<uint32_t>(requests.size());
    const uint32_t casterCount = static_cast<uint32_t>(m_shadowDrawList.size());
    const uint32_t batchCount = static_cast<uint32_t>(batches.size());
    if (!ensureShadowGpuBuffers(requestCount, casterCount, batchCount)) {
        return false;
    }

    std::vector<Vec4> requestData(static_cast<std::size_t>(requestCount) * 6u);
    for (uint32_t requestIndex = 0; requestIndex < requestCount; ++requestIndex) {
        for (uint32_t planeIndex = 0; planeIndex < 6u; ++planeIndex) {
            requestData[static_cast<std::size_t>(requestIndex) * 6u + planeIndex] =
                requests[requestIndex].frustumPlanes[planeIndex];
        }
    }

    std::vector<Vec4> casterData(static_cast<std::size_t>(casterCount) * 7u);
    const std::vector<DrawItem>& items = m_shadowDrawList.items();
    for (uint32_t casterIndex = 0; casterIndex < casterCount; ++casterIndex) {
        const DrawItem& item = items[casterIndex];
        const std::size_t base = static_cast<std::size_t>(casterIndex) * 7u;
        casterData[base + 0u] = Vec4(item.world[0], item.world[1], item.world[2], item.world[3]);
        casterData[base + 1u] = Vec4(item.world[4], item.world[5], item.world[6], item.world[7]);
        casterData[base + 2u] = Vec4(item.world[8], item.world[9], item.world[10], item.world[11]);
        casterData[base + 3u] = Vec4(item.world[12], item.world[13], item.world[14], item.world[15]);
        const bool valid = item.worldBounds.valid();
        const Vec3 center = valid ? item.worldBounds.center() : Vec3(item.world[12], item.world[13], item.world[14]);
        const Vec3 extents = valid ? item.worldBounds.extents() : Vec3(0.0f, 0.0f, 0.0f);
        casterData[base + 4u] = Vec4(center.x, center.y, center.z, 0.0f);
        casterData[base + 5u] = Vec4(extents.x, extents.y, extents.z, 0.0f);
        casterData[base + 6u] = Vec4(valid ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    }

    std::vector<uint32_t> batchData(static_cast<std::size_t>(4u + batchCount * 4u), 0u);
    batchData[0] = requestCount;
    batchData[1] = batchCount;
    batchData[2] = casterCount;
    for (uint32_t batchIndex = 0; batchIndex < batchCount; ++batchIndex) {
        const DrawBatch& batch = batches[batchIndex];
        const std::size_t base = 4u + static_cast<std::size_t>(batchIndex) * 4u;
        const DrawItem& first = items[batch.firstItem];
        batchData[base + 0u] = batch.firstItem;
        batchData[base + 1u] = batch.itemCount;
        batchData[base + 2u] = first.indexOffset;
        batchData[base + 3u] = first.indexCount;
    }

    const bool updated = m_resources->updateBuffer(m_shadowRequestBuffer, requestData.data(),
                                                   static_cast<uint32_t>(requestData.size() * sizeof(Vec4))) &&
                         m_resources->updateBuffer(m_shadowCasterBuffer, casterData.data(),
                                                   static_cast<uint32_t>(casterData.size() * sizeof(Vec4))) &&
                         m_resources->updateBuffer(m_shadowBatchBuffer, batchData.data(),
                                                   static_cast<uint32_t>(batchData.size() * sizeof(uint32_t)));
    if (!updated) {
        if (!m_shadowGpuWarningLogged) {
            HBG_LOGW("gpu shadow: failed to upload culling data; using CPU shadow culling");
            m_shadowGpuWarningLogged = true;
        }
        return false;
    }

    m_shadowGpuRequestCount = requestCount;
    m_shadowGpuCasterCount = casterCount;
    m_shadowGpuBatchCount = batchCount;
    m_shadowGpuCullDispatches = requestCount * batchCount;
    m_shadowGpuCullingActive = true;
    m_shadowGpuIndirectActive = true;
    return true;
}

void ForwardRenderer::addGpuShadowCullPass(RenderGraph& graph, const FramePassResources& resources) {
    if (!m_shadowGpuCullingActive) {
        return;
    }
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowCull, 0, 0});
    if (!program.valid() || !resources.shadowRequestBuffer.valid() || !resources.shadowCasterBuffer.valid() ||
        !resources.shadowBatchBuffer.valid() || !resources.shadowInstanceBuffer.valid() ||
        !resources.shadowIndirectBuffer.valid() || !resources.shadowStatsBuffer.valid()) {
        m_shadowGpuCullingActive = false;
        m_shadowGpuIndirectActive = false;
        return;
    }

    graph.addComputePass("GPU Shadow Caster Culling")
        .readBuffer(resources.shadowRequestBuffer)
        .readBuffer(resources.shadowCasterBuffer)
        .readBuffer(resources.shadowBatchBuffer)
        .writeBuffer(resources.shadowInstanceBuffer)
        .writeBuffer(resources.shadowIndirectBuffer)
        .writeBuffer(resources.shadowStatsBuffer)
        .allowCulling(false)
        .setRenderFunc([this, resources, program](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
            encoder.setViewFrameBuffer(context.viewId(), {});
            encoder.setStorageBuffer(0, context.buffer(resources.shadowRequestBuffer), bgfx::Access::Read);
            encoder.setStorageBuffer(1, context.buffer(resources.shadowCasterBuffer), bgfx::Access::Read);
            encoder.setStorageBuffer(2, context.buffer(resources.shadowInstanceBuffer), bgfx::Access::Write);
            encoder.setStorageBuffer(3, context.buffer(resources.shadowBatchBuffer), bgfx::Access::Read);
            encoder.setStorageBuffer(4, context.buffer(resources.shadowIndirectBuffer), bgfx::Access::Write);
            encoder.setStorageBuffer(5, context.buffer(resources.shadowStatsBuffer), bgfx::Access::Write);
            encoder.dispatch(context.viewId(), program, m_shadowGpuBatchCount, m_shadowGpuRequestCount, 1);
        });
}

void ForwardRenderer::addGpuSkinningPass(RenderGraph& graph) {
    if ((!m_gpuSkinningActive && !m_gpuMorphActive) || m_resources == nullptr ||
        (m_materialSystem.gpuSkinMeshes().empty() && m_materialSystem.gpuMorphMeshes().empty())) {
        return;
    }
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Skinning, 0, 0});
    if (!program.valid() || !m_skinParamsUniform.valid()) {
        if (!m_gpuSkinningWarningLogged) {
            HBG_LOGW("gpu deformation: compute program unavailable; using the CPU path");
            m_gpuSkinningWarningLogged = true;
        }
        m_gpuSkinningActive = false;
        m_gpuMorphActive = false;
        m_materialSystem.setGpuSkinningEnabled(false);
        return;
    }

    graph.addComputePass("GPU Skinning")
        .allowCulling(false)
        .setRenderFunc([this, program](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            const bgfx::ViewId view = context.viewId();
            encoder.setViewRect(view, 0, 0, 1, 1);
            encoder.setViewFrameBuffer(view, {});

            const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
            m_gpuSkinningDispatches = 0;
            m_gpuSkinningVertices = 0;
            m_gpuMorphDispatches = 0;
            m_gpuMorphVertices = 0;

            for (uint32_t meshIndex : m_materialSystem.gpuSkinMeshes()) {
                if (meshIndex >= meshes.size()) {
                    continue;
                }
                const GpuMesh& mesh = meshes[meshIndex];
                const gfx::Buffer* output = m_resources->buffer(mesh.deformOutputBuffer);
                if (output == nullptr || !output->valid() || output->count() == 0 ||
                    !mesh.deformBaseBuffer.valid() || !mesh.skinInfoBuffer.valid() ||
                    !mesh.skinInfluenceBuffer.valid() || !mesh.skinJointBuffer.valid()) {
                    continue;
                }
                const uint32_t vertexCount = output->count();
                const uint32_t jointCount = static_cast<uint32_t>(mesh.previousJointMatrices.size());
                if (jointCount == 0) {
                    continue;
                }
                const bool hasMorph = mesh.morphTargetCount > 0 && mesh.morphDeltasBuffer.valid() &&
                                      mesh.morphWeightsBuffer.valid();

                const Vec4 params(static_cast<float>(vertexCount), static_cast<float>(jointCount),
                                  hasMorph ? static_cast<float>(mesh.morphTargetCount) : 0.0f, 0.0f);
                encoder.setUniform(m_skinParamsUniform, &params.x, 1);
                encoder.setStorageBuffer(0, mesh.deformBaseBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(1, mesh.skinInfoBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(2, mesh.skinInfluenceBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(3, mesh.skinJointBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(4, mesh.deformOutputBuffer, bgfx::Access::Write);
                encoder.setStorageBuffer(5, hasMorph ? mesh.morphDeltasBuffer : mesh.deformBaseBuffer,
                                         bgfx::Access::Read);
                encoder.setStorageBuffer(6, hasMorph ? mesh.morphWeightsBuffer : mesh.deformBaseBuffer,
                                         bgfx::Access::Read);
                const uint32_t groups = (vertexCount + 63u) / 64u;
                encoder.dispatch(view, program, groups, 1, 1);
                ++m_gpuSkinningDispatches;
                m_gpuSkinningVertices += vertexCount;
                if (hasMorph) {
                    ++m_gpuMorphDispatches;
                    m_gpuMorphVertices += vertexCount;
                }
            }

            for (uint32_t meshIndex : m_materialSystem.gpuMorphMeshes()) {
                if (meshIndex >= meshes.size()) {
                    continue;
                }
                const GpuMesh& mesh = meshes[meshIndex];
                const gfx::Buffer* output = m_resources->buffer(mesh.deformOutputBuffer);
                if (output == nullptr || !output->valid() || output->count() == 0 ||
                    !mesh.deformBaseBuffer.valid() || !mesh.morphDeltasBuffer.valid() ||
                    !mesh.morphWeightsBuffer.valid() || mesh.morphTargetCount == 0) {
                    continue;
                }
                const uint32_t vertexCount = output->count();
                const Vec4 params(static_cast<float>(vertexCount), 0.0f,
                                  static_cast<float>(mesh.morphTargetCount), 0.0f);
                encoder.setUniform(m_skinParamsUniform, &params.x, 1);
                encoder.setStorageBuffer(0, mesh.deformBaseBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(1, mesh.deformBaseBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(2, mesh.deformBaseBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(3, mesh.deformBaseBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(4, mesh.deformOutputBuffer, bgfx::Access::Write);
                encoder.setStorageBuffer(5, mesh.morphDeltasBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(6, mesh.morphWeightsBuffer, bgfx::Access::Read);
                const uint32_t groups = (vertexCount + 63u) / 64u;
                encoder.dispatch(view, program, groups, 1, 1);
                ++m_gpuMorphDispatches;
                m_gpuMorphVertices += vertexCount;
            }
            encoder.touch(view);
        });
}

void ForwardRenderer::addGpuDeformBoundsPass(RenderGraph& graph) {
    if ((!m_gpuSkinningActive && !m_gpuMorphActive) || m_resources == nullptr) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DeformBounds, 0, 0});
    const gfx::BufferHandle boundsBuffer = m_materialSystem.deformBoundsBuffer();
    if (!program.valid() || !m_deformBoundsParamsUniform.valid() || !boundsBuffer.valid()) {
        if (!m_gpuSkinningWarningLogged) {
            HBG_LOGW("gpu deform bounds: compute program or buffer unavailable; using the CPU path");
            m_gpuSkinningWarningLogged = true;
        }
        m_gpuSkinningActive = false;
        m_gpuMorphActive = false;
        m_materialSystem.setGpuSkinningEnabled(false);
        return;
    }

    graph.addComputePass("GPU Deform Bounds")
        .allowCulling(false)
        .setRenderFunc([this, program, boundsBuffer](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            const bgfx::ViewId view = context.viewId();
            encoder.setViewRect(view, 0, 0, 1, 1);
            encoder.setViewFrameBuffer(view, {});

            const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
            for (uint32_t meshIndex : m_materialSystem.gpuSkinMeshes()) {
                if (meshIndex >= meshes.size()) {
                    continue;
                }
                const GpuMesh& mesh = meshes[meshIndex];
                const gfx::Buffer* output = m_resources->buffer(mesh.deformOutputBuffer);
                if (output == nullptr || !output->valid() || output->count() == 0) {
                    continue;
                }
                const Vec4 params(static_cast<float>(output->count()), static_cast<float>(meshIndex * 8u), 0.0f,
                                  0.0f);
                encoder.setUniform(m_deformBoundsParamsUniform, &params.x, 1);
                encoder.setStorageBuffer(0, mesh.deformOutputBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(1, boundsBuffer, bgfx::Access::Write);
                encoder.dispatch(view, program, 1, 1, 1);
            }
            for (uint32_t meshIndex : m_materialSystem.gpuMorphMeshes()) {
                if (meshIndex >= meshes.size()) {
                    continue;
                }
                const GpuMesh& mesh = meshes[meshIndex];
                const gfx::Buffer* output = m_resources->buffer(mesh.deformOutputBuffer);
                if (output == nullptr || !output->valid() || output->count() == 0) {
                    continue;
                }
                const Vec4 params(static_cast<float>(output->count()), static_cast<float>(meshIndex * 8u), 0.0f,
                                  0.0f);
                encoder.setUniform(m_deformBoundsParamsUniform, &params.x, 1);
                encoder.setStorageBuffer(0, mesh.deformOutputBuffer, bgfx::Access::Read);
                encoder.setStorageBuffer(1, boundsBuffer, bgfx::Access::Write);
                encoder.dispatch(view, program, 1, 1, 1);
            }
            encoder.touch(view);
        });
}

bool ForwardRenderer::gpuLightListPathAvailable() {
    if (!m_gpuLightListEnabled || m_resources == nullptr) {
        return false;
    }
    const bgfx::Caps* caps = bgfx::getCaps();
    if (caps == nullptr || (caps->supported & BGFX_CAPS_COMPUTE) == 0 || (caps->supported & BGFX_CAPS_IMAGE_RW) == 0) {
        return false;
    }
    if (!m_lightDataTexture.valid() || !m_lightScreenBoundsTexture.valid() || !m_lightListTexture.valid() ||
        !m_lightBigTileTexture.valid() || !m_lightViewRowsTexture.valid() || !m_lightDataSampler.valid() ||
        !m_lightListSampler.valid() || !m_lightScreenBoundsSampler.valid() || !m_lightBigTileSampler.valid() ||
        !m_lightViewRowsSampler.valid()) {
        return false;
    }
    const bool clusterProgramValid =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightCluster, 0, 0}).valid();
    if (m_lightClusterEnabled && (!m_clusterTexture.valid() || !clusterProgramValid)) {
        return false;
    }
    return m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightScreenAABB, 0, 0}).valid() &&
           m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightBigTile, 0, 0}).valid() &&
           m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightFptl, 0, 0}).valid() &&
           (!m_lightClusterEnabled || clusterProgramValid);
}

void ForwardRenderer::updateLightList() {
    m_lightListCpuMs = 0.0;
    m_gpuLightListActive = false;
    m_gpuLightListBufferActive = false;
    m_gpuLightListIndirectActive = false;
    if (m_pipelineSettings.supportAsyncGpuLightList && !m_asyncGpuLightListWarningLogged) {
        HBG_LOGW("gpu light list: async compute is unavailable in bgfx; keeping the light list synchronous");
        m_asyncGpuLightListWarningLogged = true;
    }
    m_activeLightListBuffer = {};

    const ViewConstants& constants = m_viewState.constants();
    if (m_resources != nullptr && m_lightViewRowsTexture.valid()) {
        const Mat4& viewProj = constants.viewProj;
        const Mat4& view = constants.view;
        const std::array<Vec4, 6> rows = {
            Vec4(viewProj[0], viewProj[4], viewProj[8], viewProj[12]),
            Vec4(viewProj[1], viewProj[5], viewProj[9], viewProj[13]),
            Vec4(viewProj[2], viewProj[6], viewProj[10], viewProj[14]),
            Vec4(viewProj[3], viewProj[7], viewProj[11], viewProj[15]),
            Vec4(view[2], view[6], view[10], view[14]),
            Vec4(0.0f, 0.0f, 0.0f, 0.0f),
        };
        m_resources->updateTexture(m_lightViewRowsTexture, rows.data(), static_cast<uint32_t>(sizeof(rows)), 6, 1,
                                   static_cast<uint16_t>(6 * sizeof(Vec4)));
    }

    const uint16_t renderWidth = m_viewState.renderWidth();
    const uint16_t renderHeight = m_viewState.renderHeight();
    const uint16_t tileCountX = LightListBuilder::tileCount(renderWidth, kLightTileSize);
    const uint16_t tileCountY = LightListBuilder::tileCount(renderHeight, kLightTileSize);
    const uint16_t clusterTileCountX = LightListBuilder::tileCount(renderWidth, kClusterTileSize);
    const uint16_t clusterTileCountY = LightListBuilder::tileCount(renderHeight, kClusterTileSize);
    const bool clusterRequested = m_lightClusterEnabled;
    const bgfx::Caps* caps = bgfx::getCaps();
    const bool computeSupported = caps != nullptr && (caps->supported & BGFX_CAPS_COMPUTE) != 0;
    const auto bufferCount = [this](gfx::BufferHandle handle) {
        const gfx::Buffer* buffer = m_resources != nullptr ? m_resources->buffer(handle) : nullptr;
        return buffer != nullptr && buffer->valid() ? buffer->count() : 0u;
    };

    const gfx::ProgramHandle aabbBufferProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightScreenAABBBuffer, 0, 0});
    const gfx::ProgramHandle bigTileBufferProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightBigTileBuffer, 0, 0});
    const gfx::ProgramHandle fptlBufferProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightFptlBuffer, 0, 0});
    const gfx::ProgramHandle clusterBufferProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightClusterBuffer, 0, 0});
    const gfx::ProgramHandle indirectArgsProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightIndirectArgs, 0, 0});
    const bool indirectRequested = m_gpuLightListBufferEnabled && m_pipelineSettings.supportGpuLightListIndirect;
    const bool indirectReady = !indirectRequested || (m_lightIndirectArgsBuffer.valid() && indirectArgsProgram.valid());
    const uint32_t listStride = lightListStrideFor(m_lightListCapacity);
    const uint32_t bufferClusterCapacity =
        LightListBuilder::clusterCapacityFor(renderWidth, renderHeight, m_lightListCapacity);
    const uint32_t bufferClusterIndexCapacity =
        LightListBuilder::clusterIndexCountFor(renderWidth, renderHeight, m_lightListCapacity);
    const uint32_t bufferClusterOffsetCount =
        static_cast<uint32_t>(clusterTileCountX) * clusterTileCountY * kClusterSliceCount * kLightCategoryCount;
    const uint32_t bufferClusterFlagCount = static_cast<uint32_t>(clusterTileCountX) * clusterTileCountY;
    const bool bufferAvailable =
        m_gpuLightListEnabled && m_gpuLightListBufferEnabled && !m_graphMaterialSystem.hasAnyMaterial() &&
        computeSupported && m_resources != nullptr && m_lightDataTexture.valid() && m_lightViewRowsTexture.valid() &&
        m_lightScreenBoundsBuffer.valid() && m_lightBigTileBuffer.valid() && m_lightFptlBuffer.valid() &&
        (bufferCount(m_lightScreenBoundsBuffer) == kMaxGpuLights * 2u) &&
        (bufferCount(m_lightBigTileBuffer) ==
         static_cast<uint32_t>(LightListBuilder::tileCount(renderWidth, kLightBigTileSize)) *
             LightListBuilder::tileCount(renderHeight, kLightBigTileSize) * listStride * kLightCategoryCount) &&
        (bufferCount(m_lightFptlBuffer) ==
         static_cast<uint32_t>(tileCountX) * tileCountY * listStride * kLightCategoryCount + m_litTileListCount) &&
        (!clusterRequested || (m_lightClusterBuffer.valid() && bufferClusterCapacity != 0 &&
                               bufferCount(m_lightClusterBuffer) ==
                                   bufferClusterOffsetCount + bufferClusterIndexCapacity + bufferClusterFlagCount)) &&
        aabbBufferProgram.valid() && bigTileBufferProgram.valid() && fptlBufferProgram.valid() &&
        (!clusterRequested || clusterBufferProgram.valid()) && indirectReady && tileCountX > 0 && tileCountY > 0 &&
        clusterTileCountX > 0 && clusterTileCountY > 0;

    const uint32_t textureCapacity = m_lightListTextureCapacity;
    const uint32_t textureClusterCapacity =
        LightListBuilder::clusterCapacityFor(renderWidth, renderHeight, textureCapacity);
    const uint32_t textureClusterIndexCapacity =
        LightListBuilder::clusterIndexCountFor(renderWidth, renderHeight, textureCapacity);
    const uint32_t textureClusterOffsetCount =
        static_cast<uint32_t>(clusterTileCountX) * clusterTileCountY * kClusterSliceCount * kLightCategoryCount;
    const uint32_t textureClusterFlagCount = static_cast<uint32_t>(clusterTileCountX) * clusterTileCountY;
    const gfx::Texture* lightListTexture = m_resources != nullptr ? m_resources->texture(m_lightListTexture) : nullptr;
    const gfx::Texture* bigTileTexture = m_resources != nullptr ? m_resources->texture(m_lightBigTileTexture) : nullptr;
    const gfx::Texture* clusterLightList = m_resources != nullptr ? m_resources->texture(m_clusterTexture) : nullptr;
    const bool textureAvailable =
        gpuLightListPathAvailable() && textureCapacity > 0 && lightListTexture != nullptr &&
        bigTileTexture != nullptr && tileCountX > 0 && tileCountY > 0 && clusterTileCountX > 0 &&
        clusterTileCountY > 0 &&
        lightListTexture->desc().width == LightListBuilder::textureWidthFor(renderWidth, textureCapacity) &&
        lightListTexture->desc().height == LightListBuilder::textureHeightFor(renderHeight) &&
        bigTileTexture->desc().width == LightListBuilder::bigTileTextureWidthFor(renderWidth, textureCapacity) &&
        bigTileTexture->desc().height == LightListBuilder::bigTileTextureHeightFor(renderHeight) &&
        (!clusterRequested ||
         (clusterLightList != nullptr && textureClusterCapacity != 0 &&
          clusterLightList->desc().width ==
              LightListBuilder::clusterIndexTextureWidthFor(textureClusterOffsetCount + textureClusterIndexCapacity +
                                                            textureClusterFlagCount) &&
          clusterLightList->desc().height ==
              LightListBuilder::clusterIndexTextureHeightFor(textureClusterOffsetCount + textureClusterIndexCapacity +
                                                             textureClusterFlagCount)));

    const bool gpuAvailable = bufferAvailable || textureAvailable;
    const uint32_t effectiveCapacity = bufferAvailable ? m_lightListCapacity : textureCapacity;
    if (!bufferAvailable) {
        if (textureCapacity == 0 && !m_lightListCapacityWarningLogged) {
            HBG_LOGW("light list: no texture tier fits {}x{} with maxTextureSize={} and uploadWidthLimit={}; "
                     "texture/CPU path unavailable",
                     renderWidth, renderHeight, backendMaxTextureSize(), kMaxTextureUploadWidth);
            m_lightListCapacityWarningLogged = true;
        } else if (textureCapacity != m_lightListCapacity && !m_lightListCapacityWarningLogged) {
            HBG_LOGW("light list: texture capacity clamped {} -> {} at {}x{} (maxTextureSize={}, "
                     "uploadWidthLimit={})",
                     m_lightListCapacity, textureCapacity, renderWidth, renderHeight, backendMaxTextureSize(),
                     kMaxTextureUploadWidth);
            m_lightListCapacityWarningLogged = true;
        } else if (textureCapacity == m_lightListCapacity) {
            m_lightListCapacityWarningLogged = false;
        }
    } else {
        m_lightListCapacityWarningLogged = false;
    }
    m_lightListEffectiveCapacity = effectiveCapacity;
    m_gpuLightListActive = gpuAvailable;
    m_gpuLightListBufferActive = bufferAvailable;
    m_gpuLightListIndirectActive = bufferAvailable && indirectRequested;

    if (gpuAvailable) {
        m_lightListBuilder.clear();
        m_passUniforms.lightListParams = Vec4(static_cast<float>(kLightTileSize), static_cast<float>(tileCountX),
                                              static_cast<float>(tileCountY), 1.0f);
        m_passUniforms.lightListParams2 = lightListCapacityParams(effectiveCapacity);
        const float width = static_cast<float>(renderWidth);
        const float height = static_cast<float>(renderHeight);
        m_passUniforms.lightScreenSize = Vec4(width, height, 1.0f / width, 1.0f / height);
        m_clusterUniforms = {};
        m_clusterUniforms.params = Vec4(static_cast<float>(kClusterTileSize), static_cast<float>(clusterTileCountX),
                                        static_cast<float>(clusterTileCountY), static_cast<float>(kClusterSliceCount));
        m_clusterUniforms.depthParams = Vec4(m_camera.nearClip, m_camera.farClip, LightListBuilder::clusterLogBase(),
                                             clusterRequested ? 1.0f : 0.0f);
        m_clusterUniforms.lightCounts = m_passUniforms.lightCounts;
        m_clusterUniforms.screenSize = m_passUniforms.lightScreenSize;
        const uint32_t effectiveClusterCapacity = bufferAvailable ? bufferClusterCapacity : textureClusterCapacity;
        const uint32_t effectiveClusterIndexCapacity =
            bufferAvailable ? bufferClusterIndexCapacity : textureClusterIndexCapacity;
        const uint32_t effectiveClusterOffsetCount =
            bufferAvailable ? bufferClusterOffsetCount : textureClusterOffsetCount;
        const uint16_t effectiveClusterWidth = LightListBuilder::clusterIndexTextureWidthFor(
            effectiveClusterOffsetCount + effectiveClusterIndexCapacity + bufferClusterFlagCount);
        m_clusterCapacity = effectiveClusterCapacity;
        m_clusterIndexCapacity = effectiveClusterIndexCapacity;
        m_clusterOffsetCount = effectiveClusterOffsetCount;
        m_clusterTextureWidth = effectiveClusterWidth;
        m_clusterUniforms.lightListParams2 = Vec4(
            static_cast<float>(lightListStrideFor(effectiveCapacity)), static_cast<float>(effectiveClusterCapacity),
            static_cast<float>(effectiveCapacity), static_cast<float>(effectiveCapacity));
        m_clusterUniforms.params2 =
            Vec4(static_cast<float>(effectiveClusterWidth), static_cast<float>(effectiveClusterOffsetCount),
                 static_cast<float>(effectiveClusterIndexCapacity), static_cast<float>(kLightCategoryCount));
        if (bufferAvailable) {
            m_activeLightListBuffer = m_lightFptlBuffer;
        }
        if (m_frameIndex == 0) {
            HBG_LOGI("light list: {}x{} tiles, {}x{} big tiles, source={}, path={}, capacity={}/{}, "
                     "cluster_capacity={}, cluster_indices={}, gpu_cluster={}",
                     tileCountX, tileCountY, LightListBuilder::tileCount(renderWidth, kLightBigTileSize),
                     LightListBuilder::tileCount(renderHeight, kLightBigTileSize), bufferAvailable ? "gpu" : "gpu",
                     bufferAvailable ? "buffer" : "texture", effectiveCapacity, m_lightListCapacity,
                     effectiveClusterCapacity, effectiveClusterIndexCapacity, clusterRequested ? "true" : "false");
        }
    } else {
        updateCpuLightList();
    }

    if (m_graphMaterialSystem.hasAnyMaterial() && textureAvailable && !m_graphLightListTextureLogged) {
        HBG_LOGI("gpu light list: graph materials use the texture path");
        m_graphLightListTextureLogged = true;
    } else if (m_gpuLightListEnabled && !bufferAvailable && m_gpuLightListBufferEnabled && textureAvailable &&
               !m_graphMaterialSystem.hasAnyMaterial() && !m_gpuLightListWarningLogged) {
        HBG_LOGW("gpu light list: buffer path unavailable; using the texture path");
        m_gpuLightListWarningLogged = true;
    }
    if (m_gpuLightListEnabled && !gpuAvailable && !m_gpuLightListWarningLogged) {
        HBG_LOGW("gpu light list: requested but compute/program/texture unavailable; using CPU fallback");
        m_gpuLightListWarningLogged = true;
    }
    updateLightListFeatureFlags();
}

void ForwardRenderer::updateLightListFeatureFlags() {
    const bool available = m_pipelineSettings.supportLightListFeatureFlags && m_passUniforms.lightListParams.w > 0.5f &&
                           (m_gpuLightListActive || m_lightListBuilder.data().enabled);
    m_passUniforms.lightListParams2.z = available ? 1.0f : 0.0f;
}

void ForwardRenderer::updateCpuLightList() {
    if (m_lightListTextureCapacity == 0) {
        m_lightListBuilder.clear();
        m_lightListEffectiveCapacity = 0;
        m_passUniforms.lightListParams = Vec4(static_cast<float>(kLightTileSize), 0.0f, 0.0f, 0.0f);
        m_passUniforms.lightListParams2 = lightListCapacityParams(0);
        updateLightListFeatureFlags();
        return;
    }
    m_lightListEffectiveCapacity = m_lightListTextureCapacity;
    const float width = static_cast<float>(m_viewState.renderWidth());
    const float height = static_cast<float>(m_viewState.renderHeight());
    m_passUniforms.lightScreenSize =
        Vec4(width, height, width > 0.0f ? 1.0f / width : 0.0f, height > 0.0f ? 1.0f / height : 0.0f);
    const ViewConstants& constants = m_viewState.constants();
    const auto buildStart = std::chrono::steady_clock::now();
    m_lightListBuilder.build(m_lightBuilder.data(), constants.viewProj, constants.view, m_camera.nearClip,
                             m_camera.farClip, m_viewState.renderWidth(), m_viewState.renderHeight(),
                             m_lightListTextureCapacity);
    const auto buildEnd = std::chrono::steady_clock::now();
    m_lightListCpuMs += std::chrono::duration<double, std::milli>(buildEnd - buildStart).count();
    uploadCpuLightList();
    uploadClusterLightList();
    updateClusterStatsFromCpu();
    updateLightListFeatureFlags();
    const GpuLightListData& list = m_lightListBuilder.data();
    if (m_frameIndex == 0 && m_passUniforms.lightListParams.w > 0.5f && list.enabled) {
        HBG_LOGI("light list: {}x{} tiles, {}x{} big tiles, max lights tile={}, big tile={}, source={}",
                 list.tileCountX, list.tileCountY, list.bigTileCountX, list.bigTileCountY, list.maxLightsPerTile,
                 list.maxLightsPerBigTile, m_gpuLightListEnabled ? "cpu_fallback" : "cpu");
    }
}

bool ForwardRenderer::uploadCpuLightList() {
    const GpuLightListData& list = m_lightListBuilder.data();
    const gfx::Texture* lightListTexture = m_resources != nullptr ? m_resources->texture(m_lightListTexture) : nullptr;
    const uint32_t capacity = list.capacity != 0 ? list.capacity : m_lightListTextureCapacity;
    m_passUniforms.lightListParams2 = lightListCapacityParams(capacity);
    if (!list.enabled || lightListTexture == nullptr || list.width != lightListTexture->desc().width ||
        list.height != lightListTexture->desc().height) {
        m_passUniforms.lightListParams = Vec4(static_cast<float>(kLightTileSize), 0.0f, 0.0f, 0.0f);
        return false;
    }

    const uint16_t pitch = static_cast<uint16_t>(list.width * sizeof(uint32_t));
    if (!m_resources->updateTexture(m_lightListTexture, list.texels.data(),
                                    static_cast<uint32_t>(list.texels.size() * sizeof(uint32_t)), list.width,
                                    list.height, pitch)) {
        m_passUniforms.lightListParams = Vec4(static_cast<float>(kLightTileSize), 0.0f, 0.0f, 0.0f);
        return false;
    }

    m_passUniforms.lightListParams = Vec4(static_cast<float>(kLightTileSize), static_cast<float>(list.tileCountX),
                                          static_cast<float>(list.tileCountY), 1.0f);
    return true;
}

void ForwardRenderer::uploadClusterLightList() {
    const GpuLightClusterData& cluster = m_lightListBuilder.clusterData();
    const gfx::Texture* clusterTexture = m_resources != nullptr ? m_resources->texture(m_clusterTexture) : nullptr;
    const uint32_t capacity =
        m_lightListTextureCapacity != 0 ? m_lightListTextureCapacity : m_lightListBuilder.data().capacity;
    const auto disableCluster = [this, capacity]() {
        m_clusterUniforms = {};
        m_clusterUniforms.params =
            Vec4(static_cast<float>(kClusterTileSize), 0.0f, 0.0f, static_cast<float>(kClusterSliceCount));
        m_clusterUniforms.depthParams =
            Vec4(m_camera.nearClip, m_camera.farClip, LightListBuilder::clusterLogBase(), 0.0f);
        m_clusterUniforms.lightListParams2 = lightListCapacityParams(capacity);
    };
    if (!cluster.enabled || clusterTexture == nullptr || cluster.offsets.empty()) {
        disableCluster();
        return;
    }

    const uint16_t width = clusterTexture->desc().width;
    const uint32_t offsetCount = static_cast<uint32_t>(cluster.offsets.size());
    const uint32_t flagCount = static_cast<uint32_t>(cluster.tileCountX) * cluster.tileCountY;
    const uint32_t combinedCount = offsetCount + cluster.indexCapacity + flagCount;
    const uint16_t height = static_cast<uint16_t>((combinedCount + width - 1u) / width);
    std::vector<uint32_t> words(static_cast<std::size_t>(width) * height, 0u);
    std::copy(cluster.offsets.begin(), cluster.offsets.end(), words.begin());
    std::copy(cluster.indices.begin(), cluster.indices.end(), words.begin() + offsetCount);
    if (cluster.tileFeatureFlags.size() == flagCount) {
        std::copy(cluster.tileFeatureFlags.begin(), cluster.tileFeatureFlags.end(),
                  words.begin() + offsetCount + cluster.indexCapacity);
    }
    if (!m_resources->updateTexture(m_clusterTexture, words.data(),
                                    static_cast<uint32_t>(words.size() * sizeof(uint32_t)), width, height,
                                    static_cast<uint16_t>(width * sizeof(uint32_t)))) {
        disableCluster();
        return;
    }

    m_clusterCapacity = cluster.capacity;
    m_clusterIndexCapacity = cluster.indexCapacity;
    m_clusterOffsetCount = offsetCount;
    m_clusterTextureWidth = width;
    m_clusterUniforms.params = Vec4(static_cast<float>(kClusterTileSize), static_cast<float>(cluster.tileCountX),
                                    static_cast<float>(cluster.tileCountY), static_cast<float>(kClusterSliceCount));
    m_clusterUniforms.depthParams = Vec4(m_camera.nearClip, m_camera.farClip, LightListBuilder::clusterLogBase(), 1.0f);
    m_clusterUniforms.lightCounts = m_passUniforms.lightCounts;
    m_clusterUniforms.screenSize = m_passUniforms.lightScreenSize;
    m_clusterUniforms.lightListParams2 =
        Vec4(static_cast<float>(lightListStrideFor(capacity)), static_cast<float>(cluster.capacity),
             static_cast<float>(capacity), static_cast<float>(capacity));
    m_clusterUniforms.params2 =
        Vec4(static_cast<float>(width), static_cast<float>(offsetCount), static_cast<float>(cluster.indexCapacity),
             static_cast<float>(kLightCategoryCount));
    if (m_frameIndex == 0) {
        HBG_LOGI("light cluster: {}x{} tiles x {} slices, texture={}x{}, used={}/{}, max lights cluster={}, "
                 "truncated clusters={}",
                 cluster.tileCountX, cluster.tileCountY, kClusterSliceCount, width, height, cluster.usedIndexCount,
                 cluster.indexCapacity, cluster.maxLightsPerCluster, cluster.truncatedClusters);
    }
}

void ForwardRenderer::requestClusterStatsReadback() {
    if (m_clusterStatsReadbackPending) {
        return;
    }
    m_clusterStatsReadbackRequested = true;
    m_clusterStatsReferenceValid = false;
}

void ForwardRenderer::updateClusterStatsFromCpu() {
    const GpuLightClusterData& cluster = m_lightListBuilder.clusterData();
    if (!cluster.enabled) {
        m_clusterStats = {};
        return;
    }
    m_clusterStats = summarizeClusterOffsets(cluster.offsets);
    m_clusterStats.gpu = false;
}

void ForwardRenderer::pollClusterStatsReadback() {
    if (!m_clusterStatsReadbackPending || m_frameIndex < m_clusterStatsReadbackFrame) {
        return;
    }
    if (m_clusterStatsReadbackData.size() > m_clusterStatsReadbackTotalCount) {
        m_clusterStatsReadbackData.resize(m_clusterStatsReadbackTotalCount);
    }
    const std::size_t offsetCount =
        std::min<std::size_t>(m_clusterStatsReadbackOffsetCount, m_clusterStatsReadbackData.size());
    const std::vector<uint32_t> offsets(m_clusterStatsReadbackData.begin(),
                                        m_clusterStatsReadbackData.begin() + offsetCount);
    m_clusterStats = summarizeClusterOffsets(offsets);
    m_clusterStats.gpu = true;
    m_clusterStatsReadbackPending = false;
    m_clusterStatsReadbackRequested = false;
    m_clusterStatsReadbackFrame = 0;
    m_clusterStatsReferenceValid = false;
    if (m_clusterStats.valid) {
        uint32_t offsetMismatch = 0;
        for (uint32_t cluster = 0; cluster < m_clusterStats.clusters; ++cluster) {
            const uint32_t packed = m_clusterStatsReadbackData[cluster];
            const uint32_t count = unpackClusterCount(packed);
            const uint32_t offset = unpackClusterOffset(packed);
            if (count > 0 && offset != cluster * m_clusterCapacity) {
                ++offsetMismatch;
            }
        }
        const GpuLightClusterData& reference = m_clusterStatsReferenceBuilder.clusterData();
        uint32_t flagMismatch = 0;
        uint32_t flagsChecked = 0;
        if (m_clusterStatsReadbackFlagCount > 0 &&
            m_clusterStatsReadbackFlagOffset + m_clusterStatsReadbackFlagCount <= m_clusterStatsReadbackData.size() &&
            reference.tileFeatureFlags.size() >= m_clusterStatsReadbackFlagCount) {
            flagsChecked = m_clusterStatsReadbackFlagCount;
            for (uint32_t index = 0; index < flagsChecked; ++index) {
                if (m_clusterStatsReadbackData[m_clusterStatsReadbackFlagOffset + index] !=
                    reference.tileFeatureFlags[index]) {
                    ++flagMismatch;
                }
            }
        }
        m_clusterStats.featureFlagsChecked = flagsChecked;
        m_clusterStats.featureFlagMismatch = flagMismatch;
        HBG_LOGI("cluster stats readback: path={} clusters={} active={} max_lights={} offset_mismatch={} "
                 "feature_flags_checked={} feature_flag_mismatch={}",
                 m_clusterStatsReadbackTexturePath ? "gpu_texture" : "gpu_buffer", m_clusterStats.clusters,
                 m_clusterStats.activeClusters, m_clusterStats.maxLights, offsetMismatch, flagsChecked, flagMismatch);
    }
}

bool ForwardRenderer::ensureClusterStatsReadbackTexture(uint16_t width, uint16_t height) {
    if (m_resources == nullptr || width == 0 || height == 0) {
        return false;
    }
    const gfx::Texture* current = m_resources->texture(m_clusterStatsReadbackTexture);
    if (current != nullptr && current->desc().width == width && current->desc().height == height) {
        return true;
    }
    releaseClusterStatsReadbackTexture();
    gfx::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = gfx::TextureFormat::R32U;
    desc.flags = BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK | BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    desc.name = "lighting.clusterStatsReadback";
    m_clusterStatsReadbackTexture = m_resources->createTexture(desc);
    if (!m_clusterStatsReadbackTexture.valid()) {
        HBG_LOGE("light list: failed to create cluster stats readback texture ({}x{})", width, height);
        return false;
    }
    return true;
}

void ForwardRenderer::releaseClusterStatsReadbackTexture() {
    if (m_resources != nullptr && m_clusterStatsReadbackTexture.valid()) {
        m_resources->destroyTexture(m_clusterStatsReadbackTexture);
    }
    m_clusterStatsReadbackTexture = {};
}

void ForwardRenderer::submitClusterStatsReadback() {
    if (!m_clusterStatsReadbackRequested || m_clusterStatsReadbackPending || !m_gpuLightListActive ||
        !m_lightClusterEnabled || m_resources == nullptr) {
        return;
    }

    if (!m_clusterStatsReferenceValid) {
        m_clusterStatsReferenceBuilder.build(
            m_lightBuilder.data(), m_viewState.constants().viewProj, m_viewState.constants().view, m_camera.nearClip,
            m_camera.farClip, m_viewState.renderWidth(), m_viewState.renderHeight(), m_lightListEffectiveCapacity);
        m_clusterStatsReferenceValid = true;
    }
    const GpuLightClusterData& reference = m_clusterStatsReferenceBuilder.clusterData();
    m_clusterStatsReadbackOffsetCount = m_clusterOffsetCount;
    m_clusterStatsReadbackFlagCount = reference.enabled ? static_cast<uint32_t>(reference.tileFeatureFlags.size()) : 0u;
    m_clusterStatsReadbackFlagOffset = m_clusterOffsetCount + m_clusterIndexCapacity;
    m_clusterStatsReadbackTotalCount = m_clusterStatsReadbackFlagOffset + m_clusterStatsReadbackFlagCount;

    if (m_gpuLightListBufferActive) {
        const gfx::Buffer* buffer = m_resources->buffer(m_lightClusterBuffer);
        if (buffer == nullptr || !buffer->valid() ||
            buffer->size() < m_clusterStatsReadbackTotalCount * sizeof(uint32_t)) {
            return;
        }
        m_clusterStatsReadbackData.resize(m_clusterStatsReadbackTotalCount);
        m_clusterStatsReadbackTexturePath = false;
        m_clusterStatsReadbackFrame = bgfx::read({.handle = m_resources->native(m_lightClusterBuffer),
                                                  .offset = 0,
                                                  .size = m_clusterStatsReadbackTotalCount * sizeof(uint32_t)},
                                                 m_clusterStatsReadbackData.data());
        m_clusterStatsReadbackPending = m_clusterStatsReadbackFrame != 0;
        return;
    }

    const gfx::Texture* clusterTexture = m_resources->texture(m_clusterTexture);
    if (clusterTexture == nullptr) {
        return;
    }
    const uint16_t width = clusterTexture->desc().width;
    const uint16_t height = clusterTexture->desc().height;
    if (!ensureClusterStatsReadbackTexture(width, height)) {
        return;
    }
    m_clusterStatsReadbackData.resize(static_cast<std::size_t>(width) * height);
    m_clusterStatsReadbackTexturePath = true;
    const bgfx::TextureHandle destination = m_resources->native(m_clusterStatsReadbackTexture);
    const bgfx::TextureHandle source = clusterTexture->native();
    bgfx::blit(kClusterStatsBlitView, {.handle = destination, .width = width, .height = height},
               {.handle = source, .width = width, .height = height});
    bgfx::touch(kClusterStatsBlitView);
    m_clusterStatsReadbackFrame =
        bgfx::read({.handle = destination, .width = width, .height = height}, m_clusterStatsReadbackData.data());
    m_clusterStatsReadbackPending = m_clusterStatsReadbackFrame != 0;
}

void ForwardRenderer::releaseLightListTexture() {
    if (m_resources != nullptr && m_lightListTexture.valid()) {
        m_resources->destroyTexture(m_lightListTexture);
    }
    m_lightListTexture = {};
}

void ForwardRenderer::releaseLightBigTileTexture() {
    if (m_resources != nullptr && m_lightBigTileTexture.valid()) {
        m_resources->destroyTexture(m_lightBigTileTexture);
    }
    m_lightBigTileTexture = {};
}

void ForwardRenderer::releaseClusterLightListTextures() {
    if (m_resources != nullptr) {
        if (m_clusterTexture.valid()) {
            m_resources->destroyTexture(m_clusterTexture);
        }
    }
    m_clusterTexture = {};
}

const DrawList& ForwardRenderer::forwardDrawList(bool transparent) const {
    return transparent ? m_transparentDrawList : m_opaqueDrawList;
}

ForwardRenderer::FrameDiagnostics ForwardRenderer::frameDiagnostics() const {
    FrameDiagnostics diagnostics;
    diagnostics.passCount = m_renderGraph.diagnostics().livePasses;
    diagnostics.gbufferTargets = m_deferredActive ? static_cast<uint32_t>(m_gbufferTextures.size()) : 0u;
    diagnostics.deferred = m_deferredActive;
    diagnostics.deferredAdvanced = m_deferredActive && m_advancedLightingActive;
    diagnostics.bakedGIActive = m_bakedGIActive;
    diagnostics.bakedGIObjects = static_cast<uint32_t>(m_bakedGIDrawList.size());
    diagnostics.litVariantsRequested = m_litVariantsEnabled;
    diagnostics.litVariantsActive = m_litVariantsActive;
    diagnostics.litVariantTilesRequested = m_litVariantTilesEnabled;
    diagnostics.litVariantTilesActive = m_litVariantTileActive;
    diagnostics.litVariantLightFlags = m_litLightFlags;
    diagnostics.stencil = m_deferredActive && selectDepthFormat() == gfx::TextureFormat::D24S8;
    diagnostics.postProcessPasses = m_postProcessChain.postProcessPassCount();
    diagnostics.postProcessActive = m_postProcessChain.effectsActive() || m_postProcessChain.exposureActive();
    diagnostics.postProcessComputeSupported = m_postProcessChain.computeSupported();
    diagnostics.postProcessHistoryValid = m_postProcessChain.historyValid() ||
                                          m_postProcessChain.exposureHistoryValid() ||
                                          m_postProcessChain.taaHistoryValid();
    diagnostics.postProcessTaaActive = m_postProcessChain.taaActive();
    diagnostics.postProcessTaaHistoryValid = m_postProcessChain.taaHistoryValid();
    diagnostics.postProcessTaaHistoryFrames = m_postProcessChain.taaHistoryFrameCount();
    diagnostics.postProcessWallMs =
        m_postProcessWallFrames > 0
            ? static_cast<float>(m_postProcessWallTotalMs / static_cast<double>(m_postProcessWallFrames))
            : 0.0f;
    diagnostics.postProcessExposureActive = m_postProcessChain.exposureActive();
    diagnostics.postProcessUberActive = m_postProcessChain.uberActive();
    diagnostics.postProcessBloomActive = m_postProcessChain.bloomActive();
    diagnostics.postProcessDofActive = m_postProcessChain.dofActive();
    diagnostics.postProcessMotionBlurActive = m_postProcessChain.motionBlurActive();
    diagnostics.postProcessFxaaActive = m_postProcessChain.fxaaActive();
    diagnostics.volumetricFogActive = m_volumetricFogActive;
    diagnostics.volumetricFogSteps = m_volumetricFogSteps;
    diagnostics.volumetricFogWidth = m_volumetricFogWidth;
    diagnostics.volumetricFogHeight = m_volumetricFogHeight;
    diagnostics.volumetricFogScale = m_volumetricFogSettings.resolutionScale;
    diagnostics.volumetricFogTemporal = m_volumetricFogTemporalActive;
    diagnostics.volumetricFogHistoryValid = m_fogHistoryValid;
    diagnostics.volumetricFogVBufferActive = m_fogVBufferActive;
    diagnostics.volumetricFogVBufferWidth = m_fogVBufferWidth;
    diagnostics.volumetricFogVBufferHeight = m_fogVBufferHeight;
    diagnostics.volumetricFogVBufferDepth = m_fogVBufferDepth;
    diagnostics.volumetricFogVBufferBytes = m_fogVBufferBytes;
    diagnostics.waterActive = m_waterActive;
    diagnostics.ssaoTemporal = m_ssaoTemporalActive;
    diagnostics.ssaoHistoryValid = m_ssaoHistoryValid;
    diagnostics.ssaoHistoryFrames = m_ssaoHistoryFrame;
    diagnostics.ssrTemporal = m_ssrTemporalActive;
    diagnostics.ssrHistoryValid = m_ssrHistoryValid;
    diagnostics.ssrHistoryFrames = m_ssrHistoryFrame;
    diagnostics.ssgiTemporal = m_ssgiTemporalActive;
    diagnostics.ssgiHistoryValid = m_ssgiHistoryValid;
    diagnostics.ssgiHistoryFrames = m_ssgiHistoryFrame;
    diagnostics.volumetricFogPunctualLights = m_volumetricFogPunctualLights;
    diagnostics.volumetricFogLocalVolumes = m_volumetricFogLocalVolumes;
    diagnostics.volumetricFogLocalMasks = m_volumetricFogLocalMasks;
    diagnostics.shadowDrawnItems = m_shadowDrawnItems;
    diagnostics.shadowCulledItems = m_shadowCulledItems;
    diagnostics.shadowDirectionalCacheActive = m_shadowManager.directionalCacheActive();
    diagnostics.shadowDirectionalMixedCached = m_shadowManager.directionalMixedCached();
    diagnostics.shadowCachedDirectionalRequests = m_shadowManager.cachedDirectionalRequestCount();
    diagnostics.shadowCacheActive = m_shadowManager.cacheActive();
    diagnostics.shadowCachedRequests = m_shadowManager.cachedRequestCount();
    diagnostics.shadowAreaCacheActive = m_shadowManager.areaCacheActive();
    diagnostics.shadowCachedAreaRequests = m_shadowManager.cachedAreaRequestCount();
    diagnostics.gpuShadowCulling = m_shadowGpuCullingActive;
    diagnostics.gpuShadowIndirect = m_shadowGpuIndirectActive;
    diagnostics.gpuSkinningRequested = m_gpuSkinningEnabled;
    diagnostics.gpuSkinningActive = m_gpuSkinningActive;
    diagnostics.gpuSkinningMeshes = m_gpuSkinningMeshes;
    diagnostics.gpuSkinningVertices = m_gpuSkinningVertices;
    diagnostics.gpuSkinningDispatches = m_gpuSkinningDispatches;
    diagnostics.gpuMorphRequested = m_gpuSkinningEnabled;
    diagnostics.gpuMorphActive = m_gpuMorphActive;
    diagnostics.gpuMorphMeshes = m_gpuMorphMeshes;
    diagnostics.gpuMorphVertices = m_gpuMorphVertices;
    diagnostics.gpuMorphDispatches = m_gpuMorphDispatches;
    diagnostics.gpuDeformBoundsPending = m_materialSystem.gpuDeformBoundsPending();
    diagnostics.gpuDeformBoundsValidMeshes = m_materialSystem.gpuDeformBoundsValidMeshes();
    diagnostics.gpuDeformBoundsHistoryUses = m_materialSystem.gpuDeformBoundsHistoryUses();
    diagnostics.depthPyramidComputeRequested = m_pipelineSettings.supportDepthPyramidCompute;
    diagnostics.depthPyramidComputeActive = m_depthPyramidComputeActive;
    diagnostics.depthPyramidMips = m_depthPyramidMipCount;
    diagnostics.gpuShadowCullDispatches = m_shadowGpuCullDispatches;
    diagnostics.gpuShadowIndirectDraws = m_shadowIndirectDraws;
    diagnostics.gpuDrivenRequested = m_gpuDrivenRequested;
    diagnostics.gpuDrivenActive = m_gpuDrivenForward.active || m_gpuDrivenGbuffer.active ||
                                  m_gpuDrivenTransparent.active || m_gpuDrivenPrepass.active;
    diagnostics.gpuDrivenHiZActive = m_depthPyramidMaxComputeActive;
    diagnostics.gpuDrivenForwardActive = m_gpuDrivenForward.active;
    diagnostics.gpuDrivenGbufferActive = m_gpuDrivenGbuffer.active;
    diagnostics.gpuDrivenTransparentActive = m_gpuDrivenTransparent.active;
    diagnostics.gpuDrivenTransparentSorted =
        m_gpuDrivenTransparent.active && m_gpuDrivenTransparent.sorted && m_gpuDrivenTransparentSortActive;
    diagnostics.gpuDrivenPrepassActive = m_gpuDrivenPrepassActive;
    diagnostics.gpuDrivenBindlessActive = m_gpuDrivenForward.active && m_gpuDrivenForward.bindless;
    diagnostics.gpuDrivenIndirectCountSupported = m_gpuDrivenIndirectCountSupported;
    diagnostics.gpuDrivenItems = (m_gpuDrivenForward.active ? m_gpuDrivenForward.itemCount : 0u) +
                                 (m_gpuDrivenGbuffer.active ? m_gpuDrivenGbuffer.itemCount : 0u) +
                                 (m_gpuDrivenTransparent.active ? m_gpuDrivenTransparent.itemCount : 0u);
    diagnostics.gpuDrivenPrepassItems = m_gpuDrivenPrepass.active ? m_gpuDrivenPrepass.itemCount : 0u;
    diagnostics.gpuDrivenBatches = (m_gpuDrivenForward.active ? m_gpuDrivenForward.batchCount : 0u) +
                                   (m_gpuDrivenGbuffer.active ? m_gpuDrivenGbuffer.batchCount : 0u) +
                                   (m_gpuDrivenTransparent.active ? m_gpuDrivenTransparent.batchCount : 0u);
    diagnostics.gpuDrivenCullingPasses = m_gpuDrivenCullingPasses;
    diagnostics.contactShadowsActive = contactShadowsActive();
    diagnostics.contactShadowWidth = m_contactShadowWidth;
    diagnostics.contactShadowHeight = m_contactShadowHeight;
    diagnostics.gpuLightListRequested = m_gpuLightListEnabled;
    diagnostics.gpuLightListActive = m_gpuLightListActive;
    diagnostics.gpuLightListFallback = m_gpuLightListEnabled && !m_gpuLightListActive;
    diagnostics.gpuLightListBufferPath = m_gpuLightListBufferActive;
    diagnostics.gpuLightListIndirect = m_gpuLightListIndirectActive;
    diagnostics.gpuLightListPasses = m_gpuLightListPasses;
    diagnostics.lightListCpuMs = static_cast<float>(m_lightListCpuMs);
    diagnostics.lightListCapacityRequested = m_pipelineSettings.lightListCapacity;
    diagnostics.lightListCapacityEffective = m_lightListEffectiveCapacity;
    diagnostics.lightListStride =
        m_lightListEffectiveCapacity != 0 ? lightListStrideFor(m_lightListEffectiveCapacity) : 0;
    diagnostics.lightListTruncated = m_lightBuilder.data().truncatedLightCount;
    diagnostics.lightListCapacityClamped =
        m_lightListEffectiveCapacity != 0 && m_lightListEffectiveCapacity < m_pipelineSettings.lightListCapacity;
    diagnostics.lightListFeatureFlagsActive = m_passUniforms.lightListParams2.z > 0.5f;
    diagnostics.asyncGpuLightListRequested = m_pipelineSettings.supportAsyncGpuLightList;
    diagnostics.asyncGpuLightListActive = false;
    diagnostics.clusterStatsValid = m_clusterStats.valid;
    diagnostics.clusterStatsGpu = m_clusterStats.gpu;
    diagnostics.clusterStatsReadbackPending = m_clusterStatsReadbackPending;
    diagnostics.clusterStatsClusters = m_clusterStats.clusters;
    diagnostics.clusterStatsActiveClusters = m_clusterStats.activeClusters;
    diagnostics.clusterStatsOverflowClusters = m_clusterStats.overflowClusters;
    diagnostics.clusterStatsOverflowLights = m_clusterStats.overflowLights;
    diagnostics.clusterStatsMaxOverflow = m_clusterStats.maxOverflow;
    diagnostics.clusterStatsMaxLights = m_clusterStats.maxLights;
    diagnostics.clusterStatsFeatureFlagsChecked = m_clusterStats.featureFlagsChecked;
    diagnostics.clusterStatsFeatureFlagMismatch = m_clusterStats.featureFlagMismatch;
    diagnostics.vfxActive = m_vfxActive;
    if (m_vfxRuntime != nullptr) {
        const ::vfx::Diagnostics vfxDiagnostics = m_vfxRuntime->diagnostics();
        diagnostics.vfxEffects = vfxDiagnostics.effects;
        diagnostics.vfxSystems = vfxDiagnostics.systems;
        diagnostics.vfxParticles = vfxDiagnostics.particles;
        diagnostics.vfxDraws = vfxDiagnostics.draws;
        diagnostics.vfxShadowDraws = vfxDiagnostics.shadowDraws;
        diagnostics.vfxDispatches = vfxDiagnostics.dispatches;
        diagnostics.vfxSortPasses = vfxDiagnostics.sortPasses;
        diagnostics.vfxEvents = vfxDiagnostics.eventCount;
        diagnostics.vfxUpdateMs = vfxDiagnostics.updateMs;
        diagnostics.vfxSimulationMs = vfxDiagnostics.simulationMs;
        diagnostics.vfxOutputMs = vfxDiagnostics.outputMs;
        diagnostics.vfxMs = vfxDiagnostics.totalMs;
    }
    return diagnostics;
}

void ForwardRenderer::buildDrawLists(const RenderScene& scene) {
    DrawListDesc desc;
    desc.cullingMask = m_camera.cullingMask;
    desc.passTags = kForwardPassMask;

    if (m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects)) {
        desc.queueRange = kRenderQueueRangeAllOpaque;
        desc.sortingCriteria = kOpaqueSortingCriteria;
        desc.frustumCull = true;
        m_opaqueDrawList.build(scene, m_viewState, desc);

        desc.passTags = kForwardOnlyOpaquePassMask;
        m_forwardOpaqueDrawList.build(scene, m_viewState, desc);

        desc.passTags = kForwardPassMask;
        desc.requireLightmap = true;
        m_bakedGIDrawList.build(scene, m_viewState, desc);
        desc.requireLightmap = false;
    } else {
        m_opaqueDrawList.clear();
        m_forwardOpaqueDrawList.clear();
        m_bakedGIDrawList.clear();
    }

    if (m_frameSettings.isEnabled(FrameSettingsField::TransparentObjects)) {
        desc.passTags = kForwardPassMask;
        desc.queueRange = kRenderQueueRangeAllTransparentWithLowRes;
        desc.sortingCriteria = kTransparentSortingCriteria;
        desc.frustumCull = true;
        m_transparentDrawList.build(scene, m_viewState, desc);

        if (m_pipelineSettings.supportDistortion && m_frameSettings.isEnabled(FrameSettingsField::Distortion)) {
            desc.passTags = shaderPassMask(ShaderPass::DistortionVectors);
            desc.queueRange = kRenderQueueRangeAllTransparentWithLowRes;
            desc.sortingCriteria = kTransparentSortingCriteria;
            desc.frustumCull = true;
            m_distortionDrawList.build(scene, m_viewState, desc);
        } else {
            m_distortionDrawList.clear();
        }

        if (m_pipelineSettings.supportTransparentBackface) {
            desc.passTags = shaderPassMask(ShaderPass::TransparentBackface);
            m_transparentBackfaceDrawList.build(scene, m_viewState, desc);
        } else {
            m_transparentBackfaceDrawList.clear();
        }

        if (motionVectorsActive()) {
            desc.passTags = kMotionVectorsPassMask;
            m_transparentMotionVectorDrawList.build(scene, m_viewState, desc);
        } else {
            m_transparentMotionVectorDrawList.clear();
        }

        if (m_pipelineSettings.supportTransparentDepthPrepass &&
            m_frameSettings.isEnabled(FrameSettingsField::TransparentPrepass)) {
            desc.passTags = shaderPassMask(ShaderPass::TransparentDepthPrepass);
            m_transparentDepthPrepassDrawList.build(scene, m_viewState, desc);
        } else {
            m_transparentDepthPrepassDrawList.clear();
        }

        if (m_pipelineSettings.supportTransparentRefraction &&
            m_frameSettings.isEnabled(FrameSettingsField::Refraction)) {
            desc.passTags = kForwardPassMask;
            desc.queueRange = kRenderQueueRangePreRefraction;
            m_transparentPreRefractionDrawList.build(scene, m_viewState, desc);
            desc.queueRange = kRenderQueueRangeTransparentWithLowRes;
            m_transparentRefractionDrawList.build(scene, m_viewState, desc);
            m_transparentRefractionHasRefractive =
                std::any_of(m_transparentRefractionDrawList.items().begin(),
                            m_transparentRefractionDrawList.items().end(), [&scene](const DrawItem& item) {
                                return item.materialIndex < scene.materials.size() &&
                                       isRefractiveMaterial(scene.materials[item.materialIndex]);
                            });
            if (m_pipelineSettings.supportTransparentDepthPrepass &&
                m_frameSettings.isEnabled(FrameSettingsField::TransparentPrepass)) {
                desc.passTags = shaderPassMask(ShaderPass::TransparentDepthPrepass);
                desc.queueRange = kRenderQueueRangePreRefraction;
                m_transparentPreRefractionDepthPrepassDrawList.build(scene, m_viewState, desc);
                desc.queueRange = kRenderQueueRangeTransparentWithLowRes;
                m_transparentRefractionDepthPrepassDrawList.build(scene, m_viewState, desc);
            } else {
                m_transparentPreRefractionDepthPrepassDrawList.clear();
                m_transparentRefractionDepthPrepassDrawList.clear();
            }
        } else {
            m_transparentPreRefractionDrawList.clear();
            m_transparentRefractionDrawList.clear();
            m_transparentPreRefractionDepthPrepassDrawList.clear();
            m_transparentRefractionDepthPrepassDrawList.clear();
            m_transparentRefractionHasRefractive = false;
        }
    } else {
        m_transparentDrawList.clear();
        m_transparentPreRefractionDrawList.clear();
        m_transparentRefractionDrawList.clear();
        m_distortionDrawList.clear();
        m_transparentRefractionHasRefractive = false;
        m_transparentBackfaceDrawList.clear();
        m_transparentDepthPrepassDrawList.clear();
        m_transparentPreRefractionDepthPrepassDrawList.clear();
        m_transparentRefractionDepthPrepassDrawList.clear();
        m_transparentMotionVectorDrawList.clear();
    }

    if (m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects)) {
        desc.passTags = kDepthPrepassPassMask;
        desc.queueRange = kRenderQueueRangeAllOpaque;
        desc.sortingCriteria = kOpaqueSortingCriteria;
        desc.frustumCull = true;
        m_prepassDrawList.build(scene, m_viewState, desc);

        desc.passTags = shaderPassMask(ShaderPass::GBuffer);
        m_gbufferDrawList.build(scene, m_viewState, desc);
    } else {
        m_prepassDrawList.clear();
        m_gbufferDrawList.clear();
    }
    m_depthPrepassActive = !m_prepassDrawList.empty();

    if (objectMotionVectorsActive()) {
        desc.passTags = kMotionVectorsPassMask;
        desc.queueRange = kRenderQueueRangeAllOpaque;
        desc.sortingCriteria = kOpaqueSortingCriteria;
        desc.frustumCull = true;
        m_motionVectorDrawList.build(scene, m_viewState, desc);
    } else {
        m_motionVectorDrawList.clear();
    }

    if (shadowsActive() && m_shadowManager.valid()) {
        desc.passTags = shaderPassMask(ShaderPass::ShadowCaster);
        desc.queueRange = kRenderQueueRangeAllOpaque;
        desc.sortingCriteria = kOpaqueSortingCriteria;
        desc.frustumCull = false;
        desc.shadowCasterFilter = ShadowCasterFilter::All;
        m_shadowDrawList.build(scene, m_viewState, desc);
        if (m_shadowManager.directionalMixedCached()) {
            desc.shadowCasterFilter = ShadowCasterFilter::StaticOnly;
            m_shadowStaticDrawList.build(scene, m_viewState, desc);
            desc.shadowCasterFilter = ShadowCasterFilter::DynamicOnly;
            m_shadowDynamicDrawList.build(scene, m_viewState, desc);
        } else {
            m_shadowStaticDrawList.clear();
            m_shadowDynamicDrawList.clear();
        }
    } else {
        m_shadowDrawList.clear();
        m_shadowStaticDrawList.clear();
        m_shadowDynamicDrawList.clear();
    }

    if (m_wireframe && (m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects) ||
                        m_frameSettings.isEnabled(FrameSettingsField::TransparentObjects))) {
        desc.passTags = kForwardPassMask;
        desc.queueRange = kRenderQueueRangeAll;
        desc.sortingCriteria = kOpaqueSortingCriteria;
        desc.frustumCull = true;
        m_wireframeDrawList.build(scene, m_viewState, desc);
    } else {
        m_wireframeDrawList.clear();
    }

    m_advancedMaterialActive = false;
    const uint32_t advancedMask = asset::MaterialFeatureClearCoat | asset::MaterialFeatureTransmission |
                                  asset::MaterialFeatureIridescence | asset::MaterialFeatureAnisotropy |
                                  asset::MaterialFeatureSubsurface;
    const std::vector<GpuMaterial>& materials = m_materialSystem.materials();
    for (const DrawItem& item : m_opaqueDrawList.items()) {
        if (item.materialIndex < materials.size() && (materials[item.materialIndex].features & advancedMask) != 0) {
            m_advancedMaterialActive = true;
            break;
        }
    }
}

void ForwardRenderer::addShadowPass(RenderGraph& graph, RenderGraphTextureHandle directionalShadow,
                                    RenderGraphTextureHandle cachedDirectionalShadow,
                                    RenderGraphTextureHandle punctualShadow, RenderGraphTextureHandle areaShadow,
                                    const RenderScene& scene) {
    if (!shadowsActive() || !m_shadowManager.valid()) {
        return;
    }
    const std::vector<ShadowRequest>& requests = m_shadowManager.requests();
    const bool mixedDirectional = m_shadowManager.directionalMixedCached();

    if (mixedDirectional) {
        for (uint32_t index = 0; index < requests.size(); ++index) {
            const ShadowRequest& request = requests[index];
            if (request.atlas != ShadowAtlasType::Directional || !cachedDirectionalShadow.valid()) {
                continue;
            }
            if (request.isCached) {
                RenderGraphBuilder pass = graph.addRasterPass("Shadow Cached " + std::to_string(index));
                pass.setDepthAttachment(cachedDirectionalShadow);
                pass.setRenderFunc([this, request](RenderGraphContext& context) {
                    m_shadowManager.beginCachedPass(context.encoder(), context.viewId(), context.frameBuffer(),
                                                    request.atlasSize);
                });
                continue;
            }
            RenderGraphBuilder pass = graph.addRasterPass("Shadow Static " + std::to_string(index));
            pass.setDepthAttachment(cachedDirectionalShadow);
            pass.setRenderFunc([this, &scene, index](RenderGraphContext& context) {
                renderShadowPass(context.encoder(), context.viewId(), context.frameBuffer(), scene, index,
                                 m_shadowStaticDrawList, true);
            });
        }
        addShadowCopyPass(graph, directionalShadow, cachedDirectionalShadow, m_shadowManager.directionalAtlasSize());
        for (uint32_t index = 0; index < requests.size(); ++index) {
            const ShadowRequest& request = requests[index];
            if (request.atlas != ShadowAtlasType::Directional || !request.enabled) {
                continue;
            }
            RenderGraphBuilder pass = graph.addRasterPass("Shadow Dynamic " + std::to_string(index));
            pass.setDepthAttachment(directionalShadow);
            pass.setRenderFunc([this, &scene, index](RenderGraphContext& context) {
                renderShadowPass(context.encoder(), context.viewId(), context.frameBuffer(), scene, index,
                                 m_shadowDynamicDrawList, false);
            });
        }
    }

    for (uint32_t index = 0; index < requests.size(); ++index) {
        const ShadowRequest& request = requests[index];
        if (request.atlas == ShadowAtlasType::Directional) {
            if (mixedDirectional || !directionalShadow.valid()) {
                continue;
            }
            if (request.isCached) {
                RenderGraphBuilder pass = graph.addRasterPass("Shadow Cached " + std::to_string(index));
                pass.setDepthAttachment(directionalShadow);
                pass.setRenderFunc([this, request](RenderGraphContext& context) {
                    m_shadowManager.beginCachedPass(context.encoder(), context.viewId(), context.frameBuffer(),
                                                    request.atlasSize);
                });
                continue;
            }
            RenderGraphBuilder pass = graph.addRasterPass("Shadow " + std::to_string(index));
            pass.setDepthAttachment(directionalShadow);
            pass.setRenderFunc([this, &scene, index](RenderGraphContext& context) {
                renderShadowPass(context.encoder(), context.viewId(), context.frameBuffer(), scene, index,
                                 m_shadowDrawList, true);
            });
            continue;
        }
        const RenderGraphTextureHandle atlas = request.atlas == ShadowAtlasType::Punctual ? punctualShadow : areaShadow;
        if (!atlas.valid()) {
            continue;
        }
        if (request.isCached) {
            RenderGraphBuilder pass = graph.addRasterPass("Shadow Cached " + std::to_string(index));
            pass.setDepthAttachment(atlas);
            pass.setRenderFunc([this, request](RenderGraphContext& context) {
                m_shadowManager.beginCachedPass(context.encoder(), context.viewId(), context.frameBuffer(),
                                                request.atlasSize);
            });
            continue;
        }
        RenderGraphBuilder pass = graph.addRasterPass("Shadow " + std::to_string(index));
        pass.setDepthAttachment(atlas);
        pass.setRenderFunc([this, &scene, index](RenderGraphContext& context) {
            renderShadowPass(context.encoder(), context.viewId(), context.frameBuffer(), scene, index, m_shadowDrawList,
                             true);
        });
    }
}

void ForwardRenderer::addShadowCopyPass(RenderGraph& graph, RenderGraphTextureHandle directionalShadow,
                                        RenderGraphTextureHandle cachedDirectionalShadow, uint16_t atlasSize) {
    if (!directionalShadow.valid() || !cachedDirectionalShadow.valid() || !m_fullscreenVertexBuffer.valid()) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowCopyDepth, 0, 0});
    if (!program.valid() || !m_shadowCopySampler.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Shadow Cached Copy");
    pass.readTexture(cachedDirectionalShadow);
    pass.setDepthAttachment(directionalShadow);
    const Vec4 copyParams(static_cast<float>(atlasSize), static_cast<float>(atlasSize),
                          1.0f / static_cast<float>(atlasSize), 1.0f / static_cast<float>(atlasSize));
    pass.setRenderFunc([this, atlasSize, copyParams, program, cachedDirectionalShadow](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, atlasSize, atlasSize);
        encoder.setViewFrameBuffer(view, context.frameBuffer());
        encoder.setViewClear(view, BGFX_CLEAR_NONE, 0x000000ff, 1.0f, 0);
        encoder.touch(view);
        encoder.setState(BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_ALWAYS);
        encoder.setUniform(m_shadowCopyParamsUniform, &copyParams.x);
        encoder.setTexture(0, m_shadowCopySampler, context.texture(cachedDirectionalShadow),
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
        encoder.submit(view, program);
    });
}

void ForwardRenderer::addShadowMomentPasses(RenderGraph& graph, RenderGraphTextureHandle directionalShadow) {
    if (!directionalShadow.valid()) {
        return;
    }
    const bool vsmActive = m_shadowManager.directionalMomentBlurActive();
    const bool msmActive = m_shadowManager.directionalMsmBlurActive();
    if (vsmActive || msmActive) {
        const gfx::ProgramHandle blurProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowEvsmBlur, 0, 0});
        const gfx::TextureHandle momentTexture =
            vsmActive ? m_shadowManager.directionalMomentBlurTexture() : m_shadowManager.directionalMsmMomentTexture();
        if (!blurProgram.valid() || !momentTexture.valid()) {
            return;
        }
        const ShadowFilter momentFilter = vsmActive ? ShadowFilter::Vsm : ShadowFilter::Msm;
        const std::string momentLabel = vsmActive ? "VSM" : "MSM";
        const Vec4 params(0.0f, 0.0f, 0.0f, vsmActive ? 1.0f : 2.0f);
        const RenderGraphTextureHandle moment = graph.importTexture(
            momentTexture, vsmActive ? "shadow.directionalVsmMoments" : "shadow.directionalMsmMoments");
        for (const ShadowRequest& request : m_shadowManager.requests()) {
            if (!request.enabled || request.atlas != ShadowAtlasType::Directional || request.filter != momentFilter) {
                continue;
            }
            const Vec4 slot(static_cast<float>(request.viewportWidth), static_cast<float>(request.viewportHeight),
                            static_cast<float>(request.viewportX), static_cast<float>(request.viewportY));
            const uint16_t atlasSize = request.atlasSize;
            const uint32_t halfWidth = (request.viewportWidth + 1u) / 2u;
            const uint32_t halfHeight = (request.viewportHeight + 1u) / 2u;
            const uint32_t groupsX = std::max<uint32_t>((halfWidth + 7u) / 8u, 1u);
            const uint32_t groupsY = std::max<uint32_t>((halfHeight + 7u) / 8u, 1u);
            const std::string suffix = std::to_string(request.requestIndex);

            graph.addComputePass("Shadow Directional " + momentLabel + " Moments " + suffix)
                .readTexture(directionalShadow)
                .writeTexture(moment)
                .allowCulling(false)
                .setRenderFunc([this, blurProgram, moment, directionalShadow, slot, params, atlasSize, groupsX,
                                groupsY](RenderGraphContext& context) {
                    gfx::Encoder& encoder = context.encoder();
                    const bgfx::ViewId view = context.viewId();
                    encoder.setViewRect(view, 0, 0, atlasSize, atlasSize);
                    encoder.setViewFrameBuffer(view, {});
                    encoder.setUniform(m_shadowMomentSlotUniform, &slot.x);
                    encoder.setUniform(m_shadowMomentParamsUniform, &params.x);
                    encoder.setTexture(0, m_shadowMomentDepthSampler, context.texture(directionalShadow),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                    encoder.setImage(1, context.texture(moment), 0, bgfx::Access::Write, gfx::TextureFormat::RGBA32F);
                    encoder.dispatch(view, blurProgram, groupsX, groupsY, 1);
                });
        }
        return;
    }
    if (!m_shadowManager.imsActive()) {
        return;
    }
    const gfx::ProgramHandle momentsProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowMoments, 0, 0});
    const gfx::ProgramHandle satHorizontalProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowSatHorizontal, 0, 0});
    const gfx::ProgramHandle satVerticalProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowSatVertical, 0, 0});
    const gfx::TextureHandle momentTexture = m_shadowManager.directionalMomentTexture();
    const gfx::TextureHandle satTexture = m_shadowManager.directionalMomentSatTexture();
    if (!momentsProgram.valid() || !satHorizontalProgram.valid() || !satVerticalProgram.valid() ||
        !momentTexture.valid() || !satTexture.valid()) {
        return;
    }

    const std::vector<ShadowRequest>& requests = m_shadowManager.requests();
    for (const ShadowRequest& request : requests) {
        if (!request.enabled || request.atlas != ShadowAtlasType::Directional || request.filter != ShadowFilter::Ims) {
            continue;
        }
        const Vec4 slot(static_cast<float>(request.viewportWidth), static_cast<float>(request.viewportHeight),
                        static_cast<float>(request.viewportX), static_cast<float>(request.viewportY));
        const uint16_t atlasSize = request.atlasSize;
        const Vec4 momentParams(request.imsKernelSize, 0.0f, 0.0f, 0.0f);
        const uint32_t momentGroupsX = (request.viewportWidth + 7u) / 8u;
        const uint32_t momentGroupsY = (request.viewportHeight + 7u) / 8u;
        const uint32_t horizontalGroups = (request.viewportHeight + 63u) / 64u;
        const uint32_t verticalGroups = (request.viewportWidth + 63u) / 64u;
        const std::string suffix = std::to_string(request.requestIndex);

        graph.addComputePass("Shadow IMS Moments " + suffix)
            .readTexture(directionalShadow)
            .allowCulling(false)
            .setRenderFunc([this, momentsProgram, momentTexture, directionalShadow, slot, atlasSize, momentGroupsX,
                            momentGroupsY](RenderGraphContext& context) {
                gfx::Encoder& encoder = context.encoder();
                const bgfx::ViewId view = context.viewId();
                encoder.setViewRect(view, 0, 0, atlasSize, atlasSize);
                encoder.setViewFrameBuffer(view, {});
                encoder.setUniform(m_shadowMomentSlotUniform, &slot.x);
                encoder.setTexture(0, m_shadowMomentDepthSampler, context.texture(directionalShadow),
                                   BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                encoder.setImage(1, momentTexture, 0, bgfx::Access::Write, gfx::TextureFormat::RGBA32F);
                encoder.dispatch(view, momentsProgram, momentGroupsX, momentGroupsY, 1);
            });

        graph.addComputePass("Shadow IMS SAT Horizontal " + suffix)
            .allowCulling(false)
            .setRenderFunc([this, satHorizontalProgram, momentTexture, satTexture, slot, momentParams, atlasSize,
                            horizontalGroups](RenderGraphContext& context) {
                gfx::Encoder& encoder = context.encoder();
                const bgfx::ViewId view = context.viewId();
                encoder.setViewRect(view, 0, 0, atlasSize, atlasSize);
                encoder.setViewFrameBuffer(view, {});
                encoder.setUniform(m_shadowMomentSlotUniform, &slot.x);
                encoder.setUniform(m_shadowMomentParamsUniform, &momentParams.x);
                encoder.setTexture(0, m_shadowMomentSampler, momentTexture,
                                   BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                encoder.setImage(1, satTexture, 0, bgfx::Access::Write, gfx::TextureFormat::RGBA32U);
                encoder.dispatch(view, satHorizontalProgram, horizontalGroups, 1, 1);
            });

        graph.addComputePass("Shadow IMS SAT Vertical " + suffix)
            .allowCulling(false)
            .setRenderFunc(
                [this, satVerticalProgram, satTexture, slot, atlasSize, verticalGroups](RenderGraphContext& context) {
                    gfx::Encoder& encoder = context.encoder();
                    const bgfx::ViewId view = context.viewId();
                    encoder.setViewRect(view, 0, 0, atlasSize, atlasSize);
                    encoder.setViewFrameBuffer(view, {});
                    encoder.setUniform(m_shadowMomentSlotUniform, &slot.x);
                    encoder.setImage(0, satTexture, 0, bgfx::Access::ReadWrite, gfx::TextureFormat::RGBA32U);
                    encoder.dispatch(view, satVerticalProgram, verticalGroups, 1, 1);
                });
    }
}

void ForwardRenderer::addAreaEvsmMomentPasses(RenderGraph& graph, RenderGraphTextureHandle areaShadow) {
    if (!m_shadowManager.areaEvsmBlurActive() || !areaShadow.valid()) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowEvsmBlur, 0, 0});
    const gfx::ProgramHandle momentBlurProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowEvsmBlurMoments, 0, 0});
    const gfx::TextureHandle momentTexture = m_shadowManager.areaEvsmMomentTexture();
    const gfx::TextureHandle momentCopyTexture = m_shadowManager.areaEvsmMomentCopyTexture();
    if (!program.valid() || !momentTexture.valid() || !momentCopyTexture.valid()) {
        return;
    }

    const RenderGraphTextureHandle moment0 = graph.importTexture(momentTexture, "shadow.areaEvsmMoments");
    const RenderGraphTextureHandle moment1 = graph.importTexture(momentCopyTexture, "shadow.areaEvsmMomentsCopy");
    bool warnedMissingBlur = false;

    for (const ShadowRequest& request : m_shadowManager.requests()) {
        if (!request.enabled || request.atlas != ShadowAtlasType::Area || request.filter != ShadowFilter::Evsm) {
            continue;
        }
        const Vec4 slot(static_cast<float>(request.viewportWidth), static_cast<float>(request.viewportHeight),
                        static_cast<float>(request.viewportX), static_cast<float>(request.viewportY));
        const Vec4 params(request.evsmExponent, request.evsmLightLeakBias, request.evsmVarianceBias, 0.0f);
        const uint16_t atlasSize = request.atlasSize;
        const uint32_t halfWidth = (request.viewportWidth + 1u) / 2u;
        const uint32_t halfHeight = (request.viewportHeight + 1u) / 2u;
        const uint32_t groupsX = std::max<uint32_t>((halfWidth + 7u) / 8u, 1u);
        const uint32_t groupsY = std::max<uint32_t>((halfHeight + 7u) / 8u, 1u);
        const std::string suffix = std::to_string(request.requestIndex);

        graph.addComputePass("Shadow Area EVSM " + suffix)
            .readTexture(areaShadow)
            .writeTexture(moment0)
            .allowCulling(false)
            .setRenderFunc([this, program, moment0, areaShadow, slot, params, atlasSize, groupsX,
                            groupsY](RenderGraphContext& context) {
                gfx::Encoder& encoder = context.encoder();
                const bgfx::ViewId view = context.viewId();
                encoder.setViewRect(view, 0, 0, atlasSize, atlasSize);
                encoder.setViewFrameBuffer(view, {});
                encoder.setUniform(m_shadowMomentSlotUniform, &slot.x);
                encoder.setUniform(m_shadowMomentParamsUniform, &params.x);
                encoder.setTexture(0, m_shadowMomentDepthSampler, context.texture(areaShadow),
                                   BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                encoder.setImage(1, context.texture(moment0), 0, bgfx::Access::Write, gfx::TextureFormat::RGBA32F);
                encoder.dispatch(view, program, groupsX, groupsY, 1);
            });

        const uint32_t blurPasses = std::min<uint32_t>(request.evsmBlurPasses, kEvsmMaxBlurPasses);
        if (blurPasses == 0) {
            continue;
        }
        if (!momentBlurProgram.valid()) {
            if (!warnedMissingBlur && !m_areaEvsmBlurWarningLogged) {
                HBG_LOGW("shadow area EVSM: blur-pass shader unavailable; ignoring evsmBlurPasses");
                m_areaEvsmBlurWarningLogged = true;
            }
            warnedMissingBlur = true;
            continue;
        }

        const Vec4 halfSlot(static_cast<float>(halfWidth), static_cast<float>(halfHeight),
                            static_cast<float>(request.viewportX / 2u), static_cast<float>(request.viewportY / 2u));
        const auto addMomentBlurPass = [&](const std::string& name, RenderGraphTextureHandle source,
                                           RenderGraphTextureHandle target, bool copy) {
            const Vec4 mode(copy ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
            graph.addComputePass(name).readTexture(source).writeTexture(target).allowCulling(false).setRenderFunc(
                [this, momentBlurProgram, source, target, halfSlot, mode, atlasSize, groupsX,
                 groupsY](RenderGraphContext& context) {
                    gfx::Encoder& encoder = context.encoder();
                    const bgfx::ViewId view = context.viewId();
                    encoder.setViewRect(view, 0, 0, atlasSize, atlasSize);
                    encoder.setViewFrameBuffer(view, {});
                    encoder.setUniform(m_shadowMomentSlotUniform, &halfSlot.x);
                    encoder.setUniform(m_shadowMomentParamsUniform, &mode.x);
                    encoder.setTexture(0, m_shadowMomentSampler, context.texture(source),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                    encoder.setImage(1, context.texture(target), 0, bgfx::Access::Write, gfx::TextureFormat::RGBA32F);
                    encoder.dispatch(view, momentBlurProgram, groupsX, groupsY, 1);
                });
        };

        uint32_t surface = 0;
        for (uint32_t pass = 0; pass < blurPasses; ++pass) {
            const RenderGraphTextureHandle source = surface == 0 ? moment0 : moment1;
            const RenderGraphTextureHandle target = surface == 0 ? moment1 : moment0;
            addMomentBlurPass("Shadow Area EVSM Blur " + suffix + "." + std::to_string(pass), source, target, false);
            surface ^= 1u;
        }
        if (surface != 0) {
            addMomentBlurPass("Shadow Area EVSM Copy " + suffix, moment1, moment0, true);
        }
    }
}

gfx::TextureHandle ForwardRenderer::directionalShadowSamplingTexture(gfx::TextureHandle fallback) const {
    if (m_shadowManager.directionalMomentBlurActive()) {
        const gfx::TextureHandle moment = m_shadowManager.directionalMomentBlurTexture();
        if (moment.valid()) {
            return moment;
        }
    }
    if (m_shadowManager.directionalMsmBlurActive()) {
        const gfx::TextureHandle moment = m_shadowManager.directionalMsmMomentTexture();
        if (moment.valid()) {
            return moment;
        }
    }
    return fallback;
}

uint32_t ForwardRenderer::directionalShadowSamplingFlags() const {
    return (m_shadowManager.directionalMomentBlurActive() || m_shadowManager.directionalMsmBlurActive())
               ? BGFX_SAMPLER_UVW_CLAMP
               : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
}

void ForwardRenderer::bindShadowMomentSat(gfx::Encoder& encoder, gfx::TextureHandle directionalShadow) const {
    if (!m_shadowPointSampler.valid()) {
        return;
    }
    const gfx::TextureHandle sat = m_shadowManager.directionalMomentSatTexture().valid()
                                       ? m_shadowManager.directionalMomentSatTexture()
                                       : m_shadowMomentSatFallback;
    const gfx::TextureHandle texture = m_shadowManager.imsActive() && sat.valid() ? sat : directionalShadow;
    if (texture.valid()) {
        encoder.setTexture(12, m_shadowPointSampler, texture, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    }
}

void ForwardRenderer::addGpuLightListPasses(RenderGraph& graph, const FramePassResources& resources) {
    if (!m_gpuLightListActive) {
        return;
    }

    const gfx::ProgramHandle aabbProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightScreenAABB, 0, 0});
    const gfx::ProgramHandle bigTileProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightBigTile, 0, 0});
    const gfx::ProgramHandle fptlProgram = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightFptl, 0, 0});
    const gfx::ProgramHandle clusterProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightCluster, 0, 0});
    const uint16_t bigTileCountX = LightListBuilder::tileCount(m_viewState.renderWidth(), kLightBigTileSize);
    const uint16_t bigTileCountY = LightListBuilder::tileCount(m_viewState.renderHeight(), kLightBigTileSize);
    const uint16_t tileCountX = LightListBuilder::tileCount(m_viewState.renderWidth(), kLightTileSize);
    const uint16_t tileCountY = LightListBuilder::tileCount(m_viewState.renderHeight(), kLightTileSize);
    const uint16_t clusterTileCountX = LightListBuilder::tileCount(m_viewState.renderWidth(), kClusterTileSize);
    const uint16_t clusterTileCountY = LightListBuilder::tileCount(m_viewState.renderHeight(), kClusterTileSize);
    const bool clusterPass = m_lightClusterEnabled;
    if (m_gpuLightListBufferActive) {
        const gfx::ProgramHandle aabbBufferProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightScreenAABBBuffer, 0, 0});
        const gfx::ProgramHandle bigTileBufferProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightBigTileBuffer, 0, 0});
        const gfx::ProgramHandle fptlBufferProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightFptlBuffer, 0, 0});
        const gfx::ProgramHandle clusterBufferProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightClusterBuffer, 0, 0});
        const gfx::ProgramHandle indirectArgsProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LightIndirectArgs, 0, 0});
        const bool clusterBufferPass = clusterPass;
        if (!aabbBufferProgram.valid() || !bigTileBufferProgram.valid() || !fptlBufferProgram.valid() ||
            !resources.lightData.valid() || !resources.lightScreenBoundsBuffer.valid() ||
            !resources.lightBigTileBuffer.valid() || !resources.lightFptlBuffer.valid() ||
            (clusterBufferPass && (!clusterBufferProgram.valid() || !resources.lightClusterBuffer.valid()))) {
            m_gpuLightListActive = false;
            m_gpuLightListBufferActive = false;
            m_gpuLightListPasses = 0;
            updateCpuLightList();
            if (!m_gpuLightListWarningLogged) {
                HBG_LOGW("gpu light list: buffer passes unavailable; falling back to the texture/CPU list");
                m_gpuLightListWarningLogged = true;
            }
            return;
        }

        graph.addComputePass("GPU Light Screen AABB Buffer")
            .readTexture(resources.lightData)
            .writeBuffer(resources.lightScreenBoundsBuffer)
            .allowCulling(false)
            .setRenderFunc([this, resources, aabbBufferProgram](RenderGraphContext& context) {
                gfx::Encoder& encoder = context.encoder();
                encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
                encoder.setViewFrameBuffer(context.viewId(), {});
                m_globalBinder.upload(m_globalUniforms);
                m_passBinder.upload(m_passUniforms);
                m_clusterBinder.upload(m_clusterUniforms);
                encoder.setTexture(5, m_lightDataSampler, context.texture(resources.lightData),
                                   BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                encoder.setTexture(6, m_lightViewRowsSampler, m_lightViewRowsTexture,
                                   BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                encoder.setStorageBuffer(1, context.buffer(resources.lightScreenBoundsBuffer), bgfx::Access::Write);
                encoder.dispatch(context.viewId(), aabbBufferProgram, 1, 1, 1);
            });

        graph.addComputePass("GPU Big Tile Light List Buffer")
            .readBuffer(resources.lightScreenBoundsBuffer)
            .readTexture(resources.lightData)
            .writeBuffer(resources.lightBigTileBuffer)
            .allowCulling(false)
            .setRenderFunc(
                [this, resources, bigTileBufferProgram, bigTileCountX, bigTileCountY](RenderGraphContext& context) {
                    gfx::Encoder& encoder = context.encoder();
                    encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
                    encoder.setViewFrameBuffer(context.viewId(), {});
                    m_globalBinder.upload(m_globalUniforms);
                    m_passBinder.upload(m_passUniforms);
                    m_clusterBinder.upload(m_clusterUniforms);
                    encoder.setStorageBuffer(1, context.buffer(resources.lightScreenBoundsBuffer), bgfx::Access::Read);
                    encoder.setStorageBuffer(2, context.buffer(resources.lightBigTileBuffer), bgfx::Access::Write);
                    encoder.setTexture(5, m_lightDataSampler, context.texture(resources.lightData),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                    encoder.dispatch(context.viewId(), bigTileBufferProgram, bigTileCountX, bigTileCountY, 1);
                });

        if (m_gpuLightListIndirectActive && resources.lightIndirectArgs.valid() && indirectArgsProgram.valid()) {
            graph.addComputePass("GPU Light List Indirect Args")
                .writeBuffer(resources.lightIndirectArgs)
                .allowCulling(false)
                .setRenderFunc([this, resources, indirectArgsProgram](RenderGraphContext& context) {
                    gfx::Encoder& encoder = context.encoder();
                    encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
                    encoder.setViewFrameBuffer(context.viewId(), {});
                    m_clusterBinder.upload(m_clusterUniforms);
                    encoder.setStorageBuffer(1, context.buffer(resources.lightIndirectArgs), bgfx::Access::Write);
                    encoder.dispatch(context.viewId(), indirectArgsProgram, 1, 1, 1);
                });
        }

        graph.addComputePass("GPU FPTL Light List Buffer")
            .readBuffer(resources.lightScreenBoundsBuffer)
            .readBuffer(resources.lightBigTileBuffer)
            .readTexture(resources.lightData)
            .writeBuffer(resources.lightFptlBuffer)
            .allowCulling(false)
            .setRenderFunc([this, resources, fptlBufferProgram, tileCountX, tileCountY,
                            indirect = m_gpuLightListIndirectActive &&
                                       resources.lightIndirectArgs.valid()](RenderGraphContext& context) {
                gfx::Encoder& encoder = context.encoder();
                encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
                encoder.setViewFrameBuffer(context.viewId(), {});
                m_globalBinder.upload(m_globalUniforms);
                m_passBinder.upload(m_passUniforms);
                m_clusterBinder.upload(m_clusterUniforms);
                encoder.setStorageBuffer(1, context.buffer(resources.lightScreenBoundsBuffer), bgfx::Access::Read);
                encoder.setStorageBuffer(2, context.buffer(resources.lightBigTileBuffer), bgfx::Access::Read);
                encoder.setStorageBuffer(3, context.buffer(resources.lightFptlBuffer), bgfx::Access::Write);
                encoder.setTexture(5, m_lightDataSampler, context.texture(resources.lightData),
                                   BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                if (indirect) {
                    encoder.dispatchIndirect(context.viewId(), fptlBufferProgram,
                                             context.buffer(resources.lightIndirectArgs), 0, 1);
                } else {
                    encoder.dispatch(context.viewId(), fptlBufferProgram, tileCountX, tileCountY, 1);
                }
            });

        if (clusterBufferPass) {
            graph.addComputePass("GPU Light Cluster Buffer")
                .readBuffer(resources.lightScreenBoundsBuffer)
                .readBuffer(resources.lightBigTileBuffer)
                .readTexture(resources.lightData)
                .writeBuffer(resources.lightClusterBuffer)
                .allowCulling(false)
                .setRenderFunc([this, resources, clusterBufferProgram, clusterTileCountX,
                                clusterTileCountY](RenderGraphContext& context) {
                    gfx::Encoder& encoder = context.encoder();
                    encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
                    encoder.setViewFrameBuffer(context.viewId(), {});
                    m_globalBinder.upload(m_globalUniforms);
                    m_passBinder.upload(m_passUniforms);
                    m_clusterBinder.upload(m_clusterUniforms);
                    encoder.setStorageBuffer(1, context.buffer(resources.lightScreenBoundsBuffer), bgfx::Access::Read);
                    encoder.setStorageBuffer(2, context.buffer(resources.lightBigTileBuffer), bgfx::Access::Read);
                    encoder.setTexture(5, m_lightDataSampler, context.texture(resources.lightData),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                    encoder.setTexture(6, m_lightViewRowsSampler, m_lightViewRowsTexture,
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                    encoder.setStorageBuffer(3, context.buffer(resources.lightClusterBuffer), bgfx::Access::Write);
                    encoder.dispatch(context.viewId(), clusterBufferProgram, clusterTileCountX, clusterTileCountY,
                                     kClusterSliceCount);
                });
        }

        m_gpuLightListPasses = (clusterBufferPass ? 4 : 3) + (m_gpuLightListIndirectActive ? 1 : 0);
        return;
    }

    if (!gpuLightListPathAvailable() || !aabbProgram.valid() || !bigTileProgram.valid() || !fptlProgram.valid() ||
        !resources.lightData.valid() || !resources.lightScreenBounds.valid() || !resources.lightBigTile.valid() ||
        !resources.lightList.valid() || bigTileCountX == 0 || bigTileCountY == 0 || tileCountX == 0 ||
        tileCountY == 0 ||
        (clusterPass && (!clusterProgram.valid() || !resources.clusterLightList.valid() || clusterTileCountX == 0 ||
                         clusterTileCountY == 0))) {
        m_gpuLightListActive = false;
        m_gpuLightListPasses = 0;
        updateCpuLightList();
        if (!m_gpuLightListWarningLogged) {
            HBG_LOGW("gpu light list: GPU passes unavailable; falling back to the CPU list");
            m_gpuLightListWarningLogged = true;
        }
        return;
    }

    graph.addComputePass("GPU Light Screen AABB")
        .readTexture(resources.lightData)
        .writeTexture(resources.lightScreenBounds)
        .allowCulling(false)
        .setRenderFunc([this, resources, aabbProgram](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
            encoder.setViewFrameBuffer(context.viewId(), {});

            m_globalBinder.upload(m_globalUniforms);
            m_passBinder.upload(m_passUniforms);
            m_clusterBinder.upload(m_clusterUniforms);
            encoder.setTexture(5, m_lightDataSampler, context.texture(resources.lightData),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(6, m_lightViewRowsSampler, m_lightViewRowsTexture,
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setImage(1, context.texture(resources.lightScreenBounds), 0, bgfx::Access::Write,
                             gfx::TextureFormat::RGBA32F);
            encoder.dispatch(context.viewId(), aabbProgram, 1, 1, 1);
        });

    graph.addComputePass("GPU Big Tile Light List")
        .readTexture(resources.lightScreenBounds)
        .readTexture(resources.lightData)
        .writeTexture(resources.lightBigTile)
        .allowCulling(false)
        .setRenderFunc([this, resources, bigTileProgram, bigTileCountX, bigTileCountY](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
            encoder.setViewFrameBuffer(context.viewId(), {});

            m_globalBinder.upload(m_globalUniforms);
            m_passBinder.upload(m_passUniforms);
            m_clusterBinder.upload(m_clusterUniforms);
            encoder.setTexture(1, m_lightScreenBoundsSampler, context.texture(resources.lightScreenBounds),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(5, m_lightDataSampler, context.texture(resources.lightData),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setImage(2, context.texture(resources.lightBigTile), 0, bgfx::Access::Write,
                             gfx::TextureFormat::R32U);
            encoder.dispatch(context.viewId(), bigTileProgram, bigTileCountX, bigTileCountY, 1);
        });

    graph.addComputePass("GPU FPTL Light List")
        .readTexture(resources.lightScreenBounds)
        .readTexture(resources.lightBigTile)
        .readTexture(resources.lightData)
        .writeTexture(resources.lightList)
        .allowCulling(false)
        .setRenderFunc([this, resources, fptlProgram, tileCountX, tileCountY](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
            encoder.setViewFrameBuffer(context.viewId(), {});

            m_globalBinder.upload(m_globalUniforms);
            m_passBinder.upload(m_passUniforms);
            m_clusterBinder.upload(m_clusterUniforms);
            encoder.setTexture(1, m_lightScreenBoundsSampler, context.texture(resources.lightScreenBounds),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(2, m_lightBigTileSampler, context.texture(resources.lightBigTile),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(5, m_lightDataSampler, context.texture(resources.lightData),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setImage(3, context.texture(resources.lightList), 0, bgfx::Access::Write, gfx::TextureFormat::R32U);
            encoder.dispatch(context.viewId(), fptlProgram, tileCountX, tileCountY, 1);
        });

    if (clusterPass) {
        graph.addComputePass("GPU Light Cluster")
            .readTexture(resources.lightScreenBounds)
            .readTexture(resources.lightBigTile)
            .readTexture(resources.lightData)
            .writeTexture(resources.clusterLightList)
            .allowCulling(false)
            .setRenderFunc(
                [this, resources, clusterProgram, clusterTileCountX, clusterTileCountY](RenderGraphContext& context) {
                    gfx::Encoder& encoder = context.encoder();
                    encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
                    encoder.setViewFrameBuffer(context.viewId(), {});

                    m_globalBinder.upload(m_globalUniforms);
                    m_passBinder.upload(m_passUniforms);
                    m_clusterBinder.upload(m_clusterUniforms);
                    encoder.setTexture(1, m_lightScreenBoundsSampler, context.texture(resources.lightScreenBounds),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                    encoder.setTexture(2, m_lightBigTileSampler, context.texture(resources.lightBigTile),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                    encoder.setTexture(5, m_lightDataSampler, context.texture(resources.lightData),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                    encoder.setTexture(6, m_lightViewRowsSampler, m_lightViewRowsTexture,
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                    encoder.setImage(3, context.texture(resources.clusterLightList), 0, bgfx::Access::Write,
                                     gfx::TextureFormat::R32U);
                    encoder.dispatch(context.viewId(), clusterProgram, clusterTileCountX, clusterTileCountY,
                                     kClusterSliceCount);
                });
    }

    m_gpuLightListPasses = clusterPass ? 4 : 3;
}

RenderGraphTextureHandle ForwardRenderer::addContactShadowPass(RenderGraph& graph, const FramePassResources& resources,
                                                               bool deferred) {
    const bool lightListAvailable = m_gpuLightListBufferActive
                                        ? resources.lightFptlBuffer.valid()
                                        : (resources.lightList.valid() && m_lightListTexture.valid());
    if (!contactShadowsActive() || !m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects) ||
        !resources.depth.valid() || !resources.lightData.valid() || !lightListAvailable) {
        return {};
    }

    const gfx::ProgramHandle program = lightListProgram(shader::PassId::ContactShadows);
    if (!program.valid()) {
        if (!m_contactShadowLogged) {
            HBG_LOGW("contact shadows: compute program is invalid; skipping");
            m_contactShadowLogged = true;
        }
        return deferred ? resources.gbuffer[1] : RenderGraphTextureHandle{};
    }

    const bool halfResolution = m_shadowSettings.contactShadows.halfResolution;
    const std::array<uint32_t, 2> resolution =
        contactShadowResolution(m_viewState.renderWidth(), m_viewState.renderHeight(), halfResolution);
    m_contactShadowWidth = static_cast<uint16_t>(resolution[0]);
    m_contactShadowHeight = static_cast<uint16_t>(resolution[1]);

    RenderGraphTextureHandle output;
    if (deferred) {
        output = resources.gbuffer[1];
        if (!output.valid()) {
            return {};
        }
    } else {
        gfx::TextureDesc desc;
        desc.width = static_cast<uint16_t>(resolution[0]);
        desc.height = static_cast<uint16_t>(resolution[1]);
        desc.format = gfx::TextureFormat::RGBA8;
        desc.computeWrite = true;
        desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        desc.name = "contactShadows";
        output = graph.createTexture(desc, "Contact Shadows");
        if (!output.valid()) {
            return {};
        }
    }

    RenderGraphBuilder pass = graph.addComputePass("Contact Shadows");
    pass.readTexture(resources.depth);
    pass.readTexture(resources.lightData);
    if (m_gpuLightListBufferActive && resources.lightFptlBuffer.valid()) {
        pass.readBuffer(resources.lightFptlBuffer);
    } else if (resources.lightList.valid()) {
        pass.readTexture(resources.lightList);
    }
    if (deferred) {
        pass.readTexture(output);
    }
    pass.writeTexture(output);
    pass.setViewSize(static_cast<uint16_t>(resolution[0]), static_cast<uint16_t>(resolution[1]));
    pass.setRenderFunc([this, output, resources, deferred, halfResolution, resolution](RenderGraphContext& context) {
        renderContactShadowPass(context.encoder(), context.viewId(), context.texture(output),
                                context.texture(resources.depth), context.texture(resources.lightData),
                                context.texture(resources.lightList), deferred, halfResolution,
                                static_cast<uint16_t>(resolution[0]), static_cast<uint16_t>(resolution[1]));
    });
    if (!m_contactShadowLogged && m_frameIndex == 0) {
        HBG_LOGI("contact shadows: {}x{} {}", resolution[0], resolution[1],
                 halfResolution ? "half-resolution" : "full-resolution");
        m_contactShadowLogged = true;
    }
    return output;
}

void ForwardRenderer::addShadowAtlasClearPass(RenderGraph& graph, RenderGraphTextureHandle atlas, uint16_t size,
                                              bool clear) {
    if (!atlas.valid() || size == 0) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Shadow Atlas Clear");
    pass.setDepthAttachment(atlas);
    pass.allowCulling(false);
    pass.setRenderFunc([size, clear](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, size, size);
        encoder.setViewFrameBuffer(view, context.frameBuffer());
        encoder.setViewClear(view, clear ? BGFX_CLEAR_DEPTH : BGFX_CLEAR_NONE, 0x000000ff, 1.0f, 0);
        encoder.touch(view);
    });
}

void ForwardRenderer::addClearPass(RenderGraph& graph, RenderGraphTextureHandle color, RenderGraphTextureHandle depth,
                                   bool debugBlack) {
    const uint32_t clearColor = packClearColor(Vec3(m_clearColor.x, m_clearColor.y, m_clearColor.z));
    RenderGraphBuilder pass = graph.addRasterPass("Scene Clear");
    pass.setColorAttachment(color);
    pass.setDepthAttachment(depth);
    pass.setRenderFunc([debugBlack, clearColor](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, context.width(), context.height());
        encoder.setViewFrameBuffer(view, context.frameBuffer());
        encoder.setViewClear(view, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, debugBlack ? 0x000000ff : clearColor, 1.0f, 0);
        encoder.touch(view);
    });
}

void ForwardRenderer::addPrepassPass(RenderGraph& graph, RenderGraphTextureHandle normal,
                                     RenderGraphTextureHandle depth, const RenderScene& scene, bool depthOnly) {
    if (!m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects) || m_prepassDrawList.empty()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Forward Depth Prepass");
    if (!depthOnly && normal.valid()) {
        pass.setColorAttachment(normal);
    }
    pass.readTexture(depth);
    pass.setDepthAttachment(depth);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene, depthOnly](RenderGraphContext& context) {
        renderPrepass(context.encoder(), context.viewId(), context.frameBuffer(), scene, depthOnly);
    });
}

void ForwardRenderer::addGpuDrivenPrepassPass(RenderGraph& graph, const GpuDrivenDrawData& data,
                                              RenderGraphTextureHandle normal, RenderGraphTextureHandle depth,
                                              RenderGraphBufferHandle indirect, const RenderScene& scene,
                                              bool depthOnly, bool clearColor, const char* name) {
    if (!data.active || !indirect.valid() || !depth.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass(name);
    if (!depthOnly && normal.valid()) {
        pass.setColorAttachment(normal);
    }
    pass.readBuffer(indirect);
    pass.readTexture(depth);
    pass.setDepthAttachment(depth);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene, data, depthOnly, clearColor](RenderGraphContext& context) {
        renderGpuDrivenPrepass(context.encoder(), context.viewId(), context.frameBuffer(), scene, data, depthOnly,
                               clearColor);
    });
}

void ForwardRenderer::renderGpuDrivenPrepass(gfx::Encoder& encoder, bgfx::ViewId view,
                                             gfx::FrameBufferHandle frameBuffer, const RenderScene& scene,
                                             const GpuDrivenDrawData& data, bool depthOnly, bool clearColor) {
    if (!m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects) || m_prepassDrawList.empty()) {
        return;
    }
    if (!data.active || !data.indirect.valid()) {
        renderPrepass(encoder, view, frameBuffer, scene, depthOnly);
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, clearColor && !depthOnly ? BGFX_CLEAR_COLOR : BGFX_CLEAR_NONE, 0x000000ff, 1.0f, 0);
    encoder.touch(view);

    m_globalBinder.upload(m_globalUniforms);
    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    const std::vector<DrawItem>& items = m_prepassDrawList.items();
    for (uint32_t itemIndex = 0; itemIndex < data.itemCount && itemIndex < items.size(); ++itemIndex) {
        const DrawItem& item = items[itemIndex];
        if (item.meshIndex >= meshes.size() || item.materialIndex >= m_materialSystem.materials().size() ||
            item.materialIndex >= scene.materials.size()) {
            continue;
        }
        const GpuMesh& mesh = meshes[item.meshIndex];
        const GpuMaterial& material = m_materialSystem.materials()[item.materialIndex];
        const asset::Material& sourceMaterial = scene.materials[item.materialIndex];
        if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
            continue;
        }
        if (m_graphMaterialSystem.hasMaterial(item.materialIndex)) {
            continue;
        }

        const gfx::ProgramHandle program =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Prepass, material.variantKey, 0});
        if (!program.valid()) {
            if (m_frameIndex == 0) {
                HBG_LOGW("prepass program invalid for material variant {}", material.variantKey);
            }
            continue;
        }

        encoder.setState(depthOnly ? prepassDepthState(sourceMaterial) : prepassState(sourceMaterial));
        encoder.setTransform(item.world.data());
        m_materialBinder.upload(material.uniforms);
        encoder.setTexture(0, m_materialSamplers.baseColorMap, material.baseColorTexture);
        encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, material.metallicRoughnessTexture);
        encoder.setTexture(2, m_materialSamplers.normalMap, material.normalTexture);
        encoder.setTexture(3, m_materialSamplers.occlusionMap, material.occlusionTexture);
        encoder.setTexture(4, m_materialSamplers.emissiveMap, material.emissiveTexture);
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.indexBuffer);
        encoder.submitIndirect(view, program, data.indirect, itemIndex, 1);
    }
}

void ForwardRenderer::addObjectsMotionVectorsPass(RenderGraph& graph, RenderGraphTextureHandle motionVector,
                                                  RenderGraphTextureHandle depth, const RenderScene& scene) {
    if (!objectMotionVectorsActive() || m_motionVectorDrawList.empty()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Objects Motion Vectors");
    pass.setColorAttachment(motionVector);
    pass.readTexture(depth);
    pass.setDepthAttachment(depth);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene](RenderGraphContext& context) {
        renderObjectsMotionVectors(context.encoder(), context.viewId(), context.frameBuffer(), scene);
    });
}

void ForwardRenderer::addTransparentDepthPrepass(RenderGraph& graph, RenderGraphTextureHandle depth,
                                                 const RenderScene& scene) {
    if (!transparentDepthPrepassActive() || !depth.valid()) {
        return;
    }
    addTransparentDepthPrepass(graph, depth, scene, m_transparentDepthPrepassDrawList,
                               "Transparent Pre-Color Depth Prepass");
}

void ForwardRenderer::addTransparentDepthPrepass(RenderGraph& graph, RenderGraphTextureHandle depth,
                                                 const RenderScene& scene, const DrawList& list, const char* passName,
                                                 bool writeRefractiveStencil) {
    if (!m_pipelineSettings.supportTransparentDepthPrepass ||
        !m_frameSettings.isEnabled(FrameSettingsField::TransparentPrepass) ||
        !m_frameSettings.isEnabled(FrameSettingsField::TransparentObjects) || list.empty() || !depth.valid() ||
        !m_shaderLibrary.program(shader::ProgramKey{shader::PassId::TransparentMotionVectors, 0, 0}).valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass(passName != nullptr ? passName : "Transparent Depth Prepass");
    pass.setDepthAttachment(depth);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene, &list, writeRefractiveStencil](RenderGraphContext& context) {
        renderTransparentDepthPrepass(context.encoder(), context.viewId(), context.frameBuffer(), scene, list,
                                      writeRefractiveStencil);
    });
}

void ForwardRenderer::addTransparentPreRefractionCompositePass(RenderGraph& graph,
                                                               const FramePassResources& resources) {
    if (!resources.color.valid() || !resources.transparentPreRefractionColor.valid() ||
        !m_bakedIndirectSampler.valid() || !m_refractionSourceDepthSampler.valid() ||
        !m_refractionPreColorSampler.valid() || !m_bakedGICompositeModeUniform.valid() ||
        !m_fullscreenVertexBuffer.valid()) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGIForwardComposite, 0, 0});
    if (!program.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Transparent PreRefraction Composite");
    pass.setColorAttachment(resources.color);
    pass.readTexture(resources.transparentPreRefractionColor);
    if (resources.transparentPreRefractionDepth.valid()) {
        pass.readTexture(resources.transparentPreRefractionDepth);
    }
    pass.allowCulling(false);
    const RenderGraphTextureHandle source = resources.transparentPreRefractionColor;
    const RenderGraphTextureHandle sourceDepth = resources.transparentPreRefractionDepth;
    pass.setRenderFunc([this, program, source, sourceDepth](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
        encoder.setViewFrameBuffer(view, context.frameBuffer());
        const float mode = 1.0f;
        encoder.setUniform(m_bakedGICompositeModeUniform, &mode, 1);
        encoder.setStencil(BGFX_STENCIL_NONE);
        encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A |
                         BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA));
        encoder.setTexture(13, m_bakedIndirectSampler, context.texture(source),
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(0, m_refractionSourceDepthSampler,
                           sourceDepth.valid() ? context.texture(sourceDepth) : m_bakedIndirectFallback,
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(1, m_refractionPreColorSampler, m_bakedIndirectFallback,
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
        encoder.submit(view, program);
    });
}

void ForwardRenderer::addTransparentRefractionSourcePass(RenderGraph& graph, const FramePassResources& resources) {
    if (!resources.color.valid() || !resources.transparentRefractionSourceColor.valid() ||
        !resources.transparentPreRefractionColor.valid() || !resources.transparentPreRefractionDepth.valid() ||
        !m_bakedIndirectSampler.valid() || !m_refractionSourceDepthSampler.valid() ||
        !m_refractionPreColorSampler.valid() || !m_bakedGICompositeModeUniform.valid() ||
        !m_fullscreenVertexBuffer.valid()) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGIForwardComposite, 0, 0});
    if (!program.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Transparent Refraction Source");
    pass.setColorAttachment(resources.transparentRefractionSourceColor);
    pass.readTexture(resources.color);
    pass.readTexture(resources.transparentPreRefractionColor);
    pass.readTexture(resources.transparentPreRefractionDepth);
    pass.allowCulling(false);
    const RenderGraphTextureHandle source = resources.color;
    const RenderGraphTextureHandle sourceColor = resources.transparentPreRefractionColor;
    const RenderGraphTextureHandle sourceDepth = resources.transparentPreRefractionDepth;
    pass.setRenderFunc([this, program, source, sourceColor, sourceDepth](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
        encoder.setViewFrameBuffer(view, context.frameBuffer());
        m_globalBinder.upload(m_globalUniforms);
        const Vec4 mode(3.0f, m_pipelineSettings.supportRefractionDepthRejection ? 1.0f : 0.0f, 0.0f, 0.0f);
        encoder.setUniform(m_bakedGICompositeModeUniform, &mode, 1);
        encoder.setStencil(BGFX_STENCIL_NONE);
        encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
        encoder.setTexture(13, m_bakedIndirectSampler, context.texture(source), BGFX_SAMPLER_UVW_CLAMP);
        encoder.setTexture(1, m_refractionPreColorSampler, context.texture(sourceColor), BGFX_SAMPLER_UVW_CLAMP);
        encoder.setTexture(0, m_refractionSourceDepthSampler, context.texture(sourceDepth),
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
        encoder.submit(view, program);
    });
    addColorPyramidMipPasses(graph, resources.transparentRefractionSourceColor, m_refractionColorPyramidMipCount);
}

void ForwardRenderer::renderDistortionVectors(gfx::Encoder& encoder, bgfx::ViewId view,
                                              gfx::FrameBufferHandle frameBuffer, const RenderScene& scene) {
    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, BGFX_CLEAR_COLOR | BGFX_CLEAR_STENCIL, 0x00000000, 1.0f, 0);
    encoder.touch(view);

    m_globalBinder.upload(m_globalUniforms);
    m_passUniforms.distortionParams = Vec4(1.0f, 0.0f, 0.0f, 0.0f);
    m_passBinder.upload(m_passUniforms);
    m_objectUniforms.lightmapST = Vec4(1.0f, 0.0f, 0.0f, 1.0f);
    m_objectUniforms.lightmapParams = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    m_objectBinder.upload(m_objectUniforms);

    const std::vector<GpuMaterial>& materials = m_materialSystem.materials();
    for (const DrawItem& item : m_distortionDrawList.items()) {
        if (item.materialIndex >= materials.size() || item.materialIndex >= scene.materials.size() ||
            item.meshIndex >= m_materialSystem.meshes().size()) {
            continue;
        }
        const asset::Material& material = scene.materials[item.materialIndex];
        const GpuMaterial& gpuMaterial = materials[item.materialIndex];
        if (m_graphMaterialSystem.hasMaterial(item.materialIndex) || !gpuMaterial.distortionTexture.valid()) {
            continue;
        }
        const GpuMesh& mesh = m_materialSystem.meshes()[item.meshIndex];
        if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
            continue;
        }
        const gfx::ProgramHandle program = m_shaderLibrary.program(
            m_advancedMaterialActive ? shader::PassId::ForwardAdvanced : shader::PassId::Forward,
            gpuMaterial.variantKey);
        if (!program.valid()) {
            continue;
        }

        encoder.setState(distortionState(material));
        encoder.setStencil(kDistortionStencilWrite);
        encoder.setTransform(item.world.data());
        m_materialBinder.upload(gpuMaterial.uniforms);
        encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
        encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, gpuMaterial.metallicRoughnessTexture);
        encoder.setTexture(2, m_materialSamplers.normalMap, gpuMaterial.normalTexture);
        encoder.setTexture(3, m_materialSamplers.occlusionMap, gpuMaterial.occlusionTexture);
        encoder.setTexture(4, m_materialSamplers.emissiveMap, gpuMaterial.emissiveTexture);
        encoder.setTexture(11, m_contactShadowSampler, gpuMaterial.distortionTexture,
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
        encoder.submit(view, program);
    }
    m_passUniforms.distortionParams = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
}

void ForwardRenderer::addColorPyramidPasses(RenderGraph& graph, RenderGraphTextureHandle color,
                                            RenderGraphTextureHandle colorPyramid) {
    if (!color.valid() || !colorPyramid.valid() || m_colorPyramidMipCount == 0 || !m_fullscreenVertexBuffer.valid() ||
        !m_bakedIndirectSampler.valid() || !m_bakedGICompositeModeUniform.valid()) {
        return;
    }
    const gfx::ProgramHandle composite =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGIForwardComposite, 0, 0});
    if (!composite.valid()) {
        return;
    }

    RenderGraphBuilder copy = graph.addRasterPass("Color Pyramid Copy");
    copy.setColorAttachment(colorPyramid, 0, 0);
    copy.readTexture(color);
    copy.allowCulling(false);
    const Vec4 copyMode(3.0f, 0.0f, 0.0f, 0.0f);
    copy.setRenderFunc([this, composite, color, copyMode](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
        encoder.setViewFrameBuffer(view, context.frameBuffer());
        m_globalBinder.upload(m_globalUniforms);
        encoder.setUniform(m_bakedGICompositeModeUniform, &copyMode.x, 1);
        encoder.setStencil(BGFX_STENCIL_NONE);
        encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
        encoder.setTexture(13, m_bakedIndirectSampler, context.texture(color), BGFX_SAMPLER_UVW_CLAMP);
        encoder.setTexture(0, m_refractionSourceDepthSampler, m_bakedIndirectFallback,
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(1, m_refractionPreColorSampler, m_bakedIndirectFallback,
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
        encoder.submit(view, composite);
    });

    addColorPyramidMipPasses(graph, colorPyramid, m_colorPyramidMipCount);
}

void ForwardRenderer::addColorPyramidMipPasses(RenderGraph& graph, RenderGraphTextureHandle colorPyramid,
                                               uint8_t mipCount) {
    if (!colorPyramid.valid() || mipCount <= 1 || !m_fullscreenVertexBuffer.valid() ||
        !m_bakedIndirectSampler.valid() || !m_bakedGICompositeModeUniform.valid()) {
        return;
    }
    const gfx::ProgramHandle composite =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGIForwardComposite, 0, 0});
    if (!composite.valid()) {
        return;
    }
    const uint16_t renderWidth = m_viewState.renderWidth();
    const uint16_t renderHeight = m_viewState.renderHeight();

    for (uint16_t mip = 1; mip < mipCount; ++mip) {
        const uint8_t sourceMip = static_cast<uint8_t>(mip - 1);
        const uint16_t sourceWidth = depthPyramidMipDimension(renderWidth, sourceMip);
        const uint16_t sourceHeight = depthPyramidMipDimension(renderHeight, sourceMip);
        const uint16_t targetWidth = depthPyramidMipDimension(renderWidth, static_cast<uint8_t>(mip));
        const uint16_t targetHeight = depthPyramidMipDimension(renderHeight, static_cast<uint8_t>(mip));

        gfx::TextureDesc downsampleDesc;
        downsampleDesc.width = targetWidth;
        downsampleDesc.height = targetHeight;
        downsampleDesc.format = gfx::TextureFormat::RGBA16F;
        downsampleDesc.renderTarget = true;
        downsampleDesc.flags = BGFX_SAMPLER_UVW_CLAMP;
        downsampleDesc.name = "forward.colorPyramidDownsample" + std::to_string(mip);
        const RenderGraphTextureHandle downsampleScratch =
            graph.createTexture(downsampleDesc, "Color Pyramid Downsample " + std::to_string(mip));

        RenderGraphBuilder downsample = graph.addRasterPass("Color Pyramid Downsample " + std::to_string(mip));
        downsample.setColorAttachment(downsampleScratch);
        downsample.readTexture(colorPyramid);
        downsample.allowCulling(false);
        const Vec4 downsampleMode(5.0f, static_cast<float>(sourceWidth), static_cast<float>(sourceHeight), 0.0f);
        downsample.setRenderFunc([this, composite, colorPyramid, sourceMip, targetWidth, targetHeight,
                                  downsampleMode](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            const bgfx::ViewId view = context.viewId();
            encoder.setViewRect(view, 0, 0, targetWidth, targetHeight);
            encoder.setViewFrameBuffer(view, context.frameBuffer());
            m_globalBinder.upload(m_globalUniforms);
            encoder.setUniform(m_bakedGICompositeModeUniform, &downsampleMode.x, 1);
            encoder.setStencil(BGFX_STENCIL_NONE);
            encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
            encoder.setTextureMip(13, m_bakedIndirectSampler, context.texture(colorPyramid), sourceMip, 1,
                                  BGFX_SAMPLER_UVW_CLAMP);
            encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
            encoder.submit(view, composite);
        });

        gfx::TextureDesc blurDesc;
        blurDesc.width = targetWidth;
        blurDesc.height = targetHeight;
        blurDesc.format = gfx::TextureFormat::RGBA16F;
        blurDesc.renderTarget = true;
        blurDesc.flags = BGFX_SAMPLER_UVW_CLAMP;
        blurDesc.name = "forward.colorPyramidBlur" + std::to_string(mip);
        const RenderGraphTextureHandle blurScratch =
            graph.createTexture(blurDesc, "Color Pyramid Blur " + std::to_string(mip));

        RenderGraphBuilder horizontal = graph.addRasterPass("Color Pyramid Blur H " + std::to_string(mip));
        horizontal.setColorAttachment(blurScratch);
        horizontal.readTexture(downsampleScratch);
        horizontal.allowCulling(false);
        const Vec4 horizontalMode(6.0f, static_cast<float>(targetWidth), static_cast<float>(targetHeight), 0.0f);
        horizontal.setRenderFunc([this, composite, downsampleScratch, targetWidth, targetHeight,
                                  horizontalMode](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            const bgfx::ViewId view = context.viewId();
            encoder.setViewRect(view, 0, 0, targetWidth, targetHeight);
            encoder.setViewFrameBuffer(view, context.frameBuffer());
            m_globalBinder.upload(m_globalUniforms);
            encoder.setUniform(m_bakedGICompositeModeUniform, &horizontalMode.x, 1);
            encoder.setStencil(BGFX_STENCIL_NONE);
            encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
            encoder.setTexture(13, m_bakedIndirectSampler, context.texture(downsampleScratch), BGFX_SAMPLER_UVW_CLAMP);
            encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
            encoder.submit(view, composite);
        });

        RenderGraphBuilder vertical = graph.addRasterPass("Color Pyramid Blur V " + std::to_string(mip));
        vertical.setColorAttachment(colorPyramid, 0, mip);
        vertical.readTexture(blurScratch);
        vertical.allowCulling(false);
        const Vec4 verticalMode(6.0f, static_cast<float>(targetWidth), static_cast<float>(targetHeight), 1.0f);
        vertical.setRenderFunc(
            [this, composite, blurScratch, targetWidth, targetHeight, verticalMode](RenderGraphContext& context) {
                gfx::Encoder& encoder = context.encoder();
                const bgfx::ViewId view = context.viewId();
                encoder.setViewRect(view, 0, 0, targetWidth, targetHeight);
                encoder.setViewFrameBuffer(view, context.frameBuffer());
                m_globalBinder.upload(m_globalUniforms);
                encoder.setUniform(m_bakedGICompositeModeUniform, &verticalMode.x, 1);
                encoder.setStencil(BGFX_STENCIL_NONE);
                encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                encoder.setTexture(13, m_bakedIndirectSampler, context.texture(blurScratch), BGFX_SAMPLER_UVW_CLAMP);
                encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
                encoder.submit(view, composite);
            });
    }
}

void ForwardRenderer::addDistortionPasses(RenderGraph& graph, const RenderScene& scene,
                                          const FramePassResources& resources) {
    if (!distortionActive() || !resources.distortionTarget.valid() || !resources.color.valid() ||
        !resources.depth.valid()) {
        return;
    }
    const gfx::ProgramHandle composite =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGIForwardComposite, 0, 0});
    if (!composite.valid()) {
        return;
    }
    const bool useRough = roughDistortionActive() && resources.colorPyramid.valid();
    if (useRough) {
        addColorPyramidPasses(graph, resources.color, resources.colorPyramid);
    } else if (!resources.distortionSourceColor.valid()) {
        return;
    }

    RenderGraphBuilder accumulate = graph.addRasterPass("Distortion Vectors");
    accumulate.setColorAttachment(resources.distortionTarget);
    accumulate.readTexture(resources.depth);
    accumulate.setDepthAttachment(resources.depth);
    accumulate.allowCulling(false);
    accumulate.setRenderFunc([this, &scene](RenderGraphContext& context) {
        renderDistortionVectors(context.encoder(), context.viewId(), context.frameBuffer(), scene);
    });

    const RenderGraphTextureHandle sourceTexture = useRough ? resources.colorPyramid : resources.distortionSourceColor;
    if (!useRough) {
        RenderGraphBuilder copy = graph.addRasterPass("Distortion Color Copy");
        copy.setColorAttachment(resources.distortionSourceColor);
        copy.readTexture(resources.color);
        copy.allowCulling(false);
        const RenderGraphTextureHandle colorSource = resources.color;
        copy.setRenderFunc([this, composite, colorSource](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            const bgfx::ViewId view = context.viewId();
            encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
            encoder.setViewFrameBuffer(view, context.frameBuffer());
            m_globalBinder.upload(m_globalUniforms);
            const Vec4 mode(3.0f, 0.0f, 0.0f, 0.0f);
            encoder.setUniform(m_bakedGICompositeModeUniform, &mode.x, 1);
            encoder.setStencil(BGFX_STENCIL_NONE);
            encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
            encoder.setTexture(13, m_bakedIndirectSampler, context.texture(colorSource), BGFX_SAMPLER_UVW_CLAMP);
            encoder.setTexture(0, m_refractionSourceDepthSampler, m_bakedIndirectFallback,
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(1, m_refractionPreColorSampler, m_bakedIndirectFallback,
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
            encoder.submit(view, composite);
        });
    }

    RenderGraphBuilder apply = graph.addRasterPass("Apply Distortion");
    apply.setColorAttachment(resources.color);
    apply.readTexture(sourceTexture);
    apply.readTexture(resources.distortionTarget);
    apply.setDepthAttachment(resources.depth);
    apply.allowCulling(false);
    const RenderGraphTextureHandle distortionTarget = resources.distortionTarget;
    const float maxMip = static_cast<float>(m_colorPyramidMipCount > 0 ? m_colorPyramidMipCount - 1 : 0);
    apply.setRenderFunc(
        [this, composite, sourceTexture, distortionTarget, useRough, maxMip](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            const bgfx::ViewId view = context.viewId();
            encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
            encoder.setViewFrameBuffer(view, context.frameBuffer());
            m_globalBinder.upload(m_globalUniforms);
            const Vec4 mode(4.0f, maxMip, useRough ? 1.0f : 0.0f, 0.0f);
            encoder.setUniform(m_bakedGICompositeModeUniform, &mode.x, 1);
            encoder.setStencil(kDistortionStencilTest);
            encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_ALWAYS);
            encoder.setTexture(13, m_bakedIndirectSampler, context.texture(sourceTexture), BGFX_SAMPLER_UVW_CLAMP);
            encoder.setTexture(2, m_materialSystem.samplers().distortionMap, context.texture(distortionTarget),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(0, m_refractionSourceDepthSampler, m_bakedIndirectFallback,
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(1, m_refractionPreColorSampler, m_bakedIndirectFallback,
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
            encoder.submit(view, composite);
            encoder.setStencil(BGFX_STENCIL_NONE);
        });
}

void ForwardRenderer::addTransparentDepthCopyPass(RenderGraph& graph, RenderGraphTextureHandle depth,
                                                  RenderGraphTextureHandle destination) {
    if (!depth.valid() || !destination.valid() || !m_fullscreenVertexBuffer.valid() || !m_shadowCopySampler.valid() ||
        !m_shadowCopyParamsUniform.valid()) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowCopyDepth, 0, 0});
    if (!program.valid()) {
        return;
    }
    const Vec4 copyParams(static_cast<float>(m_viewState.renderWidth()), static_cast<float>(m_viewState.renderHeight()),
                          1.0f / static_cast<float>(m_viewState.renderWidth()),
                          1.0f / static_cast<float>(m_viewState.renderHeight()));
    RenderGraphBuilder pass = graph.addRasterPass("Transparent PreRefraction Depth Copy");
    pass.readTexture(depth);
    pass.setDepthAttachment(destination);
    pass.allowCulling(false);
    pass.setRenderFunc([this, depth, program, copyParams](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
        encoder.setViewFrameBuffer(view, context.frameBuffer());
        encoder.setViewClear(view, BGFX_CLEAR_DEPTH, 0x000000ff, 1.0f, 0);
        encoder.touch(view);
        encoder.setState(BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_ALWAYS);
        encoder.setUniform(m_shadowCopyParamsUniform, &copyParams.x);
        encoder.setTexture(0, m_shadowCopySampler, context.texture(depth), BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
        encoder.submit(view, program);
    });
}

void ForwardRenderer::addTransparentMotionVectorsPass(RenderGraph& graph, RenderGraphTextureHandle motionVector,
                                                      RenderGraphTextureHandle depth, const RenderScene& scene) {
    if (!transparentMotionVectorsActive() || !motionVector.valid() || !depth.valid()) {
        return;
    }
    const bool objectMotion = m_frameSettings.isEnabled(FrameSettingsField::TransparentsWriteMotionVector);
    RenderGraphBuilder pass = graph.addRasterPass("Transparent Motion Vectors");
    pass.setColorAttachment(motionVector);
    pass.readTexture(depth);
    pass.setDepthAttachment(depth, 0, true);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene, objectMotion](RenderGraphContext& context) {
        renderTransparentMotionVectors(context.encoder(), context.viewId(), context.frameBuffer(), scene, objectMotion);
    });
}

void ForwardRenderer::addCameraMotionVectorsPass(RenderGraph& graph, RenderGraphTextureHandle motionVector,
                                                 RenderGraphTextureHandle depth,
                                                 RenderGraphTextureHandle depthPyramid) {
    if (!motionVectorsActive()) {
        return;
    }
    const RenderGraphTextureHandle depthSource = depthPyramid.valid() ? depthPyramid : depth;
    if (!depthSource.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Camera Motion Vectors");
    pass.setColorAttachment(motionVector);
    pass.setDepthAttachment(depth);
    pass.readTexture(depthSource);
    pass.allowCulling(false);
    const bool cameraOnly = !objectMotionVectorsActive() || m_motionVectorDrawList.empty();
    pass.setRenderFunc([this, depthSource, cameraOnly](RenderGraphContext& context) {
        renderCameraMotionVectors(context.encoder(), context.viewId(), context.frameBuffer(),
                                  context.texture(depthSource), cameraOnly);
    });
}

void ForwardRenderer::addDepthPyramidPasses(RenderGraph& graph, RenderGraphTextureHandle depth,
                                            RenderGraphTextureHandle depthPyramid) {
    if (!m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects) || m_prepassDrawList.empty()) {
        return;
    }
    const uint16_t renderWidth = m_viewState.renderWidth();
    const uint16_t renderHeight = m_viewState.renderHeight();
    m_depthPyramidMipCount = depthPyramidMipCount(renderWidth, renderHeight);

    const gfx::ProgramHandle computeProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DepthPyramidCompute, 0, 0});
    if (m_depthPyramidComputeActive && computeProgram.valid()) {
        for (uint16_t mip = 0; mip < m_depthPyramidMipCount; ++mip) {
            const uint16_t targetWidth = depthPyramidMipDimension(renderWidth, static_cast<uint8_t>(mip));
            const uint16_t targetHeight = depthPyramidMipDimension(renderHeight, static_cast<uint8_t>(mip));
            const uint8_t sourceMip = mip > 0 ? static_cast<uint8_t>(mip - 1) : 0;
            const uint16_t sourceWidth = depthPyramidMipDimension(renderWidth, sourceMip);
            const uint16_t sourceHeight = depthPyramidMipDimension(renderHeight, sourceMip);
            const uint32_t groupsX = (static_cast<uint32_t>(targetWidth) + 7u) / 8u;
            const uint32_t groupsY = (static_cast<uint32_t>(targetHeight) + 7u) / 8u;

            RenderGraphBuilder pass = graph.addComputePass(mip == 0 ? "Depth Pyramid Copy Compute"
                                                                    : "Depth Pyramid Mip " + std::to_string(mip));
            if (mip == 0) {
                pass.readTexture(depth);
            } else {
                pass.readTexture(depthPyramid);
            }
            pass.writeTexture(depthPyramid);
            pass.setViewSize(targetWidth, targetHeight);
            pass.allowCulling(false);
            pass.setRenderFunc([this, depth, depthPyramid, computeProgram, mip, sourceMip, sourceWidth, sourceHeight,
                                targetWidth, targetHeight, groupsX, groupsY](RenderGraphContext& context) {
                gfx::Encoder& encoder = context.encoder();
                const bgfx::ViewId view = context.viewId();
                encoder.setViewRect(view, 0, 0, targetWidth, targetHeight);
                encoder.setViewFrameBuffer(view, {});

                m_prepassUniforms = {};
                m_prepassUniforms.depthPyramidParams =
                    Vec4(1.0f / static_cast<float>(sourceWidth), 1.0f / static_cast<float>(sourceHeight),
                         static_cast<float>(sourceWidth), static_cast<float>(sourceHeight));
                m_prepassBinder.upload(m_prepassUniforms);

                if (mip == 0) {
                    encoder.setTexture(0, m_depthSourceSampler, context.texture(depth),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                } else {
                    encoder.setTextureMip(0, m_depthSourceSampler, context.texture(depthPyramid), sourceMip, 1,
                                          BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                }
                encoder.setImage(1, context.texture(depthPyramid), static_cast<uint8_t>(mip), bgfx::Access::Write,
                                 gfx::TextureFormat::R32F);
                encoder.dispatch(view, computeProgram, groupsX, groupsY, 1);
            });
        }
        return;
    }

    if (m_depthPyramidComputeActive) {
        if (!m_depthPyramidComputeWarningLogged) {
            HBG_LOGW("depth pyramid compute program is unavailable; falling back to the raster path");
            m_depthPyramidComputeWarningLogged = true;
        }
        m_depthPyramidComputeActive = false;
    }

    for (uint16_t mip = 0; mip < m_depthPyramidMipCount; ++mip) {
        const uint16_t targetWidth = depthPyramidMipDimension(renderWidth, static_cast<uint8_t>(mip));
        const uint16_t targetHeight = depthPyramidMipDimension(renderHeight, static_cast<uint8_t>(mip));

        if (mip == 0) {
            RenderGraphBuilder pass = graph.addRasterPass("Depth Pyramid Copy");
            pass.setColorAttachment(depthPyramid, 0, 0);
            pass.readTexture(depth);
            pass.allowCulling(false);
            pass.setRenderFunc(
                [this, depth, renderWidth, renderHeight, targetWidth, targetHeight](RenderGraphContext& context) {
                    renderDepthPyramidMip(context.encoder(), context.viewId(), context.frameBuffer(),
                                          context.texture(depth), renderWidth, renderHeight, targetWidth, targetHeight,
                                          0, true);
                });
            continue;
        }

        const uint8_t sourceMip = static_cast<uint8_t>(mip - 1);
        const uint16_t sourceWidth = depthPyramidMipDimension(renderWidth, sourceMip);
        const uint16_t sourceHeight = depthPyramidMipDimension(renderHeight, sourceMip);
        gfx::TextureDesc scratchDesc;
        scratchDesc.width = sourceWidth;
        scratchDesc.height = sourceHeight;
        scratchDesc.format = selectDepthPyramidFormat();
        scratchDesc.renderTarget = true;
        scratchDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        scratchDesc.name = "prepass.depthPyramidScratch";
        const RenderGraphTextureHandle scratch =
            graph.createTexture(scratchDesc, "Depth Pyramid Scratch " + std::to_string(mip));

        RenderGraphBuilder copyPass = graph.addRasterPass("Depth Pyramid Read " + std::to_string(mip));
        copyPass.setColorAttachment(scratch);
        copyPass.readTexture(depthPyramid);
        copyPass.allowCulling(false);
        copyPass.setRenderFunc([this, depthPyramid, sourceWidth, sourceHeight, sourceMip](RenderGraphContext& context) {
            renderDepthPyramidMip(context.encoder(), context.viewId(), context.frameBuffer(),
                                  context.texture(depthPyramid), sourceWidth, sourceHeight, sourceWidth, sourceHeight,
                                  sourceMip, true);
        });

        RenderGraphBuilder downsamplePass = graph.addRasterPass("Depth Pyramid Mip " + std::to_string(mip));
        downsamplePass.setColorAttachment(depthPyramid, 0, mip);
        downsamplePass.readTexture(scratch);
        downsamplePass.allowCulling(false);
        downsamplePass.setRenderFunc([this, scratch, sourceWidth, sourceHeight, targetWidth,
                                      targetHeight](RenderGraphContext& context) {
            renderDepthPyramidMip(context.encoder(), context.viewId(), context.frameBuffer(), context.texture(scratch),
                                  sourceWidth, sourceHeight, targetWidth, targetHeight, 0, false);
        });
    }
}

void ForwardRenderer::addDepthPyramidMaxPasses(RenderGraph& graph, RenderGraphTextureHandle depth,
                                               RenderGraphTextureHandle depthPyramidMax) {
    if (!m_depthPyramidMaxComputeActive || !depth.valid() || !depthPyramidMax.valid()) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DepthPyramidMaxCompute, 0, 0});
    if (!program.valid()) {
        if (!m_depthPyramidMaxWarningLogged) {
            HBG_LOGW("Hi-Z depth pyramid compute program is unavailable; disabling GPU-driven geometry");
            m_depthPyramidMaxWarningLogged = true;
        }
        m_depthPyramidMaxComputeActive = false;
        releaseGpuDrivenDrawData(m_gpuDrivenForward);
        releaseGpuDrivenDrawData(m_gpuDrivenGbuffer);
        releaseGpuDrivenDrawData(m_gpuDrivenTransparent);
        releaseGpuDrivenDrawData(m_gpuDrivenPrepass);
        releaseGpuDrivenDrawData(m_gpuDrivenPrepassSecond);
        return;
    }

    const uint16_t renderWidth = m_viewState.renderWidth();
    const uint16_t renderHeight = m_viewState.renderHeight();
    m_depthPyramidMipCount = depthPyramidMipCount(renderWidth, renderHeight);
    for (uint16_t mip = 0; mip < m_depthPyramidMipCount; ++mip) {
        const uint16_t targetWidth = depthPyramidMipDimension(renderWidth, static_cast<uint8_t>(mip));
        const uint16_t targetHeight = depthPyramidMipDimension(renderHeight, static_cast<uint8_t>(mip));
        const uint8_t sourceMip = mip > 0 ? static_cast<uint8_t>(mip - 1) : 0;
        const uint16_t sourceWidth = depthPyramidMipDimension(renderWidth, sourceMip);
        const uint16_t sourceHeight = depthPyramidMipDimension(renderHeight, sourceMip);
        const uint32_t groupsX = (static_cast<uint32_t>(targetWidth) + 7u) / 8u;
        const uint32_t groupsY = (static_cast<uint32_t>(targetHeight) + 7u) / 8u;

        RenderGraphBuilder pass = graph.addComputePass(mip == 0 ? "Hi-Z Depth Pyramid Copy"
                                                                : "Hi-Z Depth Pyramid Mip " + std::to_string(mip));
        if (mip == 0) {
            pass.readTexture(depth);
        } else {
            pass.readTexture(depthPyramidMax);
        }
        pass.writeTexture(depthPyramidMax);
        pass.setViewSize(targetWidth, targetHeight);
        pass.allowCulling(false);
        pass.setRenderFunc([this, depth, depthPyramidMax, program, mip, sourceMip, sourceWidth, sourceHeight,
                            targetWidth, targetHeight, groupsX, groupsY](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            const bgfx::ViewId view = context.viewId();
            encoder.setViewRect(view, 0, 0, targetWidth, targetHeight);
            encoder.setViewFrameBuffer(view, {});
            m_prepassUniforms = {};
            m_prepassUniforms.depthPyramidParams =
                Vec4(1.0f / static_cast<float>(sourceWidth), 1.0f / static_cast<float>(sourceHeight),
                     static_cast<float>(sourceWidth), static_cast<float>(sourceHeight));
            m_prepassBinder.upload(m_prepassUniforms);
            if (mip == 0) {
                encoder.setTexture(0, m_depthSourceSampler, context.texture(depth),
                                   BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            } else {
                encoder.setTextureMip(0, m_depthSourceSampler, context.texture(depthPyramidMax), sourceMip, 1,
                                      BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            }
            encoder.setImage(1, context.texture(depthPyramidMax), static_cast<uint8_t>(mip), bgfx::Access::Write,
                             gfx::TextureFormat::R32F);
            encoder.dispatch(view, program, groupsX, groupsY, 1);
        });
    }
}

bool ForwardRenderer::addGpuDrivenCullingPass(RenderGraph& graph, const GpuDrivenDrawData& data,
                                              RenderGraphBufferHandle input, RenderGraphBufferHandle batches,
                                              RenderGraphBufferHandle visible, RenderGraphBufferHandle indirect,
                                              RenderGraphBufferHandle drawRecords, RenderGraphBufferHandle count,
                                              RenderGraphTextureHandle hiZ, RenderGraphBufferHandle previousIndirect,
                                              const char* name, bool retestCulled) {
    if (!data.active || !input.valid() || !batches.valid() || !visible.valid() || !indirect.valid() ||
        !drawRecords.valid() || !count.valid() || !hiZ.valid() || !m_gpuDrivenParamsUniform.valid() ||
        !m_gpuDrivenCullModeUniform.valid()) {
        return false;
    }
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::GpuDrivenCull, 0, 0});
    if (!program.valid()) {
        return false;
    }

    const Vec4 params(static_cast<float>(m_viewState.renderWidth()), static_cast<float>(m_viewState.renderHeight()),
                      static_cast<float>(m_depthPyramidMipCount), 1.0e-4f);
    const bool hasPrevious = previousIndirect.valid();
    const Vec4 cullMode(retestCulled ? 1.0f : 0.0f, data.bindless ? 1.0f : 0.0f, 0.0f, 0.0f);
    RenderGraphBuilder pass = graph.addComputePass(name);
    pass.readTexture(hiZ)
        .readBuffer(input)
        .readBuffer(batches)
        .writeBuffer(visible)
        .writeBuffer(indirect)
        .writeBuffer(drawRecords)
        .writeBuffer(count)
        .allowCulling(false);
    if (hasPrevious) {
        pass.readBuffer(previousIndirect);
    }
    pass.setRenderFunc([this, data, program, params, cullMode, input, batches, visible, indirect, drawRecords, count,
                        hiZ, previousIndirect, hasPrevious](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, 1, 1);
        encoder.setViewFrameBuffer(view, {});
        m_globalBinder.upload(m_globalUniforms);
        encoder.setUniform(m_gpuDrivenParamsUniform, &params.x, 1);
        encoder.setUniform(m_gpuDrivenCullModeUniform, &cullMode.x, 1);
        encoder.setTexture(0, m_depthPyramidSampler, context.texture(hiZ), BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setStorageBuffer(1, context.buffer(input), bgfx::Access::Read);
        encoder.setStorageBuffer(2, context.buffer(batches), bgfx::Access::Read);
        encoder.setStorageBuffer(3, context.buffer(visible), bgfx::Access::Write);
        encoder.setStorageBuffer(4, context.buffer(indirect), bgfx::Access::Write);
        encoder.setStorageBuffer(5, hasPrevious ? context.buffer(previousIndirect) : context.buffer(indirect),
                                 bgfx::Access::Read);
        encoder.setStorageBuffer(6, context.buffer(count), bgfx::Access::Write);
        encoder.setStorageBuffer(7, context.buffer(drawRecords), bgfx::Access::Write);
        encoder.dispatch(view, program, data.batchCount, 1, 1);
    });
    ++m_gpuDrivenCullingPasses;
    return true;
}

bool ForwardRenderer::addGpuDrivenTransparentSortPass(RenderGraph& graph, const GpuDrivenDrawData& data,
                                                      RenderGraphBufferHandle input, RenderGraphBufferHandle visible,
                                                      RenderGraphBufferHandle drawRecords,
                                                      RenderGraphBufferHandle count,
                                                      RenderGraphBufferHandle sortedVisible,
                                                      RenderGraphBufferHandle sortedIndirect) {
    if (!data.active || !data.sorted || !data.bindless || data.itemCount == 0 || !input.valid() || !visible.valid() ||
        !drawRecords.valid() || !count.valid() || !sortedVisible.valid() || !sortedIndirect.valid() ||
        !m_gpuSortParamsUniform.valid()) {
        return false;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::GpuDrivenTransparentSort, 0, 0});
    if (!program.valid()) {
        return false;
    }

    const Vec4 params(static_cast<float>(data.itemCount), 0.0f, 0.0f, 0.0f);
    const uint32_t groups = (data.itemCount + 63u) / 64u;
    RenderGraphBuilder pass = graph.addComputePass("GPU-Driven Transparent Sort");
    pass.readBuffer(input)
        .readBuffer(visible)
        .readBuffer(drawRecords)
        .readBuffer(count)
        .writeBuffer(sortedVisible)
        .writeBuffer(sortedIndirect)
        .allowCulling(false);
    pass.setRenderFunc([this, program, params, groups, input, visible, drawRecords, count, sortedVisible,
                        sortedIndirect](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, 1, 1);
        encoder.setViewFrameBuffer(view, {});
        encoder.setUniform(m_gpuSortParamsUniform, &params.x, 1);
        encoder.setStorageBuffer(1, context.buffer(input), bgfx::Access::Read);
        encoder.setStorageBuffer(2, context.buffer(visible), bgfx::Access::Read);
        encoder.setStorageBuffer(3, context.buffer(count), bgfx::Access::Read);
        encoder.setStorageBuffer(4, context.buffer(drawRecords), bgfx::Access::Read);
        encoder.setStorageBuffer(5, context.buffer(sortedVisible), bgfx::Access::Write);
        encoder.setStorageBuffer(6, context.buffer(sortedIndirect), bgfx::Access::Write);
        encoder.dispatch(view, program, groups, 1, 1);
    });
    return true;
}

void ForwardRenderer::addGpuDrivenCullingPasses(RenderGraph& graph, const FramePassResources& resources) {
    m_gpuDrivenTransparentSortActive = false;
    if (!m_depthPyramidMaxComputeActive || !resources.hiZDepthPyramid.valid() || !m_gpuDrivenParamsUniform.valid() ||
        !m_gpuDrivenCullModeUniform.valid()) {
        releaseGpuDrivenDrawData(m_gpuDrivenForward);
        releaseGpuDrivenDrawData(m_gpuDrivenGbuffer);
        releaseGpuDrivenDrawData(m_gpuDrivenTransparent);
        releaseGpuDrivenDrawData(m_gpuDrivenPrepass);
        releaseGpuDrivenDrawData(m_gpuDrivenPrepassSecond);
        return;
    }
    if (!m_shaderLibrary.program(shader::ProgramKey{shader::PassId::GpuDrivenCull, 0, 0}).valid()) {
        releaseGpuDrivenDrawData(m_gpuDrivenForward);
        releaseGpuDrivenDrawData(m_gpuDrivenGbuffer);
        releaseGpuDrivenDrawData(m_gpuDrivenTransparent);
        releaseGpuDrivenDrawData(m_gpuDrivenPrepass);
        releaseGpuDrivenDrawData(m_gpuDrivenPrepassSecond);
        return;
    }

    addGpuDrivenCullingPass(
        graph, m_gpuDrivenForward, resources.gpuDrivenForwardInput, resources.gpuDrivenForwardBatches,
        resources.gpuDrivenForwardVisible, resources.gpuDrivenForwardIndirect, resources.gpuDrivenForwardDrawRecords,
        resources.gpuDrivenForwardCount, resources.hiZDepthPyramid, {}, "GPU-Driven Forward Culling", false);
    addGpuDrivenCullingPass(
        graph, m_gpuDrivenGbuffer, resources.gpuDrivenGbufferInput, resources.gpuDrivenGbufferBatches,
        resources.gpuDrivenGbufferVisible, resources.gpuDrivenGbufferIndirect, resources.gpuDrivenGbufferDrawRecords,
        resources.gpuDrivenGbufferCount, resources.hiZDepthPyramid, {}, "GPU-Driven GBuffer Culling", false);
    addGpuDrivenCullingPass(graph, m_gpuDrivenTransparent, resources.gpuDrivenTransparentInput,
                            resources.gpuDrivenTransparentBatches, resources.gpuDrivenTransparentVisible,
                            resources.gpuDrivenTransparentIndirect, resources.gpuDrivenTransparentDrawRecords,
                            resources.gpuDrivenTransparentCount, resources.hiZDepthPyramid, {},
                            "GPU-Driven Transparent Culling", false);
    if (m_gpuDrivenTransparent.sorted) {
        m_gpuDrivenTransparentSortActive = addGpuDrivenTransparentSortPass(
            graph, m_gpuDrivenTransparent, resources.gpuDrivenTransparentInput, resources.gpuDrivenTransparentVisible,
            resources.gpuDrivenTransparentDrawRecords, resources.gpuDrivenTransparentCount,
            resources.gpuDrivenTransparentSortedVisible, resources.gpuDrivenTransparentSortedIndirect);
    }
}

void ForwardRenderer::addSkyPass(RenderGraph& graph, RenderGraphTextureHandle color,
                                 RenderGraphTextureHandle environment) {
    if (!m_skyManager.valid() || !color.valid() || !environment.valid()) {
        return;
    }

    RenderGraphBuilder pass = graph.addRasterPass("Sky");
    pass.setColorAttachment(color);
    pass.readTexture(environment);
    pass.setRenderFunc([this, environment](RenderGraphContext& context) {
        renderSkyPass(context.encoder(), context.viewId(), context.frameBuffer(), context.texture(environment));
    });
}

RenderGraphTextureHandle ForwardRenderer::addVolumetricFogPass(RenderGraph& graph, const FramePassResources& resources,
                                                               RenderGraphTextureHandle color,
                                                               const RenderScene& scene) {
    if (!m_volumetricFogActive || !color.valid() || !resources.depth.valid() || !resources.fullscreen.valid() ||
        !m_fogSourceSampler.valid() || !m_fogHistorySampler.valid() || !m_fogLowResSampler.valid()) {
        return {};
    }

    const gfx::ProgramHandle compositeProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::VolumetricFogComposite, 0, 0});
    if (!compositeProgram.valid()) {
        if (!m_volumetricFogLogged) {
            HBG_LOGW("volumetric fog: shader program is unavailable");
            m_volumetricFogLogged = true;
        }
        return {};
    }

    const uint16_t renderWidth = m_viewState.renderWidth();
    const uint16_t renderHeight = m_viewState.renderHeight();
    if (renderWidth == 0 || renderHeight == 0) {
        return {};
    }

    const float resolutionScale = std::clamp(m_volumetricFogSettings.resolutionScale, 0.25f, 1.0f);
    const uint16_t fogWidth = static_cast<uint16_t>(
        std::max(1, static_cast<int>(std::lround(static_cast<float>(renderWidth) * resolutionScale))));
    const uint16_t fogHeight = static_cast<uint16_t>(
        std::max(1, static_cast<int>(std::lround(static_cast<float>(renderHeight) * resolutionScale))));
    const bool vBufferReady = ensureVolumetricFogVBuffer();
    if (m_volumetricFogSettings.vBuffer && !vBufferReady && !m_volumetricFogSettings.vBufferFallbackScreenSpace) {
        if (!m_volumetricFogLogged) {
            HBG_LOGW("volumetric fog: VBuffer unavailable and screen-space fallback is disabled");
            m_volumetricFogLogged = true;
        }
        return {};
    }
    if (!ensureVolumetricFogHistory(fogWidth, fogHeight)) {
        if (!m_volumetricFogLogged) {
            HBG_LOGW("volumetric fog: history resources are unavailable");
            m_volumetricFogLogged = true;
        }
        return {};
    }

    if (!m_viewState.historyValid()) {
        m_fogHistoryValid = false;
    }

    const GpuLightData& lightData = m_lightBuilder.data();
    const uint32_t localLightCount =
        lightData.lightCount > lightData.directionalCount ? lightData.lightCount - lightData.directionalCount : 0u;
    const bool hasFogLocalLights =
        lightData.punctualCount > 0 || (m_volumetricFogSettings.areaLights && lightData.areaCount > 0);
    const bool punctualLights =
        m_volumetricFogSettings.punctualLights && m_lightDataTexture.valid() && hasFogLocalLights;
    const bool useCluster = punctualLights && m_lightClusterEnabled && m_clusterUniforms.depthParams.w > 0.5f;
    const bool fogTexturePath = !m_gpuLightListBufferActive;
    const gfx::ProgramHandle raymarchProgram = lightListProgram(shader::PassId::VolumetricFog, 0);
    if (!raymarchProgram.valid()) {
        if (!m_volumetricFogLogged) {
            HBG_LOGW("volumetric fog: light-list shader variant is unavailable");
            m_volumetricFogLogged = true;
        }
        return {};
    }
    const RenderGraphTextureHandle punctualLightList = useCluster ? resources.clusterLightList : resources.lightList;
    const RenderGraphBufferHandle punctualLightBuffer =
        useCluster ? resources.lightClusterBuffer : resources.lightFptlBuffer;
    const bool historyValid = m_fogHistoryValid && m_viewState.historyValid();
    if (!m_viewState.historyValid()) {
        m_fogVBufferFilteredHistoryValid = false;
    }
    const bool temporalActive = m_volumetricFogSettings.temporal && historyValid && resources.motionVector.valid();
    m_volumetricFogWidth = fogWidth;
    m_volumetricFogHeight = fogHeight;
    m_volumetricFogTemporalActive = temporalActive;
    m_volumetricFogPunctualLights =
        punctualLights ? std::min(localLightCount, m_volumetricFogSettings.maxPunctualLights) : 0;
    updateVolumetricFogUniforms(true, temporalActive, temporalActive, punctualLights, fogWidth, fogHeight);
    uint32_t localVolumeCount = 0;
    updateLocalFogUniforms(scene, localVolumeCount);
    m_volumetricFogLocalVolumes = localVolumeCount;
    m_volumetricFogLocalMasks = localVolumeCount > 0 ? m_localFogMaskCount : 0;
    m_fogUniforms.params3.w =
        (m_volumetricFogSettings.punctualShadows && resources.punctualShadow.valid() && resources.shadowContext.valid())
            ? 1.0f
            : 0.0f;
    m_fogUniforms.params5.z = useCluster ? 1.0f : 0.0f;
    if (m_dumpFog && !m_dumpFogLogged) {
        const bool vBufferFallback = m_fogVBufferActive &&
                                     m_volumetricFogSettings.vBufferDepthExtent <
                                         m_volumetricFogSettings.depthExtent;
        HBG_LOGI("fog dump: vbuffer={} active={} resolution={}x{}x{} extent={:.2f}/{:.2f} filtering={} "
                 "temporal={} history={} lights={} local_volumes={} steps={} scale={:.2f} fallback={} bytes={}",
                 m_volumetricFogSettings.vBuffer ? "true" : "false", m_fogVBufferActive ? "true" : "false",
                 m_fogVBufferWidth, m_fogVBufferHeight, m_fogVBufferDepth,
                 m_volumetricFogSettings.vBufferDepthExtent, m_volumetricFogSettings.depthExtent,
                 m_fogVBufferLightingFilteringActive ? "true" : "false",
                 m_volumetricFogSettings.vBufferTemporal ? "true" : "false",
                 m_fogVBufferFilteredHistoryValid ? "true" : "false", m_volumetricFogPunctualLights,
                 localVolumeCount, m_volumetricFogSettings.stepCount, m_volumetricFogSettings.resolutionScale,
                 vBufferFallback ? "true" : "false", m_fogVBufferBytes);
        m_dumpFogLogged = true;
    }

    const gfx::ProgramHandle voxelizationProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::FogVoxelization, 0, 0});
    if (m_fogVBufferActive && voxelizationProgram.valid()) {
        const uint32_t voxelWidth = m_fogVBufferWidth;
        const uint32_t voxelHeight = m_fogVBufferHeight;
        const uint32_t voxelDepth = m_fogVBufferDepth;
        const uint32_t groupsX = (voxelWidth + 7u) / 8u;
        const uint32_t groupsY = (voxelHeight + 7u) / 8u;
        const uint32_t groupsZ = (voxelDepth + 3u) / 4u;
        const RenderGraphTextureHandle vbuffer =
            graph.importTexture(m_fogVBuffer, "Volumetric Fog VBuffer");
        const RenderGraphTextureHandle surface =
            graph.importTexture(m_fogVBufferSurface, "Volumetric Fog VBuffer Surface");
        graph.addComputePass("Volumetric Fog Voxelization")
            .writeTexture(vbuffer)
            .writeTexture(surface)
            .allowCulling(false)
            .setRenderFunc([this, vbuffer, surface, resources, voxelizationProgram, groupsX, groupsY, groupsZ,
                            voxelWidth, voxelHeight, localVolumeCount](RenderGraphContext& context) {
                gfx::Encoder& encoder = context.encoder();
                const bgfx::ViewId view = context.viewId();
                encoder.setViewRect(view, 0, 0, static_cast<uint16_t>(voxelWidth),
                                    static_cast<uint16_t>(voxelHeight));
                encoder.setViewFrameBuffer(view, {});
                m_globalBinder.upload(m_globalUniforms);
                m_passBinder.upload(m_passUniforms);
                m_fogBinder.upload(m_fogUniforms);
                encoder.setImage(0, context.texture(vbuffer), 0, bgfx::Access::Write,
                                 gfx::TextureFormat::RGBA16F);
                encoder.setImage(1, context.texture(surface), 0, bgfx::Access::Write,
                                 gfx::TextureFormat::RGBA16F);
                if (resources.depth.valid() && m_depthSourceSampler.valid()) {
                    encoder.setTexture(5, m_depthSourceSampler, context.texture(resources.depth),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                }
                const gfx::TextureHandle normalTexture =
                    resources.normal.valid() ? context.texture(resources.normal) : m_fogVBufferNormalFallback;
                if (normalTexture.valid() && m_normalSampler.valid()) {
                    encoder.setTexture(6, m_normalSampler, normalTexture,
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                }
                if (localVolumeCount > 0) {
                    for (std::size_t index = 0; index < m_fogMaskSamplers.size(); ++index) {
                        if (!m_fogMaskSamplers[index].valid()) {
                            continue;
                        }
                        const bool used = index < m_localFogMaskCount && m_fogMaskTextures[index].valid();
                        const gfx::TextureHandle texture = used ? m_fogMaskTextures[index] : m_fogMaskFallback;
                        if (texture.valid()) {
                            encoder.setTexture(static_cast<uint8_t>(10 + index), m_fogMaskSamplers[index], texture,
                                               BGFX_SAMPLER_UVW_CLAMP);
                        }
                    }
                }
                encoder.dispatch(view, voxelizationProgram, groupsX, groupsY, groupsZ);
            });
        if (!m_fogVBufferVoxelizationLogged) {
            HBG_LOGI("volumetric fog: VBuffer voxelization dispatched {}x{}x{} ({}, {}, {})", voxelWidth,
                     voxelHeight, voxelDepth, groupsX, groupsY, groupsZ);
            m_fogVBufferVoxelizationLogged = true;
        }
    }

    const gfx::ProgramHandle lightingProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::VolumetricLighting, 0, 0});
    if (m_fogVBufferActive && lightingProgram.valid()) {
        const uint32_t voxelWidth = m_fogVBufferWidth;
        const uint32_t voxelHeight = m_fogVBufferHeight;
        const uint32_t voxelDepth = m_fogVBufferDepth;
        const uint32_t groupsX = (voxelWidth + 7u) / 8u;
        const uint32_t groupsY = (voxelHeight + 7u) / 8u;
        const uint32_t groupsZ = (voxelDepth + 3u) / 4u;
        const RenderGraphTextureHandle density =
            graph.importTexture(m_fogVBuffer, "Volumetric Fog VBuffer Density");
        const RenderGraphTextureHandle lighting =
            graph.importTexture(m_fogVBufferLighting, "Volumetric Fog VBuffer Lighting");
        const RenderGraphTextureHandle lightCount =
            graph.importTexture(m_fogVBufferLightCount, "Volumetric Fog VBuffer Light Count");
        graph.addComputePass("Volumetric Fog Lighting")
            .readTexture(density)
            .writeTexture(lighting)
            .writeTexture(lightCount)
            .allowCulling(false)
            .setRenderFunc([this, density, lighting, lightCount, lightingProgram, groupsX, groupsY, groupsZ,
                            voxelWidth, voxelHeight, resources](RenderGraphContext& context) {
                gfx::Encoder& encoder = context.encoder();
                const bgfx::ViewId view = context.viewId();
                encoder.setViewRect(view, 0, 0, static_cast<uint16_t>(voxelWidth),
                                    static_cast<uint16_t>(voxelHeight));
                encoder.setViewFrameBuffer(view, {});
                m_globalBinder.upload(m_globalUniforms);
                m_passBinder.upload(m_passUniforms);
                m_environmentBinder.upload(m_environmentUniforms);
                m_fogBinder.upload(m_fogUniforms);
                encoder.setImage(0, context.texture(density), 0, bgfx::Access::Read,
                                 gfx::TextureFormat::RGBA16F);
                encoder.setImage(1, context.texture(lighting), 0, bgfx::Access::Write,
                                 gfx::TextureFormat::RGBA16F);
                encoder.setImage(2, context.texture(lightCount), 0, bgfx::Access::Write,
                                 gfx::TextureFormat::RGBA16F);
                if (m_lightDataTexture.valid() && m_lightDataSampler.valid()) {
                    encoder.setTexture(5, m_lightDataSampler, m_lightDataTexture,
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                }
                if (resources.directionalShadow.valid() && m_shadowSampler.valid()) {
                    encoder.setTexture(6, m_shadowSampler, context.texture(resources.directionalShadow),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                }
                if (resources.punctualShadow.valid() && m_shadowPunctualSampler.valid()) {
                    encoder.setTexture(9, m_shadowPunctualSampler, context.texture(resources.punctualShadow),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                }
                if (resources.shadowContext.valid()) {
                    encoder.setStorageBuffer(8, context.buffer(resources.shadowContext), bgfx::Access::Read);
                }
                encoder.dispatch(view, lightingProgram, groupsX, groupsY, groupsZ);
            });
        if (!m_fogVBufferLightingLogged) {
            HBG_LOGI("volumetric fog: VBuffer lighting dispatched {}x{}x{} ({}, {}, {})", voxelWidth,
                     voxelHeight, voxelDepth, groupsX, groupsY, groupsZ);
            m_fogVBufferLightingLogged = true;
        }
    }

    const gfx::ProgramHandle filteringProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::VolumetricLightingFiltering, 0, 0});
    if (m_fogVBufferActive && m_fogVBufferLightingFilteringActive && filteringProgram.valid()) {
        const uint32_t voxelWidth = m_fogVBufferWidth;
        const uint32_t voxelHeight = m_fogVBufferHeight;
        const uint32_t voxelDepth = m_fogVBufferDepth;
        const uint32_t groupsX = (voxelWidth + 7u) / 8u;
        const uint32_t groupsY = (voxelHeight + 7u) / 8u;
        const uint32_t groupsZ = (voxelDepth + 3u) / 4u;
        const RenderGraphTextureHandle lightingSource =
            graph.importTexture(m_fogVBufferLighting, "Volumetric Fog Lighting Source");
        const RenderGraphTextureHandle lightingFiltered =
            graph.importTexture(m_fogVBufferLightingFiltered, "Volumetric Fog Lighting Filtered");
        const RenderGraphTextureHandle lightingHistory =
            graph.importTexture(m_fogVBufferLightingFilteredHistory, "Volumetric Fog Lighting History");
        const RenderGraphTextureHandle surface =
            graph.importTexture(m_fogVBufferSurface, "Volumetric Fog VBuffer Surface");
        const RenderGraphTextureHandle surfaceHistory =
            graph.importTexture(m_fogVBufferSurfaceHistory, "Volumetric Fog VBuffer Surface History");
        graph.addComputePass("Volumetric Fog Lighting Filtering")
            .readTexture(lightingSource)
            .readTexture(lightingHistory)
            .readTexture(surface)
            .readTexture(surfaceHistory)
            .writeTexture(lightingFiltered)
            .allowCulling(false)
            .setRenderFunc([this, lightingSource, lightingHistory, lightingFiltered, surface, surfaceHistory,
                            filteringProgram, groupsX, groupsY, groupsZ, voxelWidth, voxelHeight](
                               RenderGraphContext& context) {
                gfx::Encoder& encoder = context.encoder();
                const bgfx::ViewId view = context.viewId();
                encoder.setViewRect(view, 0, 0, static_cast<uint16_t>(voxelWidth),
                                    static_cast<uint16_t>(voxelHeight));
                encoder.setViewFrameBuffer(view, {});
                m_globalBinder.upload(m_globalUniforms);
                m_fogBinder.upload(m_fogUniforms);
                encoder.setImage(0, context.texture(lightingSource), 0, bgfx::Access::Read,
                                 gfx::TextureFormat::RGBA16F);
                encoder.setImage(1, context.texture(lightingFiltered), 0, bgfx::Access::Write,
                                 gfx::TextureFormat::RGBA16F);
                if (m_fogVBufferHistorySampler.valid()) {
                    encoder.setTexture(2, m_fogVBufferHistorySampler, context.texture(lightingHistory),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                }
                if (m_fogVBufferSurfaceSampler.valid()) {
                    encoder.setTexture(3, m_fogVBufferSurfaceSampler, context.texture(surface),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                }
                if (m_fogVBufferSurfaceHistorySampler.valid()) {
                    encoder.setTexture(4, m_fogVBufferSurfaceHistorySampler, context.texture(surfaceHistory),
                                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                }
                encoder.dispatch(view, filteringProgram, groupsX, groupsY, groupsZ);
            });
        if (!m_fogVBufferLightingFilteringLogged) {
            HBG_LOGI("volumetric fog: VBuffer lighting filtering dispatched {}x{}x{} ({}, {}, {})", voxelWidth,
                     voxelHeight, voxelDepth, groupsX, groupsY, groupsZ);
            m_fogVBufferLightingFilteringLogged = true;
        }
    }

    const uint32_t previousIndex = m_fogHistoryIndex;
    const uint32_t nextIndex = previousIndex ^ 1u;
    const RenderGraphTextureHandle previous =
        graph.importTexture(m_fogHistoryTextures[previousIndex], "Volumetric Fog History Previous");
    const RenderGraphTextureHandle next =
        graph.importTexture(m_fogHistoryTextures[nextIndex], "Volumetric Fog History");
    const bool readHistory = temporalActive && m_fogHistoryTextures[previousIndex].valid();

    RenderGraphBuilder raymarch = graph.addRasterPass("Volumetric Fog Raymarch");
    raymarch.setColorAttachment(next);
    raymarch.readTexture(resources.depth);
    if (readHistory) {
        raymarch.readTexture(previous);
    }
    if (temporalActive) {
        raymarch.readTexture(resources.motionVector);
    }
    if (punctualLights) {
        raymarch.readTexture(resources.lightData);
        if (!fogTexturePath && punctualLightBuffer.valid()) {
            raymarch.readBuffer(punctualLightBuffer);
        } else if (punctualLightList.valid()) {
            raymarch.readTexture(punctualLightList);
        }
    }
    if (resources.directionalShadow.valid()) {
        raymarch.readTexture(resources.directionalShadow);
    }
    if (resources.punctualShadow.valid()) {
        raymarch.readTexture(resources.punctualShadow);
    }
    if (resources.shadowContext.valid()) {
        raymarch.readBuffer(resources.shadowContext);
    }
    raymarch.readBuffer(resources.fullscreen);
    RenderGraphTextureHandle vbufferSample{};
    const bool useVBuffer = m_fogVBufferActive && m_fogVBufferSampler.valid();
    if (useVBuffer) {
        const gfx::TextureHandle vbufferTexture =
            m_fogVBufferLightingFilteringActive ? m_fogVBufferLightingFiltered : m_fogVBufferLighting;
        vbufferSample = graph.importTexture(vbufferTexture, "Volumetric Fog VBuffer Sample");
        raymarch.readTexture(vbufferSample);
    }
    raymarch.setViewSize(fogWidth, fogHeight);
    raymarch.allowCulling(false);
    raymarch.setRenderFunc([this, resources, previous, next, readHistory, temporalActive, punctualLights, useCluster,
                            fogTexturePath, localVolumeCount, fogWidth, fogHeight, useVBuffer, vbufferSample,
                            raymarchProgram](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, fogWidth, fogHeight);
        encoder.setViewFrameBuffer(view, context.frameBuffer());
        encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x000000ff, 1.0f, 0);
        encoder.touch(view);
        encoder.setState(gfx::state::kFullscreen);
        m_globalBinder.upload(m_globalUniforms);
        m_passBinder.upload(m_passUniforms);
        m_clusterBinder.upload(m_clusterUniforms);
        m_environmentBinder.upload(m_environmentUniforms);
        m_fogBinder.upload(m_fogUniforms);
        encoder.setTexture(2, m_depthSourceSampler, context.texture(resources.depth),
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        if (temporalActive && resources.motionVector.valid() && m_motionVectorSampler.valid()) {
            encoder.setTexture(3, m_motionVectorSampler, context.texture(resources.motionVector),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        }
        if (readHistory && m_fogHistorySampler.valid()) {
            encoder.setTexture(4, m_fogHistorySampler, context.texture(previous), BGFX_SAMPLER_UVW_CLAMP);
        }
        if (useVBuffer && vbufferSample.valid() && m_fogVBufferSampler.valid()) {
            encoder.setTexture(14, m_fogVBufferSampler, context.texture(vbufferSample),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        }
        if (punctualLights && resources.lightData.valid() && m_lightDataSampler.valid()) {
            encoder.setTexture(5, m_lightDataSampler, context.texture(resources.lightData),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        }
        if (resources.directionalShadow.valid() && m_shadowSampler.valid()) {
            encoder.setTexture(6, m_shadowSampler, context.texture(resources.directionalShadow),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        }
        if (punctualLights) {
            if (fogTexturePath) {
                bindLightListTexture(encoder, useCluster);
            } else {
                bindLightList(encoder, useCluster);
            }
        }
        if (resources.shadowContext.valid()) {
            encoder.setStorageBuffer(8, context.buffer(resources.shadowContext), bgfx::Access::Read);
        }
        if (resources.punctualShadow.valid() && m_shadowPunctualSampler.valid()) {
            encoder.setTexture(9, m_shadowPunctualSampler, context.texture(resources.punctualShadow),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        }
        if (localVolumeCount > 0) {
            for (std::size_t index = 0; index < m_fogMaskSamplers.size(); ++index) {
                if (!m_fogMaskSamplers[index].valid()) {
                    continue;
                }
                const bool used = index < m_localFogMaskCount && m_fogMaskTextures[index].valid();
                const gfx::TextureHandle texture = used ? m_fogMaskTextures[index] : m_fogMaskFallback;
                if (texture.valid()) {
                    encoder.setTexture(static_cast<uint8_t>(10 + index), m_fogMaskSamplers[index], texture,
                                       BGFX_SAMPLER_UVW_CLAMP);
                }
            }
        }
        encoder.setVertexBuffer(0, context.buffer(resources.fullscreen));
        encoder.submit(view, raymarchProgram);
    });

    gfx::TextureDesc desc;
    desc.width = renderWidth;
    desc.height = renderHeight;
    desc.format = selectHdrFormat();
    desc.renderTarget = true;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    desc.name = "atmosphere.volumetricFog.composite";
    const RenderGraphTextureHandle output = graph.createTexture(desc, "Volumetric Fog Composite");

    RenderGraphBuilder composite = graph.addRasterPass("Volumetric Fog Composite");
    composite.setColorAttachment(output);
    composite.readTexture(color);
    composite.readTexture(next);
    composite.readTexture(resources.depth);
    composite.readBuffer(resources.fullscreen);
    composite.setViewSize(renderWidth, renderHeight);
    composite.allowCulling(false);
    composite.setRenderFunc(
        [this, color, next, resources, renderWidth, renderHeight, compositeProgram](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            const bgfx::ViewId view = context.viewId();
            encoder.setViewRect(view, 0, 0, renderWidth, renderHeight);
            encoder.setViewFrameBuffer(view, context.frameBuffer());
            encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x000000ff, 1.0f, 0);
            encoder.touch(view);
            encoder.setState(gfx::state::kFullscreen);
            m_globalBinder.upload(m_globalUniforms);
            m_fogBinder.upload(m_fogUniforms);
            encoder.setTexture(0, m_fogSourceSampler, context.texture(color), BGFX_SAMPLER_UVW_CLAMP);
            encoder.setTexture(1, m_fogLowResSampler, context.texture(next), BGFX_SAMPLER_UVW_CLAMP);
            encoder.setTexture(2, m_depthSourceSampler, context.texture(resources.depth),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setVertexBuffer(0, context.buffer(resources.fullscreen));
            encoder.submit(view, compositeProgram);
        });

    m_fogHistoryIndex = nextIndex;
    m_fogHistoryValid = true;
    ++m_fogHistoryFrame;
    if (m_fogVBufferActive && m_fogVBufferLightingFilteringActive) {
        std::swap(m_fogVBufferLightingFiltered, m_fogVBufferLightingFilteredHistory);
        std::swap(m_fogVBufferSurface, m_fogVBufferSurfaceHistory);
        m_fogVBufferFilteredHistoryValid = true;
    }
    return output;
}

RenderGraphTextureHandle ForwardRenderer::addWaterAbsorptionPass(RenderGraph& graph,
                                                                 const FramePassResources& resources,
                                                                 RenderGraphTextureHandle color,
                                                                 const RenderScene& scene) {
    if (!scene.water.active() || !color.valid() || !resources.depth.valid() || !resources.fullscreen.valid() ||
        !m_fullscreenVertexBuffer.valid() || !m_bakedIndirectSampler.valid() ||
        !m_refractionSourceDepthSampler.valid() || !m_bakedGICompositeModeUniform.valid() ||
        !m_waterParamsUniform.valid() || !m_waterExtinctionUniform.valid() || !m_waterScatteringUniform.valid() ||
        !m_waterSurfaceFadeUniform.valid() || !m_waterWindUniform.valid() || !m_waterCausticsUniform.valid() ||
        !m_waterFoamUniform.valid() || !m_waterFoamColorUniform.valid() || !m_waterFoam2Uniform.valid() ||
        !m_waterFoamSampler.valid() || !m_waterFoamFallback.valid() || !m_waterFoamMaskUniform.valid() ||
        !m_waterFoamMaskSampler.valid() || !m_waterFoamMaskFallback.valid() || !m_waterMaskUniform.valid() ||
        !m_waterMaskRemapUniform.valid() || !m_waterMaskSampler.valid() || !m_waterMaskFallback.valid() ||
        !m_waterLargeCurrentUniform.valid() || !m_waterLargeCurrentParamsUniform.valid() ||
        !m_waterLargeCurrentSampler.valid() || !m_waterLargeCurrentFallback.valid() ||
        !m_waterRipplesCurrentUniform.valid() || !m_waterRipplesCurrentParamsUniform.valid() ||
        !m_waterRipplesCurrentSampler.valid() || !m_waterCurrentUniform.valid() ||
        !m_waterCurrentDecalUniform.valid() || !m_waterBandsUniform.valid() ||
        !m_waterBandFadeUniform.valid() || !m_waterBandFade2Uniform.valid()) {
        return {};
    }

    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGIForwardComposite, 0, 0});
    if (!program.valid()) {
        return {};
    }

    const uint16_t renderWidth = m_viewState.renderWidth();
    const uint16_t renderHeight = m_viewState.renderHeight();
    if (renderWidth == 0 || renderHeight == 0) {
        return {};
    }

    const Vec3 extinction = scene.water.underWaterExtinction();
    constexpr float kDegreesToRadians = 3.14159265358979323846f / 180.0f;
    const float largeOrientation = scene.water.surfaceLargeOrientation * kDegreesToRadians;
    const float ripplesOrientationDegrees =
        scene.water.surfaceRipplesOrientationInherit ? scene.water.surfaceLargeOrientation
                                                     : scene.water.surfaceRipplesOrientation;
    const float ripplesOrientation = ripplesOrientationDegrees * kDegreesToRadians;
    const Vec4 waterParams(scene.water.height, scene.water.absorptionDistanceMultiplier,
                           scene.water.surfaceRipples ? 1.0f : 0.0f, largeOrientation);
    const Vec4 waterExtinction(extinction.x, extinction.y, extinction.z, 0.0f);
    const Vec3 scatteringColor =
        scene.water.scatteringColorEnabled
            ? evaluateWaterScatteringColor(scene.water, m_environmentUniforms, m_passUniforms.lightColor,
                                           m_passUniforms.lightDirection)
            : scene.water.underwaterColor;
    const Vec4 waterScattering(scatteringColor.x, scatteringColor.y, scatteringColor.z, 0.0f);
    const Vec4 waterSurface(scene.water.surfaceActive() ? 1.0f : 0.0f, scene.water.surfaceSmoothness,
                            scene.water.surfaceOpacity, scene.water.surfaceReflection);
    // River flow direction is packed into unused alpha slots; the shader only
    // reads these components on the River branch.
    const Vec4 waterSurfaceColor(scene.water.surfaceColor.x, scene.water.surfaceColor.y, scene.water.surfaceColor.z,
                                 scene.water.surfaceCurrentDirection.x);
    const Vec4 waterSurfaceWave(scene.water.surfaceWaveScale, scene.water.surfaceWaveSpeed,
                                scene.water.surfaceNormalStrength,
                                static_cast<float>(scene.water.surfaceType));
    const Vec4 waterSurfaceRefraction(scene.water.surfaceRefraction, scene.water.surfaceMaxRefractionDistance,
                                      scene.water.surfaceRepetitionSize, scene.water.surfaceCurrentSpeed);
    const Vec4 waterSurfaceFade(scene.water.surfaceEndSmoothness, scene.water.surfaceSmoothnessFadeStart,
                                scene.water.surfaceSmoothnessFadeDistance,
                                scene.water.surfaceEnvPerceptualRoughness());
    const Vec4 waterWind(scene.water.surfaceRipplesWindSpeed, scene.water.surfaceLargeWindAmplitude(),
                         scene.water.surfaceLargeChaosAmount(), scene.water.surfaceRipplesChaosAmount());
    const Vec4 waterCurrent(scene.water.surfaceLargeCurrentSpeedValue(),
                            scene.water.surfaceRipplesCurrentSpeedValue(),
                            scene.water.surfaceLargeCurrentSpeedSpecified ? 1.0f : 0.0f,
                            scene.water.surfaceRipplesCurrentSpeedSpecified ? 1.0f : 0.0f);
    const bool currentDecalEnabled = scene.water.surfaceCurrentDecalEnabled;
    Decal currentDecal;
    currentDecal.position = scene.water.surfaceCurrentDecalPosition;
    currentDecal.rotation = scene.water.surfaceCurrentDecalRotation;
    currentDecal.size = scene.water.surfaceCurrentDecalSize;
    const Mat4 currentDecalWorldToDecal =
        currentDecalEnabled ? decalWorldToDecal(currentDecal) : Mat4::identity();
    const Vec4 waterBands(scene.water.surfaceLargeBand1Multiplier,
                          scene.water.surfaceOceanThreeBand ? 1.0f : 0.0f,
                          scene.water.surfaceLargeBand1SizeRatio, 0.0f);
    const Vec4 waterBandFade(scene.water.surfaceLargeBand0FadeStart,
                             scene.water.surfaceLargeBand0FadeDistance,
                             scene.water.surfaceLargeBand1FadeStart,
                             scene.water.surfaceLargeBand1FadeDistance);
    const Vec4 waterBandFade2(scene.water.surfaceRipplesFadeStart,
                              scene.water.surfaceRipplesFadeDistance, 0.0f, 0.0f);
    const Vec4 waterCaustics(scene.water.causticsEnabled ? 1.0f : 0.0f, scene.water.causticsIntensity,
                             scene.water.causticsTilingFactor, scene.water.surfaceCurrentDirection.y);
    const bool foamActive = scene.water.surfaceFoamActive();
    const Vec4 waterFoam(foamActive ? 1.0f : 0.0f, scene.water.surfaceSimulationFoamAmount,
                          scene.water.surfaceFoamSmoothness, scene.water.surfaceFoamWindAttenuation());
    const Vec4 waterFoamColor(scene.water.surfaceFoamColor.x, scene.water.surfaceFoamColor.y,
                              scene.water.surfaceFoamColor.z, ripplesOrientation);
    const float foamTiling = foamActive && m_waterFoamTexture.valid()
                                 ? scene.water.surfaceFoamTextureTiling
                                 : 0.0f;
    const Vec4 waterFoam2(foamTiling, scene.water.surfaceFoamCurrentInfluence,
                          scene.water.surfaceFoamCurrentDirection.x, scene.water.surfaceFoamCurrentDirection.y);
    const bool foamMaskEnabled = foamActive && m_waterFoamMaskTexture.valid() &&
                                 scene.water.surfaceFoamMaskExtent.x > 0.0f &&
                                 scene.water.surfaceFoamMaskExtent.y > 0.0f;
    const float foamMaskScaleX =
        foamMaskEnabled ? 1.0f / scene.water.surfaceFoamMaskExtent.x : 0.0f;
    const float foamMaskScaleY =
        foamMaskEnabled ? 1.0f / scene.water.surfaceFoamMaskExtent.y : 0.0f;
    const Vec4 waterFoamMask(foamMaskScaleX, foamMaskScaleY, scene.water.surfaceFoamMaskOffset.x,
                             scene.water.surfaceFoamMaskOffset.y);
    const bool waterMaskEnabled = scene.water.surfaceActive() && m_waterMaskTexture.valid();
    const Vec4 waterMask(waterMaskEnabled ? 1.0f / scene.water.surfaceWaterMaskExtent.x : 0.0f,
                         waterMaskEnabled ? 1.0f / scene.water.surfaceWaterMaskExtent.y : 0.0f,
                         scene.water.surfaceWaterMaskOffset.x, scene.water.surfaceWaterMaskOffset.y);
    const Vec4 waterMaskRemap(scene.water.surfaceWaterMaskRemap.x,
                              scene.water.surfaceWaterMaskRemap.y - scene.water.surfaceWaterMaskRemap.x,
                              waterMaskEnabled ? 1.0f : 0.0f, 0.0f);
    const bool largeCurrentEnabled =
        scene.water.surfaceActive() && m_waterLargeCurrentTexture.valid() &&
        scene.water.surfaceLargeCurrentMapInfluence > 0.0f;
    const Vec4 waterLargeCurrent(
        largeCurrentEnabled ? 1.0f / scene.water.surfaceLargeCurrentRegionExtent.x : 0.0f,
        largeCurrentEnabled ? 1.0f / scene.water.surfaceLargeCurrentRegionExtent.y : 0.0f,
        scene.water.surfaceLargeCurrentRegionOffset.x, scene.water.surfaceLargeCurrentRegionOffset.y);
    const Vec4 waterLargeCurrentParams(scene.water.surfaceLargeCurrentMapInfluence,
                                       largeCurrentEnabled ? 1.0f : 0.0f,
                                       currentDecalEnabled ? 1.0f : 0.0f, 0.0f);
    const bool ripplesCurrentEnabled =
        scene.water.surfaceActive() && scene.water.surfaceType != WaterSurfaceType::Pool &&
        m_waterRipplesCurrentTexture.valid() && scene.water.surfaceRipplesCurrentMapInfluence > 0.0f;
    const Vec4 waterRipplesCurrent(
        ripplesCurrentEnabled ? 1.0f / scene.water.surfaceRipplesCurrentRegionExtent.x : 0.0f,
        ripplesCurrentEnabled ? 1.0f / scene.water.surfaceRipplesCurrentRegionExtent.y : 0.0f,
        scene.water.surfaceRipplesCurrentRegionOffset.x, scene.water.surfaceRipplesCurrentRegionOffset.y);
    const Vec4 waterRipplesCurrentParams(scene.water.surfaceRipplesCurrentMapInfluence,
                                         ripplesCurrentEnabled ? 1.0f : 0.0f,
                                         currentDecalEnabled ? 1.0f : 0.0f, 0.0f);

    gfx::TextureDesc desc;
    desc.width = renderWidth;
    desc.height = renderHeight;
    desc.format = selectHdrFormat();
    desc.renderTarget = true;
    desc.flags = BGFX_SAMPLER_UVW_CLAMP;
    desc.name = "water.absorption";
    const RenderGraphTextureHandle output = graph.createTexture(desc, "Water Absorption");

    RenderGraphBuilder pass = graph.addRasterPass("Water Absorption");
    pass.setColorAttachment(output);
    pass.readTexture(color);
    pass.readTexture(resources.depth);
    if (resources.environment.valid()) {
        pass.readTexture(resources.environment);
    }
    pass.readBuffer(resources.fullscreen);
    pass.setViewSize(renderWidth, renderHeight);
    pass.allowCulling(false);
    pass.setRenderFunc([this, color, depth = resources.depth, environment = resources.environment,
                        fullscreen = resources.fullscreen, program, waterParams, waterExtinction, waterScattering,
                        waterSurface, waterSurfaceColor, waterSurfaceWave, waterSurfaceRefraction, waterSurfaceFade,
                        waterWind, waterCurrent, currentDecalWorldToDecal, waterBands, waterBandFade,
                        waterBandFade2, waterCaustics, waterFoam, waterFoamColor,
                        waterFoam2, waterFoamMask, waterMask,
                        waterMaskRemap, waterLargeCurrent, waterLargeCurrentParams, waterRipplesCurrent,
                        waterRipplesCurrentParams, renderWidth,
                        renderHeight](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        const bgfx::ViewId view = context.viewId();
        encoder.setViewRect(view, 0, 0, renderWidth, renderHeight);
        encoder.setViewFrameBuffer(view, context.frameBuffer());
        encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x000000ff, 1.0f, 0);
        encoder.touch(view);
        encoder.setState(gfx::state::kFullscreen);
        m_globalBinder.upload(m_globalUniforms);
        const Vec4 mode(7.0f, 0.0f, 0.0f, 0.0f);
        encoder.setUniform(m_bakedGICompositeModeUniform, &mode, 1);
        encoder.setUniform(m_waterParamsUniform, &waterParams, 1);
        encoder.setUniform(m_waterExtinctionUniform, &waterExtinction, 1);
        encoder.setUniform(m_waterScatteringUniform, &waterScattering, 1);
        encoder.setUniform(m_waterSurfaceUniform, &waterSurface, 1);
        encoder.setUniform(m_waterSurfaceColorUniform, &waterSurfaceColor, 1);
        encoder.setUniform(m_waterSurfaceWaveUniform, &waterSurfaceWave, 1);
        encoder.setUniform(m_waterSurfaceRefractionUniform, &waterSurfaceRefraction, 1);
        encoder.setUniform(m_waterSurfaceFadeUniform, &waterSurfaceFade, 1);
        encoder.setUniform(m_waterWindUniform, &waterWind, 1);
        encoder.setUniform(m_waterCurrentUniform, &waterCurrent, 1);
        encoder.setUniform(m_waterCurrentDecalUniform, &currentDecalWorldToDecal, 1);
        encoder.setUniform(m_waterBandsUniform, &waterBands, 1);
        encoder.setUniform(m_waterBandFadeUniform, &waterBandFade, 1);
        encoder.setUniform(m_waterBandFade2Uniform, &waterBandFade2, 1);
        encoder.setUniform(m_waterCausticsUniform, &waterCaustics, 1);
        encoder.setUniform(m_waterFoamUniform, &waterFoam, 1);
        encoder.setUniform(m_waterFoamColorUniform, &waterFoamColor, 1);
        encoder.setUniform(m_waterFoam2Uniform, &waterFoam2, 1);
        encoder.setUniform(m_waterFoamMaskUniform, &waterFoamMask, 1);
        encoder.setUniform(m_waterMaskUniform, &waterMask, 1);
        encoder.setUniform(m_waterMaskRemapUniform, &waterMaskRemap, 1);
        encoder.setUniform(m_waterLargeCurrentUniform, &waterLargeCurrent, 1);
        encoder.setUniform(m_waterLargeCurrentParamsUniform, &waterLargeCurrentParams, 1);
        encoder.setUniform(m_waterRipplesCurrentUniform, &waterRipplesCurrent, 1);
        encoder.setUniform(m_waterRipplesCurrentParamsUniform, &waterRipplesCurrentParams, 1);
        m_environmentBinder.upload(m_environmentUniforms);
        m_probeBinder.upload(m_probeUniforms);
        const gfx::TextureHandle environmentTexture =
            environment.valid() ? context.texture(environment) : m_environmentFallback;
        encoder.setTexture(10, m_environmentSampler, environmentTexture, BGFX_SAMPLER_V_CLAMP);
        bindProbeTextures(encoder, false);
        encoder.setTexture(13, m_bakedIndirectSampler, context.texture(color), BGFX_SAMPLER_UVW_CLAMP);
        encoder.setTexture(0, m_refractionSourceDepthSampler, context.texture(depth),
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(12, m_waterFoamSampler,
                           m_waterFoamTexture.valid() ? m_waterFoamTexture : m_waterFoamFallback);
        encoder.setTexture(8, m_waterFoamMaskSampler,
                           m_waterFoamMaskTexture.valid() ? m_waterFoamMaskTexture : m_waterFoamMaskFallback,
                           BGFX_SAMPLER_UVW_CLAMP);
        encoder.setTexture(3, m_waterMaskSampler,
                           m_waterMaskTexture.valid() ? m_waterMaskTexture : m_waterMaskFallback,
                           BGFX_SAMPLER_UVW_CLAMP);
        encoder.setTexture(4, m_waterLargeCurrentSampler,
                           m_waterLargeCurrentTexture.valid() ? m_waterLargeCurrentTexture
                                                              : m_waterLargeCurrentFallback,
                           BGFX_SAMPLER_UVW_CLAMP);
        encoder.setTexture(5, m_waterRipplesCurrentSampler,
                           m_waterRipplesCurrentTexture.valid() ? m_waterRipplesCurrentTexture
                                                               : m_waterLargeCurrentFallback,
                           BGFX_SAMPLER_UVW_CLAMP);
        encoder.setVertexBuffer(0, context.buffer(fullscreen));
        encoder.submit(view, program);
    });

    return output;
}

void ForwardRenderer::addGBufferClearPass(RenderGraph& graph, const std::array<RenderGraphTextureHandle, 5>& gbuffer,
                                          RenderGraphTextureHandle depth, RenderGraphBufferHandle fullscreen) {
    if (!std::all_of(gbuffer.begin(), gbuffer.end(),
                     [](RenderGraphTextureHandle texture) { return texture.valid(); }) ||
        !depth.valid() || !fullscreen.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("GBuffer Clear");
    for (std::size_t index = 0; index < gbuffer.size(); ++index) {
        pass.setColorAttachment(gbuffer[index], static_cast<uint8_t>(index));
    }
    pass.readTexture(depth);
    pass.setDepthAttachment(depth);
    pass.readBuffer(fullscreen);
    pass.allowCulling(false);
    const gfx::ProgramHandle clearProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::GBufferClear, 0, 0});
    const bool useShader = clearProgram.valid();
    pass.setRenderFunc([this, useShader, fullscreen, clearProgram](RenderGraphContext& context) {
        renderGBufferClear(context.encoder(), context.viewId(), context.frameBuffer(), useShader);
        if (useShader) {
            context.encoder().setVertexBuffer(0, context.buffer(fullscreen));
            context.encoder().submit(context.viewId(), clearProgram);
        }
    });
}

void ForwardRenderer::addDecalPasses(RenderGraph& graph, const FramePassResources& resources,
                                     const RenderScene& scene) {
    if (!std::all_of(resources.decal.begin(), resources.decal.end(),
                     [](RenderGraphTextureHandle texture) { return texture.valid(); }) ||
        !resources.depth.valid() || !resources.depthPyramid.valid() || !resources.fullscreen.valid() ||
        scene.decals.empty()) {
        return;
    }

    RenderGraphBuilder clear = graph.addRasterPass("DBuffer Clear");
    for (std::size_t index = 0; index < resources.decal.size(); ++index) {
        clear.setColorAttachment(resources.decal[index], static_cast<uint8_t>(index));
    }
    clear.readBuffer(resources.fullscreen);
    clear.allowCulling(false);
    clear.setRenderFunc([this](RenderGraphContext& context) {
        renderDecalClear(context.encoder(), context.viewId(), context.frameBuffer());
    });

    for (std::size_t index = 0; index < scene.decals.size(); ++index) {
        if (!scene.decals[index].enabled) {
            continue;
        }
        RenderGraphBuilder pass = graph.addRasterPass("Decal " + scene.decals[index].name);
        for (std::size_t target = 0; target < resources.decal.size(); ++target) {
            pass.setColorAttachment(resources.decal[target], static_cast<uint8_t>(target));
        }
        pass.readTexture(resources.depthPyramid);
        pass.allowCulling(false);
        pass.setRenderFunc([this, &scene, index, resources](RenderGraphContext& context) {
            renderDecalPass(context.encoder(), context.viewId(), context.frameBuffer(), scene, index,
                            context.texture(resources.depthPyramid));
        });
    }
}

void ForwardRenderer::addGBufferPass(RenderGraph& graph, const FramePassResources& resources,
                                     const RenderScene& scene) {
    if (!m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects) || m_gbufferDrawList.empty() ||
        !resources.depth.valid()) {
        return;
    }
    if (!std::all_of(resources.gbuffer.begin(), resources.gbuffer.end(),
                     [](RenderGraphTextureHandle texture) { return texture.valid(); })) {
        return;
    }

    const bool decals = std::all_of(resources.decal.begin(), resources.decal.end(),
                                    [](RenderGraphTextureHandle texture) { return texture.valid(); });
    const bool gpuDriven = m_gpuDrivenGbuffer.active && resources.gpuDrivenGbufferVisible.valid() &&
                           resources.gpuDrivenGbufferIndirect.valid() && !decals;
    RenderGraphBuilder pass = graph.addRasterPass(decals ? "GBuffer + Decals" : "GBuffer");
    for (std::size_t index = 0; index < resources.gbuffer.size(); ++index) {
        pass.setColorAttachment(resources.gbuffer[index], static_cast<uint8_t>(index));
    }
    if (resources.vtFeedback.valid()) {
        pass.setColorAttachment(resources.vtFeedback, 5);
    }
    pass.readTexture(resources.depth);
    pass.setDepthAttachment(resources.depth);
    const RenderGraphTextureHandle graphSceneDepth = resources.depthPyramid;
    if (graphSceneDepth.valid()) {
        pass.readTexture(graphSceneDepth);
    }
    if (decals) {
        for (RenderGraphTextureHandle decal : resources.decal) {
            pass.readTexture(decal);
        }
    }
    if (gpuDriven) {
        pass.readBuffer(resources.gpuDrivenGbufferVisible);
        pass.readBuffer(resources.gpuDrivenGbufferIndirect);
    }
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene, decals, gpuDriven, graphSceneDepth](RenderGraphContext& context) {
        const gfx::TextureHandle sceneDepth =
            graphSceneDepth.valid() ? context.texture(graphSceneDepth) : gfx::TextureHandle{};
        renderGBufferPass(context.encoder(), context.viewId(), context.frameBuffer(), scene, decals, gpuDriven,
                          sceneDepth);
    });
}

void ForwardRenderer::addSSAOPasses(RenderGraph& graph, FramePassResources& resources) {
    if (!resources.ssao.valid() || !resources.ssaoRaw.valid() || !resources.ssaoBlur.valid() ||
        !resources.depthPyramid.valid() || !resources.gbuffer[2].valid() || !resources.fullscreen.valid()) {
        return;
    }
    if (!m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAO, 0, 0}).valid() ||
        !m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAOBlur, 0, 0}).valid() ||
        !m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAOUpsample, 0, 0}).valid()) {
        return;
    }

    const std::array<uint16_t, 2> resolution =
        ssaoResolution(m_viewState.renderWidth(), m_viewState.renderHeight(), m_ssaoSettings.halfResolution);

    RenderGraphBuilder trace = graph.addRasterPass("SSAO");
    trace.setColorAttachment(resources.ssaoRaw);
    trace.readTexture(resources.depthPyramid);
    trace.readTexture(resources.gbuffer[2]);
    trace.readBuffer(resources.fullscreen);
    trace.setViewSize(resolution[0], resolution[1]);
    trace.allowCulling(false);
    trace.setRenderFunc([this, resources](RenderGraphContext& context) {
        renderSSAOPass(context.encoder(), context.viewId(), context.frameBuffer(), context.width(), context.height(),
                       context.texture(resources.depthPyramid), context.texture(resources.gbuffer[2]));
    });

    RenderGraphBuilder blur = graph.addRasterPass("SSAO Blur");
    blur.setColorAttachment(resources.ssaoBlur);
    blur.readTexture(resources.ssaoRaw);
    blur.readTexture(resources.depthPyramid);
    blur.readTexture(resources.gbuffer[2]);
    blur.readBuffer(resources.fullscreen);
    blur.setViewSize(resolution[0], resolution[1]);
    blur.allowCulling(false);
    blur.setRenderFunc([this, resources](RenderGraphContext& context) {
        renderSSAOBlurPass(context.encoder(), context.viewId(), context.frameBuffer(), context.width(),
                           context.height(), context.texture(resources.ssaoRaw),
                           context.texture(resources.depthPyramid), context.texture(resources.gbuffer[2]));
    });

    RenderGraphTextureHandle upsampleInput = resources.ssaoBlur;
    const bool temporal = m_ssaoTemporalActive && resources.motionVector.valid() && m_ssaoHistoryTextures[0].valid() &&
                          m_ssaoHistoryTextures[1].valid() && m_ssaoHistoryWidth == resolution[0] &&
                          m_ssaoHistoryHeight == resolution[1];
    if (temporal) {
        const uint32_t previousIndex = m_ssaoHistoryIndex;
        const uint32_t nextIndex = previousIndex ^ 1u;
        const RenderGraphTextureHandle previous =
            graph.importTexture(m_ssaoHistoryTextures[previousIndex], "SSAO History Previous");
        const RenderGraphTextureHandle next = graph.importTexture(m_ssaoHistoryTextures[nextIndex], "SSAO History");
        const bool historyValid = m_ssaoHistoryValid && m_ssaoHistoryFrame > 0 && m_viewState.historyValid();
        if (historyValid) {
            resources.ssaoHistoryPrevious = previous;
        }

        RenderGraphBuilder temporalPass = graph.addRasterPass("SSAO Temporal");
        temporalPass.setColorAttachment(next);
        temporalPass.readTexture(resources.ssaoBlur);
        temporalPass.readTexture(resources.depthPyramid);
        temporalPass.readTexture(resources.motionVector);
        temporalPass.readTexture(previous);
        temporalPass.readBuffer(resources.fullscreen);
        temporalPass.setViewSize(resolution[0], resolution[1]);
        temporalPass.allowCulling(false);
        temporalPass.setRenderFunc([this, resources, previous, historyValid](RenderGraphContext& context) {
            renderSSAOTemporalPass(context.encoder(), context.viewId(), context.frameBuffer(), context.width(),
                                   context.height(), context.texture(resources.ssaoBlur),
                                   context.texture(resources.depthPyramid), context.texture(resources.motionVector),
                                   context.texture(previous), historyValid);
        });

        m_ssaoHistoryIndex = nextIndex;
        m_ssaoHistoryValid = true;
        ++m_ssaoHistoryFrame;
        resources.ssaoHistory = next;
        upsampleInput = next;
    } else {
        m_ssaoHistoryValid = false;
    }

    RenderGraphBuilder upsample = graph.addRasterPass("SSAO Upsample");
    upsample.setColorAttachment(resources.ssao);
    upsample.readTexture(upsampleInput);
    upsample.readTexture(resources.depthPyramid);
    upsample.readTexture(resources.gbuffer[2]);
    upsample.readBuffer(resources.fullscreen);
    upsample.allowCulling(false);
    upsample.setRenderFunc([this, resources, upsampleInput](RenderGraphContext& context) {
        renderSSAOUpsamplePass(context.encoder(), context.viewId(), context.frameBuffer(), context.width(),
                               context.height(), context.texture(upsampleInput),
                               context.texture(resources.depthPyramid), context.texture(resources.gbuffer[2]));
    });
}

void ForwardRenderer::addSSGIPasses(RenderGraph& graph, FramePassResources& resources) {
    if (!resources.ssgiRaw.valid() || !resources.ssgi.valid() || !resources.color.valid() || !resources.depth.valid() ||
        !resources.depthPyramid.valid() || !resources.gbuffer[0].valid() || !resources.gbuffer[1].valid() ||
        !resources.gbuffer[2].valid() || !resources.fullscreen.valid()) {
        return;
    }
    if (!m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGI, 0, 0}).valid() ||
        !m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGIDenoise, 0, 0}).valid() ||
        !m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGIComposite, 0, 0}).valid()) {
        return;
    }

    const std::array<uint16_t, 2> resolution =
        ssgiResolution(m_viewState.renderWidth(), m_viewState.renderHeight(), m_ssgiSettings.halfResolution);

    RenderGraphBuilder trace = graph.addRasterPass("SSGI Trace");
    trace.setColorAttachment(resources.ssgiRaw);
    trace.readTexture(resources.color);
    trace.readTexture(resources.depthPyramid);
    trace.readTexture(resources.gbuffer[2]);
    if (resources.environment.valid()) {
        trace.readTexture(resources.environment);
    }
    trace.readBuffer(resources.fullscreen);
    trace.setViewSize(resolution[0], resolution[1]);
    trace.allowCulling(false);
    trace.setRenderFunc([this, resources](RenderGraphContext& context) {
        renderSSGITracePass(context.encoder(), context.viewId(), context.frameBuffer(), context.width(),
                            context.height(), context.texture(resources.color), context.texture(resources.depthPyramid),
                            context.texture(resources.gbuffer[2]), context.texture(resources.environment));
    });

    RenderGraphTextureHandle denoiseInput = resources.ssgiRaw;
    const bool temporal = m_ssgiTemporalActive && resources.motionVector.valid() && m_ssgiHistoryTextures[0].valid() &&
                          m_ssgiHistoryTextures[1].valid() && m_ssgiHistoryDepthTextures[0].valid() &&
                          m_ssgiHistoryDepthTextures[1].valid() && m_ssgiHistoryNormalTextures[0].valid() &&
                          m_ssgiHistoryNormalTextures[1].valid() && m_ssgiHistoryWidth == resolution[0] &&
                          m_ssgiHistoryHeight == resolution[1] &&
                          m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGITemporal, 0, 0}).valid();
    if (temporal) {
        const uint32_t previousIndex = m_ssgiHistoryIndex;
        const uint32_t nextIndex = previousIndex ^ 1u;
        const RenderGraphTextureHandle previous =
            graph.importTexture(m_ssgiHistoryTextures[previousIndex], "SSGI History Previous");
        const RenderGraphTextureHandle next = graph.importTexture(m_ssgiHistoryTextures[nextIndex], "SSGI History");
        const RenderGraphTextureHandle previousDepth =
            graph.importTexture(m_ssgiHistoryDepthTextures[previousIndex], "SSGI History Depth Previous");
        const RenderGraphTextureHandle nextDepth =
            graph.importTexture(m_ssgiHistoryDepthTextures[nextIndex], "SSGI History Depth");
        const RenderGraphTextureHandle previousNormal =
            graph.importTexture(m_ssgiHistoryNormalTextures[previousIndex], "SSGI History Normal Previous");
        const RenderGraphTextureHandle nextNormal =
            graph.importTexture(m_ssgiHistoryNormalTextures[nextIndex], "SSGI History Normal");
        const bool historyValid = m_ssgiHistoryValid && m_ssgiHistoryFrame > 0 && m_viewState.historyValid();
        if (historyValid) {
            resources.ssgiHistoryPrevious = previous;
        }

        RenderGraphBuilder temporalPass = graph.addRasterPass("SSGI Temporal");
        temporalPass.setColorAttachment(next, 0);
        temporalPass.setColorAttachment(nextDepth, 1);
        temporalPass.setColorAttachment(nextNormal, 2);
        temporalPass.readTexture(resources.ssgiRaw);
        temporalPass.readTexture(resources.depthPyramid);
        temporalPass.readTexture(resources.motionVector);
        temporalPass.readTexture(resources.gbuffer[2]);
        temporalPass.readTexture(previous);
        temporalPass.readTexture(previousDepth);
        temporalPass.readTexture(previousNormal);
        temporalPass.readBuffer(resources.fullscreen);
        temporalPass.setViewSize(resolution[0], resolution[1]);
        temporalPass.allowCulling(false);
        temporalPass.setRenderFunc(
            [this, resources, previous, previousDepth, previousNormal, historyValid](RenderGraphContext& context) {
                renderSSGITemporalPass(
                    context.encoder(), context.viewId(), context.frameBuffer(), context.width(), context.height(),
                    context.texture(resources.ssgiRaw), context.texture(resources.depthPyramid),
                    context.texture(resources.motionVector), context.texture(previous), context.texture(previousDepth),
                    context.texture(previousNormal), context.texture(resources.gbuffer[2]), historyValid);
            });

        m_ssgiHistoryIndex = nextIndex;
        m_ssgiHistoryValid = true;
        ++m_ssgiHistoryFrame;
        denoiseInput = next;
    } else {
        m_ssgiHistoryValid = false;
    }

    RenderGraphBuilder denoise = graph.addRasterPass("SSGI Denoise");
    denoise.setColorAttachment(resources.ssgi);
    denoise.readTexture(denoiseInput);
    denoise.readTexture(resources.depthPyramid);
    denoise.readBuffer(resources.fullscreen);
    denoise.setViewSize(resolution[0], resolution[1]);
    denoise.allowCulling(false);
    denoise.setRenderFunc([this, resources, denoiseInput](RenderGraphContext& context) {
        renderSSGIDenoisePass(context.encoder(), context.viewId(), context.frameBuffer(), context.width(),
                              context.height(), context.texture(denoiseInput), context.texture(resources.depthPyramid));
    });

    RenderGraphBuilder composite = graph.addRasterPass("SSGI Composite");
    composite.setColorAttachment(resources.color);
    composite.setDepthAttachment(resources.depth);
    composite.readTexture(resources.ssgi);
    composite.readTexture(resources.depth);
    composite.readTexture(resources.depthPyramid);
    composite.readTexture(resources.gbuffer[0]);
    composite.readTexture(resources.gbuffer[1]);
    if (resources.ssao.valid()) {
        composite.readTexture(resources.ssao);
    }
    if (resources.bakedIndirect.valid()) {
        composite.readTexture(resources.bakedIndirect);
    }
    composite.readBuffer(resources.fullscreen);
    composite.allowCulling(false);
    composite.setRenderFunc([this, resources](RenderGraphContext& context) {
        renderSSGICompositePass(context.encoder(), context.viewId(), context.frameBuffer(), context.width(),
                                context.height(), context.texture(resources.ssgi),
                                context.texture(resources.depthPyramid), context.texture(resources.gbuffer[0]),
                                context.texture(resources.gbuffer[1]), context.texture(resources.ssao),
                                resources.bakedIndirect.valid() ? context.texture(resources.bakedIndirect)
                                                                : gfx::TextureHandle{});
    });
}

void ForwardRenderer::addSSRPasses(RenderGraph& graph, FramePassResources& resources) {
    if (!resources.ssr.valid() || !resources.color.valid() || !resources.depth.valid() ||
        !resources.depthPyramid.valid() || !resources.gbuffer[0].valid() || !resources.gbuffer[1].valid() ||
        !resources.gbuffer[2].valid() || !resources.fullscreen.valid()) {
        return;
    }
    if (!m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSR, 0, 0}).valid() ||
        !m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSRComposite, 0, 0}).valid()) {
        return;
    }

    resources.ssrRaw = resources.ssr;
    RenderGraphBuilder trace = graph.addRasterPass("SSR");
    trace.setColorAttachment(resources.ssr);
    trace.setDepthAttachment(resources.depth);
    trace.readTexture(resources.color);
    trace.readTexture(resources.depth);
    trace.readTexture(resources.depthPyramid);
    trace.readTexture(resources.gbuffer[0]);
    trace.readTexture(resources.gbuffer[1]);
    trace.readTexture(resources.gbuffer[2]);
    if (resources.environment.valid()) {
        trace.readTexture(resources.environment);
    }
    if (resources.ssao.valid()) {
        trace.readTexture(resources.ssao);
    }
    trace.readBuffer(resources.fullscreen);
    trace.allowCulling(false);
    trace.setRenderFunc([this, resources](RenderGraphContext& context) {
        renderSSRTracePass(context.encoder(), context.viewId(), context.frameBuffer(), context.width(),
                           context.height(), context.texture(resources.color), context.texture(resources.depthPyramid),
                           context.texture(resources.gbuffer[0]), context.texture(resources.gbuffer[1]),
                           context.texture(resources.gbuffer[2]), context.texture(resources.environment),
                           context.texture(resources.ssao));
    });

    const bool temporal = m_ssrTemporalActive && resources.motionVector.valid() && m_ssrHistoryTextures[0].valid() &&
                          m_ssrHistoryTextures[1].valid() && m_ssrHistoryWidth == m_viewState.renderWidth() &&
                          m_ssrHistoryHeight == m_viewState.renderHeight() &&
                          m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSRTemporal, 0, 0}).valid();
    if (temporal) {
        const uint32_t previousIndex = m_ssrHistoryIndex;
        const uint32_t nextIndex = previousIndex ^ 1u;
        const RenderGraphTextureHandle previous =
            graph.importTexture(m_ssrHistoryTextures[previousIndex], "SSR History Previous");
        const RenderGraphTextureHandle next = graph.importTexture(m_ssrHistoryTextures[nextIndex], "SSR History");
        const bool historyValid = m_ssrHistoryValid && m_ssrHistoryFrame > 0 && m_viewState.historyValid();
        if (historyValid) {
            resources.ssrHistoryPrevious = previous;
        }

        RenderGraphBuilder temporalPass = graph.addRasterPass("SSR Temporal");
        temporalPass.setColorAttachment(next);
        temporalPass.readTexture(resources.ssr);
        temporalPass.readTexture(resources.depthPyramid);
        temporalPass.readTexture(resources.motionVector);
        temporalPass.readTexture(previous);
        temporalPass.readBuffer(resources.fullscreen);
        temporalPass.allowCulling(false);
        temporalPass.setRenderFunc([this, resources, previous, historyValid](RenderGraphContext& context) {
            renderSSRTemporalPass(context.encoder(), context.viewId(), context.frameBuffer(), context.width(),
                                  context.height(), context.texture(resources.ssr),
                                  context.texture(resources.depthPyramid), context.texture(resources.motionVector),
                                  context.texture(previous), historyValid);
        });

        m_ssrHistoryIndex = nextIndex;
        m_ssrHistoryValid = true;
        ++m_ssrHistoryFrame;
        resources.ssr = next;
    } else {
        m_ssrHistoryValid = false;
    }

    RenderGraphBuilder composite = graph.addRasterPass("SSR Composite");
    composite.setColorAttachment(resources.color);
    composite.setDepthAttachment(resources.depth);
    composite.readTexture(resources.ssr);
    composite.readTexture(resources.depth);
    composite.readBuffer(resources.fullscreen);
    composite.allowCulling(false);
    composite.setRenderFunc([this, resources](RenderGraphContext& context) {
        renderSSRCompositePass(context.encoder(), context.viewId(), context.frameBuffer(), context.width(),
                               context.height(), context.texture(resources.ssr));
    });
}

void ForwardRenderer::addLitVariantTilePasses(RenderGraph& graph, const FramePassResources& resources) {
    if (!m_litVariantTileActive || !resources.litTileFeatureFlags.valid() || !resources.litIndirectArgs.valid() ||
        !resources.lightFptlBuffer.valid() || !resources.litTileFeatureFlags.valid() || m_litTileWidth == 0 ||
        m_litTileHeight == 0 ||
        !std::all_of(resources.gbuffer.begin(), resources.gbuffer.end(),
                     [](RenderGraphTextureHandle texture) { return texture.valid(); })) {
        return;
    }

    const gfx::ProgramHandle materialFlagsProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LitMaterialFlags, 0, 0});
    const gfx::ProgramHandle clearProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LitVariantIndirectClear, 0, 0});
    const gfx::ProgramHandle indirectProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LitVariantIndirect, 0, 0});
    if (!materialFlagsProgram.valid() || !clearProgram.valid() || !indirectProgram.valid()) {
        return;
    }

    graph.addComputePass("Lit Tile Feature Flags")
        .readTexture(resources.gbuffer[4])
        .readTexture(resources.depthPyramid)
        .writeTexture(resources.litTileFeatureFlags)
        .allowCulling(false)
        .setRenderFunc([this, resources, materialFlagsProgram](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
            encoder.setViewFrameBuffer(context.viewId(), {});
            m_passBinder.upload(m_passUniforms);
            encoder.setTexture(1, m_gbufferSamplers[4], context.texture(resources.gbuffer[4]),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(2, m_depthPyramidSampler, context.texture(resources.depthPyramid),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setImage(0, context.texture(resources.litTileFeatureFlags), 0, bgfx::Access::Write,
                             gfx::TextureFormat::R32U);
            encoder.dispatch(context.viewId(), materialFlagsProgram, m_litTileWidth, m_litTileHeight, 1);
        });

    const uint32_t tileCount = static_cast<uint32_t>(m_litTileWidth) * m_litTileHeight;
    const uint32_t clearGroups = (tileCount * kLitVariantCount + 63u) / 64u;
    const uint32_t groups = (tileCount + 63u) / 64u;
    graph.addComputePass("Lit Variant Indirect Clear")
        .readBuffer(resources.lightFptlBuffer)
        .writeBuffer(resources.lightFptlBuffer)
        .writeBuffer(resources.litIndirectArgs)
        .allowCulling(false)
        .setRenderFunc([this, resources, clearProgram, clearGroups](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
            encoder.setViewFrameBuffer(context.viewId(), {});
            m_passBinder.upload(m_passUniforms);
            encoder.setStorageBuffer(1, context.buffer(resources.litIndirectArgs), bgfx::Access::Write);
            encoder.setStorageBuffer(2, context.buffer(resources.lightFptlBuffer), bgfx::Access::Write);
            encoder.dispatch(context.viewId(), clearProgram, clearGroups, 1, 1);
        });
    graph.addComputePass("Lit Variant Indirect")
        .readTexture(resources.litTileFeatureFlags)
        .readBuffer(resources.lightFptlBuffer)
        .writeBuffer(resources.lightFptlBuffer)
        .writeBuffer(resources.litIndirectArgs)
        .allowCulling(false)
        .setRenderFunc([this, resources, indirectProgram, groups](RenderGraphContext& context) {
            gfx::Encoder& encoder = context.encoder();
            encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
            encoder.setViewFrameBuffer(context.viewId(), {});
            m_passBinder.upload(m_passUniforms);
            encoder.setTexture(0, m_lightListSampler, context.texture(resources.litTileFeatureFlags),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setStorageBuffer(1, context.buffer(resources.lightFptlBuffer), bgfx::Access::Write);
            encoder.setStorageBuffer(2, context.buffer(resources.litIndirectArgs), bgfx::Access::Write);
            encoder.dispatch(context.viewId(), indirectProgram, groups, 1, 1);
        });
}

void ForwardRenderer::addDeferredLightingComputePass(RenderGraph& graph, const FramePassResources& resources) {
    if (!m_litVariantTileActive || !resources.color.valid() || !resources.depthPyramid.valid() ||
        !resources.lightData.valid() || !resources.lightFptlBuffer.valid() || !resources.litIndirectArgs.valid() ||
        !std::all_of(resources.gbuffer.begin(), resources.gbuffer.end(),
                     [](RenderGraphTextureHandle texture) { return texture.valid(); })) {
        return;
    }

    RenderGraphBuilder pass = graph.addComputePass("Deferred Lighting Compute");
    pass.writeTexture(resources.color);
    pass.readTexture(resources.depthPyramid);
    for (RenderGraphTextureHandle gbuffer : resources.gbuffer) {
        pass.readTexture(gbuffer);
    }
    pass.readTexture(resources.lightData);
    pass.readBuffer(resources.lightFptlBuffer);
    pass.readBuffer(resources.litIndirectArgs);
    if (resources.directionalShadow.valid()) {
        pass.readTexture(resources.directionalShadow);
    }
    if (resources.punctualShadow.valid()) {
        pass.readTexture(resources.punctualShadow);
    }
    if (resources.areaShadow.valid() && m_shadowManager.areaRequestCount() > 0) {
        pass.readTexture(resources.areaShadow);
    }
    if (resources.shadowContext.valid()) {
        pass.readBuffer(resources.shadowContext);
    }
    if (resources.environment.valid()) {
        pass.readTexture(resources.environment);
    }
    if (resources.ssao.valid()) {
        pass.readTexture(resources.ssao);
    }
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources](RenderGraphContext& context) {
        gfx::Encoder& encoder = context.encoder();
        encoder.setViewRect(context.viewId(), 0, 0, context.width(), context.height());
        encoder.setViewFrameBuffer(context.viewId(), {});
        encoder.setViewClear(context.viewId(), BGFX_CLEAR_NONE, 0, 1.0f, 0);

        m_globalBinder.upload(m_globalUniforms);
        m_contactBinder.upload(m_contactUniforms);
        m_passBinder.upload(m_passUniforms);
        gfx::generated::ClusterUniforms clusterUniforms = m_clusterUniforms;
        clusterUniforms.depthParams.w = 0.0f;
        m_clusterBinder.upload(clusterUniforms);
        m_environmentBinder.upload(m_environmentUniforms);
        m_probeBinder.upload(m_probeUniforms);
        gfx::generated::ObjectUniforms objectUniforms = m_objectUniforms;
        objectUniforms.lightLayerMask =
            Vec4(static_cast<float>(kRenderingLayersMask), 127.0f, 0.0f, m_deferredLightLayersActive ? 1.0f : 0.0f);
        m_objectBinder.upload(objectUniforms);

        const std::array<gfx::TextureHandle, 5> gbuffer = {
            context.texture(resources.gbuffer[0]), context.texture(resources.gbuffer[1]),
            context.texture(resources.gbuffer[2]), context.texture(resources.gbuffer[3]),
            context.texture(resources.gbuffer[4]),
        };
        for (std::size_t index = 0; index < 4; ++index) {
            encoder.setTexture(static_cast<uint8_t>(index), m_gbufferSamplers[index], gbuffer[index],
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        }
        encoder.setTexture(4, m_depthPyramidSampler, context.texture(resources.depthPyramid),
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(5, m_lightDataSampler, context.texture(resources.lightData),
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        bindLightList(encoder, false);
        if (resources.shadowContext.valid()) {
            encoder.setStorageBuffer(8, context.buffer(resources.shadowContext), bgfx::Access::Read);
        }
        if (resources.punctualShadow.valid()) {
            encoder.setTexture(9, m_shadowPunctualSampler, context.texture(resources.punctualShadow),
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        }
        const gfx::TextureHandle environmentTexture =
            resources.environment.valid() ? context.texture(resources.environment) : m_environmentFallback;
        encoder.setTexture(10, m_environmentSampler, environmentTexture,
                           resources.environment.valid() ? BGFX_SAMPLER_V_CLAMP : BGFX_SAMPLER_UVW_CLAMP);
        bindCookieAtlas(encoder, 11);
        if (resources.areaShadow.valid() && m_shadowManager.areaRequestCount() > 0) {
            const uint32_t flags = m_shadowManager.areaEvsmBlurActive() ? BGFX_SAMPLER_UVW_CLAMP
                                                                        : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(13, m_shadowPointPunctualSampler, m_shadowManager.activeAreaSamplingTexture(), flags);
        }
        bindProbeTextures(encoder, false);
        const gfx::TextureHandle ssaoTexture =
            resources.ssao.valid() ? context.texture(resources.ssao) : m_ssaoFallback;
        encoder.setTexture(15, m_ssaoSampler, ssaoTexture, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setImage(14, context.texture(resources.color), 0, bgfx::Access::Write, gfx::TextureFormat::RGBA16F);

        const uint32_t dispatchMask = m_usedLitVariantMask;
        const bool imsRequested = m_shadowManager.imsActive();
        if (m_frameIndex == 0) {
            HBG_LOGI("lit tile dispatch: used_mask=0x{:x} dispatch_mask=0x{:x}", m_usedLitVariantMask, dispatchMask);
        }
        for (uint32_t variant = 0; variant < kLitVariantCount; ++variant) {
            if ((dispatchMask & (1u << variant)) == 0) {
                continue;
            }
            const bool variantAdvanced =
                (kLitFeatureVariantFlags[variant] & (kLitMaterialAll & ~kLitMaterialStandard)) != 0;
            gfx::ProgramHandle program;
            bool variantIms = false;
            if (imsRequested) {
                program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DeferredLightingVariantComputeIms,
                                                                     variant, shader::kLightListBufferProgramKey});
                variantIms = variantAdvanced && program.valid();
            }
            if (!program.valid()) {
                program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DeferredLightingVariantCompute,
                                                                     variant, shader::kLightListBufferProgramKey});
                if (program.valid() && variantAdvanced && imsRequested && !m_litVariantImsWarningLogged) {
                    HBG_LOGW("advanced lit-variant IMS compute program is unavailable; "
                             "falling back to raw-depth variant");
                    m_litVariantImsWarningLogged = true;
                }
            }
            if (!program.valid()) {
                continue;
            }
            if (variantIms) {
                const gfx::TextureHandle sat = m_shadowManager.directionalMomentSatTexture();
                if (sat.valid()) {
                    encoder.setTexture(6, m_shadowPointSampler, sat, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                }
                encoder.setTexture(12, m_gbufferSamplers[4], gbuffer[4], BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            } else if (variantAdvanced) {
                if (resources.directionalShadow.valid()) {
                    encoder.setTexture(6, m_shadowSampler,
                                       directionalShadowSamplingTexture(context.texture(resources.directionalShadow)),
                                       directionalShadowSamplingFlags());
                }
                encoder.setTexture(12, m_gbufferSamplers[4], gbuffer[4], BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            } else {
                if (resources.directionalShadow.valid()) {
                    encoder.setTexture(6, m_shadowSampler,
                                       directionalShadowSamplingTexture(context.texture(resources.directionalShadow)),
                                       directionalShadowSamplingFlags());
                    bindShadowMomentSat(encoder, context.texture(resources.directionalShadow));
                }
            }
            encoder.dispatchIndirect(context.viewId(), program, context.buffer(resources.litIndirectArgs), variant, 1);
        }
    });
}

void ForwardRenderer::addDeferredLightingPass(RenderGraph& graph, const FramePassResources& resources) {
    if (!m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects) || m_gbufferDrawList.empty() ||
        !resources.color.valid() || !resources.depth.valid() || !resources.depthPyramid.valid() ||
        !resources.lightData.valid() || !resources.fullscreen.valid()) {
        return;
    }
    if (!std::all_of(resources.gbuffer.begin(), resources.gbuffer.end(),
                     [](RenderGraphTextureHandle texture) { return texture.valid(); })) {
        return;
    }
    if (m_litVariantTileActive) {
        addDeferredLightingComputePass(graph, resources);
        return;
    }

    const bool advancedRequested = m_advancedMaterialActive;
    bool advancedIms = advancedRequested && !m_litVariantsActive && m_shadowManager.imsActive();
    shader::PassId deferredPass = m_litVariantsActive
                                      ? shader::PassId::DeferredLightingVariant
                                      : (advancedIms ? shader::PassId::DeferredLightingAdvancedIms
                                                     : (advancedRequested ? shader::PassId::DeferredLightingAdvanced
                                                                          : shader::PassId::DeferredLighting));
    gfx::ProgramHandle program = m_litVariantsActive ? lightListProgram(shader::PassId::DeferredLightingVariant, 0)
                                                     : lightListProgram(deferredPass);
    if (!program.valid() && advancedIms) {
        if (m_frameIndex == 0) {
            HBG_LOGW("advanced deferred IMS program is invalid; falling back to raw-depth advanced deferred");
        }
        advancedIms = false;
        deferredPass = shader::PassId::DeferredLightingAdvanced;
        program = lightListProgram(deferredPass);
    }
    if (!program.valid() && advancedRequested) {
        if (m_frameIndex == 0) {
            HBG_LOGW("advanced deferred lighting program is invalid; falling back to standard deferred");
        }
        advancedIms = false;
        deferredPass = shader::PassId::DeferredLighting;
        program = lightListProgram(deferredPass);
    }
    if (!program.valid()) {
        if (m_frameIndex == 0) {
            HBG_LOGW("deferred lighting program is invalid; deferred opaque will not be lit");
        }
        return;
    }
    const bool advanced = deferredPass == shader::PassId::DeferredLightingAdvanced ||
                          deferredPass == shader::PassId::DeferredLightingAdvancedIms;
    m_advancedLightingActive = advanced;

    RenderGraphBuilder pass = graph.addRasterPass("Deferred Lighting");
    pass.setColorAttachment(resources.color);
    pass.setDepthAttachment(resources.depth);
    pass.readTexture(resources.depthPyramid);
    for (RenderGraphTextureHandle gbuffer : resources.gbuffer) {
        pass.readTexture(gbuffer);
    }
    pass.readTexture(resources.lightData);
    if (m_gpuLightListBufferActive && resources.lightFptlBuffer.valid()) {
        pass.readBuffer(resources.lightFptlBuffer);
    } else if (resources.lightList.valid()) {
        pass.readTexture(resources.lightList);
    }
    if (resources.directionalShadow.valid()) {
        pass.readTexture(resources.directionalShadow);
    }
    if (resources.punctualShadow.valid()) {
        pass.readTexture(resources.punctualShadow);
    }
    if (resources.areaShadow.valid() && m_shadowManager.areaRequestCount() > 0) {
        pass.readTexture(resources.areaShadow);
    }
    if (resources.shadowContext.valid()) {
        pass.readBuffer(resources.shadowContext);
    }
    if (resources.environment.valid()) {
        pass.readTexture(resources.environment);
    }
    if (resources.ssao.valid()) {
        pass.readTexture(resources.ssao);
    }
    pass.readBuffer(resources.fullscreen);
    pass.setRenderFunc([this, resources, program, advanced, advancedIms](RenderGraphContext& context) {
        const std::array<gfx::TextureHandle, 5> gbuffer = {
            context.texture(resources.gbuffer[0]), context.texture(resources.gbuffer[1]),
            context.texture(resources.gbuffer[2]), context.texture(resources.gbuffer[3]),
            context.texture(resources.gbuffer[4]),
        };
        renderDeferredLighting(context.encoder(), context.viewId(), context.frameBuffer(),
                               context.texture(resources.depthPyramid), gbuffer, context.texture(resources.lightData),
                               context.texture(resources.lightList), context.texture(resources.directionalShadow),
                               context.texture(resources.punctualShadow), context.buffer(resources.shadowContext),
                               context.texture(resources.environment), context.texture(resources.ssao), advanced,
                               advancedIms);
    });
}

bool ForwardRenderer::ensureVfxRuntime() {
    if (m_vfxRuntime != nullptr) {
        return true;
    }
    if (!m_pipelineSettings.supportVFX || m_resources == nullptr) {
        return false;
    }

    m_vfxBackend = std::make_unique<hbg::vfxbridge::HbgVfxBackend>(*m_resources);
    m_vfxRuntime = std::make_unique<::vfx::Runtime>(m_vfxBackend->device(), &m_vfxBackend->shading());
    m_vfxRuntime->setErrorCallback([](std::string_view message) { HBG_LOGW("VFX runtime: {}", message); });
    m_vfxInitialized = true;
    return true;
}

bool ForwardRenderer::replaceVfxRuntime(VfxInstanceRuntime& runtime, const std::filesystem::path& binaryPath,
                                        bool preview, std::string& error, bool forceReload) {
    if (m_vfxRuntime == nullptr) {
        error = "no VFX runtime is active";
        return false;
    }

    std::string localError;
    const std::string cacheKey = binaryPath.generic_string();
    std::shared_ptr<const ::vfx::Asset> asset;
    if (!forceReload) {
        const auto cached = m_vfxAssetCache.find(cacheKey);
        if (cached != m_vfxAssetCache.end()) {
            asset = cached->second;
        }
    }
    if (asset == nullptr) {
        asset = m_vfxRuntime->loadAsset(binaryPath, &localError);
        if (asset == nullptr) {
            error = localError;
            return false;
        }
        m_vfxAssetCache[cacheKey] = asset;
    }

    const VfxInstance* primary = runtime.instances.empty() ? nullptr : &runtime.instances.front();
    ::vfx::EffectDesc desc;
    desc.transform = primary != nullptr ? toVfxMatrix(vfxInstanceWorld(*primary)) : ::vfx::Mat4::identity();
    desc.playOnAwake = runtime.playing;
    desc.playRate = runtime.playRate;
    desc.randomSeed = runtime.randomSeed;
    desc.instanceBatchLimit = m_pipelineSettings.vfxInstanceBatchSize;
    ::vfx::Effect* replacement = runtime.effect != nullptr
                                     ? m_vfxRuntime->reloadEffect(runtime.effect, *asset, desc, &localError)
                                     : m_vfxRuntime->createEffect(*asset, desc, &localError);
    if (replacement == nullptr) {
        error = localError;
        return false;
    }

    runtime.effect = replacement;
    runtime.preview = preview;
    replacement->setPlayRate(runtime.playRate);
    if (runtime.paused) {
        replacement->pause();
    } else if (runtime.playing) {
        replacement->play();
    }

    if (primary != nullptr) {
        for (const VfxPropertyValue& property : primary->properties) {
            if (!replacement->setProperty(property.name, toVfxProperty(property))) {
                HBG_LOGW("VFX effect '{}': property '{}' was not applied", primary->name, property.name);
            }
        }
    }
    if (runtime.instances.size() > 1u && !replacement->supportsEffectInstancing()) {
        HBG_LOGW("VFX instancing group '{}' no longer supports grouped rendering; recreate the scene",
                 primary != nullptr ? primary->name : std::string("<preview>"));
    }
    return true;
}

bool ForwardRenderer::findVfxRuntime(VfxInstanceHandle handle, std::size_t& runtimeIndex,
                                     std::size_t& instanceIndex) const {
    if (handle == 0) {
        return false;
    }
    for (std::size_t runtime = 0; runtime < m_vfxInstanceRuntimes.size(); ++runtime) {
        const VfxInstanceRuntime& candidate = m_vfxInstanceRuntimes[runtime];
        for (std::size_t instance = 0; instance < candidate.handles.size(); ++instance) {
            if (candidate.handles[instance] == handle) {
                runtimeIndex = runtime;
                instanceIndex = instance;
                return true;
            }
        }
    }
    return false;
}

void ForwardRenderer::refreshVfxActive() {
    m_vfxActive = false;
    m_vfxHasLitOutputs = m_vfxRuntime != nullptr && m_vfxRuntime->hasLitOutputs();
    for (const VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
        if (runtime.effect == nullptr) {
            continue;
        }
        for (const VfxInstance& instance : runtime.instances) {
            if (instance.enabled) {
                m_vfxActive = true;
                return;
            }
        }
    }
}

bool ForwardRenderer::createVfxInstance(const VfxInstance& instance, VfxInstanceHandle& handle, std::string& error) {
    handle = 0;
    if (!m_pipelineSettings.supportVFX) {
        error = "VFX support is disabled";
        return false;
    }
    if (!ensureVfxRuntime()) {
        error = "VFX runtime is unavailable";
        return false;
    }

    const VfxInstanceHandle nextHandle = m_nextVfxHandle++;
    if (m_pipelineSettings.supportVFXInstancing) {
        for (VfxInstanceRuntime& group : m_vfxInstanceRuntimes) {
            if (group.preview || group.effect == nullptr || group.instances.empty() ||
                !group.effect->supportsEffectInstancing()) {
                continue;
            }
            const VfxInstance& first = group.instances.front();
            if (equivalentPath(first.asset, instance.asset) && first.randomSeed == instance.randomSeed &&
                std::abs(first.playRate - instance.playRate) <= 1.0e-6f && first.playOnAwake == instance.playOnAwake &&
                first.enabled == instance.enabled && sameVfxProperties(first, instance) &&
                sameVfxFogSettings(first.fog, instance.fog)) {
                group.instances.push_back(instance);
                group.handles.push_back(nextHandle);
                handle = nextHandle;
                refreshVfxActive();
                return true;
            }
        }
    }

    VfxInstanceRuntime runtime;
    runtime.instances.push_back(instance);
    runtime.handles.push_back(nextHandle);
    runtime.assetPath = instance.asset;
    runtime.playRate = instance.playRate;
    runtime.randomSeed = instance.randomSeed;
    runtime.playing = instance.enabled && instance.playOnAwake;
    runtime.paused = !runtime.playing;
    if (!replaceVfxRuntime(runtime, instance.asset, false, error)) {
        return false;
    }
    m_vfxInstanceRuntimes.push_back(std::move(runtime));
    handle = nextHandle;
    refreshVfxActive();
    return true;
}

bool ForwardRenderer::updateVfxInstance(VfxInstanceHandle handle, const VfxInstance& instance, std::string& error) {
    std::size_t runtimeIndex = 0;
    std::size_t instanceIndex = 0;
    if (!findVfxRuntime(handle, runtimeIndex, instanceIndex)) {
        error = "VFX instance handle is not registered";
        return false;
    }

    VfxInstanceRuntime& runtime = m_vfxInstanceRuntimes[runtimeIndex];
    VfxInstance& current = runtime.instances[instanceIndex];
    if (!equivalentPath(current.asset, instance.asset)) {
        error = "VFX instance asset changes require destroy/create";
        return false;
    }

    const bool wasEnabled = current.enabled;
    const bool propertiesChanged = !sameVfxProperties(current, instance);
    const bool seedChanged = current.randomSeed != instance.randomSeed;
    current = instance;
    runtime.playRate = std::clamp(instance.playRate, 0.0f, 100.0f);
    runtime.randomSeed = instance.randomSeed;

    if (seedChanged) {
        if (!replaceVfxRuntime(runtime, runtime.assetPath, false, error)) {
            return false;
        }
    } else if (runtime.effect != nullptr) {
        runtime.effect->setPlayRate(runtime.playRate);
        if (propertiesChanged) {
            for (const VfxPropertyValue& property : current.properties) {
                if (!runtime.effect->setProperty(property.name, toVfxProperty(property))) {
                    HBG_LOGW("VFX effect '{}': property '{}' was not applied", current.name, property.name);
                }
            }
        }
        if (wasEnabled != current.enabled) {
            if (current.enabled) {
                runtime.effect->play();
                runtime.playing = true;
                runtime.paused = false;
            } else {
                runtime.effect->pause();
                runtime.playing = false;
                runtime.paused = true;
            }
        }
    }

    refreshVfxActive();
    error.clear();
    return true;
}

bool ForwardRenderer::destroyVfxInstance(VfxInstanceHandle handle, std::string& error) {
    std::size_t runtimeIndex = 0;
    std::size_t instanceIndex = 0;
    if (!findVfxRuntime(handle, runtimeIndex, instanceIndex)) {
        error = "VFX instance handle is not registered";
        return false;
    }

    VfxInstanceRuntime& runtime = m_vfxInstanceRuntimes[runtimeIndex];
    runtime.instances.erase(runtime.instances.begin() + static_cast<std::ptrdiff_t>(instanceIndex));
    runtime.handles.erase(runtime.handles.begin() + static_cast<std::ptrdiff_t>(instanceIndex));
    if (runtime.instances.empty()) {
        if (runtime.effect != nullptr && m_vfxRuntime != nullptr) {
            m_vfxRuntime->destroyEffect(runtime.effect);
        }
        m_vfxInstanceRuntimes.erase(m_vfxInstanceRuntimes.begin() + static_cast<std::ptrdiff_t>(runtimeIndex));
    }
    refreshVfxActive();
    error.clear();
    return true;
}

bool ForwardRenderer::setVfxPaused(VfxInstanceHandle handle, bool paused, std::string& error) {
    std::size_t runtimeIndex = 0;
    std::size_t instanceIndex = 0;
    if (!findVfxRuntime(handle, runtimeIndex, instanceIndex)) {
        error = "VFX instance handle is not registered";
        return false;
    }
    VfxInstanceRuntime& runtime = m_vfxInstanceRuntimes[runtimeIndex];
    if (runtime.effect == nullptr) {
        error = "VFX instance has no runtime effect";
        return false;
    }
    if (paused) {
        runtime.effect->pause();
        runtime.playing = true;
        runtime.paused = true;
    } else {
        runtime.effect->play();
        runtime.playing = true;
        runtime.paused = false;
    }
    error.clear();
    return true;
}

bool ForwardRenderer::setVfxPlayRate(VfxInstanceHandle handle, float rate, std::string& error) {
    if (!std::isfinite(rate)) {
        error = "VFX play rate must be finite";
        return false;
    }
    std::size_t runtimeIndex = 0;
    std::size_t instanceIndex = 0;
    if (!findVfxRuntime(handle, runtimeIndex, instanceIndex)) {
        error = "VFX instance handle is not registered";
        return false;
    }
    VfxInstanceRuntime& runtime = m_vfxInstanceRuntimes[runtimeIndex];
    runtime.playRate = std::clamp(rate, 0.0f, 100.0f);
    for (VfxInstance& instance : runtime.instances) {
        instance.playRate = runtime.playRate;
    }
    if (runtime.effect != nullptr) {
        runtime.effect->setPlayRate(runtime.playRate);
    }
    error.clear();
    return true;
}

bool ForwardRenderer::stepVfx(VfxInstanceHandle handle, std::string& error) {
    std::size_t runtimeIndex = 0;
    std::size_t instanceIndex = 0;
    if (!findVfxRuntime(handle, runtimeIndex, instanceIndex)) {
        error = "VFX instance handle is not registered";
        return false;
    }
    VfxInstanceRuntime& runtime = m_vfxInstanceRuntimes[runtimeIndex];
    if (runtime.effect == nullptr) {
        error = "VFX instance has no runtime effect";
        return false;
    }
    runtime.effect->advanceOneFrame();
    runtime.playing = true;
    runtime.paused = true;
    error.clear();
    return true;
}

bool ForwardRenderer::restartVfx(VfxInstanceHandle handle, std::string& error) {
    std::size_t runtimeIndex = 0;
    std::size_t instanceIndex = 0;
    if (!findVfxRuntime(handle, runtimeIndex, instanceIndex)) {
        error = "VFX instance handle is not registered";
        return false;
    }
    VfxInstanceRuntime& runtime = m_vfxInstanceRuntimes[runtimeIndex];
    if (runtime.effect == nullptr) {
        error = "VFX instance has no runtime effect";
        return false;
    }
    runtime.effect->reset();
    runtime.effect->play();
    runtime.playing = true;
    runtime.paused = false;
    error.clear();
    return true;
}

void ForwardRenderer::ensureVfx(const RenderScene& scene) {
    if (!m_pipelineSettings.supportVFX || scene.vfxInstances.empty() || m_vfxSceneInitialized) {
        return;
    }
    if (!ensureVfxRuntime()) {
        return;
    }
    m_vfxSceneInitialized = true;
    m_vfxTransparentSortLogged = false;

    for (const VfxInstance& instance : scene.vfxInstances) {
        VfxInstanceHandle handle = 0;
        std::string error;
        if (!createVfxInstance(instance, handle, error)) {
            HBG_LOGW("VFX instance '{}': {}", instance.name, error);
        }
    }
    m_vfxHasLitOutputs = m_vfxRuntime->hasLitOutputs();
    if (m_vfxActive) {
        std::size_t instanceCount = 0;
        for (const VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
            instanceCount += runtime.instances.empty() ? 1u : runtime.instances.size();
        }
        HBG_LOGI("VFX runtime: active effects={} instances={} instancing={}", m_vfxInstanceRuntimes.size(),
                 instanceCount, m_pipelineSettings.supportVFXInstancing ? "true" : "false");
    }
}

bool ForwardRenderer::reloadVfxAsset(const std::filesystem::path& binaryPath, std::string& error) {
    if (m_vfxRuntime == nullptr) {
        error = "no VFX runtime is active for the loaded scene";
        return false;
    }

    bool matched = false;
    bool reloaded = false;
    for (VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
        if (runtime.instances.empty() || !equivalentPath(runtime.assetPath, binaryPath)) {
            continue;
        }
        matched = true;
        std::string localError;
        if (!replaceVfxRuntime(runtime, runtime.assetPath, false, localError, true)) {
            error = localError;
            continue;
        }
        reloaded = true;
    }

    if (!matched) {
        error = "no scene VFX instance uses '" + binaryPath.string() + "'";
        return false;
    }
    if (!reloaded) {
        return false;
    }
    m_vfxActive = true;
    m_vfxHasLitOutputs = m_vfxRuntime->hasLitOutputs();
    HBG_LOGI("VFX hot reload: '{}'", binaryPath.string());
    error.clear();
    return true;
}

bool ForwardRenderer::previewVfxAsset(const std::filesystem::path& sourceAssetPath,
                                      const std::filesystem::path& binaryPath, std::string& error) {
    if (!ensureVfxRuntime()) {
        error = "VFX runtime is unavailable (supportVFX is disabled)";
        return false;
    }

    bool matched = false;
    bool replaced = false;
    for (VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
        if (!equivalentPath(runtime.assetPath, sourceAssetPath)) {
            continue;
        }
        matched = true;
        std::string localError;
        if (!replaceVfxRuntime(runtime, binaryPath, true, localError, true)) {
            error = localError;
            continue;
        }
        replaced = true;
    }

    if (!matched) {
        VfxInstanceRuntime runtime;
        runtime.assetPath = sourceAssetPath;
        runtime.playRate = 1.0f;
        runtime.randomSeed = 0;
        runtime.playing = true;
        runtime.paused = false;
        if (!replaceVfxRuntime(runtime, binaryPath, true, error, true)) {
            return false;
        }
        m_vfxInstanceRuntimes.push_back(std::move(runtime));
        replaced = true;
    }

    if (!replaced) {
        if (error.empty()) {
            error = "VFX preview could not be loaded";
        }
        return false;
    }
    m_vfxActive = true;
    m_vfxHasLitOutputs = m_vfxRuntime->hasLitOutputs();
    HBG_LOGI("VFX preview: '{}' -> '{}'", sourceAssetPath.string(), binaryPath.string());
    error.clear();
    return true;
}

bool ForwardRenderer::setVfxPlayRate(const std::filesystem::path& assetPath, float rate, std::string& error) {
    if (!std::isfinite(rate)) {
        error = "VFX play rate must be finite";
        return false;
    }
    bool matched = false;
    for (VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
        if (!equivalentPath(runtime.assetPath, assetPath)) {
            continue;
        }
        matched = true;
        runtime.playRate = std::clamp(rate, 0.0f, 100.0f);
        if (runtime.effect != nullptr) {
            runtime.effect->setPlayRate(runtime.playRate);
        }
    }
    if (!matched) {
        error = "no VFX effect uses '" + assetPath.string() + "'";
        return false;
    }
    error.clear();
    return true;
}

bool ForwardRenderer::toggleVfxPaused(const std::filesystem::path& assetPath, std::string& error) {
    bool matched = false;
    for (VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
        if (!equivalentPath(runtime.assetPath, assetPath)) {
            continue;
        }
        matched = true;
        if (runtime.effect == nullptr) {
            continue;
        }
        if (!runtime.playing || runtime.paused) {
            runtime.effect->play();
            runtime.playing = true;
            runtime.paused = false;
        } else {
            runtime.effect->pause();
            runtime.paused = true;
        }
    }
    if (!matched) {
        error = "no VFX effect uses '" + assetPath.string() + "'";
        return false;
    }
    error.clear();
    return true;
}

bool ForwardRenderer::stepVfx(const std::filesystem::path& assetPath, std::string& error) {
    bool matched = false;
    for (VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
        if (!equivalentPath(runtime.assetPath, assetPath)) {
            continue;
        }
        matched = true;
        if (runtime.effect == nullptr) {
            continue;
        }
        runtime.effect->advanceOneFrame();
        runtime.playing = true;
        runtime.paused = true;
    }
    if (!matched) {
        error = "no VFX effect uses '" + assetPath.string() + "'";
        return false;
    }
    error.clear();
    return true;
}

bool ForwardRenderer::restartVfx(const std::filesystem::path& assetPath, std::string& error) {
    bool matched = false;
    for (VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
        if (!equivalentPath(runtime.assetPath, assetPath)) {
            continue;
        }
        matched = true;
        if (runtime.effect == nullptr) {
            continue;
        }
        runtime.effect->reset();
        runtime.effect->play();
        runtime.playing = true;
        runtime.paused = false;
    }
    if (!matched) {
        error = "no VFX effect uses '" + assetPath.string() + "'";
        return false;
    }
    error.clear();
    return true;
}

ForwardRenderer::VfxPlaybackStatus ForwardRenderer::vfxPlaybackStatus(const std::filesystem::path& assetPath) const {
    VfxPlaybackStatus status;
    for (const VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
        if (!equivalentPath(runtime.assetPath, assetPath)) {
            continue;
        }
        if (!status.available) {
            status.playRate = runtime.playRate;
            status.randomSeed = runtime.randomSeed;
            status.preview = runtime.preview;
        }
        status.available = true;
        status.paused = status.paused || runtime.paused || !runtime.playing;
        status.preview = status.preview || runtime.preview;
        status.instances += static_cast<std::uint32_t>(runtime.instances.empty() ? 1u : runtime.instances.size());
        if (runtime.effect != nullptr) {
            const ::vfx::Bounds bounds = runtime.effect->bounds();
            if (bounds.valid) {
                status.bounds.expand(Vec3{bounds.min.x, bounds.min.y, bounds.min.z});
                status.bounds.expand(Vec3{bounds.max.x, bounds.max.y, bounds.max.z});
            }
        }
    }
    return status;
}

void ForwardRenderer::releaseVfx() {
    m_vfxTransparentSegments.clear();
    m_vfxTransparentSortLogged = false;
    m_vfxInstanceRuntimes.clear();
    m_vfxAssetCache.clear();
    m_vfxRuntime.reset();
    m_vfxBackend.reset();
    m_vfxInitialized = false;
    m_vfxSceneInitialized = false;
    m_vfxActive = false;
    m_vfxHasLitOutputs = false;
    m_vfxClusterReady = false;
}

void ForwardRenderer::updateVfx(const RenderScene& scene, float deltaSeconds) {
    (void)scene;
    if (m_vfxRuntime == nullptr) {
        return;
    }
    const std::array<Vec4, 6>& frustumPlanes = m_viewState.constants().frustumPlanes;
    std::vector<::vfx::Mat4> transforms;
    for (VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
        if (runtime.effect == nullptr) {
            continue;
        }
        if (runtime.instances.empty()) {
            runtime.effect->setCulled(!intersectsFrustum(frustumPlanes, toRenderBounds(runtime.effect->bounds())));
            continue;
        }
        transforms.clear();
        transforms.reserve(runtime.instances.size());
        for (const VfxInstance& instance : runtime.instances) {
            transforms.push_back(toVfxMatrix(vfxInstanceWorld(instance)));
        }
        runtime.effect->setInstanceTransforms(transforms);
        for (std::size_t i = 0; i < runtime.effect->instanceCount(); ++i) {
            runtime.effect->setInstanceCulled(
                i, !intersectsFrustum(frustumPlanes, toRenderBounds(runtime.effect->instanceBounds(i))));
        }
    }
    m_vfxDeltaSeconds = deltaSeconds;
    m_vfxRuntime->update(deltaSeconds);
}

bool ForwardRenderer::prepareVfxClusterLighting() {
    m_vfxClusterReady = false;
    m_vfxHasLitOutputs = m_vfxRuntime != nullptr && m_vfxRuntime->hasLitOutputs();
    if (!m_vfxActive || !m_vfxHasLitOutputs || !m_lightClusterEnabled || m_resources == nullptr ||
        !m_clusterTexture.valid() || m_lightListTextureCapacity == 0) {
        return false;
    }

    if (!m_gpuLightListBufferActive) {
        if (m_clusterUniforms.depthParams.w <= 0.5f) {
            return false;
        }
        m_vfxClusterUniforms = m_clusterUniforms;
        m_vfxLightListParams = m_passUniforms.lightListParams;
        m_vfxLightListParams.w = 1.0f;
        m_vfxLightListParams2 = m_passUniforms.lightListParams2;
        m_vfxLightScreenSize = m_passUniforms.lightScreenSize;
        m_vfxClusterReady = true;
        if (m_frameIndex == 0) {
            HBG_LOGI("VFX lighting: lit outputs use the cluster texture light list");
        }
        return true;
    }

    const ViewConstants& constants = m_viewState.constants();
    m_lightListBuilder.build(m_lightBuilder.data(), constants.viewProj, constants.view, m_camera.nearClip,
                             m_camera.farClip, m_viewState.renderWidth(), m_viewState.renderHeight(),
                             m_lightListTextureCapacity);
    const GpuLightListData& list = m_lightListBuilder.data();
    const GpuLightClusterData& cluster = m_lightListBuilder.clusterData();
    const gfx::Texture* texture = m_resources->texture(m_clusterTexture);
    if (!cluster.enabled || cluster.offsets.empty() || texture == nullptr) {
        return false;
    }

    const uint32_t offsetCount = static_cast<uint32_t>(cluster.offsets.size());
    const uint32_t flagCount = static_cast<uint32_t>(cluster.tileCountX) * cluster.tileCountY;
    const uint32_t combinedCount = offsetCount + cluster.indexCapacity + flagCount;
    const uint16_t width = texture->desc().width;
    const uint16_t height = static_cast<uint16_t>((combinedCount + width - 1u) / width);
    if (width == 0 || height == 0 || height > texture->desc().height) {
        return false;
    }

    std::vector<uint32_t> words(static_cast<std::size_t>(width) * height, 0u);
    std::copy(cluster.offsets.begin(), cluster.offsets.end(), words.begin());
    std::copy(cluster.indices.begin(), cluster.indices.end(), words.begin() + offsetCount);
    if (cluster.tileFeatureFlags.size() == flagCount) {
        std::copy(cluster.tileFeatureFlags.begin(), cluster.tileFeatureFlags.end(),
                  words.begin() + offsetCount + cluster.indexCapacity);
    }
    if (!m_resources->updateTexture(m_clusterTexture, words.data(),
                                    static_cast<uint32_t>(words.size() * sizeof(uint32_t)), width, height,
                                    static_cast<uint16_t>(width * sizeof(uint32_t)))) {
        return false;
    }

    const uint32_t capacity = list.capacity != 0 ? list.capacity : m_lightListTextureCapacity;
    m_vfxLightListParams = Vec4(static_cast<float>(kLightTileSize), static_cast<float>(list.tileCountX),
                                static_cast<float>(list.tileCountY), 1.0f);
    m_vfxLightListParams2 = lightListCapacityParams(capacity);
    m_vfxLightListParams2.z = m_passUniforms.lightListParams2.z;
    m_vfxLightListParams2.w = m_passUniforms.lightListParams2.w;
    m_vfxLightScreenSize = Vec4(
        static_cast<float>(m_viewState.renderWidth()), static_cast<float>(m_viewState.renderHeight()),
        1.0f / static_cast<float>(m_viewState.renderWidth()), 1.0f / static_cast<float>(m_viewState.renderHeight()));
    m_vfxClusterUniforms = {};
    m_vfxClusterUniforms.params = Vec4(static_cast<float>(kClusterTileSize), static_cast<float>(cluster.tileCountX),
                                       static_cast<float>(cluster.tileCountY), static_cast<float>(kClusterSliceCount));
    m_vfxClusterUniforms.depthParams =
        Vec4(m_camera.nearClip, m_camera.farClip, LightListBuilder::clusterLogBase(), 1.0f);
    m_vfxClusterUniforms.lightCounts = m_passUniforms.lightCounts;
    m_vfxClusterUniforms.screenSize = m_vfxLightScreenSize;
    m_vfxClusterUniforms.lightListParams2 =
        Vec4(static_cast<float>(lightListStrideFor(capacity)), static_cast<float>(cluster.capacity),
             static_cast<float>(capacity), static_cast<float>(capacity));
    m_vfxClusterUniforms.params2 =
        Vec4(static_cast<float>(width), static_cast<float>(offsetCount), static_cast<float>(cluster.indexCapacity),
             static_cast<float>(kLightCategoryCount));
    m_vfxClusterReady = true;
    if (m_frameIndex == 0) {
        HBG_LOGI("VFX lighting: lit outputs use a CPU cluster-texture mirror of the GPU light list");
    }
    return true;
}

::vfx::FrameContext ForwardRenderer::makeVfxFrameContext(const RenderGraphContext& context,
                                                         const FramePassResources& resources) const {
    const ViewConstants& constants = m_viewState.constants();
    ::vfx::FrameContext frame;
    frame.view = toVfxMatrix(constants.view);
    frame.projection = toVfxMatrix(constants.proj);
    frame.viewProjection = toVfxMatrix(constants.viewProj);
    frame.prevViewProjection = toVfxMatrix(constants.prevViewProj);
    frame.cameraPosition = toVfxVec3(constants.worldSpaceCameraPos);
    frame.cameraForward = toVfxVec3(m_cameraForward);
    frame.cameraRight = toVfxVec3(transformDirection(m_camera.world, Vec3(1.0f, 0.0f, 0.0f)));
    frame.cameraUp = toVfxVec3(transformDirection(m_camera.world, Vec3(0.0f, 1.0f, 0.0f)));
    frame.screenSize =
        ::vfx::Vec2{static_cast<float>(m_viewState.renderWidth()), static_cast<float>(m_viewState.renderHeight())};
    frame.time = m_globalUniforms.time.x;
    frame.deltaTime = m_vfxDeltaSeconds;
    frame.frameIndex = m_viewState.frameIndex();
    if (m_vfxBackend != nullptr && resources.depth.valid()) {
        frame.sceneDepth = m_vfxBackend->importTexture(context.texture(resources.depth));
    }
    return frame;
}

void ForwardRenderer::addVfxSimulationPass(RenderGraph& graph) {
    if (m_vfxRuntime == nullptr || !m_vfxActive) {
        return;
    }
    RenderGraphBuilder pass = graph.addComputePass("VFX Simulation");
    pass.allowCulling(false);
    pass.setRenderFunc([this](RenderGraphContext& context) {
        m_vfxBackend->begin(context.encoder(), context.viewId());
        const FramePassResources emptyResources;
        const ::vfx::FrameContext frame = makeVfxFrameContext(context, emptyResources);
        m_vfxRuntime->encodeSimulation(*m_vfxBackend, frame);
        m_vfxBackend->end();
    });
}

void ForwardRenderer::addVfxOutputPass(RenderGraph& graph, const FramePassResources& resources, ::vfx::Effect* effect,
                                       const char* passName, std::uint32_t batchIndex, float bandMin, float bandMax,
                                       bool particleBand) {
    if (m_vfxRuntime == nullptr || !m_vfxActive || !resources.color.valid() || !resources.depth.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass(passName != nullptr ? passName : "VFX Output");
    pass.setColorAttachment(resources.color);
    pass.readTexture(resources.depth);
    pass.setDepthAttachment(resources.depth, 0, true);
    if (resources.lightData.valid()) {
        pass.readTexture(resources.lightData);
    }
    if (m_vfxClusterReady && resources.clusterLightList.valid()) {
        pass.readTexture(resources.clusterLightList);
    }
    if (resources.directionalShadow.valid()) {
        pass.readTexture(resources.directionalShadow);
    }
    if (resources.punctualShadow.valid()) {
        pass.readTexture(resources.punctualShadow);
    }
    if (resources.shadowContext.valid()) {
        pass.readBuffer(resources.shadowContext);
    }
    if (resources.environment.valid()) {
        pass.readTexture(resources.environment);
    }
    if (!m_deferredActive && resources.contactShadow.valid()) {
        pass.readTexture(resources.contactShadow);
    }
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources, effect, batchIndex, bandMin, bandMax,
                        particleBand](RenderGraphContext& context) {
        context.encoder().setViewRect(context.viewId(), 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
        context.encoder().setViewFrameBuffer(context.viewId(), context.frameBuffer());
        m_vfxBackend->begin(context.encoder(), context.viewId());
        ::vfx::FrameContext frame = makeVfxFrameContext(context, resources);
        gfx::generated::ObjectUniforms objectUniforms = m_objectUniforms;
        objectUniforms.lightLayerMask = Vec4(65535.0f, 0.0f, 0.0f, 0.0f);
        const bool contactShadows = !m_deferredActive && contactShadowsActive();
        const gfx::TextureHandle contactShadow =
            resources.contactShadow.valid() ? context.texture(resources.contactShadow) : gfx::TextureHandle{};
        ForwardLightingContext lighting =
            makeForwardLightingContext(objectUniforms, contactShadow, m_vfxClusterReady, contactShadows, false);
        lighting.passUniforms.lightColor.w = contactShadows ? 1.0f : 0.0f;
        if (m_vfxClusterReady) {
            lighting.lightListBuffer = {};
            lighting.lightListTexture = m_clusterTexture;
            lighting.gpuLightList = false;
            lighting.passUniforms.lightListParams = m_vfxLightListParams;
            lighting.passUniforms.lightListParams2 = m_vfxLightListParams2;
            lighting.passUniforms.lightScreenSize = m_vfxLightScreenSize;
            lighting.clusterUniforms = m_vfxClusterUniforms;
            lighting.clusterUniforms.depthParams.w = 1.0f;
            lighting.clusterUniforms.lightCounts = m_passUniforms.lightCounts;
        } else {
            lighting.passUniforms.lightListParams.w = 0.0f;
            lighting.clusterUniforms.depthParams.w = 0.0f;
        }
        frame.lighting = &lighting;
        if (effect != nullptr) {
            if (particleBand) {
                m_vfxRuntime->encodeOutputEffectParticleBand(*m_vfxBackend, frame, *effect, bandMin, bandMax);
            } else if (batchIndex == 0xffffffffu) {
                m_vfxRuntime->encodeOutputEffect(*m_vfxBackend, frame, *effect);
            } else {
                m_vfxRuntime->encodeOutputEffectBatch(*m_vfxBackend, frame, *effect, batchIndex);
            }
        } else {
            m_vfxRuntime->encodeOutput(*m_vfxBackend, frame);
        }
        m_vfxBackend->end();
    });
}

void ForwardRenderer::addVfxMotionVectorsPass(RenderGraph& graph, const FramePassResources& resources) {
    if (m_vfxRuntime == nullptr || !m_vfxActive || !motionVectorsActive() || !resources.motionVector.valid() ||
        !resources.depth.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("VFX Motion Vectors");
    pass.setColorAttachment(resources.motionVector);
    pass.readTexture(resources.depth);
    pass.setDepthAttachment(resources.depth, 0, true);
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources](RenderGraphContext& context) {
        context.encoder().setViewRect(context.viewId(), 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
        context.encoder().setViewFrameBuffer(context.viewId(), context.frameBuffer());
        m_globalBinder.upload(m_globalUniforms);
        m_vfxBackend->begin(context.encoder(), context.viewId());
        const ::vfx::FrameContext frame = makeVfxFrameContext(context, resources);
        m_vfxRuntime->encodeMotionVectors(*m_vfxBackend, frame);
        m_vfxBackend->end();
    });
}

void ForwardRenderer::addTransparentFramePasses(RenderGraph& graph, const RenderScene& scene,
                                                FramePassResources& resources, bool vfxVisible) {
    const auto addTransparent = [&](const DrawList* list, RenderGraphTextureHandle depthOverride,
                                    const char* passName) {
        addForwardPass(graph, resources, resources.color, resources.depth, resources.lightData, resources.lightList,
                       resources.clusterLightList, resources.lightFptlBuffer, resources.lightClusterBuffer,
                       resources.directionalShadow, resources.punctualShadow, resources.areaShadow,
                       resources.shadowContext, resources.contactShadow, scene, true, false, list, depthOverride,
                       passName);
    };

    m_vfxTransparentSegments.clear();
    bool particleSort = vfxVisible && m_pipelineSettings.supportVFXTransparentParticleSort && m_vfxActive &&
                        m_vfxRuntime != nullptr && !m_transparentDrawList.empty() && !transparentRefractionActive() &&
                        !transparentBackfaceActive();
    if (particleSort) {
        for (const VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
            if (runtime.effect != nullptr && !runtime.effect->isCulled() &&
                !runtime.effect->supportsParticleTransparentSort()) {
                particleSort = false;
                HBG_LOGW("VFX particle sort requested but an effect has opaque outputs; "
                         "falling back to the normal VFX pass");
                break;
            }
        }
        float previousDistance = std::numeric_limits<float>::max();
        for (const DrawItem& item : m_transparentDrawList.items()) {
            if (item.distance > previousDistance + 1.0e-5f) {
                particleSort = false;
                HBG_LOGW("VFX particle sort requires distance-sorted transparents; falling back");
                break;
            }
            previousDistance = item.distance;
        }
    }
    const bool sortVfx = vfxVisible && m_pipelineSettings.supportVFXTransparentSort && m_vfxActive &&
                         m_vfxRuntime != nullptr && !m_transparentDrawList.empty() && !transparentRefractionActive() &&
                         !transparentBackfaceActive();
    if (particleSort) {
        const std::vector<DrawItem>& items = m_transparentDrawList.items();
        m_vfxRuntime->beginOutputFrame();
        addTransparentDepthPrepass(graph, resources.depth, scene);

        const auto addBandPasses = [&](std::size_t gap, float bandMin, float bandMax) {
            std::size_t effectIndex = 0;
            for (const VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
                if (runtime.effect == nullptr || runtime.effect->isCulled()) {
                    continue;
                }
                std::string name =
                    "VFX Output " + std::to_string(effectIndex++) + " Particle Band " + std::to_string(gap);
                addVfxOutputPass(graph, resources, runtime.effect, name.c_str(), 0xffffffffu, bandMin, bandMax, true);
            }
        };

        const float firstDistance = items.empty() ? 0.0f : items.front().distance;
        addBandPasses(0, firstDistance, 1.0e30f);
        for (std::size_t gap = 0; gap < items.size(); ++gap) {
            auto segment = std::make_unique<DrawList>();
            segment->buildRange(m_transparentDrawList, static_cast<std::uint32_t>(gap), 1u);
            DrawList* segmentPtr = segment.get();
            m_vfxTransparentSegments.push_back(std::move(segment));
            const std::string name = "Forward Transparent Particle " + std::to_string(gap);
            addTransparent(segmentPtr, {}, name.c_str());
            const float nextDistance = gap + 1u < items.size() ? items[gap + 1u].distance : 0.0f;
            addBandPasses(gap + 1u, nextDistance, items[gap].distance);
        }
        HBG_LOGI("VFX transparent particle order: effects={} bands={} segments={}", m_vfxInstanceRuntimes.size(),
                 items.size() + 1u, m_vfxTransparentSegments.size());
        if (vfxVisible) {
            addVfxMotionVectorsPass(graph, resources);
        }
        addTransparentMotionVectorsPass(graph, resources.motionVector, resources.depth, scene);
        return;
    }
    if (!sortVfx) {
        if (vfxVisible) {
            addVfxOutputPass(graph, resources);
            addVfxMotionVectorsPass(graph, resources);
        }
        if (transparentRefractionActive()) {
            const bool perPixelSorting = perPixelRefractionSortingActive();
            addTransparentDepthPrepass(graph, resources.depth, scene, m_transparentPreRefractionDepthPrepassDrawList,
                                       "Transparent PreRefraction Depth Prepass");
            addTransparentDepthCopyPass(graph, resources.depth, resources.transparentPreRefractionDepth);
            addTransparentDepthPrepass(graph, resources.depth, scene, m_transparentRefractionDepthPrepassDrawList,
                                       "Transparent Refraction Depth Prepass", perPixelSorting);
            if (perPixelSorting) {
                addForwardPass(graph, resources, resources.color, resources.depth, resources.lightData,
                               resources.lightList, resources.clusterLightList, resources.lightFptlBuffer,
                               resources.lightClusterBuffer, resources.directionalShadow, resources.punctualShadow,
                               resources.areaShadow, resources.shadowContext, resources.contactShadow, scene, true,
                               false, &m_transparentPreRefractionDrawList, resources.transparentPreRefractionDepth,
                               "Forward PreRefraction Front", TransparentPassRoute::PreRefractionFront);
                addForwardPass(graph, resources, resources.transparentPreRefractionColor, resources.depth,
                               resources.lightData, resources.lightList, resources.clusterLightList,
                               resources.lightFptlBuffer, resources.lightClusterBuffer, resources.directionalShadow,
                               resources.punctualShadow, resources.areaShadow, resources.shadowContext,
                               resources.contactShadow, scene, true, false, &m_transparentPreRefractionDrawList, {},
                               "Forward PreRefraction Behind", TransparentPassRoute::PreRefractionBehind);
                addTransparentRefractionSourcePass(graph, resources);
                addTransparentPreRefractionCompositePass(graph, resources);
                addTransparent(&m_transparentRefractionDrawList, {}, "Forward Refraction");
            } else {
                addForwardPass(graph, resources, resources.transparentPreRefractionColor, resources.depth,
                               resources.lightData, resources.lightList, resources.clusterLightList,
                               resources.lightFptlBuffer, resources.lightClusterBuffer, resources.directionalShadow,
                               resources.punctualShadow, resources.areaShadow, resources.shadowContext,
                               resources.contactShadow, scene, true, false, &m_transparentPreRefractionDrawList,
                               resources.transparentPreRefractionDepth, "Forward PreRefraction");
                addTransparentRefractionSourcePass(graph, resources);
                addTransparent(&m_transparentRefractionDrawList, {}, "Forward Refraction");
                addTransparentPreRefractionCompositePass(graph, resources);
            }
        } else {
            addTransparentDepthPrepass(graph, resources.depth, scene);
            addTransparent(nullptr, {}, nullptr);
        }
        addTransparentMotionVectorsPass(graph, resources.motionVector, resources.depth, scene);
        return;
    }

    constexpr std::uint32_t kEffectLevelBatch = 0xffffffffu;
    struct Submission {
        ::vfx::Effect* effect = nullptr;
        std::uint32_t batchIndex = kEffectLevelBatch;
        DrawSortKey key;
    };
    std::vector<Submission> submissions;
    submissions.reserve(m_vfxInstanceRuntimes.size());
    std::vector<std::uint32_t> activeInstances;
    std::size_t effectCount = 0;
    const Vec3 cameraPosition = m_viewState.cameraPosition();
    const auto boundsCenter = [&](const ::vfx::Bounds& bounds, const VfxInstanceRuntime& runtime,
                                  std::size_t instanceIndex) {
        if (bounds.valid) {
            return Vec3{(bounds.min.x + bounds.max.x) * 0.5f, (bounds.min.y + bounds.max.y) * 0.5f,
                        (bounds.min.z + bounds.max.z) * 0.5f};
        }
        if (instanceIndex < runtime.instances.size()) {
            return runtime.instances[instanceIndex].position;
        }
        return cameraPosition;
    };
    const auto appendSubmission = [&](const VfxInstanceRuntime& runtime, std::uint32_t batchIndex, const Vec3& center) {
        Submission submission;
        submission.effect = runtime.effect;
        submission.batchIndex = batchIndex;
        submission.key.renderQueue = kRenderQueueTransparent;
        submission.key.distance = length(cameraPosition - center);
        submission.key.quantizedDistance = quantizeDrawDistance(submission.key.distance);
        submission.key.sequence = static_cast<uint32_t>(m_transparentDrawList.size() + submissions.size());
        submissions.push_back(submission);
    };
    for (const VfxInstanceRuntime& runtime : m_vfxInstanceRuntimes) {
        if (runtime.effect == nullptr || runtime.effect->isCulled()) {
            continue;
        }
        const std::uint32_t batchCount = runtime.effect->outputBatchCount();
        if (batchCount > 1u) {
            const std::uint32_t batchSize = std::max(runtime.effect->outputBatchSize(), 1u);
            activeInstances.clear();
            const std::size_t instanceCount = runtime.effect->instanceCount();
            for (std::size_t i = 0; i < instanceCount; ++i) {
                if (!runtime.effect->isInstanceCulled(i)) {
                    activeInstances.push_back(static_cast<std::uint32_t>(i));
                }
            }
            bool added = false;
            for (std::uint32_t batch = 0; batch < batchCount; ++batch) {
                const std::size_t first = static_cast<std::size_t>(batch) * batchSize;
                if (first >= activeInstances.size()) {
                    break;
                }
                const std::size_t last = std::min(first + batchSize, activeInstances.size());
                ::vfx::Bounds batchBounds;
                for (std::size_t i = first; i < last; ++i) {
                    const ::vfx::Bounds instance = runtime.effect->instanceBounds(activeInstances[i]);
                    if (!instance.valid) {
                        continue;
                    }
                    if (!batchBounds.valid) {
                        batchBounds = instance;
                    } else {
                        batchBounds.min.x = std::min(batchBounds.min.x, instance.min.x);
                        batchBounds.min.y = std::min(batchBounds.min.y, instance.min.y);
                        batchBounds.min.z = std::min(batchBounds.min.z, instance.min.z);
                        batchBounds.max.x = std::max(batchBounds.max.x, instance.max.x);
                        batchBounds.max.y = std::max(batchBounds.max.y, instance.max.y);
                        batchBounds.max.z = std::max(batchBounds.max.z, instance.max.z);
                    }
                }
                appendSubmission(runtime, batch, boundsCenter(batchBounds, runtime, activeInstances[first]));
                added = true;
            }
            if (added) {
                ++effectCount;
            }
            continue;
        }
        const ::vfx::Bounds bounds = runtime.effect->visibleBounds();
        appendSubmission(runtime, kEffectLevelBatch, boundsCenter(bounds, runtime, 0u));
        ++effectCount;
    }
    std::stable_sort(submissions.begin(), submissions.end(), [](const Submission& lhs, const Submission& rhs) {
        return drawSortKeyLess(lhs.key, rhs.key, kTransparentSortingCriteria);
    });
    if (submissions.empty()) {
        if (vfxVisible) {
            addVfxMotionVectorsPass(graph, resources);
        }
        addTransparentDepthPrepass(graph, resources.depth, scene);
        addTransparent(nullptr, {}, nullptr);
        addTransparentMotionVectorsPass(graph, resources.motionVector, resources.depth, scene);
        return;
    }

    m_vfxRuntime->beginOutputFrame();
    addTransparentDepthPrepass(graph, resources.depth, scene);
    const std::vector<DrawItem>& items = m_transparentDrawList.items();
    uint32_t segmentStart = 0;
    uint32_t cursor = 0;
    std::size_t segmentCount = 0;
    std::size_t effectIndex = 0;
    for (const Submission& submission : submissions) {
        while (cursor < items.size() &&
               !drawSortKeyLess(submission.key, items[cursor].sortKey, kTransparentSortingCriteria)) {
            ++cursor;
        }
        if (cursor > segmentStart) {
            auto segment = std::make_unique<DrawList>();
            segment->buildRange(m_transparentDrawList, segmentStart, cursor - segmentStart);
            DrawList* segmentPtr = segment.get();
            m_vfxTransparentSegments.push_back(std::move(segment));
            const std::string name = "Forward Transparent " + std::to_string(segmentCount++);
            addTransparent(segmentPtr, {}, name.c_str());
            segmentStart = cursor;
        }
        std::string name = "VFX Output " + std::to_string(effectIndex++);
        if (submission.batchIndex != kEffectLevelBatch) {
            name += " Batch " + std::to_string(submission.batchIndex);
        }
        addVfxOutputPass(graph, resources, submission.effect, name.c_str(), submission.batchIndex);
    }
    if (segmentStart < items.size()) {
        auto segment = std::make_unique<DrawList>();
        segment->buildRange(m_transparentDrawList, segmentStart, static_cast<uint32_t>(items.size() - segmentStart));
        DrawList* segmentPtr = segment.get();
        m_vfxTransparentSegments.push_back(std::move(segment));
        const std::string name = "Forward Transparent " + std::to_string(segmentCount++);
        addTransparent(segmentPtr, {}, name.c_str());
    }
    if (!m_vfxTransparentSortLogged) {
        HBG_LOGI("VFX transparent order: effects={} batches={} segments={}", effectCount, submissions.size(),
                 segmentCount);
        m_vfxTransparentSortLogged = true;
    }
    addVfxMotionVectorsPass(graph, resources);
    addTransparentMotionVectorsPass(graph, resources.motionVector, resources.depth, scene);
}

void ForwardRenderer::renderVfxShadow(gfx::Encoder& encoder, bgfx::ViewId view, const ShadowRequest& request) {
    if (m_vfxRuntime == nullptr || !m_vfxActive || !m_vfxHasShadowCasters) {
        return;
    }
    m_globalBinder.upload(m_globalUniforms);
    m_vfxBackend->begin(encoder, view);
    m_vfxRuntime->encodeShadow(*m_vfxBackend, toVfxMatrix(request.viewProj));
    m_vfxBackend->end();
}

void ForwardRenderer::recordForwardFrame(RenderGraph& graph, FramePassResources& resources, const RenderScene& scene,
                                         DebugDisplayMode debugMode, bool materialDebug) {
    m_bakedGIActive = false;
    m_passUniforms.lightmapParams2.w = 0.0f;
    addVirtualTextureFeedbackClearPass(graph, resources.vtFeedback);
    if (debugMode == DebugDisplayMode::Lightmap) {
        addDebugLightmapPass(graph, resources.color, resources.depth, scene);
        return;
    }
    if (materialDebug) {
        addDebugMaterialPass(graph, resources.color, resources.depth, scene, debugMode);
        return;
    }
    addSkyPass(graph, resources.color, resources.skyEnvironment);
    const bool vfxVisible = debugMode == DebugDisplayMode::None || debugMode == DebugDisplayMode::MotionVectors;
    resources.contactShadow = addContactShadowPass(graph, resources, false);
    m_bakedGIActive = !m_deferredActive && m_depthPrepassActive && m_lightmapSet.valid() &&
                      !m_bakedGIDrawList.empty() && bakedGIProgramsReady();
    m_passUniforms.lightmapParams2.w = m_bakedGIActive ? 1.0f : 0.0f;
    addBakedGIDrawPass(graph, resources, scene, m_bakedGIDrawList);
    addForwardPass(graph, resources, resources.color, resources.depth, resources.lightData, resources.lightList,
                   resources.clusterLightList, resources.lightFptlBuffer, resources.lightClusterBuffer,
                   resources.directionalShadow, resources.punctualShadow, resources.areaShadow, resources.shadowContext,
                   resources.contactShadow, scene, false);
    addStandardVirtualTextureFeedbackPass(graph, scene);
    addPlanarLightPasses(graph, resources, scene);
    addSpritePass(graph, resources, scene);
    addPlanarVolumePasses(graph, resources, scene);
    addTransparentFramePasses(graph, scene, resources, vfxVisible);
    addBakedGIForwardCompositePass(graph, resources);
    addDistortionPasses(graph, scene, resources);
    addWireframePass(graph, resources.color, resources.depth, scene);
}

void ForwardRenderer::recordDeferredFrame(RenderGraph& graph, FramePassResources& resources, const RenderScene& scene,
                                          DebugDisplayMode debugMode, bool materialDebug) {
    m_bakedGIActive = false;
    m_passUniforms.lightmapParams2.w = 0.0f;
    addVirtualTextureFeedbackClearPass(graph, resources.vtFeedback);
    if (debugMode == DebugDisplayMode::Lightmap) {
        addDebugLightmapPass(graph, resources.color, resources.depth, scene);
        return;
    }
    if (isGbufferDebug(debugMode)) {
        addDecalPasses(graph, resources, scene);
        addGBufferClearPass(graph, resources.gbuffer, resources.depth, resources.fullscreen);
        addGBufferPass(graph, resources, scene);
        addDebugGBufferPass(graph, resources, debugMode);
        return;
    }
    if (materialDebug) {
        addDebugMaterialPass(graph, resources.color, resources.depth, scene, debugMode);
        return;
    }
    m_bakedGIActive = debugMode == DebugDisplayMode::None && m_depthPrepassActive && m_lightmapSet.valid() &&
                      !m_bakedGIDrawList.empty() && bakedGIProgramsReady();
    m_litVariantTileActive = false;
    const bool d3dAdvancedTile = bgfx::getRendererType() == bgfx::RendererType::Direct3D11 && m_advancedMaterialActive;
    if (d3dAdvancedTile && m_litVariantTilesEnabled && m_frameIndex == 0 && !m_litVariantTileWarningLogged) {
        HBG_LOGW("D3D11 advanced lit-variant tiles use no-opt compute shaders; "
                 "falling back to the raster stencil path");
        m_litVariantTileWarningLogged = true;
    }
    if (m_litVariantTilesEnabled && m_litVariantsActive && m_gpuLightListBufferActive && !d3dAdvancedTile &&
        debugMode == DebugDisplayMode::None && resources.litTileFeatureFlags.valid() &&
        resources.litIndirectArgs.valid()) {
        bool programsValid =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LitMaterialFlags, 0, 0}).valid() &&
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LitVariantIndirectClear, 0, 0}).valid() &&
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::LitVariantIndirect, 0, 0}).valid();
        for (uint32_t variant = 0; programsValid && variant < kLitVariantCount; ++variant) {
            programsValid = m_shaderLibrary
                                .program(shader::ProgramKey{shader::PassId::DeferredLightingVariantCompute, variant,
                                                            shader::kLightListBufferProgramKey})
                                .valid();
        }
        m_litVariantTileActive = programsValid;
        if (!programsValid && m_frameIndex == 0 && !m_litVariantTileWarningLogged) {
            HBG_LOGW("lit variant tiles requested but unavailable (compute programs); "
                     "falling back to the raster stencil path");
            m_litVariantTileWarningLogged = true;
        }
    }
    m_passUniforms.litVariantParams = Vec4(static_cast<float>(m_litLightFlags), static_cast<float>(m_litTileListBase),
                                           m_litVariantTileActive ? 1.0f : 0.0f, static_cast<float>(kLightTileSize));

    addSkyPass(graph, resources.color, resources.skyEnvironment);
    const bool vfxVisible = debugMode == DebugDisplayMode::None || debugMode == DebugDisplayMode::MotionVectors;
    addDecalPasses(graph, resources, scene);
    addGBufferClearPass(graph, resources.gbuffer, resources.depth, resources.fullscreen);
    addGBufferPass(graph, resources, scene);
    addBakedGIDrawPass(graph, resources, scene, m_gbufferDrawList);
    addContactShadowPass(graph, resources, true);
    resources.contactShadow = resources.gbuffer[1];
    addLitVariantTilePasses(graph, resources);
    addSSAOPasses(graph, resources);
    addDeferredLightingPass(graph, resources);
    addSSGIPasses(graph, resources);
    addBakedGICompensatePass(graph, resources);
    addSSRPasses(graph, resources);
    addForwardPass(graph, resources, resources.color, resources.depth, resources.lightData, resources.lightList,
                   resources.clusterLightList, resources.lightFptlBuffer, resources.lightClusterBuffer,
                   resources.directionalShadow, resources.punctualShadow, resources.areaShadow, resources.shadowContext,
                   resources.contactShadow, scene, false, true);
    addStandardVirtualTextureFeedbackPass(graph, scene);
    addPlanarLightPasses(graph, resources, scene);
    addSpritePass(graph, resources, scene);
    addPlanarVolumePasses(graph, resources, scene);
    addTransparentFramePasses(graph, scene, resources, vfxVisible);
    addDistortionPasses(graph, scene, resources);
    addWireframePass(graph, resources.color, resources.depth, scene);
}

void ForwardRenderer::renderBakedGIDraws(gfx::Encoder& encoder, bgfx::ViewId view, const DrawList& list,
                                         const RenderScene& scene) {
    if (m_resources == nullptr || !m_lightmapSet.valid() || list.empty() || !m_lightmapSampler.valid()) {
        return;
    }

    m_globalBinder.upload(m_globalUniforms);
    m_passBinder.upload(m_passUniforms);
    m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(kRenderingLayersMask), 0.0f, 0.0f, 0.0f);

    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    const std::vector<GpuMaterial>& materials = m_materialSystem.materials();
    for (const DrawBatch& batch : list.batches()) {
        if (batch.firstItem + batch.itemCount > list.items().size() || batch.meshIndex >= meshes.size() ||
            batch.materialIndex >= materials.size() || batch.materialIndex >= scene.materials.size()) {
            continue;
        }

        const GpuMesh& mesh = meshes[batch.meshIndex];
        const GpuMaterial& material = materials[batch.materialIndex];
        const asset::Material& sourceMaterial = scene.materials[batch.materialIndex];
        if (sourceMaterial.type != asset::MaterialType::Lit || m_graphMaterialSystem.hasMaterial(batch.materialIndex)) {
            continue;
        }
        const gfx::ProgramHandle program =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGI, material.variantKey, 0});
        if (!program.valid() || !mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
            continue;
        }

        encoder.setState(bakedGIState(sourceMaterial));
        m_materialBinder.upload(material.uniforms);
        encoder.setTexture(1, m_materialSamplers.baseColorMap, material.baseColorTexture);
        encoder.setTexture(2, m_materialSamplers.normalMap, material.normalTexture);

        for (uint32_t index = 0; index < batch.itemCount; ++index) {
            const DrawItem& item = list.items()[batch.firstItem + index];
            const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
            if (lightmap.params.x < 0.5f) {
                continue;
            }
            m_objectUniforms.lightmapST = lightmap.st;
            m_objectUniforms.lightmapParams = lightmap.params;
            m_objectBinder.upload(m_objectUniforms);
            encoder.setTexture(15, m_lightmapSampler, m_lightmapSet.shArray(), BGFX_SAMPLER_UVW_CLAMP);
            encoder.setTransform(item.world.data());
            encoder.setVertexBuffer(0, mesh.vertexBuffer);
            encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
            encoder.submit(view, program);
        }
    }
}

bool ForwardRenderer::bakedGIProgramsReady() {
    if (!m_lightmapSampler.valid()) {
        return false;
    }
    for (const DrawItem& item : m_bakedGIDrawList.items()) {
        if (item.materialIndex >= m_materialSystem.materials().size() ||
            !m_shaderLibrary
                 .program(shader::ProgramKey{shader::PassId::BakedGI,
                                             m_materialSystem.materials()[item.materialIndex].variantKey, 0})
                 .valid()) {
            return false;
        }
    }
    return true;
}

void ForwardRenderer::renderBakedGIPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                        const DrawList& list, const RenderScene& scene) {
    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    encoder.touch(view);
    renderBakedGIDraws(encoder, view, list, scene);
}

void ForwardRenderer::renderBakedGICompensatePass(gfx::Encoder& encoder, bgfx::ViewId view,
                                                  gfx::FrameBufferHandle frameBuffer, gfx::TextureHandle bakedIndirect,
                                                  gfx::TextureHandle depthPyramid, gfx::TextureHandle ssao,
                                                  const std::array<gfx::TextureHandle, 5>& gbuffer) {
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGICompensate, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !bakedIndirect.valid() || !depthPyramid.valid() ||
        !std::all_of(gbuffer.begin(), gbuffer.end(), [](gfx::TextureHandle texture) { return texture.valid(); })) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_NONE, 0, 1.0f, 0);
    encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_BLEND_ADD | BGFX_STATE_MSAA);

    m_globalBinder.upload(m_globalUniforms);
    m_passBinder.upload(m_passUniforms);
    m_environmentBinder.upload(m_environmentUniforms);
    m_ssaoBinder.upload(m_ssaoUniforms);
    m_objectUniforms.lightLayerMask =
        Vec4(static_cast<float>(kRenderingLayersMask), 127.0f, 0.0f, m_deferredLightLayersActive ? 1.0f : 0.0f);
    m_objectBinder.upload(m_objectUniforms);

    for (std::size_t index = 0; index < 4; ++index) {
        encoder.setTexture(static_cast<uint8_t>(index), m_gbufferSamplers[index], gbuffer[index],
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    }
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(11, m_ssaoSampler, ssao.valid() ? ssao : m_ssaoFallback,
                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(12, m_gbufferSamplers[4], gbuffer[4], BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(13, m_bakedIndirectSampler, bakedIndirect, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderBakedGIForwardCompositePass(gfx::Encoder& encoder, bgfx::ViewId view,
                                                        gfx::FrameBufferHandle frameBuffer,
                                                        gfx::TextureHandle bakedIndirect) {
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::BakedGIForwardComposite, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !bakedIndirect.valid() ||
        !m_refractionSourceDepthSampler.valid() || !m_refractionPreColorSampler.valid() ||
        !m_bakedGICompositeModeUniform.valid()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_NONE, 0, 1.0f, 0);
    const float mode = 0.0f;
    encoder.setUniform(m_bakedGICompositeModeUniform, &mode, 1);
    encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_BLEND_ADD | BGFX_STATE_MSAA);
    encoder.setTexture(13, m_bakedIndirectSampler, bakedIndirect, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(0, m_refractionSourceDepthSampler, m_bakedIndirectFallback,
                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(1, m_refractionPreColorSampler, m_bakedIndirectFallback,
                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::addBakedGIDrawPass(RenderGraph& graph, const FramePassResources& resources,
                                         const RenderScene& scene, const DrawList& list) {
    if (!m_bakedGIActive || !resources.bakedIndirect.valid() || !resources.depth.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Baked GI");
    pass.setColorAttachment(resources.bakedIndirect);
    pass.readTexture(resources.depth);
    pass.setDepthAttachment(resources.depth);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene, &list](RenderGraphContext& context) {
        renderBakedGIPass(context.encoder(), context.viewId(), context.frameBuffer(), list, scene);
    });
}

void ForwardRenderer::addBakedGICompensatePass(RenderGraph& graph, const FramePassResources& resources) {
    if (!m_bakedGIActive || !resources.bakedIndirect.valid() || !resources.color.valid() ||
        !resources.depthPyramid.valid() || !resources.fullscreen.valid() ||
        !std::all_of(resources.gbuffer.begin(), resources.gbuffer.end(),
                     [](RenderGraphTextureHandle texture) { return texture.valid(); })) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Baked GI Compensate");
    pass.setColorAttachment(resources.color);
    pass.readTexture(resources.bakedIndirect);
    pass.readTexture(resources.depthPyramid);
    for (RenderGraphTextureHandle gbuffer : resources.gbuffer) {
        pass.readTexture(gbuffer);
    }
    if (resources.ssao.valid()) {
        pass.readTexture(resources.ssao);
    }
    pass.readBuffer(resources.fullscreen);
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources](RenderGraphContext& context) {
        const std::array<gfx::TextureHandle, 5> gbuffer = {
            context.texture(resources.gbuffer[0]), context.texture(resources.gbuffer[1]),
            context.texture(resources.gbuffer[2]), context.texture(resources.gbuffer[3]),
            context.texture(resources.gbuffer[4]),
        };
        renderBakedGICompensatePass(context.encoder(), context.viewId(), context.frameBuffer(),
                                    context.texture(resources.bakedIndirect), context.texture(resources.depthPyramid),
                                    resources.ssao.valid() ? context.texture(resources.ssao) : gfx::TextureHandle{},
                                    gbuffer);
    });
}

void ForwardRenderer::addBakedGIForwardCompositePass(RenderGraph& graph, const FramePassResources& resources) {
    if (!m_bakedGIActive || !resources.bakedIndirect.valid() || !resources.color.valid() ||
        !resources.fullscreen.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Baked GI Forward Composite");
    pass.setColorAttachment(resources.color);
    pass.readTexture(resources.bakedIndirect);
    pass.readBuffer(resources.fullscreen);
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources](RenderGraphContext& context) {
        renderBakedGIForwardCompositePass(context.encoder(), context.viewId(), context.frameBuffer(),
                                          context.texture(resources.bakedIndirect));
    });
}

bool ForwardRenderer::ensureVirtualTextureFeedback(uint16_t width, uint16_t height) {
    if (m_resources == nullptr || width == 0 || height == 0 || !m_graphMaterialSystem.hasVirtualTextureMaterials()) {
        releaseVirtualTextureFeedback();
        return false;
    }
    if (m_vtFeedbackWidth == width && m_vtFeedbackHeight == height && m_vtFeedback.valid() &&
        m_vtFeedbackReadback.valid()) {
        return true;
    }
    if (m_vtFeedbackReadbackPending) {
        return false;
    }
    releaseVirtualTextureFeedback();

    const auto createFeedbackTarget = [&](const char* targetName, gfx::TextureHandle& target) {
        gfx::TextureDesc feedbackDesc;
        feedbackDesc.width = width;
        feedbackDesc.height = height;
        feedbackDesc.format = gfx::TextureFormat::RGBA32F;
        feedbackDesc.renderTarget = true;
        feedbackDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        feedbackDesc.name = targetName;
        target = m_resources->createTexture(feedbackDesc);
        if (!target.valid()) {
            HBG_LOGW("virtual texture feedback: failed to create the {} target", targetName);
            return false;
        }
        return true;
    };
    if (!createFeedbackTarget("graph.virtualTexture.feedback", m_vtFeedback)) {
        releaseVirtualTextureFeedback();
        return false;
    }

    gfx::TextureDesc readbackDesc;
    readbackDesc.width = width;
    readbackDesc.height = height;
    readbackDesc.format = gfx::TextureFormat::RGBA32F;
    readbackDesc.flags =
        BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK | BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    readbackDesc.name = "graph.virtualTexture.feedbackReadback";
    m_vtFeedbackReadback = m_resources->createTexture(readbackDesc);
    if (!m_vtFeedbackReadback.valid()) {
        releaseVirtualTextureFeedback();
        HBG_LOGW("virtual texture feedback: failed to create the readback target");
        return false;
    }
    m_vtFeedbackReadbackData.assign(static_cast<std::size_t>(width) * height * 16u, 0u);
    m_vtFeedbackWidth = width;
    m_vtFeedbackHeight = height;
    m_vtFeedbackLogged = false;
    return true;
}

void ForwardRenderer::releaseVirtualTextureFeedback() {
    if (m_vtFeedbackReadbackPending) {
        static std::vector<uint8_t>* abandonedFeedbackReadback = nullptr;
        if (abandonedFeedbackReadback == nullptr) {
            abandonedFeedbackReadback = new std::vector<uint8_t>();
        }
        *abandonedFeedbackReadback = std::move(m_vtFeedbackReadbackData);
        m_vtFeedback = {};
        m_vtFeedbackSecondary = {};
        m_vtFeedbackTertiary = {};
        m_vtFeedbackReadback = {};
        m_vtFeedbackWidth = 0;
        m_vtFeedbackHeight = 0;
        m_vtFeedbackReadbackPending = false;
        return;
    }
    if (m_resources != nullptr) {
        if (m_vtFeedback.valid()) {
            m_resources->destroyTexture(m_vtFeedback);
        }
        if (m_vtFeedbackSecondary.valid()) {
            m_resources->destroyTexture(m_vtFeedbackSecondary);
        }
        if (m_vtFeedbackTertiary.valid()) {
            m_resources->destroyTexture(m_vtFeedbackTertiary);
        }
        if (m_vtFeedbackReadback.valid()) {
            m_resources->destroyTexture(m_vtFeedbackReadback);
        }
    }
    m_vtFeedback = {};
    m_vtFeedbackSecondary = {};
    m_vtFeedbackTertiary = {};
    m_vtFeedbackReadback = {};
    m_vtFeedbackReadbackData.clear();
    m_vtFeedbackWidth = 0;
    m_vtFeedbackHeight = 0;
    m_vtFeedbackReadbackPending = false;
}

void ForwardRenderer::addVirtualTextureFeedbackClearPass(RenderGraph& graph, RenderGraphTextureHandle feedback) {
    if (!feedback.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("VT Feedback Clear");
    pass.setColorAttachment(feedback);
    pass.allowCulling(false);
    pass.setRenderFunc([this](RenderGraphContext& context) {
        context.encoder().setViewRect(context.viewId(), 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
        context.encoder().setViewFrameBuffer(context.viewId(), context.frameBuffer());
        context.encoder().setViewClear(context.viewId(), BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
        context.encoder().touch(context.viewId());
    });
}

void ForwardRenderer::submitVirtualTextureFeedbackReadback(uint16_t width, uint16_t height) {
    if (m_resources == nullptr || !m_vtFeedback.valid() || !m_vtFeedbackReadback.valid() ||
        m_vtFeedbackReadbackPending || width == 0 || height == 0) {
        return;
    }
    if (m_frameIndex == 0) {
        return;
    }
    if (m_frameIndex < m_vtFeedbackLastSubmitFrame + kVtFeedbackInterval) {
        return;
    }
    bgfx::TextureRegion primaryDst;
    primaryDst.init(m_resources->native(m_vtFeedbackReadback), 0, 0, width, height);
    bgfx::TextureRegion primarySrc;
    primarySrc.init(m_resources->native(m_vtFeedback), 0, 0, width, height);
    bgfx::setViewRect(kVtFeedbackBlitView, 0, 0, width, height);
    bgfx::blit(kVtFeedbackBlitView, primaryDst, primarySrc);
    bgfx::touch(kVtFeedbackBlitView);

    std::fill(m_vtFeedbackReadbackData.begin(), m_vtFeedbackReadbackData.end(), static_cast<uint8_t>(0xcdu));
    const uint32_t expectedFrame =
        bgfx::read({.handle = m_resources->native(m_vtFeedbackReadback), .width = width, .height = height},
                   m_vtFeedbackReadbackData.data());
    if (expectedFrame == 0) {
        HBG_LOGW("virtual texture feedback: readback request failed");
        return;
    }
    m_vtFeedbackSubmitFrame = m_frameIndex;
    m_vtFeedbackLastSubmitFrame = m_frameIndex;
    m_vtFeedbackReadbackPending = true;
}

void ForwardRenderer::pollVirtualTextureFeedbackReadback() {
    if (!m_vtFeedbackReadbackPending || m_vtFeedbackReadbackData.empty()) {
        return;
    }
    if (m_frameIndex < m_vtFeedbackSubmitFrame + kVtFeedbackReadbackDelay) {
        return;
    }
    if (std::all_of(m_vtFeedbackReadbackData.begin(), m_vtFeedbackReadbackData.end(),
                    [](uint8_t value) { return value == 0xcdu; })) {
        if (m_frameIndex > m_vtFeedbackSubmitFrame + 30u) {
            HBG_LOGW("virtual texture feedback: readback did not complete");
            m_vtFeedbackReadbackPending = false;
        }
        return;
    }
    const uint32_t requests = m_graphMaterialSystem.applyVirtualTextureFeedbackPacked(
        m_vtFeedbackReadbackData.data(), m_vtFeedbackWidth, m_vtFeedbackHeight);
    m_graphMaterialSystem.flushVirtualTextureFeedback();
    m_vtFeedbackReadbackPending = false;
    if (!m_vtFeedbackLogged || requests != 0u) {
        HBG_LOGI("virtual texture feedback: {} page requests from {}x{} readback", requests, m_vtFeedbackWidth,
                 m_vtFeedbackHeight);
        m_vtFeedbackLogged = true;
    }
}

bool ForwardRenderer::ensureStandardVirtualTextureFeedback(uint16_t renderWidth, uint16_t renderHeight) {
    if (m_resources == nullptr || renderWidth == 0 || renderHeight == 0 ||
        m_virtualTextureCache.stats().textures == 0) {
        releaseStandardVirtualTextureFeedback();
        return false;
    }
    const uint16_t width = static_cast<uint16_t>(std::max(1u, renderWidth / 4u));
    const uint16_t height = static_cast<uint16_t>(std::max(1u, renderHeight / 4u));
    if (m_stdVtFeedbackWidth == width && m_stdVtFeedbackHeight == height &&
        m_stdVtFeedbackFrameBuffer.valid() && m_stdVtFeedbackReadback.valid()) {
        return true;
    }
    if (m_stdVtFeedbackReadbackPending) {
        return false;
    }
    releaseStandardVirtualTextureFeedback();

    gfx::TextureDesc colorDesc;
    colorDesc.width = width;
    colorDesc.height = height;
    colorDesc.format = gfx::TextureFormat::RGBA8;
    colorDesc.renderTarget = true;
    colorDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    colorDesc.name = "virtualTexture.standardFeedback";
    m_stdVtFeedbackColor = m_resources->createTexture(colorDesc);
    gfx::TextureDesc depthDesc;
    depthDesc.width = width;
    depthDesc.height = height;
    depthDesc.format = gfx::TextureFormat::D32F;
    depthDesc.depthStencil = true;
    depthDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    depthDesc.name = "virtualTexture.standardFeedbackDepth";
    m_stdVtFeedbackDepth = m_resources->createTexture(depthDesc);
    if (!m_stdVtFeedbackColor.valid() || !m_stdVtFeedbackDepth.valid()) {
        releaseStandardVirtualTextureFeedback();
        HBG_LOGW("standard virtual texture feedback: failed to create the {}x{} target", width, height);
        return false;
    }
    gfx::FrameBufferKey key;
    key.attachments = {m_stdVtFeedbackColor, m_stdVtFeedbackDepth};
    m_stdVtFeedbackFrameBuffer =
        m_resources->createFrameBuffer(key, "virtualTexture.standardFeedbackFramebuffer");
    if (!m_stdVtFeedbackFrameBuffer.valid()) {
        releaseStandardVirtualTextureFeedback();
        HBG_LOGW("standard virtual texture feedback: failed to create the framebuffer");
        return false;
    }

    gfx::TextureDesc readbackDesc;
    readbackDesc.width = width;
    readbackDesc.height = height;
    readbackDesc.format = gfx::TextureFormat::RGBA8;
    readbackDesc.flags =
        BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK | BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    readbackDesc.name = "virtualTexture.standardFeedbackReadback";
    m_stdVtFeedbackReadback = m_resources->createTexture(readbackDesc);
    if (!m_stdVtFeedbackReadback.valid()) {
        releaseStandardVirtualTextureFeedback();
        HBG_LOGW("standard virtual texture feedback: failed to create the readback target");
        return false;
    }
    m_stdVtFeedbackReadbackData.assign(static_cast<std::size_t>(width) * height * 4u, 0u);
    m_stdVtFeedbackWidth = width;
    m_stdVtFeedbackHeight = height;
    m_stdVtFeedbackLogged = false;
    HBG_LOGI("standard virtual texture: feedback target {}x{}", width, height);
    return true;
}

void ForwardRenderer::releaseStandardVirtualTextureFeedback() {
    if (m_stdVtFeedbackReadbackPending) {
        static std::vector<uint8_t>* abandonedFeedbackReadback = nullptr;
        if (abandonedFeedbackReadback == nullptr) {
            abandonedFeedbackReadback = new std::vector<uint8_t>();
        }
        *abandonedFeedbackReadback = std::move(m_stdVtFeedbackReadbackData);
        m_stdVtFeedbackColor = {};
        m_stdVtFeedbackReadback = {};
        m_stdVtFeedbackWidth = 0;
        m_stdVtFeedbackHeight = 0;
        m_stdVtFeedbackReadbackPending = false;
        return;
    }
    if (m_resources != nullptr) {
        if (m_stdVtFeedbackColor.valid()) {
            m_resources->destroyTexture(m_stdVtFeedbackColor);
        }
        if (m_stdVtFeedbackReadback.valid()) {
            m_resources->destroyTexture(m_stdVtFeedbackReadback);
        }
    }
    m_stdVtFeedbackColor = {};
    m_stdVtFeedbackReadback = {};
    m_stdVtFeedbackReadbackData.clear();
    m_stdVtFeedbackWidth = 0;
    m_stdVtFeedbackHeight = 0;
    m_stdVtFeedbackReadbackPending = false;
}

void ForwardRenderer::renderStandardVirtualTextureFeedback(gfx::Encoder& encoder, bgfx::ViewId view,
                                                           gfx::FrameBufferHandle frameBuffer,
                                                           const RenderScene& scene) {
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::VirtualTextureFeedback, 0, 0});
    if (!program.valid()) {
        return;
    }
    const uint16_t renderWidth = m_viewState.renderWidth();
    const float lodBias = -std::log2(static_cast<float>(renderWidth) /
                                     static_cast<float>(m_stdVtFeedbackWidth));
    encoder.setViewRect(view, 0, 0, m_stdVtFeedbackWidth, m_stdVtFeedbackHeight);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    encoder.setViewMode(view, bgfx::ViewMode::Sequential);

    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    const std::vector<GpuMaterial>& materials = m_materialSystem.materials();
    for (const DrawItem& item : m_opaqueDrawList.items()) {
        if (item.meshIndex >= meshes.size() || item.materialIndex >= materials.size() ||
            item.materialIndex >= scene.materials.size() || item.indexCount == 0) {
            continue;
        }
        const asset::Material& material = scene.materials[item.materialIndex];
        if (material.virtualTexture < 0) {
            continue;
        }
        const GpuMesh& mesh = meshes[item.meshIndex];
        if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
            continue;
        }
        const VirtualTextureCache::GpuTexture* texture =
            m_virtualTextureCache.get(material.virtualTexture);
        if (texture == nullptr || !texture->valid()) {
            continue;
        }
        gfx::generated::VirtualTextureUniforms uniforms;
        uniforms.params = Vec4(static_cast<float>(texture->width), static_cast<float>(texture->height),
                               static_cast<float>(texture->tableWidth),
                               static_cast<float>(texture->tableHeight));
        uniforms.layer = Vec4(static_cast<float>(texture->tableMips), 0.0f, lodBias,
                              static_cast<float>(texture->pageSize));
        uniforms.flags = Vec4(0.0f, 0.0f, static_cast<float>(texture->apron),
                              static_cast<float>(material.virtualTexture + 1));
        uniforms.cache = Vec4(static_cast<float>(texture->physicalWidth),
                              static_cast<float>(texture->physicalHeight),
                              static_cast<float>(texture->physicalSlots), 0.0f);
        m_virtualTextureBinder.upload(uniforms);
        encoder.setState(forwardState(material, false, false));
        encoder.setTransform(item.world.data());
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
        encoder.submit(view, program);
    }
}

void ForwardRenderer::addStandardVirtualTextureFeedbackPass(RenderGraph& graph, const RenderScene& scene) {
    if (!ensureStandardVirtualTextureFeedback(m_viewState.renderWidth(), m_viewState.renderHeight())) {
        return;
    }
    RenderGraphTextureHandle color =
        graph.importTexture(m_stdVtFeedbackColor, "VT Standard Feedback");
    if (!color.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("VT Standard Feedback");
    pass.setColorAttachment(color);
    pass.setViewSize(m_stdVtFeedbackWidth, m_stdVtFeedbackHeight);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene](RenderGraphContext& context) {
        renderStandardVirtualTextureFeedback(context.encoder(), context.viewId(), context.frameBuffer(), scene);
    });
}

void ForwardRenderer::submitStandardVirtualTextureFeedbackReadback() {
    if (m_resources == nullptr || !m_stdVtFeedbackColor.valid() || !m_stdVtFeedbackReadback.valid() ||
        m_stdVtFeedbackReadbackPending || m_stdVtFeedbackWidth == 0 || m_stdVtFeedbackHeight == 0) {
        return;
    }
    if (m_frameIndex < m_stdVtFeedbackLastSubmitFrame + 1u) {
        return;
    }
    if (m_frameIndex == 0) {
        return;
    }
    bgfx::TextureRegion destination;
    destination.init(m_resources->native(m_stdVtFeedbackReadback), 0, 0, m_stdVtFeedbackWidth,
                     m_stdVtFeedbackHeight);
    bgfx::TextureRegion source;
    source.init(m_resources->native(m_stdVtFeedbackColor), 0, 0, m_stdVtFeedbackWidth,
                m_stdVtFeedbackHeight);
    bgfx::setViewRect(kVtFeedbackBlitView, 0, 0, m_stdVtFeedbackWidth, m_stdVtFeedbackHeight);
    bgfx::blit(kVtFeedbackBlitView, destination, source);
    bgfx::touch(kVtFeedbackBlitView);

    std::fill(m_stdVtFeedbackReadbackData.begin(), m_stdVtFeedbackReadbackData.end(),
              static_cast<uint8_t>(0xcdu));
    const uint32_t expectedFrame =
        bgfx::read({.handle = m_resources->native(m_stdVtFeedbackReadback),
                    .width = m_stdVtFeedbackWidth,
                    .height = m_stdVtFeedbackHeight},
                   m_stdVtFeedbackReadbackData.data());
    if (expectedFrame == 0) {
        HBG_LOGW("standard virtual texture feedback: readback request failed");
        return;
    }
    m_stdVtFeedbackSubmitFrame = m_frameIndex;
    m_stdVtFeedbackLastSubmitFrame = m_frameIndex;
    m_stdVtFeedbackReadbackPending = true;
}

void ForwardRenderer::pollStandardVirtualTextureFeedbackReadback() {
    if (!m_stdVtFeedbackReadbackPending || m_stdVtFeedbackReadbackData.empty()) {
        return;
    }
    if (m_frameIndex < m_stdVtFeedbackSubmitFrame + kVtFeedbackReadbackDelay) {
        return;
    }
    if (std::all_of(m_stdVtFeedbackReadbackData.begin(), m_stdVtFeedbackReadbackData.end(),
                    [](uint8_t value) { return value == 0xcdu; })) {
        if (m_frameIndex > m_stdVtFeedbackSubmitFrame + 30u) {
            HBG_LOGW("standard virtual texture feedback: readback did not complete");
            m_stdVtFeedbackReadbackPending = false;
        }
        return;
    }
    m_vtFeedbackPages.clear();
    std::unordered_set<std::uint64_t> seen;
    for (std::size_t offset = 0; offset + 3 < m_stdVtFeedbackReadbackData.size(); offset += 4) {
        const std::uint32_t x = m_stdVtFeedbackReadbackData[offset + 0];
        const std::uint32_t y = m_stdVtFeedbackReadbackData[offset + 1];
        const std::uint32_t mip = m_stdVtFeedbackReadbackData[offset + 2];
        const std::uint32_t textureIndex = m_stdVtFeedbackReadbackData[offset + 3];
        if (textureIndex == 0) {
            continue;
        }
        const std::uint64_t key = (static_cast<std::uint64_t>(textureIndex - 1u) << 40u) |
                                  (static_cast<std::uint64_t>(mip) << 32u) |
                                  (static_cast<std::uint64_t>(y) << 16u) | x;
        if (!seen.insert(key).second) {
            continue;
        }
        VirtualTextureFeedbackPage page;
        page.textureIndex = textureIndex - 1u;
        page.mip = mip;
        page.x = x;
        page.y = y;
        m_vtFeedbackPages.push_back(page);
    }
    m_stdVtFeedbackReadbackPending = false;
    if (!m_stdVtFeedbackLogged || !m_vtFeedbackPages.empty()) {
        HBG_LOGI("standard virtual texture feedback: {} page requests from {}x{} readback",
                 static_cast<uint32_t>(m_vtFeedbackPages.size()), m_stdVtFeedbackWidth,
                 m_stdVtFeedbackHeight);
        m_stdVtFeedbackLogged = true;
    }
}

void ForwardRenderer::addForwardPass(RenderGraph& graph, const FramePassResources& resources,
                                     RenderGraphTextureHandle color, RenderGraphTextureHandle depth,
                                     RenderGraphTextureHandle lightData, RenderGraphTextureHandle lightList,
                                     RenderGraphTextureHandle clusterLightList, RenderGraphBufferHandle lightFptlBuffer,
                                     RenderGraphBufferHandle clusterLightListBuffer,
                                     RenderGraphTextureHandle directionalShadow,
                                     RenderGraphTextureHandle punctualShadow, RenderGraphTextureHandle areaShadow,
                                     RenderGraphBufferHandle shadowContext, RenderGraphTextureHandle contactShadow,
                                     const RenderScene& scene, bool transparent, bool forwardOnly,
                                     const DrawList* listOverride, RenderGraphTextureHandle depthOverride,
                                     const char* passName, TransparentPassRoute transparentRoute) {
    const FrameSettingsField visibility =
        transparent ? FrameSettingsField::TransparentObjects : FrameSettingsField::OpaqueObjects;
    const DrawList& list = listOverride != nullptr
                               ? *listOverride
                               : (forwardOnly ? m_forwardOpaqueDrawList : forwardDrawList(transparent));
    if (!m_frameSettings.isEnabled(visibility) || list.empty()) {
        return;
    }
    const GpuDrivenDrawData& gpuDrivenData = transparent ? m_gpuDrivenTransparent : m_gpuDrivenForward;
    const bool transparentSorted = transparent && gpuDrivenData.sorted && m_gpuDrivenTransparentSortActive;
    const RenderGraphBufferHandle gpuDrivenVisible =
        transparentSorted ? resources.gpuDrivenTransparentSortedVisible
                          : (transparent ? resources.gpuDrivenTransparentVisible : resources.gpuDrivenForwardVisible);
    const RenderGraphBufferHandle gpuDrivenIndirect =
        transparentSorted ? resources.gpuDrivenTransparentSortedIndirect
                          : (transparent ? resources.gpuDrivenTransparentIndirect : resources.gpuDrivenForwardIndirect);
    const RenderGraphBufferHandle gpuDrivenCount =
        transparent ? resources.gpuDrivenTransparentCount : resources.gpuDrivenForwardCount;
    const bool gpuDriven = listOverride == nullptr && gpuDrivenData.active && gpuDrivenVisible.valid() &&
                           gpuDrivenIndirect.valid() && (!transparentSorted || gpuDrivenCount.valid());
    RenderGraphBuilder pass = graph.addRasterPass(
        passName != nullptr
            ? passName
            : (transparent ? "Forward Transparent" : (forwardOnly ? "Forward Only Opaque" : "Forward Opaque")));
    pass.setColorAttachment(color);
    const bool preRefractionFeedback =
        listOverride == &m_transparentPreRefractionDrawList || transparentRoute != TransparentPassRoute::None;
    if (resources.vtFeedback.valid() && !preRefractionFeedback) {
        pass.setColorAttachment(resources.vtFeedback, 1);
    }
    pass.readTexture(depth);
    pass.setDepthAttachment(depthOverride.valid() ? depthOverride : depth);
    const RenderGraphTextureHandle graphSceneDepth = resources.depthPyramid;
    if (graphSceneDepth.valid()) {
        pass.readTexture(graphSceneDepth);
    }
    pass.readTexture(lightData);
    if (m_gpuLightListBufferActive && lightFptlBuffer.valid()) {
        pass.readBuffer(lightFptlBuffer);
        if (clusterLightListBuffer.valid()) {
            pass.readBuffer(clusterLightListBuffer);
        }
    } else {
        if (lightList.valid()) {
            pass.readTexture(lightList);
        }
        if (clusterLightList.valid()) {
            pass.readTexture(clusterLightList);
        }
    }
    if (directionalShadow.valid()) {
        pass.readTexture(directionalShadow);
    }
    if (punctualShadow.valid()) {
        pass.readTexture(punctualShadow);
    }
    if (areaShadow.valid() && m_shadowManager.areaRequestCount() > 0) {
        pass.readTexture(areaShadow);
    }
    if (shadowContext.valid()) {
        pass.readBuffer(shadowContext);
    }
    if (contactShadow.valid()) {
        pass.readTexture(contactShadow);
    }
    const bool refractionSourceEnabled =
        listOverride == &m_transparentRefractionDrawList && resources.transparentRefractionSourceColor.valid();
    const RenderGraphTextureHandle graphRefractionSource =
        refractionSourceEnabled ? resources.transparentRefractionSourceColor : RenderGraphTextureHandle{};
    if (graphRefractionSource.valid()) {
        pass.readTexture(graphRefractionSource);
    }
    if (gpuDriven) {
        pass.readBuffer(gpuDrivenVisible);
        pass.readBuffer(gpuDrivenIndirect);
        if (gpuDrivenCount.valid()) {
            pass.readBuffer(gpuDrivenCount);
        }
    }
    pass.setRenderFunc([this, &scene, transparent, forwardOnly, contactShadow, graphSceneDepth, graphRefractionSource,
                        gpuDriven, listOverride, transparentRoute](RenderGraphContext& context) {
        const gfx::TextureHandle sceneDepth =
            graphSceneDepth.valid() ? context.texture(graphSceneDepth) : gfx::TextureHandle{};
        const gfx::TextureHandle refractionSource =
            graphRefractionSource.valid() ? context.texture(graphRefractionSource) : gfx::TextureHandle{};
        renderForwardPass(context.encoder(), context.viewId(), context.frameBuffer(), scene, transparent, forwardOnly,
                          context.texture(contactShadow), sceneDepth, refractionSource, gpuDriven, listOverride,
                          transparentRoute);
    });
}

void ForwardRenderer::addWireframePass(RenderGraph& graph, RenderGraphTextureHandle color,
                                       RenderGraphTextureHandle depth, const RenderScene& scene) {
    if (!m_wireframe || m_wireframeDrawList.empty()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Wireframe");
    pass.setColorAttachment(color);
    pass.readTexture(depth);
    pass.setDepthAttachment(depth);
    pass.setRenderFunc([this, &scene](RenderGraphContext& context) {
        renderWireframePass(context.encoder(), context.viewId(), context.frameBuffer(), scene);
    });
}

void ForwardRenderer::addPlanarLightPasses(RenderGraph& graph, const FramePassResources& resources,
                                           const RenderScene& scene) {
    m_planarFrame = {};
    if (m_resources == nullptr || scene.sprites.empty() || scene.planarLights.empty() || !resources.color.valid()) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::PlanarLight, 0, 0});
    if (!program.valid()) {
        return;
    }

    const SortedSprites sortedSprites = sortSpritesForRender(scene.sprites, m_viewState.cameraPosition());
    if (sortedSprites.drawable.empty()) {
        return;
    }
    const PlanarLightRuns runs = buildPlanarLightRuns(scene, sortedSprites.drawable);
    if (runs.runs.empty()) {
        return;
    }

    m_planarFrame.sortedSprites = sortedSprites;
    m_planarFrame.runs = runs;
    m_planarFrame.normalTextures.assign(runs.runs.size(), RenderGraphTextureHandle{});
    m_planarFrame.shadowTextures.resize(runs.runs.size());
    m_planarFrame.shadowDepthTextures.resize(runs.runs.size());
    m_planarFrame.shadowLightIndices.resize(runs.runs.size());
    m_planarFrame.styleTextures.assign(
        runs.runs.size(), std::array<RenderGraphTextureHandle, kMaxPlanarLightStyles>{});
    const bool hasMaskSources =
        std::any_of(scene.sprites.begin(), scene.sprites.end(),
                    [](const Sprite& sprite) { return sprite.maskSource; });
    const bool normalProgramReady =
        m_planarNormalSampler.valid() &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SpritePlanarNormal, 0, 0}).valid() &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Sprite, 0, 0}).valid() &&
        m_materialSystem.samplers().baseColorMap.valid();
    const bool shadowProgramReady =
        m_planarShadowSampler.valid() && m_planarShadowParamsUniform.valid() &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::PlanarShadow, 0, 0}).valid();
    const gfx::TextureHandle whiteCookie = m_cookieAtlasFallback;
    for (const PlanarLight& light : scene.planarLights) {
        if ((light.shape != PlanarLightShape::Sprite && light.shape != PlanarLightShape::Point) ||
            light.cookieImageIndex < 0) {
            continue;
        }
        const gfx::TextureHandle cookie =
            m_materialSystem.imageTexture(scene, light.cookieImageIndex, true, false);
        if (!cookie.valid() || cookie == whiteCookie) {
            ++m_planarFrame.missingCookieAssets;
        }
    }
    if (m_planarFrame.missingCookieAssets > 0) {
        static bool warnedMissingCookie = false;
        if (!warnedMissingCookie) {
            HBG_LOGW("planar light: {} cookie asset(s) missing; using untextured light",
                     m_planarFrame.missingCookieAssets);
            warnedMissingCookie = true;
        }
    }
    bool anyStyleTexture = false;
    static bool warnedShadowLimit = false;
    const uint16_t width = m_viewState.renderWidth();
    const uint16_t height = m_viewState.renderHeight();
    for (std::size_t runIndex = 0; runIndex < runs.runs.size(); ++runIndex) {
        const PlanarLightRun& run = m_planarFrame.runs.runs[runIndex];
        const std::vector<PlanarLightStylePass> stylePasses = buildPlanarLightStylePasses(scene, run);
        RenderGraphTextureHandle normalTexture;
        if (run.needsNormals && normalProgramReady && resources.depth.valid() && !stylePasses.empty()) {
            gfx::TextureDesc desc;
            desc.width = width;
            desc.height = height;
            desc.format = gfx::TextureFormat::RGBA8;
            desc.renderTarget = true;
            desc.flags = BGFX_SAMPLER_UVW_CLAMP;
            desc.name = "planarLight.normal.run" + std::to_string(runIndex);
            normalTexture = graph.createTexture(desc, "Planar Normal " + desc.name);
            if (normalTexture.valid()) {
                m_planarFrame.normalTextures[runIndex] = normalTexture;
                const PlanarLightRun* runPtr = &run;
                const SortedSprites* sortedPtr = &m_planarFrame.sortedSprites;
                RenderGraphBuilder normalPass =
                    graph.addRasterPass("Planar Normal Run " + std::to_string(runIndex));
                normalPass.setColorAttachment(normalTexture);
                normalPass.readTexture(resources.depth);
                normalPass.setDepthAttachment(resources.depth, 0, !hasMaskSources);
                normalPass.setViewSize(width, height);
                normalPass.allowCulling(false);
                normalPass.setRenderFunc([this, &scene, sortedPtr, runPtr](RenderGraphContext& context) {
                    renderPlanarNormalPass(context.encoder(), context.viewId(), context.frameBuffer(), scene,
                                           *sortedPtr, *runPtr);
                });
            }
        }
        if (shadowProgramReady && !run.shadowIndices.empty() &&
            (!stylePasses.empty() || run.hasVolumetricShadows)) {
            for (const std::uint32_t lightIndex : run.lightIndices) {
                if (lightIndex >= scene.planarLights.size()) {
                    continue;
                }
                const PlanarLight& light = scene.planarLights[lightIndex];
                if (light.shape == PlanarLightShape::Global || !light.shadowsEnabled ||
                    light.shadowIntensity <= 0.0f) {
                    continue;
                }
                std::vector<std::uint32_t> casterIndices;
                for (const std::uint32_t casterIndex : run.shadowIndices) {
                    if (casterIndex >= scene.planarShadowCasters.size()) {
                        continue;
                    }
                    if (planarCasterAffectsLight(scene.planarShadowCasters[casterIndex], light)) {
                        casterIndices.push_back(casterIndex);
                    }
                }
                if (casterIndices.empty()) {
                    continue;
                }
                if (m_planarFrame.shadowLightIndices[runIndex].size() >= kMaxPlanarShadowLightsPerRun) {
                    if (!warnedShadowLimit) {
                        HBG_LOGW("planar light: run {} exceeds {} shadow lights; additional shadows skipped",
                                 runIndex, kMaxPlanarShadowLightsPerRun);
                        warnedShadowLimit = true;
                    }
                    break;
                }

                gfx::TextureDesc shadowDesc;
                shadowDesc.width = width;
                shadowDesc.height = height;
                shadowDesc.format = gfx::TextureFormat::RGBA8;
                shadowDesc.renderTarget = true;
                shadowDesc.flags = BGFX_SAMPLER_UVW_CLAMP;
                shadowDesc.name = "planarLight.shadow.light" + std::to_string(lightIndex) + ".run" +
                                  std::to_string(runIndex);
                const RenderGraphTextureHandle shadowTexture =
                    graph.createTexture(shadowDesc, "Planar Shadow " + shadowDesc.name);
                if (!shadowTexture.valid()) {
                    continue;
                }

                gfx::TextureDesc depthDesc;
                depthDesc.width = width;
                depthDesc.height = height;
                depthDesc.format = gfx::TextureFormat::D24S8;
                depthDesc.renderTarget = true;
                depthDesc.depthStencil = true;
                depthDesc.flags = BGFX_SAMPLER_UVW_CLAMP;
                depthDesc.name = "planarLight.shadowDepth.light" + std::to_string(lightIndex) + ".run" +
                                 std::to_string(runIndex);
                const RenderGraphTextureHandle shadowDepth =
                    graph.createTexture(depthDesc, "Planar Shadow Depth " + depthDesc.name);
                if (!shadowDepth.valid()) {
                    continue;
                }

                m_planarFrame.shadowLightIndices[runIndex].push_back(lightIndex);
                m_planarFrame.shadowTextures[runIndex].push_back(shadowTexture);
                m_planarFrame.shadowDepthTextures[runIndex].push_back(shadowDepth);
                RenderGraphBuilder shadowPass = graph.addRasterPass(
                    "Planar Shadow Light " + std::to_string(lightIndex) + " Run " + std::to_string(runIndex));
                shadowPass.setColorAttachment(shadowTexture);
                shadowPass.setDepthAttachment(shadowDepth);
                shadowPass.setViewSize(width, height);
                shadowPass.allowCulling(false);
                shadowPass.setRenderFunc([this, &scene, lightIndex,
                                          casterIndices = std::move(casterIndices)](RenderGraphContext& context) {
                    renderPlanarShadowPass(context.encoder(), context.viewId(), context.frameBuffer(), scene,
                                           scene.planarLights[lightIndex], casterIndices);
                });
            }
        }
        for (const PlanarLightStylePass& stylePass : stylePasses) {
            gfx::TextureDesc desc;
            desc.width = width;
            desc.height = height;
            desc.format = gfx::TextureFormat::RGBA8;
            desc.renderTarget = true;
            desc.flags = BGFX_SAMPLER_UVW_CLAMP;
            desc.name = "planarLight.style" + std::to_string(stylePass.styleIndex) + ".run" +
                        std::to_string(runIndex);
            const RenderGraphTextureHandle styleTexture =
                graph.createTexture(desc, "Planar Light " + desc.name);
            if (!styleTexture.valid()) {
                continue;
            }

            m_planarFrame.styleTextures[runIndex][stylePass.styleIndex] = styleTexture;
            anyStyleTexture = true;
            RenderGraphBuilder pass = graph.addRasterPass("Planar Light " + std::to_string(stylePass.styleIndex) +
                                                          " Run " + std::to_string(runIndex));
            pass.setColorAttachment(styleTexture);
            if (normalTexture.valid()) {
                pass.readTexture(normalTexture);
            }
            for (const RenderGraphTextureHandle shadowTexture : m_planarFrame.shadowTextures[runIndex]) {
                if (shadowTexture.valid()) {
                    pass.readTexture(shadowTexture);
                }
            }
            pass.setViewSize(width, height);
            pass.allowCulling(false);
            pass.setRenderFunc([this, &scene, stylePass, normalTexture,
                                shadowLightIndices = m_planarFrame.shadowLightIndices[runIndex],
                                shadowTextures = m_planarFrame.shadowTextures[runIndex]](
                                   RenderGraphContext& context) {
                const gfx::TextureHandle normal =
                    normalTexture.valid() ? context.texture(normalTexture) : gfx::TextureHandle{};
                std::vector<gfx::TextureHandle> resolvedShadowTextures;
                resolvedShadowTextures.reserve(shadowTextures.size());
                for (const RenderGraphTextureHandle shadowTexture : shadowTextures) {
                    resolvedShadowTextures.push_back(
                        shadowTexture.valid() ? context.texture(shadowTexture) : gfx::TextureHandle{});
                }
                renderPlanarLightPass(context.encoder(), context.viewId(), context.frameBuffer(), scene,
                                      stylePass, normal, shadowLightIndices, resolvedShadowTextures);
            });
        }
    }
    m_planarFrame.active = anyStyleTexture;
}

void ForwardRenderer::addPlanarVolumePasses(RenderGraph& graph, const FramePassResources& resources,
                                            const RenderScene& scene) {
    if (m_resources == nullptr || !resources.color.valid() || scene.sprites.empty() ||
        scene.planarLights.empty() || m_planarFrame.runs.runs.empty()) {
        return;
    }
    const gfx::ProgramHandle volumeProgram = m_shaderLibrary.program(
        shader::ProgramKey{shader::PassId::PlanarLightVolume, 0, 0});
    if (!volumeProgram.valid()) {
        return;
    }
    const gfx::ProgramHandle shadowProgram = m_shaderLibrary.program(
        shader::ProgramKey{shader::PassId::PlanarShadowVolume, 0, 0});
    const uint16_t width = m_viewState.renderWidth();
    const uint16_t height = m_viewState.renderHeight();
    const std::size_t runCount = m_planarFrame.runs.runs.size();

    std::vector<bool> selected(scene.planarLights.size(), false);
    std::vector<std::uint32_t> volumeLightIndices;
    std::vector<RenderGraphTextureHandle> volumeShadowTextures;
    struct ShadowRequest {
        std::size_t drawIndex = 0;
        std::uint32_t lightIndex = 0;
        std::uint32_t runIndex = 0;
        RenderGraphTextureHandle shadowTexture;
        RenderGraphTextureHandle shadowDepthTexture;
    };
    std::vector<ShadowRequest> shadowRequests;

    for (std::size_t offset = 0; offset < runCount; ++offset) {
        const std::size_t runIndex = runCount - 1 - offset;
        const PlanarLightRun& run = m_planarFrame.runs.runs[runIndex];
        for (const std::uint32_t lightIndex : run.lightIndices) {
            if (lightIndex >= scene.planarLights.size() || selected[lightIndex]) {
                continue;
            }
            const PlanarLight& light = scene.planarLights[lightIndex];
            if (!light.volumetricEnabled || light.volumeIntensity <= 0.0f ||
                light.shape == PlanarLightShape::Global || light.vertexCount == 0 || light.indexCount == 0) {
                continue;
            }
            selected[lightIndex] = true;

            RenderGraphTextureHandle shadowTexture;
            RenderGraphTextureHandle shadowDepthTexture;
            if (shadowProgram.valid() && light.volumetricShadowsEnabled && light.shadowsEnabled &&
                light.shadowIntensity > 0.0f && light.shadowVolumeIntensity > 0.0f &&
                runIndex < m_planarFrame.shadowLightIndices.size() &&
                runIndex < m_planarFrame.shadowTextures.size() &&
                runIndex < m_planarFrame.shadowDepthTextures.size()) {
                const std::vector<std::uint32_t>& shadowLightIndices = m_planarFrame.shadowLightIndices[runIndex];
                const std::vector<RenderGraphTextureHandle>& shadowTextures = m_planarFrame.shadowTextures[runIndex];
                const std::vector<RenderGraphTextureHandle>& shadowDepthTextures =
                    m_planarFrame.shadowDepthTextures[runIndex];
                for (std::size_t slot = 0; slot < shadowLightIndices.size() &&
                                             slot < shadowTextures.size() && slot < shadowDepthTextures.size();
                     ++slot) {
                    if (shadowLightIndices[slot] != lightIndex) {
                        continue;
                    }
                    shadowTexture = shadowTextures[slot];
                    shadowDepthTexture = shadowDepthTextures[slot];
                    break;
                }
            }

            const std::size_t drawIndex = volumeLightIndices.size();
            volumeLightIndices.push_back(lightIndex);
            volumeShadowTextures.push_back(shadowTexture);
            if (shadowTexture.valid() && shadowDepthTexture.valid()) {
                shadowRequests.push_back(ShadowRequest{drawIndex, lightIndex, static_cast<std::uint32_t>(runIndex),
                                                       shadowTexture, shadowDepthTexture});
            }
        }
    }
    if (volumeLightIndices.empty()) {
        return;
    }

    for (const ShadowRequest& request : shadowRequests) {
        const PlanarLightRun& run = m_planarFrame.runs.runs[request.runIndex];
        std::vector<std::uint32_t> casterIndices;
        for (const std::uint32_t casterIndex : run.shadowIndices) {
            if (casterIndex >= scene.planarShadowCasters.size()) {
                continue;
            }
            if (planarCasterAffectsLight(scene.planarShadowCasters[casterIndex],
                                         scene.planarLights[request.lightIndex])) {
                casterIndices.push_back(casterIndex);
            }
        }
        if (casterIndices.empty()) {
            volumeShadowTextures[request.drawIndex] = {};
            continue;
        }
        const float coverageScale =
            std::clamp(scene.planarLights[request.lightIndex].shadowVolumeIntensity, 0.0f, 1.0f);
        RenderGraphBuilder shadowPass = graph.addRasterPass(
            "Planar Shadow Volume Light " + std::to_string(request.lightIndex) + " Run " +
            std::to_string(request.runIndex));
        shadowPass.setColorAttachment(request.shadowTexture);
        shadowPass.setDepthAttachment(request.shadowDepthTexture);
        shadowPass.setViewSize(width, height);
        shadowPass.allowCulling(false);
        shadowPass.setRenderFunc([this, &scene, lightIndex = request.lightIndex,
                                  casterIndices = std::move(casterIndices), coverageScale](RenderGraphContext& context) {
            renderPlanarShadowPass(context.encoder(), context.viewId(), context.frameBuffer(), scene,
                                   scene.planarLights[lightIndex], casterIndices, coverageScale, true);
        });
    }

    RenderGraphBuilder pass = graph.addRasterPass("Planar Light Volume");
    pass.setColorAttachment(resources.color);
    for (const RenderGraphTextureHandle shadowTexture : volumeShadowTextures) {
        if (shadowTexture.valid()) {
            pass.readTexture(shadowTexture);
        }
    }
    pass.setViewSize(width, height);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene, volumeLightIndices, volumeShadowTextures](RenderGraphContext& context) {
        std::vector<gfx::TextureHandle> resolvedShadowTextures;
        resolvedShadowTextures.reserve(volumeShadowTextures.size());
        for (const RenderGraphTextureHandle shadowTexture : volumeShadowTextures) {
            resolvedShadowTextures.push_back(shadowTexture.valid() ? context.texture(shadowTexture)
                                                                   : gfx::TextureHandle{});
        }
        renderPlanarLightVolumePass(context.encoder(), context.viewId(), context.frameBuffer(), scene,
                                    volumeLightIndices, resolvedShadowTextures);
    });
}

void ForwardRenderer::renderPlanarNormalPass(gfx::Encoder& encoder, bgfx::ViewId view,
                                             gfx::FrameBufferHandle frameBuffer, const RenderScene& scene,
                                             const SortedSprites& sortedSprites, const PlanarLightRun& run) {
    if (m_resources == nullptr || !m_planarNormalSampler.valid()) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SpritePlanarNormal, 0, 0});
    const gfx::ProgramHandle maskProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Sprite, 0, 0});
    const gfx::UniformHandle baseSampler = m_materialSystem.samplers().baseColorMap;
    if (!program.valid() || !maskProgram.valid() || !baseSampler.valid()) {
        return;
    }

    const std::vector<const Sprite*>& sorted = sortedSprites.drawable;
    const std::size_t begin = std::min<std::size_t>(run.spriteBegin, sorted.size());
    const std::size_t end = std::min<std::size_t>(run.spriteEnd, sorted.size());
    if (begin >= end) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    m_globalBinder.upload(m_globalUniforms);

    const bool hasMaskSources = !sortedSprites.maskSources.empty();
    const uint16_t clearFlags = BGFX_CLEAR_COLOR | (hasMaskSources ? BGFX_CLEAR_STENCIL : 0);
    encoder.setViewClear(view, clearFlags, packPlanarColor(Vec4(0.5f, 0.5f, 1.0f, 1.0f)), 1.0f, 0);

    if (hasMaskSources) {
        encoder.setState(BGFX_STATE_DEPTH_TEST_ALWAYS | BGFX_STATE_MSAA);
        encoder.setStencil(gfx::state::kSpriteMaskWrite, gfx::state::kSpriteMaskWrite);
        for (const Sprite* sprite : sortedSprites.maskSources) {
            const gfx::TextureHandle texture =
                m_materialSystem.imageTexture(scene, sprite->imageIndex, true, false);
            if (!texture.valid()) {
                continue;
            }
            bgfx::TransientVertexBuffer vertexBuffer{};
            bgfx::TransientIndexBuffer indexBuffer{};
            if (bgfx::getAvailTransientVertexBuffer(4, kSpritePassLayout) < 4 ||
                bgfx::getAvailTransientIndexBuffer(6, true) < 6) {
                continue;
            }
            bgfx::allocTransientVertexBuffer(&vertexBuffer, 4, kSpritePassLayout);
            bgfx::allocTransientIndexBuffer(&indexBuffer, 6, true);
            if (vertexBuffer.data == nullptr || indexBuffer.data == nullptr) {
                continue;
            }
            auto* vertices = reinterpret_cast<SpritePassVertex*>(vertexBuffer.data);
            auto* indices = reinterpret_cast<std::uint32_t*>(indexBuffer.data);
            writeSpriteQuad(vertices, indices, *sprite, 0, true, 0);
            encoder.setTexture(0, baseSampler, texture, BGFX_SAMPLER_UVW_CLAMP);
            bgfx::setVertexBuffer(0, &vertexBuffer);
            bgfx::setIndexBuffer(&indexBuffer);
            encoder.submit(view, maskProgram);
        }
        encoder.setStencil(BGFX_STENCIL_NONE);
    }

    encoder.setStencil(BGFX_STENCIL_NONE);
    encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_MSAA |
                     BGFX_STATE_DEPTH_TEST_LEQUAL);
    const auto sameBindings = [](const Sprite& lhs, const Sprite& rhs) {
        return lhs.secondaryMask == rhs.secondaryMask &&
               lhs.secondaryImageIndices == rhs.secondaryImageIndices &&
               lhs.maskMode == rhs.maskMode && lhs.maskDepth == rhs.maskDepth;
    };

    for (std::size_t batchBegin = begin; batchBegin < end;) {
        const int imageIndex = sorted[batchBegin]->imageIndex;
        const int normalIndex = sorted[batchBegin]->normalImageIndex;
        std::size_t batchEnd = batchBegin;
        while (batchEnd < end && sorted[batchEnd]->imageIndex == imageIndex &&
               sorted[batchEnd]->normalImageIndex == normalIndex &&
               sameBindings(*sorted[batchBegin], *sorted[batchEnd])) {
            ++batchEnd;
        }
        const std::uint32_t count = static_cast<std::uint32_t>(batchEnd - batchBegin);
        const gfx::TextureHandle texture = m_materialSystem.imageTexture(scene, imageIndex, true, false);
        const gfx::TextureHandle normalTexture =
            m_materialSystem.imageTexture(scene, normalIndex, false, true);
        if (!texture.valid() || !normalTexture.valid()) {
            batchBegin = batchEnd;
            continue;
        }

        std::uint32_t boundSecondaryMask = 0;
        for (std::size_t slot = 0; slot < kMaxSpriteSecondaryTextures; ++slot) {
            if ((sorted[batchBegin]->secondaryMask & (std::uint32_t{1} << slot)) == 0U) {
                continue;
            }
            const std::int32_t secondaryIndex = sorted[batchBegin]->secondaryImageIndices[slot];
            if (secondaryIndex < 0) {
                continue;
            }
            const gfx::TextureHandle secondaryTexture =
                m_materialSystem.imageTexture(scene, secondaryIndex, false, false);
            if (!secondaryTexture.valid() || !m_spriteSecondarySamplers[slot].valid()) {
                continue;
            }
            encoder.setTexture(static_cast<std::uint8_t>(2U + slot), m_spriteSecondarySamplers[slot],
                               secondaryTexture, BGFX_SAMPLER_UVW_CLAMP);
            boundSecondaryMask |= std::uint32_t{1} << slot;
        }

        const std::uint32_t vertexCount = count * 4u;
        const std::uint32_t indexCount = count * 6u;
        if (bgfx::getAvailTransientVertexBuffer(vertexCount, kSpritePassLayout) < vertexCount ||
            bgfx::getAvailTransientIndexBuffer(indexCount, true) < indexCount) {
            batchBegin = batchEnd;
            continue;
        }
        bgfx::TransientVertexBuffer vertexBuffer{};
        bgfx::TransientIndexBuffer indexBuffer{};
        bgfx::allocTransientVertexBuffer(&vertexBuffer, vertexCount, kSpritePassLayout);
        bgfx::allocTransientIndexBuffer(&indexBuffer, indexCount, true);
        if (vertexBuffer.data == nullptr || indexBuffer.data == nullptr) {
            batchBegin = batchEnd;
            continue;
        }
        auto* vertices = reinterpret_cast<SpritePassVertex*>(vertexBuffer.data);
        auto* indices = reinterpret_cast<std::uint32_t*>(indexBuffer.data);
        for (std::uint32_t index = 0; index < count; ++index) {
            const Sprite& sprite = *sorted[batchBegin + index];
            writeSpriteQuad(vertices + index * 4u, indices + index * 6u, sprite, boundSecondaryMask,
                            false, index * 4u);
        }

        if (sorted[batchBegin]->maskMode != SpriteMaskMode::None && sorted[batchBegin]->maskDepth > 0) {
            const std::uint32_t stencil = gfx::state::spriteMaskTestState(
                sorted[batchBegin]->maskDepth, sorted[batchBegin]->maskMode == SpriteMaskMode::VisibleInside);
            encoder.setStencil(stencil, stencil);
        } else {
            encoder.setStencil(BGFX_STENCIL_NONE);
        }

        encoder.setTexture(0, baseSampler, texture, BGFX_SAMPLER_UVW_CLAMP);
        encoder.setTexture(14, m_planarNormalSampler, normalTexture, BGFX_SAMPLER_UVW_CLAMP);
        bgfx::setVertexBuffer(0, &vertexBuffer);
        bgfx::setIndexBuffer(&indexBuffer);
        encoder.submit(view, program);
        batchBegin = batchEnd;
    }
    encoder.touch(view);
}

void ForwardRenderer::renderPlanarShadowPass(gfx::Encoder& encoder, bgfx::ViewId view,
                                             gfx::FrameBufferHandle frameBuffer, const RenderScene& scene,
                                             const PlanarLight& light,
                                             const std::vector<std::uint32_t>& casterIndices, float coverageScale,
                                             bool volumeShadow) {
    if (m_resources == nullptr || !m_planarShadowParamsUniform.valid()) {
        return;
    }
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{
        volumeShadow ? shader::PassId::PlanarShadowVolume : shader::PassId::PlanarShadow, 0, 0});
    if (!program.valid()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH | BGFX_CLEAR_STENCIL,
                         packPlanarColor(Vec4(0.0f, 0.0f, 0.0f, 0.0f)), 1.0f, 0);
    encoder.setStencil(BGFX_STENCIL_NONE);
    m_globalBinder.upload(m_globalUniforms);
    const Vec4 shadowCoverage(std::clamp(coverageScale, 0.0f, 1.0f), 0.0f, 0.0f, 0.0f);
    encoder.setUniform(m_planarShadowParamsUniform, &shadowCoverage);

    const Vec2 lightPosition(light.world.values[12], light.world.values[13]);
    const float shadowRadius = planarLightShadowRadius(scene, light);
    std::vector<PlanarShadowPassVertex> selfFillVertices;
    std::vector<std::uint32_t> selfFillIndices;
    std::vector<PlanarShadowPassVertex> casterFillVertices;
    std::vector<std::uint32_t> casterFillIndices;
    std::vector<PlanarShadowPassVertex> volumeVertices;
    std::vector<std::uint32_t> volumeIndices;
    std::vector<PlanarShadowPassVertex> unshadowVolumeVertices;
    std::vector<std::uint32_t> unshadowVolumeIndices;

    const auto appendMesh = [](std::vector<PlanarShadowPassVertex>& destinationVertices,
                               std::vector<std::uint32_t>& destinationIndices,
                               const std::vector<Vec3>& sourceVertices,
                               const std::vector<std::uint32_t>& sourceIndices) {
        const std::uint32_t base = static_cast<std::uint32_t>(destinationVertices.size());
        for (const Vec3& source : sourceVertices) {
            destinationVertices.push_back(PlanarShadowPassVertex{source.x, source.y, source.z});
        }
        for (const std::uint32_t sourceIndex : sourceIndices) {
            destinationIndices.push_back(base + sourceIndex);
        }
    };

    for (const std::uint32_t casterIndex : casterIndices) {
        if (casterIndex >= scene.planarShadowCasters.size()) {
            continue;
        }
        const PlanarShadowCaster& caster = scene.planarShadowCasters[casterIndex];
        if ((!caster.castsShadows && !caster.selfShadows) ||
            (caster.lightLayerMask & light.lightLayerMask) == 0) {
            continue;
        }
        const std::uint64_t pointEnd = static_cast<std::uint64_t>(caster.pointOffset) + caster.pointCount;
        if (caster.pointCount < 3 || pointEnd > scene.planarShadowPoints.size()) {
            continue;
        }
        std::vector<Vec2> outline;
        outline.reserve(caster.pointCount);
        for (std::uint32_t pointIndex = 0; pointIndex < caster.pointCount; ++pointIndex) {
            outline.push_back(scene.planarShadowPoints[caster.pointOffset + pointIndex]);
        }
        const PlanarShadowMesh mesh = buildPlanarShadowMesh(outline, lightPosition, shadowRadius);
        if (!mesh.fillVertices.empty() && !mesh.fillIndices.empty()) {
            if (caster.selfShadows) {
                appendMesh(selfFillVertices, selfFillIndices, mesh.fillVertices, mesh.fillIndices);
            } else {
                appendMesh(casterFillVertices, casterFillIndices, mesh.fillVertices, mesh.fillIndices);
            }
        }
        if (caster.castsShadows && !mesh.volumeVertices.empty() && !mesh.volumeIndices.empty()) {
            appendMesh(volumeVertices, volumeIndices, mesh.volumeVertices, mesh.volumeIndices);
            if (!caster.selfShadows) {
                appendMesh(unshadowVolumeVertices, unshadowVolumeIndices, mesh.volumeVertices,
                           mesh.volumeIndices);
            }
        }
    }

    const auto drawMesh = [&](const std::vector<PlanarShadowPassVertex>& vertices,
                              const std::vector<std::uint32_t>& indices, std::uint64_t state,
                              std::uint32_t stencil) {
        if (vertices.empty() || indices.empty()) {
            return;
        }
        if (bgfx::getAvailTransientVertexBuffer(static_cast<std::uint32_t>(vertices.size()),
                                                kPlanarShadowPassLayout) < vertices.size() ||
            bgfx::getAvailTransientIndexBuffer(static_cast<std::uint32_t>(indices.size()), true) <
                indices.size()) {
            return;
        }
        bgfx::TransientVertexBuffer vertexBuffer{};
        bgfx::TransientIndexBuffer indexBuffer{};
        bgfx::allocTransientVertexBuffer(&vertexBuffer, static_cast<std::uint32_t>(vertices.size()),
                                         kPlanarShadowPassLayout);
        bgfx::allocTransientIndexBuffer(&indexBuffer, static_cast<std::uint32_t>(indices.size()), true);
        if (vertexBuffer.data == nullptr || indexBuffer.data == nullptr) {
            return;
        }
        auto* destinationVertices = reinterpret_cast<PlanarShadowPassVertex*>(vertexBuffer.data);
        auto* destinationIndices = reinterpret_cast<std::uint32_t*>(indexBuffer.data);
        for (std::size_t index = 0; index < vertices.size(); ++index) {
            destinationVertices[index] = vertices[index];
        }
        for (std::size_t index = 0; index < indices.size(); ++index) {
            destinationIndices[index] = indices[index];
        }
        encoder.setState(state);
        encoder.setStencil(stencil, stencil);
        bgfx::setVertexBuffer(0, &vertexBuffer);
        bgfx::setIndexBuffer(&indexBuffer);
        encoder.submit(view, program);
    };

    drawMesh(selfFillVertices, selfFillIndices,
             BGFX_STATE_WRITE_R | BGFX_STATE_DEPTH_TEST_ALWAYS | BGFX_STATE_BLEND_EQUATION_MAX,
             BGFX_STENCIL_NONE);
    drawMesh(casterFillVertices, casterFillIndices, BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_ALWAYS,
             kPlanarShadowMarkStencil);
    drawMesh(volumeVertices, volumeIndices,
             BGFX_STATE_WRITE_R | BGFX_STATE_DEPTH_TEST_ALWAYS | BGFX_STATE_BLEND_EQUATION_MAX,
             kPlanarShadowProjectedStencil);
    drawMesh(unshadowVolumeVertices, unshadowVolumeIndices,
             BGFX_STATE_WRITE_G | BGFX_STATE_DEPTH_TEST_ALWAYS | BGFX_STATE_BLEND_EQUATION_MAX,
             kPlanarShadowUnshadowStencil);
    drawMesh(casterFillVertices, casterFillIndices,
             BGFX_STATE_WRITE_B | BGFX_STATE_DEPTH_TEST_ALWAYS | BGFX_STATE_BLEND_ADD,
             kPlanarShadowClearStencil);
    encoder.setStencil(BGFX_STENCIL_NONE);
    encoder.touch(view);
}

void ForwardRenderer::renderPlanarLightVolumePass(gfx::Encoder& encoder, bgfx::ViewId view,
                                                  gfx::FrameBufferHandle frameBuffer, const RenderScene& scene,
                                                  const std::vector<std::uint32_t>& lightIndices,
                                                  const std::vector<gfx::TextureHandle>& shadowTextures) {
    if (m_resources == nullptr) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::PlanarLightVolume, 0, 0});
    if (!program.valid()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, BGFX_CLEAR_NONE, 0, 1.0f, 0);
    encoder.setStencil(BGFX_STENCIL_NONE);
    encoder.setState(gfx::state::kAdditiveNoDepth);
    m_globalBinder.upload(m_globalUniforms);

    const gfx::TextureHandle whiteCookie = m_cookieAtlasFallback;
    for (std::size_t drawIndex = 0; drawIndex < lightIndices.size(); ++drawIndex) {
        const std::uint32_t lightIndex = lightIndices[drawIndex];
        if (lightIndex >= scene.planarLights.size()) {
            continue;
        }
        const PlanarLight& light = scene.planarLights[lightIndex];
        if (!light.volumetricEnabled || light.volumeIntensity <= 0.0f ||
            light.shape == PlanarLightShape::Global || light.vertexCount == 0 || light.indexCount == 0) {
            continue;
        }
        const std::uint64_t vertexEnd = static_cast<std::uint64_t>(light.vertexOffset) + light.vertexCount;
        const std::uint64_t indexEnd = static_cast<std::uint64_t>(light.indexOffset) + light.indexCount;
        if (vertexEnd > scene.planarLightVertices.size() || indexEnd > scene.planarLightIndices.size()) {
            continue;
        }
        if (bgfx::getAvailTransientVertexBuffer(light.vertexCount, kPlanarLightPassLayout) < light.vertexCount ||
            bgfx::getAvailTransientIndexBuffer(light.indexCount, true) < light.indexCount) {
            continue;
        }

        bgfx::TransientVertexBuffer vertexBuffer{};
        bgfx::TransientIndexBuffer indexBuffer{};
        bgfx::allocTransientVertexBuffer(&vertexBuffer, light.vertexCount, kPlanarLightPassLayout);
        bgfx::allocTransientIndexBuffer(&indexBuffer, light.indexCount, true);
        if (vertexBuffer.data == nullptr || indexBuffer.data == nullptr) {
            continue;
        }

        auto* vertices = reinterpret_cast<PlanarLightPassVertex*>(vertexBuffer.data);
        auto* indices = reinterpret_cast<std::uint32_t*>(indexBuffer.data);
        for (std::uint32_t index = 0; index < light.vertexCount; ++index) {
            const PlanarLightVertex& source = scene.planarLightVertices[light.vertexOffset + index];
            PlanarLightPassVertex& destination = vertices[index];
            destination.x = source.position.x;
            destination.y = source.position.y;
            destination.z = source.position.z;
            destination.r = source.color.x;
            destination.g = source.color.y;
            destination.b = source.color.z;
            destination.a = source.color.w;
            destination.u = source.uv.x;
            destination.v = source.uv.y;
        }

        bool validIndices = true;
        for (std::uint32_t index = 0; index < light.indexCount; ++index) {
            const std::uint32_t globalIndex = scene.planarLightIndices[light.indexOffset + index];
            if (globalIndex < light.vertexOffset || globalIndex >= vertexEnd) {
                validIndices = false;
                break;
            }
            indices[index] = globalIndex - light.vertexOffset;
        }
        if (!validIndices) {
            continue;
        }

        const float intensity = std::max(light.intensity * light.color.w, 0.0f);
        const Vec4 color(light.color.x * intensity, light.color.y * intensity, light.color.z * intensity,
                         std::max(light.volumeIntensity, 0.0f));
        const float innerRadius =
            light.pointOuterRadius > 1.0e-4f
                ? std::clamp(light.pointInnerRadius / light.pointOuterRadius, 0.0f, 0.9999f)
                : 0.0f;
        float innerAngle = std::clamp(light.pointInnerAngleRadians / 3.14159265358979323846f, 0.0f, 2.0f);
        float outerAngle = std::clamp(light.pointOuterAngleRadians / 3.14159265358979323846f, 0.0f, 2.0f);
        outerAngle = std::max(innerAngle, outerAngle);
        const Vec4 params(light.falloffIntensity, light.falloffDistance, static_cast<float>(light.shape),
                          light.overlapOperation == PlanarLightOverlapOperation::Additive ? 0.0f : 1.0f);
        const Vec4 point(innerRadius, light.pointOuterRadius, innerAngle, outerAngle);

        bool hasCookie = false;
        gfx::TextureHandle cookieSource = whiteCookie;
        if ((light.shape == PlanarLightShape::Sprite || light.shape == PlanarLightShape::Point) &&
            light.cookieImageIndex >= 0) {
            const gfx::TextureHandle cookie =
                m_materialSystem.imageTexture(scene, light.cookieImageIndex, true, false);
            hasCookie = cookie.valid() && cookie != whiteCookie;
            if (hasCookie) {
                cookieSource = cookie;
            }
        }
        const Vec4 cookieParams(hasCookie ? 1.0f : 0.0f,
                                light.shape == PlanarLightShape::Point ? 1.0f : 0.0f, 0.0f, 0.0f);

        const bool hasShadow = drawIndex < shadowTextures.size() && shadowTextures[drawIndex].valid();
        const Vec4 shadowParams(hasShadow ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);

        encoder.setUniform(m_planarColorUniform, &color);
        encoder.setUniform(m_planarParamsUniform, &params);
        encoder.setUniform(m_planarPointUniform, &point);
        encoder.setUniform(m_planarCookieUniform, &light.cookieUvRect);
        encoder.setUniform(m_planarCookieParamsUniform, &cookieParams);
        encoder.setUniform(m_planarShadowParamsUniform, &shadowParams);
        encoder.setUniform(m_planarModelUniform, light.world.data());
        if (m_planarCookieSampler.valid() && cookieSource.valid()) {
            encoder.setTexture(15, m_planarCookieSampler, cookieSource, BGFX_SAMPLER_UVW_CLAMP);
        }
        if (hasShadow && m_planarShadowSampler.valid()) {
            encoder.setTexture(6, m_planarShadowSampler, shadowTextures[drawIndex], BGFX_SAMPLER_UVW_CLAMP);
        }
        const Mat4 worldToLight = inverse(light.world);
        encoder.setUniform(m_planarWorldToLightUniform, worldToLight.data());

        bgfx::setVertexBuffer(0, &vertexBuffer);
        bgfx::setIndexBuffer(&indexBuffer);
        encoder.submit(view, program);
    }
    encoder.touch(view);
}

void ForwardRenderer::renderPlanarLightPass(gfx::Encoder& encoder, bgfx::ViewId view,
                                            gfx::FrameBufferHandle frameBuffer, const RenderScene& scene,
                                            const PlanarLightStylePass& stylePass, gfx::TextureHandle normalTexture,
                                            const std::vector<std::uint32_t>& shadowLightIndices,
                                            const std::vector<gfx::TextureHandle>& shadowTextures) {
    if (m_resources == nullptr) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::PlanarLight, 0, 0});
    if (!program.valid()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, packPlanarColor(stylePass.clearColor), 1.0f, 0);
    encoder.setStencil(BGFX_STENCIL_NONE);
    m_globalBinder.upload(m_globalUniforms);

    const gfx::TextureHandle whiteCookie = m_cookieAtlasFallback;
    for (const std::uint32_t lightIndex : stylePass.lightIndices) {
        if (lightIndex >= scene.planarLights.size()) {
            continue;
        }
        const PlanarLight& light = scene.planarLights[lightIndex];
        if (light.vertexCount == 0 || light.indexCount == 0) {
            continue;
        }
        const std::uint64_t vertexEnd = static_cast<std::uint64_t>(light.vertexOffset) + light.vertexCount;
        const std::uint64_t indexEnd = static_cast<std::uint64_t>(light.indexOffset) + light.indexCount;
        if (vertexEnd > scene.planarLightVertices.size() || indexEnd > scene.planarLightIndices.size()) {
            continue;
        }
        if (bgfx::getAvailTransientVertexBuffer(light.vertexCount, kPlanarLightPassLayout) < light.vertexCount ||
            bgfx::getAvailTransientIndexBuffer(light.indexCount, true) < light.indexCount) {
            continue;
        }

        bgfx::TransientVertexBuffer vertexBuffer{};
        bgfx::TransientIndexBuffer indexBuffer{};
        bgfx::allocTransientVertexBuffer(&vertexBuffer, light.vertexCount, kPlanarLightPassLayout);
        bgfx::allocTransientIndexBuffer(&indexBuffer, light.indexCount, true);
        if (vertexBuffer.data == nullptr || indexBuffer.data == nullptr) {
            continue;
        }

        auto* vertices = reinterpret_cast<PlanarLightPassVertex*>(vertexBuffer.data);
        auto* indices = reinterpret_cast<std::uint32_t*>(indexBuffer.data);
        for (std::uint32_t index = 0; index < light.vertexCount; ++index) {
            const PlanarLightVertex& source = scene.planarLightVertices[light.vertexOffset + index];
            PlanarLightPassVertex& destination = vertices[index];
            destination.x = source.position.x;
            destination.y = source.position.y;
            destination.z = source.position.z;
            destination.r = source.color.x;
            destination.g = source.color.y;
            destination.b = source.color.z;
            destination.a = source.color.w;
            destination.u = source.uv.x;
            destination.v = source.uv.y;
        }

        bool validIndices = true;
        for (std::uint32_t index = 0; index < light.indexCount; ++index) {
            const std::uint32_t globalIndex = scene.planarLightIndices[light.indexOffset + index];
            if (globalIndex < light.vertexOffset || globalIndex >= vertexEnd) {
                validIndices = false;
                break;
            }
            indices[index] = globalIndex - light.vertexOffset;
        }
        if (!validIndices) {
            continue;
        }

        const float intensity = std::max(light.intensity * light.color.w, 0.0f);
        const Vec4 color(light.color.x * intensity, light.color.y * intensity, light.color.z * intensity, 1.0f);
        const float innerRadius =
            light.pointOuterRadius > 1.0e-4f
                ? std::clamp(light.pointInnerRadius / light.pointOuterRadius, 0.0f, 0.9999f)
                : 0.0f;
        float innerAngle = std::clamp(light.pointInnerAngleRadians / 3.14159265358979323846f, 0.0f, 2.0f);
        float outerAngle = std::clamp(light.pointOuterAngleRadians / 3.14159265358979323846f, 0.0f, 2.0f);
        outerAngle = std::max(innerAngle, outerAngle);
        const Vec4 params(light.falloffIntensity, light.falloffDistance, static_cast<float>(light.shape),
                          light.overlapOperation == PlanarLightOverlapOperation::Additive ? 0.0f : 1.0f);
        const Vec4 point(innerRadius, light.pointOuterRadius, innerAngle, outerAngle);
        const bool useNormal =
            light.useNormalMap && light.shape != PlanarLightShape::Global && normalTexture.valid();
        const Vec4 normalParams(light.normalMapDistance, useNormal ? 1.0f : 0.0f, 0.0f, 0.0f);
        const Vec4 lightPosition(light.world.values[12], light.world.values[13], light.world.values[14],
                                 light.normalMapDistance);
        const gfx::TextureHandle normalSource =
            normalTexture.valid() ? normalTexture
                                  : m_materialSystem.imageTexture(scene, -1, false, true);
        bool hasCookie = false;
        gfx::TextureHandle cookieSource = whiteCookie;
        if ((light.shape == PlanarLightShape::Sprite || light.shape == PlanarLightShape::Point) &&
            light.cookieImageIndex >= 0) {
            const gfx::TextureHandle cookie =
                m_materialSystem.imageTexture(scene, light.cookieImageIndex, true, false);
            hasCookie = cookie.valid() && cookie != whiteCookie;
            if (hasCookie) {
                cookieSource = cookie;
            }
        }
        const Vec4 cookieParams(hasCookie ? 1.0f : 0.0f,
                                light.shape == PlanarLightShape::Point ? 1.0f : 0.0f, 0.0f, 0.0f);
        bool hasShadow = false;
        gfx::TextureHandle shadowSource = whiteCookie;
        for (std::size_t slot = 0; slot < shadowLightIndices.size() && slot < shadowTextures.size(); ++slot) {
            if (shadowLightIndices[slot] == lightIndex && shadowTextures[slot].valid()) {
                shadowSource = shadowTextures[slot];
                hasShadow = light.shadowsEnabled && light.shadowIntensity > 0.0f;
                break;
            }
        }
        const Vec4 shadowParams(hasShadow ? 1.0f : 0.0f, light.shadowIntensity, light.shadowSoftness,
                                light.shadowSoftnessFalloff);

        encoder.setUniform(m_planarColorUniform, &color);
        encoder.setUniform(m_planarParamsUniform, &params);
        encoder.setUniform(m_planarPointUniform, &point);
        encoder.setUniform(m_planarPositionUniform, &lightPosition);
        encoder.setUniform(m_planarNormalParamsUniform, &normalParams);
        encoder.setUniform(m_planarCookieUniform, &light.cookieUvRect);
        encoder.setUniform(m_planarCookieParamsUniform, &cookieParams);
        encoder.setUniform(m_planarShadowParamsUniform, &shadowParams);
        encoder.setUniform(m_planarModelUniform, light.world.data());
        if (m_planarNormalSampler.valid() && normalSource.valid()) {
            encoder.setTexture(14, m_planarNormalSampler, normalSource, BGFX_SAMPLER_UVW_CLAMP);
        }
        if (m_planarCookieSampler.valid() && cookieSource.valid()) {
            encoder.setTexture(15, m_planarCookieSampler, cookieSource, BGFX_SAMPLER_UVW_CLAMP);
        }
        if (m_planarShadowSampler.valid() && shadowSource.valid()) {
            encoder.setTexture(6, m_planarShadowSampler, shadowSource, BGFX_SAMPLER_UVW_CLAMP);
        }
        const Mat4 worldToLight = inverse(light.world);
        encoder.setUniform(m_planarWorldToLightUniform, worldToLight.data());

        const uint64_t blendState =
            light.overlapOperation == PlanarLightOverlapOperation::Additive
                ? BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_ONE)
                : BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA,
                                                BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA);
        encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_MSAA | blendState);
        bgfx::setVertexBuffer(0, &vertexBuffer);
        bgfx::setIndexBuffer(&indexBuffer);
        encoder.submit(view, program);
    }
    encoder.touch(view);
}

void ForwardRenderer::addSpritePass(RenderGraph& graph, const FramePassResources& resources, const RenderScene& scene) {
    if (scene.sprites.empty() || !resources.color.valid() || !resources.depth.valid()) {
        return;
    }
    if (!m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Sprite, 0, 0}).valid()) {
        return;
    }
    const PlanarLightFrame* planarFrame = m_planarFrame.active ? &m_planarFrame : nullptr;
    const bool hasMaskSources =
        std::any_of(scene.sprites.begin(), scene.sprites.end(),
                    [](const Sprite& sprite) { return sprite.maskSource; });
    RenderGraphBuilder pass = graph.addRasterPass("Sprites");
    pass.setColorAttachment(resources.color);
    pass.readTexture(resources.depth);
    if (planarFrame != nullptr) {
        for (const std::array<RenderGraphTextureHandle, kMaxPlanarLightStyles>& styleTextures :
             planarFrame->styleTextures) {
            for (const RenderGraphTextureHandle styleTexture : styleTextures) {
                if (styleTexture.valid()) {
                    pass.readTexture(styleTexture);
                }
            }
        }
    }
    pass.setDepthAttachment(resources.depth, 0, !hasMaskSources);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene, resources, planarFrame](RenderGraphContext& context) {
        std::vector<std::array<gfx::TextureHandle, kMaxPlanarLightStyles>> resolvedStyleTextures;
        if (planarFrame != nullptr) {
            resolvedStyleTextures.resize(planarFrame->styleTextures.size());
            for (std::size_t runIndex = 0; runIndex < planarFrame->styleTextures.size(); ++runIndex) {
                for (std::size_t styleIndex = 0; styleIndex < kMaxPlanarLightStyles; ++styleIndex) {
                    const RenderGraphTextureHandle styleTexture = planarFrame->styleTextures[runIndex][styleIndex];
                    if (styleTexture.valid()) {
                        resolvedStyleTextures[runIndex][styleIndex] = context.texture(styleTexture);
                    }
                }
            }
        }
        renderSpritePass(context.encoder(), context.viewId(), context.frameBuffer(), scene,
                         context.texture(resources.depth), planarFrame,
                         planarFrame != nullptr ? &resolvedStyleTextures : nullptr);
    });
}

void ForwardRenderer::addDebugMaterialPass(RenderGraph& graph, RenderGraphTextureHandle color,
                                           RenderGraphTextureHandle depth, const RenderScene& scene,
                                           DebugDisplayMode debugMode) {
    if (!isMaterialDebug(debugMode) || !m_depthPrepassActive || m_opaqueDrawList.empty()) {
        return;
    }
    RenderGraphBuilder pass =
        graph.addRasterPass(debugMode == DebugDisplayMode::Albedo ? "Debug Albedo" : "Debug Roughness");
    pass.setColorAttachment(color);
    pass.readTexture(depth);
    pass.setDepthAttachment(depth);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene, debugMode](RenderGraphContext& context) {
        renderDebugMaterialPass(context.encoder(), context.viewId(), context.frameBuffer(), scene, debugMode);
    });
}

void ForwardRenderer::addDebugLightmapPass(RenderGraph& graph, RenderGraphTextureHandle color,
                                           RenderGraphTextureHandle depth, const RenderScene& scene) {
    if (!color.valid() || !depth.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Debug Lightmap");
    pass.setColorAttachment(color);
    pass.readTexture(depth);
    pass.setDepthAttachment(depth);
    pass.allowCulling(false);
    pass.setRenderFunc([this, &scene](RenderGraphContext& context) {
        m_passUniforms.lightmapParams2.w = 0.0f;
        renderBakedGIPass(context.encoder(), context.viewId(), context.frameBuffer(), m_bakedGIDrawList, scene);
    });
}

void ForwardRenderer::addDebugGBufferPass(RenderGraph& graph, const FramePassResources& resources,
                                          DebugDisplayMode debugMode) {
    if (!isGbufferDebug(debugMode) || !resources.color.valid() || !resources.depth.valid() ||
        !resources.fullscreen.valid() ||
        !std::all_of(resources.gbuffer.begin(), resources.gbuffer.end(),
                     [](RenderGraphTextureHandle texture) { return texture.valid(); })) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("Debug GBuffer");
    pass.setColorAttachment(resources.color);
    pass.readTexture(resources.depth);
    for (RenderGraphTextureHandle gbuffer : resources.gbuffer) {
        pass.readTexture(gbuffer);
    }
    pass.readBuffer(resources.fullscreen);
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources, debugMode](RenderGraphContext& context) {
        const std::array<gfx::TextureHandle, 5> gbuffer = {
            context.texture(resources.gbuffer[0]), context.texture(resources.gbuffer[1]),
            context.texture(resources.gbuffer[2]), context.texture(resources.gbuffer[3]),
            context.texture(resources.gbuffer[4]),
        };
        renderDebugGBufferPass(context.encoder(), context.viewId(), context.frameBuffer(), gbuffer,
                               context.texture(resources.depth), debugMode);
    });
}

void ForwardRenderer::addExternalVideoPass(RenderGraph& graph, const FramePassResources& resources) {
    if (!m_externalVideoPassCallback || !resources.color.valid() || !resources.depth.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("External Video Surface");
    pass.setColorAttachment(resources.color);
    pass.readTexture(resources.depth);
    pass.setDepthAttachment(resources.depth, 0, true);
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources](RenderGraphContext& context) {
        context.encoder().setViewRect(context.viewId(), 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
        context.encoder().setViewFrameBuffer(context.viewId(), context.frameBuffer());
        ExternalVideoPassContext video{
            context.encoder(),
            context.viewId(),
            context.frameBuffer(),
            context.texture(resources.color),
            context.texture(resources.depth),
            m_viewState.constants().viewProj,
            m_cameraPosition,
            Vec2{static_cast<float>(m_viewState.renderWidth()), static_cast<float>(m_viewState.renderHeight())},
        };
        m_externalVideoPassCallback(video);
    });
}

void ForwardRenderer::addExternalDebugPass(RenderGraph& graph, const FramePassResources& resources,
                                           RenderGraphTextureHandle presentationColor) {
    if (!m_externalDebugPassCallback || !presentationColor.valid() || !resources.depth.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("External Debug");
    pass.setColorAttachment(presentationColor);
    pass.readTexture(resources.depth);
    pass.setDepthAttachment(resources.depth, 0, true);
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources, presentationColor](RenderGraphContext& context) {
        context.encoder().setViewRect(context.viewId(), 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
        context.encoder().setViewFrameBuffer(context.viewId(), context.frameBuffer());
        ExternalDebugPassContext debug{
            context.encoder(),
            context.viewId(),
            context.frameBuffer(),
            context.texture(presentationColor),
            context.texture(resources.depth),
            m_viewState.constants().viewProj,
            Vec2{static_cast<float>(m_viewState.renderWidth()), static_cast<float>(m_viewState.renderHeight())},
        };
        m_externalDebugPassCallback(debug);
    });
}

void ForwardRenderer::addExternalDynamicMeshPass(RenderGraph& graph,
                                                 const FramePassResources& resources) {
    if (!m_externalDynamicMeshPassCallback || !resources.color.valid() || !resources.depth.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("External Dynamic Mesh");
    pass.setColorAttachment(resources.color);
    pass.readTexture(resources.depth);
    pass.setDepthAttachment(resources.depth, 0, true);
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources](RenderGraphContext& context) {
        context.encoder().setViewRect(context.viewId(), 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
        context.encoder().setViewFrameBuffer(context.viewId(), context.frameBuffer());
        ExternalDynamicMeshPassContext dynamicMesh{
            context.encoder(),
            context.viewId(),
            context.frameBuffer(),
            context.texture(resources.color),
            context.texture(resources.depth),
            m_viewState.constants().viewProj,
            Vec2{static_cast<float>(m_viewState.renderWidth()), static_cast<float>(m_viewState.renderHeight())},
        };
        m_externalDynamicMeshPassCallback(dynamicMesh);
    });
}

void ForwardRenderer::addExternalTerrainSplatPass(RenderGraph& graph,
                                                  const FramePassResources& resources) {
    if (!m_externalTerrainSplatPassCallback || !resources.color.valid() ||
        !resources.depth.valid()) {
        return;
    }
    RenderGraphBuilder pass = graph.addRasterPass("External Terrain Splat");
    pass.setColorAttachment(resources.color);
    pass.readTexture(resources.depth);
    pass.setDepthAttachment(resources.depth, 0, true);
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources](RenderGraphContext& context) {
        context.encoder().setViewRect(context.viewId(), 0, 0, m_viewState.renderWidth(),
                                      m_viewState.renderHeight());
        context.encoder().setViewFrameBuffer(context.viewId(), context.frameBuffer());
        ExternalTerrainSplatPassContext splat{
            context.encoder(),
            context.viewId(),
            context.frameBuffer(),
            context.texture(resources.color),
            context.texture(resources.depth),
            m_viewState.constants().viewProj,
            Vec2{static_cast<float>(m_viewState.renderWidth()),
                 static_cast<float>(m_viewState.renderHeight())},
        };
        m_externalTerrainSplatPassCallback(splat);
    });
}

void ForwardRenderer::addPresentationPass(RenderGraph& graph, const FramePassResources& resources,
                                          RenderGraphTextureHandle presentationColor, DebugDisplayMode debugMode,
                                          RenderGraphTextureHandle bloomColor, RenderGraphTextureHandle taaHistory,
                                          RenderGraphTextureHandle dofCoc) {
    const bool lightDataDebug = debugMode == DebugDisplayMode::LightData;
    const bool normalDebug = debugMode == DebugDisplayMode::Normal;
    const bool motionDebug = debugMode == DebugDisplayMode::MotionVectors;
    const bool depthDebug = debugMode == DebugDisplayMode::Depth;
    const bool pyramidDebug = debugMode == DebugDisplayMode::DepthPyramid;
    const bool clusterDebug = debugMode == DebugDisplayMode::LightCluster;
    const bool directionalAtlasDebug = debugMode == DebugDisplayMode::ShadowAtlasDirectional;
    const bool punctualAtlasDebug = debugMode == DebugDisplayMode::ShadowAtlasPunctual;
    const bool shadowCascadeDebug = debugMode == DebugDisplayMode::ShadowCascade;
    const bool shadowFilterDebug = debugMode == DebugDisplayMode::ShadowFilter;
    const bool ssaoDebug = debugMode == DebugDisplayMode::SSAO;
    const bool ssaoRawDebug = debugMode == DebugDisplayMode::SSAORaw;
    const bool ssaoHistoryDebug = debugMode == DebugDisplayMode::SSAOHistory;
    const bool ssrDebug = debugMode == DebugDisplayMode::SSR;
    const bool ssrRawDebug = debugMode == DebugDisplayMode::SSRRaw;
    const bool ssrHistoryDebug = debugMode == DebugDisplayMode::SSRHistory;
    const bool ssgiDebug = debugMode == DebugDisplayMode::SSGI;
    const bool ssgiRawDebug = debugMode == DebugDisplayMode::SSGIRaw;
    const bool ssgiHistoryDebug = debugMode == DebugDisplayMode::SSGIHistory;
    const bool ssaoAnyDebug = ssaoDebug || ssaoRawDebug || ssaoHistoryDebug;
    const bool ssrAnyDebug = ssrDebug || ssrRawDebug || ssrHistoryDebug;
    const bool ssgiAnyDebug = ssgiDebug || ssgiRawDebug || ssgiHistoryDebug;
    const RenderGraphTextureHandle ssaoSource = ssaoRawDebug       ? resources.ssaoRaw
                                                : ssaoHistoryDebug ? resources.ssaoHistoryPrevious
                                                                   : resources.ssao;
    const RenderGraphTextureHandle ssrSource = ssrRawDebug       ? resources.ssrRaw
                                               : ssrHistoryDebug ? resources.ssrHistoryPrevious
                                                                 : resources.ssr;
    const RenderGraphTextureHandle ssgiSource = ssgiRawDebug       ? resources.ssgiRaw
                                                : ssgiHistoryDebug ? resources.ssgiHistoryPrevious
                                                                   : resources.ssgi;
    const bool contactDebug = debugMode == DebugDisplayMode::ContactShadows;
    const bool decalDebug = debugMode == DebugDisplayMode::Decals;
    const bool exposureDebug = debugMode == DebugDisplayMode::Exposure;
    const bool colorGradingDebug = debugMode == DebugDisplayMode::ColorGrading;
    const bool bloomDebug = debugMode == DebugDisplayMode::Bloom;
    const bool taaHistoryDebug = debugMode == DebugDisplayMode::TaaHistory;
    const bool dofDebug = debugMode == DebugDisplayMode::Dof;
    const bool fxaaDebug = debugMode == DebugDisplayMode::Fxaa;
    const bool lightmapDebug = debugMode == DebugDisplayMode::Lightmap;
    const bool reflectionProbeDebug = debugMode == DebugDisplayMode::ReflectionProbe;
    const RenderGraphTextureHandle colorGradingLut =
        colorGradingDebug && m_postProcessChain.colorGradingLutTexture().valid()
            ? graph.importTexture(m_postProcessChain.colorGradingLutTexture(), "Debug Color Grading LUT")
            : RenderGraphTextureHandle{};
    const RenderGraphTextureHandle exposureValue =
        exposureDebug && m_postProcessChain.exposureTexture().valid()
            ? graph.importTexture(m_postProcessChain.exposureTexture(), "Debug Exposure Value")
            : RenderGraphTextureHandle{};
    const RenderGraphTextureHandle exposureHistogram =
        exposureDebug && m_postProcessChain.histogramTexture().valid()
            ? graph.importTexture(m_postProcessChain.histogramTexture(), "Debug Exposure Histogram")
            : RenderGraphTextureHandle{};
    const bool gbufferDebug = isGbufferDebug(debugMode) && resources.gbuffer[0].valid();
    const bool materialDebug = isMaterialDebug(debugMode) && !gbufferDebug;
    const bool needsNormalSource = normalDebug || shadowCascadeDebug || shadowFilterDebug || reflectionProbeDebug;
    const RenderGraphTextureHandle normalSource =
        needsNormalSource && !resources.normal.valid() && resources.gbuffer[2].valid() ? resources.gbuffer[2]
                                                                                       : resources.normal;
    const char* passName = lightDataDebug          ? "Debug Light Data"
                           : normalDebug           ? "Debug Normal Buffer"
                           : motionDebug           ? "Debug Motion Vectors"
                           : depthDebug            ? "Debug Depth"
                           : pyramidDebug          ? "Debug Depth Pyramid"
                           : clusterDebug          ? "Debug Light Cluster"
                           : directionalAtlasDebug ? "Debug Directional Shadow Atlas"
                           : punctualAtlasDebug    ? "Debug Punctual Shadow Atlas"
                           : shadowCascadeDebug    ? "Debug Shadow Cascade"
                           : shadowFilterDebug     ? "Debug Shadow Filter"
                           : ssaoDebug             ? "Debug SSAO"
                           : ssaoRawDebug          ? "Debug SSAO Raw"
                           : ssaoHistoryDebug      ? "Debug SSAO History"
                           : ssrDebug              ? "Debug SSR"
                           : ssrRawDebug           ? "Debug SSR Raw"
                           : ssrHistoryDebug       ? "Debug SSR History"
                           : ssgiDebug             ? "Debug SSGI"
                           : ssgiRawDebug          ? "Debug SSGI Raw"
                           : ssgiHistoryDebug      ? "Debug SSGI History"
                           : contactDebug          ? "Debug Contact Shadows"
                           : decalDebug            ? "Debug Decals"
                           : exposureDebug         ? "Debug Exposure"
                           : colorGradingDebug     ? "Debug Color Grading"
                           : bloomDebug            ? "Debug Bloom"
                           : taaHistoryDebug       ? "Debug TAA History"
                           : dofDebug              ? "Debug Depth of Field CoC"
                           : fxaaDebug             ? "Debug FXAA"
                           : lightmapDebug         ? "Debug Lightmap"
                           : reflectionProbeDebug  ? "Debug Reflection Probe"
                           : gbufferDebug          ? "Present Debug GBuffer"
                           : materialDebug         ? "Debug Material"
                                                   : "Tonemap";
    RenderGraphBuilder pass = graph.addRasterPass(passName);
    if (lightDataDebug) {
        pass.readTexture(resources.lightData);
    } else if (normalDebug) {
        pass.readTexture(normalSource);
    } else if (motionDebug) {
        pass.readTexture(resources.motionVector);
    } else if (depthDebug) {
        pass.readTexture(resources.depth);
    } else if (pyramidDebug) {
        pass.readTexture(resources.depthPyramid);
    } else if (clusterDebug) {
        pass.readTexture(resources.lightData);
        if (m_gpuLightListBufferActive) {
            if (resources.lightFptlBuffer.valid()) {
                pass.readBuffer(resources.lightFptlBuffer);
            }
            if (resources.lightClusterBuffer.valid()) {
                pass.readBuffer(resources.lightClusterBuffer);
            }
        } else {
            pass.readTexture(resources.lightList);
            if (resources.clusterLightList.valid()) {
                pass.readTexture(resources.clusterLightList);
            }
        }
    } else if (directionalAtlasDebug) {
        pass.readTexture(resources.directionalShadow);
    } else if (punctualAtlasDebug) {
        pass.readTexture(resources.punctualShadow);
    } else if (shadowCascadeDebug || shadowFilterDebug) {
        pass.readTexture(normalSource);
        pass.readTexture(resources.depth);
        pass.readTexture(resources.directionalShadow);
        pass.readBuffer(resources.shadowContext);
    } else if (ssaoAnyDebug) {
        pass.readTexture(ssaoSource);
    } else if (ssrAnyDebug) {
        pass.readTexture(ssrSource);
    } else if (ssgiAnyDebug) {
        pass.readTexture(ssgiSource);
        if (ssgiDebug) {
            pass.readTexture(resources.depthPyramid);
        }
    } else if (contactDebug) {
        if (resources.contactShadow.valid()) {
            pass.readTexture(resources.contactShadow);
        }
    } else if (decalDebug) {
        pass.readTexture(resources.decal[0]);
    } else if (exposureDebug) {
        if (exposureValue.valid()) {
            pass.readTexture(exposureValue);
        }
        if (exposureHistogram.valid()) {
            pass.readTexture(exposureHistogram);
        }
    } else if (colorGradingDebug) {
        if (colorGradingLut.valid()) {
            pass.readTexture(colorGradingLut);
        }
    } else if (bloomDebug) {
        if (bloomColor.valid()) {
            pass.readTexture(bloomColor);
        }
    } else if (taaHistoryDebug) {
        if (taaHistory.valid()) {
            pass.readTexture(taaHistory);
        }
    } else if (dofDebug) {
        if (dofCoc.valid()) {
            pass.readTexture(dofCoc);
        }
    } else if (fxaaDebug) {
        pass.readTexture(presentationColor);
    } else if (lightmapDebug) {
        pass.readTexture(resources.color);
    } else if (reflectionProbeDebug) {
        pass.readTexture(resources.depth);
        pass.readTexture(normalSource);
    } else {
        pass.readTexture(presentationColor);
    }
    pass.readBuffer(resources.fullscreen);
    RenderGraphTextureHandle target;
    if (m_backbufferTarget.valid()) {
        target = graph.importTexture(m_backbufferTarget, "Presentation Target");
        pass.setColorAttachment(target);
    } else {
        pass.writeBackbuffer();
    }
    pass.allowCulling(false);
    pass.setRenderFunc([this, resources, normalSource, presentationColor, colorGradingLut, exposureValue,
                        exposureHistogram, bloomColor, taaHistory, dofCoc, ssaoSource, ssrSource, ssgiSource,
                        debugMode](RenderGraphContext& context) {
        renderPresentation(
            context.encoder(), context.viewId(), context.frameBuffer(),
            context.texture(presentationColor), context.texture(resources.depth),
            context.texture(resources.lightData), context.texture(resources.lightList), context.texture(normalSource),
            context.texture(resources.motionVector), context.texture(resources.depthPyramid),
            context.texture(resources.directionalShadow), context.texture(resources.punctualShadow),
            context.buffer(resources.shadowContext), context.texture(resources.contactShadow),
            context.texture(ssaoSource), context.texture(ssrSource), context.texture(ssgiSource),
            context.texture(resources.decal[0]), context.buffer(resources.fullscreen), debugMode,
            context.texture(exposureValue), context.texture(exposureHistogram), context.texture(colorGradingLut),
            context.texture(bloomColor), context.texture(taaHistory), context.texture(dofCoc));
    });
}

bool ForwardRenderer::drawShadowBatch(gfx::Encoder& encoder, bgfx::ViewId view, const DrawList& list,
                                      const DrawBatch& batch, const RenderScene& scene) {
    if (batch.itemCount < 2 || batch.firstItem + batch.itemCount > list.items().size()) {
        return false;
    }
    const DrawItem& first = list.items()[batch.firstItem];
    if (m_graphMaterialSystem.hasMaterial(first.materialIndex) || first.meshIndex >= m_materialSystem.meshes().size() ||
        first.materialIndex >= m_materialSystem.materials().size() || first.materialIndex >= scene.materials.size() ||
        first.indexCount == 0) {
        return false;
    }
    const GpuMesh& mesh = m_materialSystem.meshes()[first.meshIndex];
    if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
        return false;
    }
    const GpuMaterial& gpuMaterial = m_materialSystem.materials()[first.materialIndex];
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowInstanced, gpuMaterial.variantKey, 0});
    if (!program.valid() || gfx::InstanceData::available(batch.itemCount, kShadowInstanceStride) < batch.itemCount) {
        return false;
    }

    gfx::InstanceData instances;
    if (!instances.allocate(batch.itemCount, kShadowInstanceStride)) {
        return false;
    }
    float* data = instances.floats();
    for (uint32_t index = 0; index < batch.itemCount; ++index) {
        const DrawItem& item = list.items()[batch.firstItem + index];
        std::memcpy(data + static_cast<std::size_t>(index) * 16, item.world.data(), 16 * sizeof(float));
    }

    encoder.setState(shadowState(scene.materials[first.materialIndex]));
    m_passBinder.upload(m_passUniforms);
    m_materialBinder.upload(gpuMaterial.uniforms);
    encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
    encoder.setVertexBuffer(0, mesh.vertexBuffer);
    encoder.setIndexBuffer(mesh.indexBuffer, first.indexOffset, first.indexCount);
    encoder.setInstanceDataBuffer(instances);
    encoder.submit(view, program);
    return true;
}

bool ForwardRenderer::renderGpuShadowPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                          const RenderScene& scene, const ShadowRequest& request,
                                          uint32_t requestIndex) {
    if (!m_shadowGpuIndirectActive || requestIndex >= m_shadowGpuRequestCount || m_shadowGpuCasterCount == 0 ||
        m_shadowGpuBatchCount == 0) {
        return false;
    }
    const std::vector<DrawItem>& items = m_shadowDrawList.items();
    const std::vector<DrawBatch>& batches = m_shadowDrawList.batches();
    if (items.empty() || batches.empty()) {
        return false;
    }

    for (const DrawBatch& batch : batches) {
        if (batch.itemCount == 0 || batch.firstItem + batch.itemCount > items.size() ||
            batch.firstItem + batch.itemCount > m_shadowGpuCasterCount) {
            return false;
        }
        const DrawItem& first = items[batch.firstItem];
        if (m_graphMaterialSystem.hasMaterial(first.materialIndex) ||
            first.meshIndex >= m_materialSystem.meshes().size() ||
            first.materialIndex >= m_materialSystem.materials().size() ||
            first.materialIndex >= scene.materials.size() || first.indexCount == 0) {
            return false;
        }
        const GpuMesh& mesh = m_materialSystem.meshes()[first.meshIndex];
        const GpuMaterial& gpuMaterial = m_materialSystem.materials()[first.materialIndex];
        if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid() ||
            !m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowInstanced, gpuMaterial.variantKey, 0})
                 .valid()) {
            return false;
        }
    }

    m_passUniforms.shadowMatrix = request.worldToShadow;
    m_passUniforms.shadowViewProj = request.viewProj;
    m_shadowManager.beginPass(encoder, view, frameBuffer, request);
    for (std::size_t batchIndex = 0; batchIndex < batches.size(); ++batchIndex) {
        const DrawBatch& batch = batches[batchIndex];
        const DrawItem& first = items[batch.firstItem];
        const GpuMesh& mesh = m_materialSystem.meshes()[first.meshIndex];
        const GpuMaterial& gpuMaterial = m_materialSystem.materials()[first.materialIndex];
        const asset::Material& sourceMaterial = scene.materials[first.materialIndex];
        const gfx::ProgramHandle program =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::ShadowInstanced, gpuMaterial.variantKey, 0});
        encoder.setState(shadowState(sourceMaterial));
        m_passBinder.upload(m_passUniforms);
        m_materialBinder.upload(gpuMaterial.uniforms);
        encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.indexBuffer);
        const uint32_t instanceStart = requestIndex * m_shadowGpuCasterCount + batch.firstItem;
        encoder.setInstanceDataBuffer(m_shadowInstanceBuffer, instanceStart, batch.itemCount);
        const uint32_t record = requestIndex * m_shadowGpuBatchCount + static_cast<uint32_t>(batchIndex);
        encoder.submitIndirect(view, program, m_shadowIndirectBuffer, record, 1);
        ++m_shadowIndirectDraws;
    }
    return true;
}

bool ForwardRenderer::drawForwardBatch(gfx::Encoder& encoder, bgfx::ViewId view, const DrawList& list,
                                       const DrawBatch& batch, const RenderScene& scene,
                                       gfx::TextureHandle contactShadow, bool clusterList) {
    if (m_advancedMaterialActive || m_pipelineSettings.supportLightLayers || batch.itemCount < 2 ||
        batch.firstItem + batch.itemCount > list.items().size()) {
        return false;
    }
    const DrawItem& first = list.items()[batch.firstItem];
    if (m_graphMaterialSystem.hasMaterial(first.materialIndex) || first.transparent ||
        first.meshIndex >= m_materialSystem.meshes().size() ||
        first.materialIndex >= m_materialSystem.materials().size() || first.materialIndex >= scene.materials.size() ||
        first.indexCount == 0 || batch.lightmapAtlas != first.lightmapAtlas) {
        return false;
    }
    const GpuMesh& mesh = m_materialSystem.meshes()[first.meshIndex];
    const GpuMaterial& material = m_materialSystem.materials()[first.materialIndex];
    const asset::Material& sourceMaterial = scene.materials[first.materialIndex];
    if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
        return false;
    }
    const gfx::ProgramHandle program = lightListProgram(shader::PassId::ForwardInstanced, material.variantKey);
    if (!program.valid() || gfx::InstanceData::available(batch.itemCount, kForwardInstanceStride) < batch.itemCount) {
        return false;
    }

    gfx::InstanceData instances;
    if (!instances.allocate(batch.itemCount, kForwardInstanceStride)) {
        return false;
    }
    float* data = instances.floats();
    for (uint32_t index = 0; index < batch.itemCount; ++index) {
        const DrawItem& item = list.items()[batch.firstItem + index];
        const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
        float* instance = data + static_cast<std::size_t>(index) * kForwardInstanceFloats;
        std::memcpy(instance, item.world.data(), 16 * sizeof(float));
        instance[16] = lightmap.st.x;
        instance[17] = lightmap.st.y;
        instance[18] = lightmap.st.z;
        instance[19] = lightmap.st.w;
    }

    encoder.setState(forwardState(sourceMaterial, false, m_depthPrepassActive));
    m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(kRenderingLayersMask), 0.0f, 0.0f, 0.0f);
    const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, first.objectIndex);
    m_objectUniforms.lightmapST = lightmap.st;
    m_objectUniforms.lightmapParams = lightmap.params;
    ForwardLightingContext lighting =
        makeForwardLightingContext(m_objectUniforms, contactShadow, clusterList, contactShadowsActive());
    lighting.passUniforms.lightColor.w = contactShadowsActive() ? 1.0f : 0.0f;
    lighting.clusterUniforms.depthParams.w = clusterList ? 1.0f : 0.0f;
    bindForwardLighting(encoder, lighting);
    m_materialBinder.upload(material.uniforms);
    encoder.setTexture(0, m_materialSamplers.baseColorMap, material.baseColorTexture);
    encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, material.metallicRoughnessTexture);
    encoder.setTexture(2, m_materialSamplers.normalMap, material.normalTexture);
    encoder.setTexture(3, m_materialSamplers.occlusionMap, material.occlusionTexture);
    encoder.setTexture(4, m_materialSamplers.emissiveMap, material.emissiveTexture);
    if (m_shadowManager.activeDirectionalTexture().valid()) {
        bindShadowMomentSat(encoder, m_shadowManager.activeDirectionalTexture());
    }
    const gfx::TextureHandle areaDepth = m_shadowManager.areaRequestCount() > 0
                                             ? m_shadowManager.activeAreaSamplingTexture()
                                             : m_shadowManager.activePunctualTexture();
    if (areaDepth.valid()) {
        const uint32_t flags = m_shadowManager.areaEvsmBlurActive() ? BGFX_SAMPLER_UVW_CLAMP
                                                                    : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(13, m_shadowPointPunctualSampler, areaDepth, flags);
    }
    encoder.setVertexBuffer(0, mesh.vertexBuffer);
    encoder.setIndexBuffer(mesh.indexBuffer, first.indexOffset, first.indexCount);
    encoder.setInstanceDataBuffer(instances);
    encoder.submit(view, program);
    return true;
}

void ForwardRenderer::renderShadowPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                       const RenderScene& scene, uint32_t requestIndex, const DrawList& drawList,
                                       bool clearDepth) {
    if (!shadowsActive() || !m_shadowManager.valid() || requestIndex >= m_shadowManager.requests().size()) {
        return;
    }
    const gfx::ProgramHandle shadowProgram = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Shadow, 0, 0});
    const bool vfxShadowActive = m_vfxActive && m_vfxHasShadowCasters;
    if (!shadowProgram.valid() && !vfxShadowActive) {
        return;
    }

    const ShadowRequest& request = m_shadowManager.requests()[requestIndex];
    if (m_shadowGpuCullingActive && m_shadowGpuIndirectActive && clearDepth &&
        renderGpuShadowPass(encoder, view, frameBuffer, scene, request, requestIndex)) {
        renderVfxShadow(encoder, view, request);
        return;
    }
    m_passUniforms.shadowMatrix = request.worldToShadow;
    m_passUniforms.shadowViewProj = request.viewProj;
    m_shadowManager.beginPass(encoder, view, frameBuffer, request, clearDepth);

    DrawList shadowList;
    shadowList.buildCulled(drawList, request.frustumPlanes);
    m_shadowDrawnItems += static_cast<uint32_t>(shadowList.size());
    m_shadowCulledItems += shadowList.culledCount();
    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    for (const DrawBatch& batch : shadowList.batches()) {
        if (drawShadowBatch(encoder, view, shadowList, batch, scene)) {
            continue;
        }
        for (uint32_t index = 0; index < batch.itemCount; ++index) {
            const DrawItem& item = shadowList.items()[batch.firstItem + index];
            if (item.meshIndex >= meshes.size() || item.materialIndex >= m_materialSystem.materials().size()) {
                continue;
            }
            const GpuMesh& mesh = meshes[item.meshIndex];
            const GpuMaterial& gpuMaterial = m_materialSystem.materials()[item.materialIndex];
            const asset::Material& material = scene.materials[item.materialIndex];
            if (m_graphMaterialSystem.hasMaterial(item.materialIndex)) {
                const gfx::ProgramHandle graphProgram =
                    m_graphMaterialSystem.program(item.materialIndex, graph::PassKind::Shadow);
                if (!graphProgram.valid()) {
                    continue;
                }
                encoder.setState(shadowState(material));
                m_passBinder.upload(m_passUniforms);
                m_graphMaterialSystem.bind(item.materialIndex, encoder, item.world);
                encoder.setTransform(item.world.data());
                encoder.setVertexBuffer(0, mesh.vertexBuffer);
                encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
                encoder.submit(view, graphProgram);
                continue;
            }
            const gfx::ProgramHandle itemProgram =
                m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Shadow, gpuMaterial.variantKey, 0});
            if (!itemProgram.valid()) {
                continue;
            }
            encoder.setState(shadowState(material));
            m_passBinder.upload(m_passUniforms);
            m_materialBinder.upload(gpuMaterial.uniforms);
            encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
            encoder.setTransform(item.world.data());
            encoder.setVertexBuffer(0, mesh.vertexBuffer);
            encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
            encoder.submit(view, itemProgram);
        }
    }
    renderVfxShadow(encoder, view, request);
}

void ForwardRenderer::renderGBufferClear(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                         bool useShader) {
    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    const uint16_t clearFlags =
        useShader ? static_cast<uint16_t>(BGFX_CLEAR_STENCIL | (m_deferredLightLayersActive ? BGFX_CLEAR_COLOR : 0))
                  : (BGFX_CLEAR_COLOR | BGFX_CLEAR_STENCIL);
    encoder.setViewClear(view, clearFlags, 0x000000ff, 1.0f, 0);
    encoder.touch(view);
    if (useShader) {
        encoder.setState(gfx::state::kNoDepth);
    }
}

void ForwardRenderer::renderDecalClear(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DecalClear, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid()) {
        return;
    }
    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_NONE, 0, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::updateDecalUniforms(const Decal& decal) {
    m_decalUniforms.worldToDecal = decalWorldToDecal(decal);
    m_decalUniforms.decalToWorld = decalToWorld(decal);
    uint32_t flags = 0;
    if (decal.albedoImage >= 0) {
        flags |= 1u;
    }
    if (decal.normalImage >= 0) {
        flags |= 2u;
    }
    if (decal.maskImage >= 0) {
        flags |= 4u;
    }
    m_decalUniforms.params = Vec4(decal.opacity, decal.angleFade, decal.normalBlend, static_cast<float>(flags));
    m_decalUniforms.params2 = Vec4(decal.metallic, decal.ambientOcclusion, decal.roughness, 0.0f);
    m_decalUniforms.params3 =
        Vec4(static_cast<float>(decal.layerMask), static_cast<float>(decal.channelMask), 0.0f, 0.0f);
    m_decalUniforms.baseColor = decal.baseColor;
}

void ForwardRenderer::renderDecalPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                      const RenderScene& scene, std::size_t decalIndex,
                                      gfx::TextureHandle depthPyramid) {
    if (decalIndex >= scene.decals.size()) {
        return;
    }
    const Decal& decal = scene.decals[decalIndex];
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Decal, 0, 0});
    if (!decal.enabled || !program.valid() || !m_fullscreenVertexBuffer.valid() || !m_resources) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_NONE, 0, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    updateDecalUniforms(decal);
    m_decalBinder.upload(m_decalUniforms);

    const std::vector<GpuDecalTextures>& textures = m_materialSystem.decals();
    GpuDecalTextures gpuTextures;
    if (decalIndex < textures.size()) {
        gpuTextures = textures[decalIndex];
    }
    const auto bind = [&](uint8_t stage, gfx::UniformHandle sampler, gfx::TextureHandle texture,
                          gfx::TextureHandle fallback) {
        const gfx::TextureHandle source = texture.valid() ? texture : fallback;
        if (source.valid()) {
            encoder.setTexture(stage, sampler, source, BGFX_SAMPLER_UVW_CLAMP);
        }
    };
    bind(0, m_decalAlbedoSampler, gpuTextures.albedo, m_decalFallbackTextures[0]);
    bind(1, m_decalNormalSampler, gpuTextures.normal, m_decalFallbackTextures[1]);
    bind(2, m_decalMaskSampler, gpuTextures.mask, m_decalFallbackTextures[2]);
    if (depthPyramid.valid()) {
        encoder.setTexture(3, m_depthSourceSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    }
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSAOPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                     uint16_t width, uint16_t height, gfx::TextureHandle depthPyramid,
                                     gfx::TextureHandle normalBuffer) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAO, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !depthPyramid.valid() || !normalBuffer.valid() ||
        width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0xffffffff, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    m_ssaoBinder.upload(m_ssaoUniforms);
    encoder.setTexture(2, m_gbufferSamplers[2], normalBuffer, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSAOBlurPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                         uint16_t width, uint16_t height, gfx::TextureHandle ssaoInput,
                                         gfx::TextureHandle depthPyramid, gfx::TextureHandle normalBuffer) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAOBlur, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !ssaoInput.valid() || !depthPyramid.valid() ||
        !normalBuffer.valid() || width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0xffffffff, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    m_ssaoBinder.upload(m_ssaoUniforms);
    encoder.setTexture(0, m_ssaoInputSampler, ssaoInput, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(2, m_gbufferSamplers[2], normalBuffer, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSAOTemporalPass(gfx::Encoder& encoder, bgfx::ViewId view,
                                             gfx::FrameBufferHandle frameBuffer, uint16_t width, uint16_t height,
                                             gfx::TextureHandle ssaoInput, gfx::TextureHandle depthPyramid,
                                             gfx::TextureHandle motionVectors, gfx::TextureHandle history,
                                             bool historyValid) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAOTemporal, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !ssaoInput.valid() || !depthPyramid.valid() ||
        !motionVectors.valid() || !history.valid() || width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0xffffffff, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    m_ssaoUniforms.params3 = Vec4(historyValid ? 1.0f : 0.0f, 0.90f, 32.0f, 0.0f);
    m_ssaoBinder.upload(m_ssaoUniforms);
    encoder.setTexture(0, m_ssaoInputSampler, ssaoInput, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(1, m_motionVectorSampler, motionVectors, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(2, m_ssaoHistorySampler, history, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSAOUpsamplePass(gfx::Encoder& encoder, bgfx::ViewId view,
                                             gfx::FrameBufferHandle frameBuffer, uint16_t width, uint16_t height,
                                             gfx::TextureHandle ssaoInput, gfx::TextureHandle depthPyramid,
                                             gfx::TextureHandle normalBuffer) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAOUpsample, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !ssaoInput.valid() || !depthPyramid.valid() ||
        !normalBuffer.valid() || width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0xffffffff, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    m_ssaoBinder.upload(m_ssaoUniforms);
    encoder.setTexture(0, m_ssaoInputSampler, ssaoInput, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(2, m_gbufferSamplers[2], normalBuffer, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSRTracePass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                         uint16_t width, uint16_t height, gfx::TextureHandle sceneColor,
                                         gfx::TextureHandle depthPyramid, gfx::TextureHandle gbuffer0,
                                         gfx::TextureHandle gbuffer1, gfx::TextureHandle gbuffer2,
                                         gfx::TextureHandle environment, gfx::TextureHandle ssao) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSR, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !sceneColor.valid() || !depthPyramid.valid() ||
        !gbuffer0.valid() || !gbuffer1.valid() || width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    encoder.setStencil(gfx::state::kDeferredLightingStencil, gfx::state::kDeferredLightingStencil);
    m_globalBinder.upload(m_globalUniforms);
    m_ssrBinder.upload(m_ssrUniforms);
    m_environmentBinder.upload(m_environmentUniforms);
    m_ssaoBinder.upload(m_ssaoUniforms);
    encoder.setTexture(0, m_gbufferSamplers[0], gbuffer0, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(1, m_gbufferSamplers[1], gbuffer1, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(2, m_gbufferSamplers[2], gbuffer2, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(10, m_environmentSampler, environment.valid() ? environment : m_environmentFallback,
                       environment.valid() ? BGFX_SAMPLER_V_CLAMP : BGFX_SAMPLER_UVW_CLAMP);
    encoder.setTexture(11, m_ssaoSampler, ssao.valid() ? ssao : m_ssaoFallback,
                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(12, m_hdrSampler, sceneColor, BGFX_SAMPLER_UVW_CLAMP);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSRTemporalPass(gfx::Encoder& encoder, bgfx::ViewId view,
                                            gfx::FrameBufferHandle frameBuffer, uint16_t width, uint16_t height,
                                            gfx::TextureHandle ssrInput, gfx::TextureHandle depthPyramid,
                                            gfx::TextureHandle motionVectors, gfx::TextureHandle history,
                                            bool historyValid) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSRTemporal, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !ssrInput.valid() || !depthPyramid.valid() ||
        !motionVectors.valid() || !history.valid() || width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    m_ssrUniforms.params3.x = historyValid ? 1.0f : 0.0f;
    m_ssrBinder.upload(m_ssrUniforms);
    encoder.setTexture(0, m_ssrSampler, ssrInput, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(1, m_motionVectorSampler, motionVectors, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(2, m_ssrHistorySampler, history, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSRCompositePass(gfx::Encoder& encoder, bgfx::ViewId view,
                                             gfx::FrameBufferHandle frameBuffer, uint16_t width, uint16_t height,
                                             gfx::TextureHandle ssr) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSRComposite, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !ssr.valid() || width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_NONE, 0x00000000, 1.0f, 0);
    encoder.touch(view);
    encoder.setStencil(gfx::state::kDeferredLightingStencil, gfx::state::kDeferredLightingStencil);
    encoder.setState(gfx::state::kAdditiveNoDepth);
    encoder.setTexture(0, m_ssrSampler, ssr, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSGITracePass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                          uint16_t width, uint16_t height, gfx::TextureHandle sceneColor,
                                          gfx::TextureHandle depthPyramid, gfx::TextureHandle gbuffer2,
                                          gfx::TextureHandle environment) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGI, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !sceneColor.valid() || !depthPyramid.valid() ||
        !gbuffer2.valid() || width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    m_passBinder.upload(m_passUniforms);
    m_ssgiBinder.upload(m_ssgiUniforms);
    m_environmentBinder.upload(m_environmentUniforms);
    encoder.setTexture(2, m_gbufferSamplers[2], gbuffer2, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(10, m_environmentSampler, environment.valid() ? environment : m_environmentFallback,
                       environment.valid() ? BGFX_SAMPLER_V_CLAMP : BGFX_SAMPLER_UVW_CLAMP);
    encoder.setTexture(12, m_hdrSampler, sceneColor, BGFX_SAMPLER_UVW_CLAMP);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSGIDenoisePass(gfx::Encoder& encoder, bgfx::ViewId view,
                                            gfx::FrameBufferHandle frameBuffer, uint16_t width, uint16_t height,
                                            gfx::TextureHandle ssgiRaw, gfx::TextureHandle depthPyramid) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGIDenoise, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !ssgiRaw.valid() || !depthPyramid.valid() ||
        width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    m_ssgiBinder.upload(m_ssgiUniforms);
    encoder.setTexture(0, m_ssgiRawSampler, ssgiRaw, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSGITemporalPass(gfx::Encoder& encoder, bgfx::ViewId view,
                                             gfx::FrameBufferHandle frameBuffer, uint16_t width, uint16_t height,
                                             gfx::TextureHandle ssgiRaw, gfx::TextureHandle depthPyramid,
                                             gfx::TextureHandle motionVectors, gfx::TextureHandle history,
                                             gfx::TextureHandle historyDepth, gfx::TextureHandle historyNormal,
                                             gfx::TextureHandle currentNormal, bool historyValid) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGITemporal, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !ssgiRaw.valid() || !depthPyramid.valid() ||
        !motionVectors.valid() || !history.valid() || !historyDepth.valid() || !historyNormal.valid() ||
        !currentNormal.valid() || width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    m_ssgiUniforms.params4.x = historyValid ? 1.0f : 0.0f;
    m_ssgiBinder.upload(m_ssgiUniforms);
    encoder.setTexture(0, m_ssgiRawSampler, ssgiRaw, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(1, m_motionVectorSampler, motionVectors, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(2, m_gbufferSamplers[2], currentNormal, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(3, m_ssgiHistorySampler, history, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(5, m_ssgiHistoryDepthSampler, historyDepth, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(6, m_ssgiHistoryNormalSampler, historyNormal, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSSGICompositePass(gfx::Encoder& encoder, bgfx::ViewId view,
                                              gfx::FrameBufferHandle frameBuffer, uint16_t width, uint16_t height,
                                              gfx::TextureHandle ssgi, gfx::TextureHandle depthPyramid,
                                              gfx::TextureHandle gbuffer0, gfx::TextureHandle gbuffer1,
                                              gfx::TextureHandle ssao, gfx::TextureHandle bakedIndirect) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGIComposite, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !ssgi.valid() || !depthPyramid.valid() ||
        !gbuffer0.valid() || !gbuffer1.valid() || width == 0 || height == 0) {
        return;
    }

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_NONE, 0x00000000, 1.0f, 0);
    encoder.touch(view);
    encoder.setStencil(gfx::state::kDeferredLightingStencil, gfx::state::kDeferredLightingStencil);
    encoder.setState(gfx::state::kAdditiveNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    m_ssgiBinder.upload(m_ssgiUniforms);
    encoder.setTexture(0, m_ssgiSampler, ssgi, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(1, m_gbufferSamplers[0], gbuffer0, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(2, m_gbufferSamplers[1], gbuffer1, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(11, m_ssaoSampler, ssao.valid() ? ssao : m_ssaoFallback,
                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(13, m_bakedIndirectSampler, bakedIndirect.valid() ? bakedIndirect : m_bakedIndirectFallback,
                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderContactShadowPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::TextureHandle output,
                                              gfx::TextureHandle depth, gfx::TextureHandle lightData,
                                              gfx::TextureHandle lightList, bool gbufferTarget, bool halfResolution,
                                              uint16_t width, uint16_t height) {
    const gfx::ProgramHandle program = lightListProgram(shader::PassId::ContactShadows);
    const bool listValid = m_gpuLightListBufferActive ? m_activeLightListBuffer.valid() : lightList.valid();
    if (!program.valid() || !output.valid() || !depth.valid() || !lightData.valid() || !listValid || width == 0 ||
        height == 0) {
        return;
    }

    gfx::generated::ContactUniforms contactUniforms = m_contactUniforms;
    contactUniforms.params3.w = halfResolution ? 1.0f : 0.0f;
    contactUniforms.params4.x = gbufferTarget ? 1.0f : 0.0f;
    contactUniforms.params4.y = 0.0f;

    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, {});
    m_globalBinder.upload(m_globalUniforms);
    m_passBinder.upload(m_passUniforms);
    m_contactBinder.upload(contactUniforms);
    encoder.setImage(0, output, 0, gbufferTarget ? bgfx::Access::ReadWrite : bgfx::Access::Write,
                     gfx::TextureFormat::RGBA8);
    encoder.setTexture(1, m_depthSourceSampler, depth, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(5, m_lightDataSampler, lightData, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    bindLightList(encoder, false);
    const uint32_t groupsX = (static_cast<uint32_t>(width) + 7u) / 8u;
    const uint32_t groupsY = (static_cast<uint32_t>(height) + 7u) / 8u;
    encoder.dispatch(view, program, groupsX, groupsY, 1);
}

void ForwardRenderer::renderDeferredLighting(gfx::Encoder& encoder, bgfx::ViewId view,
                                             gfx::FrameBufferHandle frameBuffer, gfx::TextureHandle depthPyramid,
                                             const std::array<gfx::TextureHandle, 5>& gbuffer,
                                             gfx::TextureHandle lightData, gfx::TextureHandle lightList,
                                             gfx::TextureHandle directionalShadow, gfx::TextureHandle punctualShadow,
                                             gfx::BufferHandle shadowContext, gfx::TextureHandle environment,
                                             gfx::TextureHandle ssao, bool advanced, bool advancedIms) {
    (void)lightList;
    const shader::PassId deferredPass =
        advancedIms ? shader::PassId::DeferredLightingAdvancedIms
                    : (advanced ? shader::PassId::DeferredLightingAdvanced : shader::PassId::DeferredLighting);
    const gfx::ProgramHandle program = lightListProgram(deferredPass);
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !depthPyramid.valid() || !lightData.valid() ||
        !std::all_of(gbuffer.begin(), gbuffer.end(), [](gfx::TextureHandle texture) { return texture.valid(); })) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_NONE, 0x000000ff, 1.0f, 0);
    encoder.setState(gfx::state::kNoDepth);
    encoder.setStencil(gfx::state::kDeferredLightingStencil, gfx::state::kDeferredLightingStencil);

    m_globalBinder.upload(m_globalUniforms);
    m_contactBinder.upload(m_contactUniforms);
    gfx::generated::PassUniforms passUniforms = m_passUniforms;
    passUniforms.lightColor.w = contactShadowsActive() ? 1.0f : 0.0f;
    m_passBinder.upload(passUniforms);
    gfx::generated::ClusterUniforms clusterUniforms = m_clusterUniforms;
    clusterUniforms.depthParams.w = 0.0f;
    m_clusterBinder.upload(clusterUniforms);
    m_environmentBinder.upload(m_environmentUniforms);
    m_probeBinder.upload(m_probeUniforms);
    m_ssaoBinder.upload(m_ssaoUniforms);
    m_objectUniforms.lightLayerMask =
        Vec4(static_cast<float>(kRenderingLayersMask), 127.0f, 0.0f, m_deferredLightLayersActive ? 1.0f : 0.0f);
    m_objectBinder.upload(m_objectUniforms);

    const gfx::TextureHandle variantAreaDepth =
        m_shadowManager.areaRequestCount() > 0 ? m_shadowManager.activeAreaSamplingTexture() : punctualShadow;
    const gfx::TextureHandle variantEnvironmentTexture = environment.valid() ? environment : m_environmentFallback;
    if (m_litVariantsActive) {
        auto bindVariantTextures = [&](bool imsStage6) {
            for (std::size_t index = 0; index < 4; ++index) {
                encoder.setTexture(static_cast<uint8_t>(index), m_gbufferSamplers[index], gbuffer[index],
                                   BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            }
            encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(5, m_lightDataSampler, lightData, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            if (directionalShadow.valid()) {
                if (imsStage6) {
                    const gfx::TextureHandle sat = m_shadowManager.directionalMomentSatTexture();
                    if (sat.valid()) {
                        encoder.setTexture(6, m_shadowPointSampler, sat, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                    }
                } else {
                    encoder.setTexture(6, m_shadowSampler, directionalShadowSamplingTexture(directionalShadow),
                                       directionalShadowSamplingFlags());
                }
            }
            bindLightList(encoder, false);
            if (shadowContext.valid()) {
                encoder.setStorageBuffer(8, shadowContext, bgfx::Access::Read);
            }
            if (punctualShadow.valid()) {
                encoder.setTexture(9, m_shadowPunctualSampler, punctualShadow,
                                   BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            }
            encoder.setTexture(10, m_environmentSampler, variantEnvironmentTexture,
                               environment.valid() ? BGFX_SAMPLER_V_CLAMP : BGFX_SAMPLER_UVW_CLAMP);
            encoder.setTexture(11, m_ssaoSampler, ssao.valid() ? ssao : m_ssaoFallback,
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            if (variantAreaDepth.valid()) {
                const uint32_t flags = m_shadowManager.areaEvsmBlurActive()
                                           ? BGFX_SAMPLER_UVW_CLAMP
                                           : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                encoder.setTexture(13, m_shadowPointPunctualSampler, variantAreaDepth, flags);
            }
            bindProbeTextures(encoder);
        };

        const bool imsRequested = m_shadowManager.imsActive();
        for (uint32_t variant = 0; variant < kLitVariantCount; ++variant) {
            if ((m_usedLitVariantMask & (1u << variant)) == 0) {
                continue;
            }
            const bool variantAdvanced =
                (kLitFeatureVariantFlags[variant] & (kLitMaterialAll & ~kLitMaterialStandard)) != 0;
            gfx::ProgramHandle variantProgram;
            bool variantIms = false;
            if (imsRequested) {
                variantProgram = lightListProgram(shader::PassId::DeferredLightingVariantIms, variant);
                variantIms = variantAdvanced && variantProgram.valid();
            }
            if (!variantProgram.valid()) {
                variantProgram = lightListProgram(shader::PassId::DeferredLightingVariant, variant);
                if (variantAdvanced && imsRequested && variantProgram.valid() && !m_litVariantImsWarningLogged) {
                    HBG_LOGW("advanced lit-variant IMS raster program is unavailable; "
                             "falling back to raw-depth variant");
                    m_litVariantImsWarningLogged = true;
                }
            }
            if (!variantProgram.valid()) {
                continue;
            }
            bindVariantTextures(variantIms);
            if (variantAdvanced) {
                encoder.setTexture(12, m_gbufferSamplers[4], gbuffer[4], BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            } else if (directionalShadow.valid()) {
                bindShadowMomentSat(encoder, directionalShadow);
            }
            const uint32_t stencil = litVariantStencilTest(variant);
            encoder.setStencil(stencil, stencil);
            encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
            encoder.submit(view, variantProgram);
        }
        return;
    }

    for (std::size_t index = 0; index < 4; ++index) {
        encoder.setTexture(static_cast<uint8_t>(index), m_gbufferSamplers[index], gbuffer[index],
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    }
    encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(5, m_lightDataSampler, lightData, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    if (directionalShadow.valid()) {
        if (advancedIms) {
            const gfx::TextureHandle sat = m_shadowManager.directionalMomentSatTexture();
            if (sat.valid()) {
                encoder.setTexture(6, m_shadowPointSampler, sat, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            }
        } else {
            encoder.setTexture(6, m_shadowSampler, directionalShadowSamplingTexture(directionalShadow),
                               directionalShadowSamplingFlags());
        }
    }
    bindLightList(encoder, false);
    if (shadowContext.valid()) {
        encoder.setStorageBuffer(8, shadowContext, bgfx::Access::Read);
    }
    if (punctualShadow.valid()) {
        encoder.setTexture(9, m_shadowPunctualSampler, punctualShadow, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    }
    if (!m_litVariantsActive) {
        if (advanced) {
            encoder.setTexture(12, m_gbufferSamplers[4], gbuffer[4], BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        } else if (directionalShadow.valid()) {
            bindShadowMomentSat(encoder, directionalShadow);
        }
    }
    const gfx::TextureHandle areaDepth =
        m_shadowManager.areaRequestCount() > 0 ? m_shadowManager.activeAreaSamplingTexture() : punctualShadow;
    if (areaDepth.valid()) {
        const uint32_t flags = m_shadowManager.areaEvsmBlurActive() ? BGFX_SAMPLER_UVW_CLAMP
                                                                    : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(13, m_shadowPointPunctualSampler, areaDepth, flags);
    }
    const gfx::TextureHandle environmentTexture = environment.valid() ? environment : m_environmentFallback;
    encoder.setTexture(10, m_environmentSampler, environmentTexture,
                       environment.valid() ? BGFX_SAMPLER_V_CLAMP : BGFX_SAMPLER_UVW_CLAMP);
    encoder.setTexture(11, m_ssaoSampler, ssao.valid() ? ssao : m_ssaoFallback,
                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    bindProbeTextures(encoder);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderPrepass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                    const RenderScene& scene, bool depthOnly) {
    if (!m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects) || m_prepassDrawList.empty()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, depthOnly ? BGFX_CLEAR_NONE : BGFX_CLEAR_COLOR, 0x000000ff, 1.0f, 0);
    encoder.touch(view);

    m_globalBinder.upload(m_globalUniforms);
    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    for (const DrawItem& item : m_prepassDrawList.items()) {
        if (item.meshIndex >= meshes.size() || item.materialIndex >= m_materialSystem.materials().size() ||
            item.materialIndex >= scene.materials.size()) {
            continue;
        }
        const GpuMesh& mesh = meshes[item.meshIndex];
        const GpuMaterial& material = m_materialSystem.materials()[item.materialIndex];
        const asset::Material& sourceMaterial = scene.materials[item.materialIndex];
        if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
            continue;
        }

        if (m_graphMaterialSystem.hasMaterial(item.materialIndex)) {
            const gfx::ProgramHandle graphProgram =
                m_graphMaterialSystem.program(item.materialIndex, graph::PassKind::Depth);
            if (!graphProgram.valid()) {
                continue;
            }
            encoder.setState(depthOnly ? prepassDepthState(sourceMaterial) : prepassState(sourceMaterial));
            encoder.setTransform(item.world.data());
            m_graphMaterialSystem.bind(item.materialIndex, encoder, item.world);
            encoder.setVertexBuffer(0, mesh.vertexBuffer);
            encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
            encoder.submit(view, graphProgram);
            continue;
        }

        const gfx::ProgramHandle program =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Prepass, material.variantKey, 0});
        if (!program.valid()) {
            if (m_frameIndex == 0) {
                HBG_LOGW("prepass program invalid for material variant {}", material.variantKey);
            }
            continue;
        }

        encoder.setState(depthOnly ? prepassDepthState(sourceMaterial) : prepassState(sourceMaterial));
        encoder.setTransform(item.world.data());
        m_materialBinder.upload(material.uniforms);
        encoder.setTexture(0, m_materialSamplers.baseColorMap, material.baseColorTexture);
        encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, material.metallicRoughnessTexture);
        encoder.setTexture(2, m_materialSamplers.normalMap, material.normalTexture);
        encoder.setTexture(3, m_materialSamplers.occlusionMap, material.occlusionTexture);
        encoder.setTexture(4, m_materialSamplers.emissiveMap, material.emissiveTexture);
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
        encoder.submit(view, program);
    }
}

void ForwardRenderer::renderObjectsMotionVectors(gfx::Encoder& encoder, bgfx::ViewId view,
                                                 gfx::FrameBufferHandle frameBuffer, const RenderScene& scene) {
    if (!objectMotionVectorsActive() || m_motionVectorDrawList.empty()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    encoder.touch(view);

    m_globalBinder.upload(m_globalUniforms);
    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    for (const DrawItem& item : m_motionVectorDrawList.items()) {
        if (item.meshIndex >= meshes.size() || item.materialIndex >= scene.materials.size()) {
            continue;
        }
        const GpuMesh& mesh = meshes[item.meshIndex];
        const asset::Material& material = scene.materials[item.materialIndex];
        if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
            continue;
        }

        const gfx::ProgramHandle program =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::MotionVectors, 0, 0});
        if (!program.valid()) {
            continue;
        }

        encoder.setState(motionVectorState(material));
        encoder.setTransform(item.world.data());
        m_objectUniforms.prevModel = item.prevWorld;
        const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
        m_objectUniforms.lightmapST = lightmap.st;
        m_objectUniforms.lightmapParams = lightmap.params;
        m_objectBinder.upload(m_objectUniforms);
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
        encoder.submit(view, program);
    }
}

void ForwardRenderer::renderTransparentDepthPrepass(gfx::Encoder& encoder, bgfx::ViewId view,
                                                    gfx::FrameBufferHandle frameBuffer, const RenderScene& scene) {
    renderTransparentDepthPrepass(encoder, view, frameBuffer, scene, m_transparentDepthPrepassDrawList);
}

void ForwardRenderer::renderTransparentDepthPrepass(gfx::Encoder& encoder, bgfx::ViewId view,
                                                    gfx::FrameBufferHandle frameBuffer, const RenderScene& scene,
                                                    const DrawList& list, bool writeRefractiveStencil) {
    if (list.empty()) {
        return;
    }

    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::TransparentMotionVectors, 0, 0});
    if (!program.valid()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, writeRefractiveStencil ? BGFX_CLEAR_STENCIL : BGFX_CLEAR_NONE, 0, 1.0f, 0);
    encoder.touch(view);
    encoder.setStencil(BGFX_STENCIL_NONE);

    m_globalBinder.upload(m_globalUniforms);
    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    for (const DrawItem& item : list.items()) {
        if (item.meshIndex >= meshes.size() || item.materialIndex >= scene.materials.size() ||
            item.materialIndex >= m_materialSystem.materials().size()) {
            continue;
        }
        const GpuMesh& mesh = meshes[item.meshIndex];
        const GpuMaterial& gpuMaterial = m_materialSystem.materials()[item.materialIndex];
        const asset::Material& material = scene.materials[item.materialIndex];
        if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
            continue;
        }

        encoder.setState(prepassDepthState(material));
        encoder.setStencil(writeRefractiveStencil && isRefractiveMaterial(material) ? kRefractiveStencilWrite
                                                                                    : BGFX_STENCIL_NONE);
        encoder.setTransform(item.world.data());
        m_objectUniforms.prevModel = item.world;
        const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
        m_objectUniforms.lightmapST = lightmap.st;
        m_objectUniforms.lightmapParams = lightmap.params;
        m_objectBinder.upload(m_objectUniforms);
        m_materialBinder.upload(gpuMaterial.uniforms);
        encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
        encoder.submit(view, program);
    }
}

void ForwardRenderer::renderTransparentMotionVectors(gfx::Encoder& encoder, bgfx::ViewId view,
                                                     gfx::FrameBufferHandle frameBuffer, const RenderScene& scene,
                                                     bool objectMotion) {
    if (!transparentMotionVectorsActive()) {
        return;
    }

    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::TransparentMotionVectors, 0, 0});
    if (!program.valid()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    encoder.setViewClear(view, BGFX_CLEAR_NONE, 0, 1.0f, 0);
    encoder.touch(view);

    m_globalBinder.upload(m_globalUniforms);
    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    for (const DrawItem& item : m_transparentMotionVectorDrawList.items()) {
        if (item.meshIndex >= meshes.size() || item.materialIndex >= scene.materials.size() ||
            item.materialIndex >= m_materialSystem.materials().size()) {
            continue;
        }
        const GpuMesh& mesh = meshes[item.meshIndex];
        const GpuMaterial& gpuMaterial = m_materialSystem.materials()[item.materialIndex];
        const asset::Material& material = scene.materials[item.materialIndex];
        if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
            continue;
        }

        encoder.setState(transparentMotionVectorState(material));
        encoder.setTransform(item.world.data());
        m_objectUniforms.prevModel = objectMotion ? item.prevWorld : item.world;
        const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
        m_objectUniforms.lightmapST = lightmap.st;
        m_objectUniforms.lightmapParams = lightmap.params;
        m_objectBinder.upload(m_objectUniforms);
        m_materialBinder.upload(gpuMaterial.uniforms);
        encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
        encoder.submit(view, program, static_cast<uint32_t>(transparentDepth(item.distance) & 0xffffffffu));
    }
}

void ForwardRenderer::renderCameraMotionVectors(gfx::Encoder& encoder, bgfx::ViewId view,
                                                gfx::FrameBufferHandle frameBuffer, gfx::TextureHandle depth,
                                                bool cameraOnly) {
    if (!motionVectorsActive()) {
        return;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::CameraMotionVectors, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !depth.valid()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    if (cameraOnly) {
        encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
        encoder.touch(view);
    }
    encoder.setState(cameraOnly ? gfx::state::kCameraMotionVectorsFull : gfx::state::kCameraMotionVectors);
    m_globalBinder.upload(m_globalUniforms);
    encoder.setTexture(0, m_depthSourceSampler, depth, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderDepthPyramidMip(gfx::Encoder& encoder, bgfx::ViewId view,
                                            gfx::FrameBufferHandle frameBuffer, gfx::TextureHandle source,
                                            uint16_t sourceWidth, uint16_t sourceHeight, uint16_t width,
                                            uint16_t height, uint8_t sourceMip, bool copyDepth) {
    const shader::PassId pass = copyDepth ? shader::PassId::DepthPyramidCopy : shader::PassId::DepthPyramidDownsample;
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{pass, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !source.valid() || sourceWidth == 0 ||
        sourceHeight == 0) {
        return;
    }
    m_prepassUniforms = {};
    m_prepassUniforms.depthPyramidParams =
        Vec4(1.0f / static_cast<float>(sourceWidth), 1.0f / static_cast<float>(sourceHeight), 0.0f, 0.0f);
    encoder.setViewRect(view, 0, 0, width, height);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setState(gfx::state::kNoDepth);
    m_prepassBinder.upload(m_prepassUniforms);
    if (sourceMip == 0) {
        encoder.setTexture(0, m_depthSourceSampler, source, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    } else {
        encoder.setTextureMip(0, m_depthSourceSampler, source, sourceMip, 1,
                              BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    }
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderSkyPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                    gfx::TextureHandle environment) {
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Sky, 0, 0});
    if (!program.valid() || !m_fullscreenVertexBuffer.valid() || !environment.valid()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setState(gfx::state::kNoDepth);
    m_globalBinder.upload(m_globalUniforms);
    m_environmentBinder.upload(m_environmentUniforms);
    encoder.setTexture(10, m_environmentSampler, environment, BGFX_SAMPLER_V_CLAMP);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

bool ForwardRenderer::drawGpuDrivenGBufferBatch(gfx::Encoder& encoder, bgfx::ViewId view, const DrawList& list,
                                                const DrawBatch& batch, uint32_t batchIndex, const RenderScene& scene) {
    if (!m_gpuDrivenGbuffer.active || batchIndex >= m_gpuDrivenGbuffer.batchCount || batch.itemCount == 0 ||
        batch.firstItem + batch.itemCount > list.items().size()) {
        return false;
    }
    const DrawItem& first = list.items()[batch.firstItem];
    if (m_graphMaterialSystem.hasMaterial(first.materialIndex) || first.meshIndex >= m_materialSystem.meshes().size() ||
        first.materialIndex >= m_materialSystem.materials().size() || first.materialIndex >= scene.materials.size() ||
        first.indexCount == 0 || m_deferredLightLayersActive) {
        return false;
    }
    const GpuMesh& mesh = m_materialSystem.meshes()[first.meshIndex];
    const GpuMaterial& gpuMaterial = m_materialSystem.materials()[first.materialIndex];
    const asset::Material& sourceMaterial = scene.materials[first.materialIndex];
    if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
        return false;
    }
    const gfx::ProgramHandle program =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::GBufferInstanced, gpuMaterial.variantKey, 0});
    if (!program.valid()) {
        return false;
    }

    encoder.setState(gbufferState(sourceMaterial));
    if (m_litVariantsActive) {
        const uint32_t variant = litVariantForMaterial(gpuMaterial.features, m_litLightFlags);
        m_usedLitVariantMask |= 1u << variant;
        const uint32_t stencil = litVariantStencilWrite(variant);
        encoder.setStencil(stencil, stencil);
    } else {
        encoder.setStencil(gfx::state::kGBufferStencil, gfx::state::kGBufferStencil);
    }
    m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(kRenderingLayersMask), 127.0f, 0.0f, 0.0f);
    const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, first.objectIndex);
    m_objectUniforms.lightmapST = lightmap.st;
    m_objectUniforms.lightmapParams = lightmap.params;
    m_objectBinder.upload(m_objectUniforms);
    m_materialBinder.upload(gpuMaterial.uniforms);
    encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
    encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, gpuMaterial.metallicRoughnessTexture);
    encoder.setTexture(2, m_materialSamplers.normalMap, gpuMaterial.normalTexture);
    encoder.setTexture(3, m_materialSamplers.occlusionMap, gpuMaterial.occlusionTexture);
    encoder.setTexture(4, m_materialSamplers.emissiveMap, gpuMaterial.emissiveTexture);
    encoder.setVertexBuffer(0, mesh.vertexBuffer);
    encoder.setIndexBuffer(mesh.indexBuffer);
    encoder.setInstanceDataBuffer(m_gpuDrivenGbuffer.visible, batch.firstItem, batch.itemCount);
    encoder.submitIndirect(view, program, m_gpuDrivenGbuffer.indirect, batchIndex, 1);
    return true;
}

void ForwardRenderer::renderGBufferPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                        const RenderScene& scene, bool decals, bool gpuDriven,
                                        gfx::TextureHandle sceneDepth) {
    if (!m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects) || m_gbufferDrawList.empty()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    m_globalBinder.upload(m_globalUniforms);

    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    const std::vector<GpuMaterial>& materials = m_materialSystem.materials();
    const auto drawItem = [&](const DrawItem& item) {
        if (item.meshIndex >= meshes.size() || item.materialIndex >= materials.size() ||
            item.materialIndex >= scene.materials.size()) {
            return;
        }
        const GpuMesh& mesh = meshes[item.meshIndex];
        const GpuMaterial& gpuMaterial = materials[item.materialIndex];
        const asset::Material& sourceMaterial = scene.materials[item.materialIndex];
        if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
            return;
        }

        if (m_graphMaterialSystem.hasMaterial(item.materialIndex)) {
            const gfx::ProgramHandle graphProgram =
                m_graphMaterialSystem.program(item.materialIndex, graph::PassKind::GBuffer);
            if (!graphProgram.valid()) {
                return;
            }
            encoder.setState(gbufferState(sourceMaterial));
            if (m_litVariantsActive) {
                const uint32_t variant = litVariantForMaterial(gpuMaterial.features, m_litLightFlags);
                m_usedLitVariantMask |= 1u << variant;
                const uint32_t stencil = litVariantStencilWrite(variant);
                encoder.setStencil(stencil, stencil);
            } else {
                encoder.setStencil(gfx::state::kGBufferStencil, gfx::state::kGBufferStencil);
            }
            encoder.setTransform(item.world.data());
            uint32_t objectLayerMask = kRenderingLayersMask;
            uint32_t objectDecalMask = 0x7fu;
            if (item.objectIndex < scene.objects.size()) {
                objectDecalMask = scene.objects[item.objectIndex].decalLayerMask;
                if (m_deferredLightLayersActive) {
                    objectLayerMask = scene.objects[item.objectIndex].lightLayerMask;
                }
            }
            m_objectUniforms.lightLayerMask =
                Vec4(static_cast<float>(objectLayerMask), static_cast<float>(objectDecalMask), 0.0f,
                     m_deferredLightLayersActive ? 1.0f : 0.0f);
            const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
            m_objectUniforms.lightmapST = lightmap.st;
            m_objectUniforms.lightmapParams = lightmap.params;
            m_objectBinder.upload(m_objectUniforms);
            m_environmentBinder.upload(m_environmentUniforms);
            m_probeBinder.upload(m_probeUniforms);
            const gfx::TextureHandle graphEnvironment =
                m_skyManager.valid() ? m_skyManager.texture() : m_environmentFallback;
            if (m_environmentSampler.valid() && graphEnvironment.valid()) {
                encoder.setTexture(10, m_environmentSampler, graphEnvironment, BGFX_SAMPLER_V_CLAMP);
            }
            const gfx::TextureHandle graphProbeArray = m_probeManager.textureArray();
            if (m_probeArraySampler.valid()) {
                encoder.setTexture(14, m_probeArraySampler,
                                   graphProbeArray.valid() ? graphProbeArray : m_probeArrayFallback,
                                   BGFX_SAMPLER_V_CLAMP);
            }
            m_fogBinder.upload(m_fogUniforms);
            m_graphMaterialSystem.bind(item.materialIndex, encoder, item.world, gfx::TextureHandle{}, sceneDepth);
            encoder.setVertexBuffer(0, mesh.vertexBuffer);
            encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
            encoder.submit(view, graphProgram);
            return;
        }

        const uint64_t pipelineKey = m_deferredLightLayersActive ? shader::kLightLayersProgramKey : 0;
        const shader::ProgramKey programKey{decals ? shader::PassId::GBufferDecals : shader::PassId::GBuffer,
                                            gpuMaterial.variantKey, pipelineKey};
        const gfx::ProgramHandle program = m_shaderLibrary.program(programKey);
        if (!program.valid()) {
            if (m_frameIndex == 0) {
                HBG_LOGW("gbuffer program invalid for material variant {}", gpuMaterial.variantKey);
            }
            return;
        }

        encoder.setState(gbufferState(sourceMaterial));
        if (m_litVariantsActive) {
            const uint32_t variant = litVariantForMaterial(gpuMaterial.features, m_litLightFlags);
            m_usedLitVariantMask |= 1u << variant;
            const uint32_t stencil = litVariantStencilWrite(variant);
            encoder.setStencil(stencil, stencil);
        } else {
            encoder.setStencil(gfx::state::kGBufferStencil, gfx::state::kGBufferStencil);
        }
        encoder.setTransform(item.world.data());
        uint32_t objectLayerMask = kRenderingLayersMask;
        uint32_t objectDecalMask = 0x7fu;
        if (item.objectIndex < scene.objects.size()) {
            objectDecalMask = scene.objects[item.objectIndex].decalLayerMask;
            if (m_deferredLightLayersActive) {
                objectLayerMask = scene.objects[item.objectIndex].lightLayerMask;
            }
        }
        m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(objectLayerMask), static_cast<float>(objectDecalMask),
                                               0.0f, m_deferredLightLayersActive ? 1.0f : 0.0f);
        const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
        m_objectUniforms.lightmapST = lightmap.st;
        m_objectUniforms.lightmapParams = lightmap.params;
        m_objectBinder.upload(m_objectUniforms);
        m_materialBinder.upload(gpuMaterial.uniforms);
        encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
        encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, gpuMaterial.metallicRoughnessTexture);
        encoder.setTexture(2, m_materialSamplers.normalMap, gpuMaterial.normalTexture);
        encoder.setTexture(3, m_materialSamplers.occlusionMap, gpuMaterial.occlusionTexture);
        encoder.setTexture(4, m_materialSamplers.emissiveMap, gpuMaterial.emissiveTexture);
        if (decals) {
            for (std::size_t index = 0; index < m_decalTextures.size(); ++index) {
                encoder.setTexture(static_cast<uint8_t>(11 + index), m_decalSamplers[index], m_decalTextures[index],
                                   BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            }
        }
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
        encoder.submit(view, program);
    };

    if (gpuDriven) {
        const std::vector<DrawBatch>& batches = m_gbufferDrawList.batches();
        for (uint32_t batchIndex = 0; batchIndex < batches.size(); ++batchIndex) {
            const DrawBatch& batch = batches[batchIndex];
            if (drawGpuDrivenGBufferBatch(encoder, view, m_gbufferDrawList, batch, batchIndex, scene)) {
                continue;
            }
            if (batch.firstItem + batch.itemCount > m_gbufferDrawList.items().size()) {
                continue;
            }
            for (uint32_t index = 0; index < batch.itemCount; ++index) {
                drawItem(m_gbufferDrawList.items()[batch.firstItem + index]);
            }
        }
        return;
    }

    for (const DrawItem& item : m_gbufferDrawList.items()) {
        drawItem(item);
    }
}

bool ForwardRenderer::drawGpuDrivenForwardBatch(gfx::Encoder& encoder, bgfx::ViewId view, const DrawList& list,
                                                const DrawBatch& batch, uint32_t batchIndex, const RenderScene& scene,
                                                gfx::TextureHandle contactShadow, bool clusterList) {
    if (!m_gpuDrivenForward.active || m_gpuDrivenForward.bindless || batchIndex >= m_gpuDrivenForward.batchCount ||
        m_advancedMaterialActive || m_pipelineSettings.supportLightLayers || batch.itemCount == 0 ||
        batch.firstItem + batch.itemCount > list.items().size()) {
        return false;
    }
    const DrawItem& first = list.items()[batch.firstItem];
    if (m_graphMaterialSystem.hasMaterial(first.materialIndex) || first.transparent ||
        first.meshIndex >= m_materialSystem.meshes().size() ||
        first.materialIndex >= m_materialSystem.materials().size() || first.materialIndex >= scene.materials.size() ||
        first.indexCount == 0 || batch.lightmapAtlas != first.lightmapAtlas) {
        return false;
    }
    const GpuMesh& mesh = m_materialSystem.meshes()[first.meshIndex];
    const GpuMaterial& material = m_materialSystem.materials()[first.materialIndex];
    const asset::Material& sourceMaterial = scene.materials[first.materialIndex];
    if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
        return false;
    }
    const gfx::ProgramHandle program = lightListProgram(shader::PassId::ForwardInstanced, material.variantKey);
    if (!program.valid()) {
        return false;
    }

    encoder.setState(forwardState(sourceMaterial, false, m_depthPrepassActive));
    m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(kRenderingLayersMask), 0.0f, 0.0f, 0.0f);
    const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, first.objectIndex);
    m_objectUniforms.lightmapST = lightmap.st;
    m_objectUniforms.lightmapParams = lightmap.params;
    ForwardLightingContext lighting =
        makeForwardLightingContext(m_objectUniforms, contactShadow, clusterList, contactShadowsActive());
    lighting.passUniforms.lightColor.w = contactShadowsActive() ? 1.0f : 0.0f;
    lighting.clusterUniforms.depthParams.w = clusterList ? 1.0f : 0.0f;
    bindForwardLighting(encoder, lighting);
    m_materialBinder.upload(material.uniforms);
    encoder.setTexture(0, m_materialSamplers.baseColorMap, material.baseColorTexture);
    encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, material.metallicRoughnessTexture);
    encoder.setTexture(2, m_materialSamplers.normalMap, material.normalTexture);
    encoder.setTexture(3, m_materialSamplers.occlusionMap, material.occlusionTexture);
    encoder.setTexture(4, m_materialSamplers.emissiveMap, material.emissiveTexture);
    if (m_shadowManager.activeDirectionalTexture().valid()) {
        bindShadowMomentSat(encoder, m_shadowManager.activeDirectionalTexture());
    }
    const gfx::TextureHandle areaDepth = m_shadowManager.areaRequestCount() > 0
                                             ? m_shadowManager.activeAreaSamplingTexture()
                                             : m_shadowManager.activePunctualTexture();
    if (areaDepth.valid()) {
        const uint32_t flags = m_shadowManager.areaEvsmBlurActive() ? BGFX_SAMPLER_UVW_CLAMP
                                                                    : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(13, m_shadowPointPunctualSampler, areaDepth, flags);
    }
    encoder.setVertexBuffer(0, mesh.vertexBuffer);
    encoder.setIndexBuffer(mesh.indexBuffer);
    encoder.setInstanceDataBuffer(m_gpuDrivenForward.visible, batch.firstItem, batch.itemCount);
    encoder.submitIndirect(view, program, m_gpuDrivenForward.indirect, batchIndex, 1);
    return true;
}

bool ForwardRenderer::drawGpuDrivenBindlessForward(gfx::Encoder& encoder, bgfx::ViewId view, const DrawList& list,
                                                   const RenderScene& scene, gfx::TextureHandle contactShadow,
                                                   bool clusterList) {
    if (!m_gpuDrivenForward.active || !m_gpuDrivenForward.bindless || list.empty() || m_advancedMaterialActive ||
        m_pipelineSettings.supportLightLayers) {
        return false;
    }
    const DrawItem& first = list.items().front();
    if (first.materialIndex >= m_materialSystem.materials().size() || first.materialIndex >= scene.materials.size()) {
        return false;
    }
    const asset::Material& sourceMaterial = scene.materials[first.materialIndex];
    const GpuMaterialTextureArrays& textures = m_materialSystem.bindlessTextures();
    if (!textures.valid() || !m_materialSystem.bindlessVertexBuffer().valid() ||
        !m_materialSystem.bindlessIndexBuffer().valid()) {
        return false;
    }
    const gfx::ProgramHandle program =
        lightListProgram(shader::PassId::BindlessForwardInstanced, m_gpuDrivenForward.materialVariant);
    if (!program.valid()) {
        return false;
    }

    encoder.setState(forwardState(sourceMaterial, false, m_depthPrepassActive));
    m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(kRenderingLayersMask), 0.0f, 0.0f, 0.0f);
    m_objectUniforms.lightmapST = Vec4(1.0f, 0.0f, 0.0f, 1.0f);
    m_objectUniforms.lightmapParams = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    ForwardLightingContext lighting =
        makeForwardLightingContext(m_objectUniforms, contactShadow, clusterList, contactShadowsActive());
    lighting.passUniforms.lightColor.w = contactShadowsActive() ? 1.0f : 0.0f;
    lighting.clusterUniforms.depthParams.w = clusterList ? 1.0f : 0.0f;
    bindForwardLighting(encoder, lighting);

    std::vector<Vec4> materialData(32u * 12u, Vec4(0.0f, 0.0f, 0.0f, 0.0f));
    const std::vector<GpuMaterial>& materials = m_materialSystem.materials();
    for (std::size_t index = 0; index < materials.size() && index < 32u; ++index) {
        const gfx::generated::MaterialUniforms& uniforms = materials[index].uniforms;
        const std::size_t base = index * 12u;
        materialData[base + 0u] = uniforms.baseColorFactor;
        materialData[base + 1u] = uniforms.metallicRoughness;
        materialData[base + 2u] = uniforms.emissiveFactor;
        materialData[base + 3u] = uniforms.advanced0;
        materialData[base + 4u] = uniforms.advanced1;
        materialData[base + 5u] = uniforms.advanced2;
        materialData[base + 6u] = Vec4(static_cast<float>(materials[index].variantKey & 3u),
                                       static_cast<float>(materials[index].bindlessWrapBits),
                                       materials[index].bindlessHeterogeneous ? 1.0f : 0.0f, 0.0f);
        const std::array<Vec2, 5>& scales = materials[index].bindlessUvScale;
        const std::array<Vec2, 5>& offsets = materials[index].bindlessUvOffset;
        materialData[base + 7u] = Vec4(scales[0].x, scales[0].y, offsets[0].x, offsets[0].y);
        materialData[base + 8u] = Vec4(scales[1].x, scales[1].y, offsets[1].x, offsets[1].y);
        materialData[base + 9u] = Vec4(scales[2].x, scales[2].y, offsets[2].x, offsets[2].y);
        materialData[base + 10u] = Vec4(scales[3].x, scales[3].y, offsets[3].x, offsets[3].y);
        materialData[base + 11u] = Vec4(scales[4].x, scales[4].y, offsets[4].x, offsets[4].y);
    }
    encoder.setUniform(m_bindlessMaterialUniform, materialData.data(), static_cast<uint16_t>(materialData.size()));
    encoder.setTexture(0, m_materialSamplers.baseColorMap, textures.baseColor);
    encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, textures.metallicRoughness);
    encoder.setTexture(2, m_materialSamplers.normalMap, textures.normal);
    encoder.setTexture(3, m_materialSamplers.occlusionMap, textures.occlusion);
    encoder.setTexture(4, m_materialSamplers.emissiveMap, textures.emissive);
    if (m_shadowManager.activeDirectionalTexture().valid()) {
        bindShadowMomentSat(encoder, m_shadowManager.activeDirectionalTexture());
    }
    const gfx::TextureHandle areaDepth = m_shadowManager.areaRequestCount() > 0
                                             ? m_shadowManager.activeAreaSamplingTexture()
                                             : m_shadowManager.activePunctualTexture();
    if (areaDepth.valid()) {
        const uint32_t flags = m_shadowManager.areaEvsmBlurActive() ? BGFX_SAMPLER_UVW_CLAMP
                                                                    : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(13, m_shadowPointPunctualSampler, areaDepth, flags);
    }

    encoder.setVertexBuffer(0, m_materialSystem.bindlessVertexBuffer());
    encoder.setIndexBuffer(m_materialSystem.bindlessIndexBuffer());
    encoder.setInstanceDataBuffer(m_gpuDrivenForward.visible, 0, m_gpuDrivenForward.itemCount);
    if (m_gpuDrivenIndirectCountSupported) {
        encoder.submitIndirectCount(view, program, m_gpuDrivenForward.indirect, 0, m_gpuDrivenForward.count, 0,
                                    m_gpuDrivenForward.itemCount, 0);
    } else {
        for (uint32_t record = 0; record < m_gpuDrivenForward.recordCount; ++record) {
            encoder.submitIndirect(view, program, m_gpuDrivenForward.indirect, record, 1, 0, BGFX_DISCARD_NONE);
        }
        encoder.discard(BGFX_DISCARD_ALL);
    }
    return true;
}

bool ForwardRenderer::drawGpuDrivenBindlessTransparent(gfx::Encoder& encoder, bgfx::ViewId view, const DrawList& list,
                                                       const RenderScene& scene, gfx::TextureHandle contactShadow,
                                                       bool clusterList) {
    if (!m_gpuDrivenTransparent.active || !m_gpuDrivenTransparent.bindless || !m_gpuDrivenTransparent.sorted ||
        list.empty() || m_advancedMaterialActive || m_pipelineSettings.supportLightLayers ||
        !m_gpuDrivenTransparent.sortedVisible.valid() || !m_gpuDrivenTransparent.sortedIndirect.valid() ||
        !m_gpuDrivenTransparent.count.valid()) {
        return false;
    }
    const DrawItem& first = list.items().front();
    if (first.materialIndex >= m_materialSystem.materials().size() || first.materialIndex >= scene.materials.size()) {
        return false;
    }
    const asset::Material& sourceMaterial = scene.materials[first.materialIndex];
    const GpuMaterialTextureArrays& textures = m_materialSystem.bindlessTextures();
    if (!textures.valid() || !m_materialSystem.bindlessVertexBuffer().valid() ||
        !m_materialSystem.bindlessIndexBuffer().valid()) {
        return false;
    }
    const gfx::ProgramHandle program =
        lightListProgram(shader::PassId::BindlessForwardInstanced, m_gpuDrivenTransparent.materialVariant);
    if (!program.valid()) {
        return false;
    }

    encoder.setState(forwardState(sourceMaterial, true, m_depthPrepassActive));
    m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(kRenderingLayersMask), 0.0f, 0.0f, 0.0f);
    m_objectUniforms.lightmapST = Vec4(1.0f, 0.0f, 0.0f, 1.0f);
    m_objectUniforms.lightmapParams = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    ForwardLightingContext lighting = makeForwardLightingContext(m_objectUniforms, contactShadow, clusterList, false);
    lighting.passUniforms.lightColor.w = 0.0f;
    lighting.clusterUniforms.depthParams.w = clusterList ? 1.0f : 0.0f;
    bindForwardLighting(encoder, lighting);

    std::vector<Vec4> materialData(32u * 12u, Vec4(0.0f, 0.0f, 0.0f, 0.0f));
    const std::vector<GpuMaterial>& materials = m_materialSystem.materials();
    for (std::size_t index = 0; index < materials.size() && index < 32u; ++index) {
        const gfx::generated::MaterialUniforms& uniforms = materials[index].uniforms;
        const std::size_t base = index * 12u;
        materialData[base + 0u] = uniforms.baseColorFactor;
        materialData[base + 1u] = uniforms.metallicRoughness;
        materialData[base + 2u] = uniforms.emissiveFactor;
        materialData[base + 3u] = uniforms.advanced0;
        materialData[base + 4u] = uniforms.advanced1;
        materialData[base + 5u] = uniforms.advanced2;
        materialData[base + 6u] = Vec4(static_cast<float>(materials[index].variantKey & 3u),
                                       static_cast<float>(materials[index].bindlessWrapBits),
                                       materials[index].bindlessHeterogeneous ? 1.0f : 0.0f, 0.0f);
        const std::array<Vec2, 5>& scales = materials[index].bindlessUvScale;
        const std::array<Vec2, 5>& offsets = materials[index].bindlessUvOffset;
        materialData[base + 7u] = Vec4(scales[0].x, scales[0].y, offsets[0].x, offsets[0].y);
        materialData[base + 8u] = Vec4(scales[1].x, scales[1].y, offsets[1].x, offsets[1].y);
        materialData[base + 9u] = Vec4(scales[2].x, scales[2].y, offsets[2].x, offsets[2].y);
        materialData[base + 10u] = Vec4(scales[3].x, scales[3].y, offsets[3].x, offsets[3].y);
        materialData[base + 11u] = Vec4(scales[4].x, scales[4].y, offsets[4].x, offsets[4].y);
    }
    encoder.setUniform(m_bindlessMaterialUniform, materialData.data(), static_cast<uint16_t>(materialData.size()));
    encoder.setTexture(0, m_materialSamplers.baseColorMap, textures.baseColor);
    encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, textures.metallicRoughness);
    encoder.setTexture(2, m_materialSamplers.normalMap, textures.normal);
    encoder.setTexture(3, m_materialSamplers.occlusionMap, textures.occlusion);
    encoder.setTexture(4, m_materialSamplers.emissiveMap, textures.emissive);
    if (m_shadowManager.activeDirectionalTexture().valid()) {
        bindShadowMomentSat(encoder, m_shadowManager.activeDirectionalTexture());
    }
    const gfx::TextureHandle areaDepth = m_shadowManager.areaRequestCount() > 0
                                             ? m_shadowManager.activeAreaSamplingTexture()
                                             : m_shadowManager.activePunctualTexture();
    if (areaDepth.valid()) {
        const uint32_t flags = m_shadowManager.areaEvsmBlurActive() ? BGFX_SAMPLER_UVW_CLAMP
                                                                    : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(13, m_shadowPointPunctualSampler, areaDepth, flags);
    }

    encoder.setVertexBuffer(0, m_materialSystem.bindlessVertexBuffer());
    encoder.setIndexBuffer(m_materialSystem.bindlessIndexBuffer());
    encoder.setInstanceDataBuffer(m_gpuDrivenTransparent.sortedVisible, 0, m_gpuDrivenTransparent.itemCount);
    if (m_gpuDrivenIndirectCountSupported) {
        encoder.submitIndirectCount(view, program, m_gpuDrivenTransparent.sortedIndirect, 0,
                                    m_gpuDrivenTransparent.count, 0, m_gpuDrivenTransparent.itemCount, 0);
    } else {
        for (uint32_t record = 0; record < m_gpuDrivenTransparent.recordCount; ++record) {
            encoder.submitIndirect(view, program, m_gpuDrivenTransparent.sortedIndirect, record, 1, record,
                                   BGFX_DISCARD_NONE);
        }
        encoder.discard(BGFX_DISCARD_ALL);
    }
    return true;
}

bool ForwardRenderer::drawGpuDrivenTransparentItem(gfx::Encoder& encoder, bgfx::ViewId view, const DrawItem& item,
                                                   uint32_t itemIndex, const RenderScene& scene,
                                                   gfx::TextureHandle contactShadow, bool clusterList) {
    if (!m_gpuDrivenTransparent.active || !item.transparent || itemIndex >= m_gpuDrivenTransparent.batchCount ||
        m_advancedMaterialActive || m_pipelineSettings.supportLightLayers ||
        m_graphMaterialSystem.hasMaterial(item.materialIndex) || item.meshIndex >= m_materialSystem.meshes().size() ||
        item.materialIndex >= m_materialSystem.materials().size() || item.materialIndex >= scene.materials.size() ||
        item.indexCount == 0) {
        return false;
    }
    const GpuMesh& mesh = m_materialSystem.meshes()[item.meshIndex];
    const GpuMaterial& gpuMaterial = m_materialSystem.materials()[item.materialIndex];
    const asset::Material& sourceMaterial = scene.materials[item.materialIndex];
    if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
        return false;
    }
    const gfx::ProgramHandle program = lightListProgram(shader::PassId::ForwardInstanced, gpuMaterial.variantKey);
    if (!program.valid()) {
        return false;
    }

    encoder.setState(forwardState(sourceMaterial, true, m_depthPrepassActive));
    m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(kRenderingLayersMask), 0.0f, 0.0f, 0.0f);
    const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
    m_objectUniforms.lightmapST = lightmap.st;
    m_objectUniforms.lightmapParams = lightmap.params;
    ForwardLightingContext lighting = makeForwardLightingContext(m_objectUniforms, contactShadow, clusterList, false);
    lighting.passUniforms.lightColor.w = 0.0f;
    lighting.clusterUniforms.depthParams.w = clusterList ? 1.0f : 0.0f;
    bindForwardLighting(encoder, lighting);
    m_materialBinder.upload(gpuMaterial.uniforms);
    encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
    encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, gpuMaterial.metallicRoughnessTexture);
    encoder.setTexture(2, m_materialSamplers.normalMap, gpuMaterial.normalTexture);
    encoder.setTexture(3, m_materialSamplers.occlusionMap, gpuMaterial.occlusionTexture);
    encoder.setTexture(4, m_materialSamplers.emissiveMap, gpuMaterial.emissiveTexture);
    if (m_shadowManager.activeDirectionalTexture().valid()) {
        bindShadowMomentSat(encoder, m_shadowManager.activeDirectionalTexture());
    }
    const gfx::TextureHandle areaDepth = m_shadowManager.areaRequestCount() > 0
                                             ? m_shadowManager.activeAreaSamplingTexture()
                                             : m_shadowManager.activePunctualTexture();
    if (areaDepth.valid()) {
        const uint32_t flags = m_shadowManager.areaEvsmBlurActive() ? BGFX_SAMPLER_UVW_CLAMP
                                                                    : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(13, m_shadowPointPunctualSampler, areaDepth, flags);
    }
    encoder.setVertexBuffer(0, mesh.vertexBuffer);
    encoder.setIndexBuffer(mesh.indexBuffer);
    encoder.setInstanceDataBuffer(m_gpuDrivenTransparent.visible, itemIndex, 1);
    const uint32_t depth = static_cast<uint32_t>(transparentDepth(item.distance) & 0xffffffffu);
    encoder.submitIndirect(view, program, m_gpuDrivenTransparent.indirect, itemIndex, 1, depth);
    return true;
}

void ForwardRenderer::bindStandardVirtualTexture(gfx::Encoder& encoder, int textureIndex) {
    const VirtualTextureCache::GpuTexture* texture = m_virtualTextureCache.get(textureIndex);
    if (texture == nullptr || !texture->valid()) {
        return;
    }
    gfx::generated::VirtualTextureUniforms uniforms;
    uniforms.params = Vec4(static_cast<float>(texture->width), static_cast<float>(texture->height),
                           static_cast<float>(texture->tableWidth), static_cast<float>(texture->tableHeight));
    uniforms.layer = Vec4(static_cast<float>(texture->tableMips),
                          static_cast<float>(texture->physical.size()), 0.0f,
                          static_cast<float>(texture->pageSize));
    uniforms.flags = Vec4(0.0f, texture->physical.size() > 1 ? 1.0f : 0.0f,
                          static_cast<float>(texture->apron),
                          static_cast<float>(textureIndex + 1));
    uniforms.cache = Vec4(static_cast<float>(texture->physicalWidth),
                          static_cast<float>(texture->physicalHeight),
                          static_cast<float>(texture->physicalSlots), 0.0f);
    m_virtualTextureBinder.upload(uniforms);
    encoder.setTexture(0, m_materialSamplers.baseColorMap, texture->physical[0],
                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(2, m_materialSamplers.normalMap,
                       texture->physical.size() > 1 ? texture->physical[1] : texture->physical[0],
                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setTexture(4, m_vtPageTableSampler, texture->pageTable,
                       BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
}

void ForwardRenderer::renderForwardPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                        const RenderScene& scene, bool transparent, bool forwardOnly,
                                        gfx::TextureHandle contactShadow, gfx::TextureHandle sceneDepth,
                                        gfx::TextureHandle refractionSource, bool gpuDriven,
                                        const DrawList* listOverride, TransparentPassRoute transparentRoute) {
    const FrameSettingsField visibility =
        transparent ? FrameSettingsField::TransparentObjects : FrameSettingsField::OpaqueObjects;
    if (!m_frameSettings.isEnabled(visibility)) {
        return;
    }
    const bool legacyPreRefraction = listOverride == &m_transparentPreRefractionDrawList;
    const bool preRefraction = legacyPreRefraction || transparentRoute != TransparentPassRoute::None;
    const bool refractionSampling = !preRefraction && refractionSource.valid();
    m_passUniforms.refractionParams =
        Vec4(refractionSampling && m_refractionColorPyramidMipCount > 1 ? 1.0f : 0.0f,
             refractionSampling && m_pipelineSettings.supportRefractionProxyRaycast ? 1.0f : 0.0f, 0.0f, 0.0f);
    m_passUniforms.distortionParams = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    if (transparentRoute == TransparentPassRoute::PreRefractionBehind ||
        (legacyPreRefraction && transparentRoute == TransparentPassRoute::None)) {
        encoder.setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    }
    encoder.setStencil(transparentRoute == TransparentPassRoute::PreRefractionBehind
                           ? kRefractiveStencilTest
                           : (transparentRoute == TransparentPassRoute::PreRefractionFront ? kNonRefractiveStencilTest
                                                                                           : BGFX_STENCIL_NONE));
    m_contactBinder.upload(m_contactUniforms);

    const bool clusterListAvailable =
        m_gpuLightListBufferActive ? m_lightClusterBuffer.valid() : m_clusterTexture.valid();
    const bool useCluster = m_lightClusterEnabled && (transparent || forwardOnly) && clusterListAvailable &&
                            m_clusterUniforms.depthParams.w > 0.5f;

    const auto drawItem = [&](const DrawItem& item, bool backface) {
        const GpuMesh& gpuMesh = m_materialSystem.meshes()[item.meshIndex];
        const GpuMaterial& gpuMaterial = m_materialSystem.materials()[item.materialIndex];
        const asset::Material& material = scene.materials[item.materialIndex];

        if (m_graphMaterialSystem.hasMaterial(item.materialIndex)) {
            const gfx::ProgramHandle graphProgram =
                m_graphMaterialSystem.program(item.materialIndex, graph::PassKind::Forward);
            if (!graphProgram.valid()) {
                return;
            }
            encoder.setState(
                backface ? transparentBackfaceState(material)
                         : (transparentRoute == TransparentPassRoute::PreRefractionBehind
                                ? preRefractionBehindState(material)
                                : (preRefraction ? preRefractionState(material)
                                                 : forwardState(material, item.transparent, m_depthPrepassActive))));
            encoder.setTransform(item.world.data());
            uint32_t objectLayerMask = kRenderingLayersMask;
            if (m_pipelineSettings.supportLightLayers && item.objectIndex < scene.objects.size()) {
                objectLayerMask = scene.objects[item.objectIndex].lightLayerMask;
            }
            m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(objectLayerMask), 0.0f, 0.0f,
                                                   m_pipelineSettings.supportLightLayers ? 1.0f : 0.0f);
            const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
            m_objectUniforms.lightmapST = lightmap.st;
            m_objectUniforms.lightmapParams = lightmap.params;
            ForwardLightingContext lighting = makeForwardLightingContext(
                m_objectUniforms, contactShadow, useCluster, contactShadowsActive() && !item.transparent, false);
            lighting.passUniforms.lightColor.w = contactShadowsActive() && !item.transparent ? 1.0f : 0.0f;
            lighting.clusterUniforms.depthParams.w = useCluster ? 1.0f : 0.0f;
            bindForwardLighting(encoder, lighting);
            if (m_shadowManager.activeDirectionalTexture().valid()) {
                bindShadowMomentSat(encoder, m_shadowManager.activeDirectionalTexture());
            }
            if (refractionSampling) {
                encoder.setTexture(11, m_contactShadowSampler, refractionSource, BGFX_SAMPLER_UVW_CLAMP);
            }
            m_fogBinder.upload(m_fogUniforms);
            m_graphMaterialSystem.bind(item.materialIndex, encoder, item.world, gfx::TextureHandle{}, sceneDepth);
            const gfx::TextureHandle graphAreaDepth = m_shadowManager.areaRequestCount() > 0
                                                          ? m_shadowManager.activeAreaSamplingTexture()
                                                          : m_shadowManager.activePunctualTexture();
            if (graphAreaDepth.valid()) {
                const uint32_t flags = m_shadowManager.areaEvsmBlurActive()
                                           ? BGFX_SAMPLER_UVW_CLAMP
                                           : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
                encoder.setTexture(13, m_shadowPointPunctualSampler, graphAreaDepth, flags);
            }
            encoder.setVertexBuffer(0, gpuMesh.vertexBuffer);
            encoder.setIndexBuffer(gpuMesh.indexBuffer, item.indexOffset, item.indexCount);
            const uint32_t depth =
                item.transparent ? static_cast<uint32_t>(transparentDepth(item.distance) & 0xffffffffu) : 0;
            encoder.submit(view, graphProgram, depth);
            return;
        }

        const bool virtualTexture = material.virtualTexture >= 0;
        const gfx::ProgramHandle program =
            virtualTexture ? lightListProgram(shader::PassId::ForwardVirtualTexture,
                                              gpuMaterial.variantKey)
                           : lightListProgram(m_advancedMaterialActive ? shader::PassId::ForwardAdvanced
                                                                       : shader::PassId::Forward,
                                             gpuMaterial.variantKey);
        if (!program.valid()) {
            return;
        }

        encoder.setState(
            backface ? transparentBackfaceState(material)
                     : (transparentRoute == TransparentPassRoute::PreRefractionBehind
                            ? preRefractionBehindState(material)
                            : (preRefraction ? preRefractionState(material)
                                             : forwardState(material, item.transparent, m_depthPrepassActive))));
        encoder.setTransform(item.world.data());
        uint32_t objectLayerMask = kRenderingLayersMask;
        if (m_pipelineSettings.supportLightLayers && item.objectIndex < scene.objects.size()) {
            objectLayerMask = scene.objects[item.objectIndex].lightLayerMask;
        }
        m_objectUniforms.lightLayerMask =
            Vec4(static_cast<float>(objectLayerMask), 0.0f, 0.0f, m_pipelineSettings.supportLightLayers ? 1.0f : 0.0f);
        const ObjectLightmapUniforms lightmap = objectLightmapUniforms(scene, item.objectIndex);
        m_objectUniforms.lightmapST = lightmap.st;
        m_objectUniforms.lightmapParams = lightmap.params;
        ForwardLightingContext lighting = makeForwardLightingContext(m_objectUniforms, contactShadow, useCluster,
                                                                     contactShadowsActive() && !transparent);
        lighting.passUniforms.lightColor.w = contactShadowsActive() && !transparent ? 1.0f : 0.0f;
        lighting.clusterUniforms.depthParams.w = useCluster ? 1.0f : 0.0f;
        bindForwardLighting(encoder, lighting);
        if (m_shadowManager.activeDirectionalTexture().valid()) {
            bindShadowMomentSat(encoder, m_shadowManager.activeDirectionalTexture());
        }
        if (refractionSampling) {
            encoder.setTexture(11, m_contactShadowSampler, refractionSource, BGFX_SAMPLER_UVW_CLAMP);
        }
        m_materialBinder.upload(gpuMaterial.uniforms);
        if (virtualTexture) {
            bindStandardVirtualTexture(encoder, material.virtualTexture);
            encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, gpuMaterial.metallicRoughnessTexture);
            encoder.setTexture(3, m_materialSamplers.occlusionMap, gpuMaterial.occlusionTexture);
        } else {
            encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
            encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, gpuMaterial.metallicRoughnessTexture);
            encoder.setTexture(2, m_materialSamplers.normalMap, gpuMaterial.normalTexture);
            encoder.setTexture(3, m_materialSamplers.occlusionMap, gpuMaterial.occlusionTexture);
            encoder.setTexture(4, m_materialSamplers.emissiveMap, gpuMaterial.emissiveTexture);
        }
        const gfx::TextureHandle areaDepth = m_shadowManager.areaRequestCount() > 0
                                                 ? m_shadowManager.activeAreaSamplingTexture()
                                                 : m_shadowManager.activePunctualTexture();
        if (areaDepth.valid()) {
            const uint32_t flags = m_shadowManager.areaEvsmBlurActive() ? BGFX_SAMPLER_UVW_CLAMP
                                                                        : (BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setTexture(13, m_shadowPointPunctualSampler, areaDepth, flags);
        }

        encoder.setVertexBuffer(0, gpuMesh.vertexBuffer);
        encoder.setIndexBuffer(gpuMesh.indexBuffer, item.indexOffset, item.indexCount);
        const uint32_t depth =
            item.transparent ? static_cast<uint32_t>(transparentDepth(item.distance) & 0xffffffffu) : 0;
        encoder.submit(view, program, depth);
    };

    const DrawList& list = listOverride != nullptr
                               ? *listOverride
                               : (forwardOnly ? m_forwardOpaqueDrawList : forwardDrawList(transparent));
    if (transparent) {
        if (transparentBackfaceActive()) {
            for (const DrawItem& item : m_transparentBackfaceDrawList.items()) {
                drawItem(item, true);
            }
        }
        if (gpuDriven && m_gpuDrivenTransparent.bindless && m_gpuDrivenTransparent.sorted &&
            m_gpuDrivenTransparentSortActive &&
            drawGpuDrivenBindlessTransparent(encoder, view, list, scene, contactShadow, useCluster)) {
            return;
        }
        for (uint32_t itemIndex = 0; itemIndex < list.size(); ++itemIndex) {
            const DrawItem& item = list.items()[itemIndex];
            if (gpuDriven &&
                drawGpuDrivenTransparentItem(encoder, view, item, itemIndex, scene, contactShadow, useCluster)) {
                continue;
            }
            drawItem(item, false);
        }
        return;
    }

    if (gpuDriven && m_gpuDrivenForward.bindless &&
        drawGpuDrivenBindlessForward(encoder, view, list, scene, contactShadow, useCluster)) {
        return;
    }

    const std::vector<DrawBatch>& batches = list.batches();
    for (uint32_t batchIndex = 0; batchIndex < batches.size(); ++batchIndex) {
        const DrawBatch& batch = batches[batchIndex];
        if (gpuDriven &&
            drawGpuDrivenForwardBatch(encoder, view, list, batch, batchIndex, scene, contactShadow, useCluster)) {
            continue;
        }
        if (drawForwardBatch(encoder, view, list, batch, scene, contactShadow, useCluster)) {
            continue;
        }
        if (batch.firstItem + batch.itemCount > list.items().size()) {
            continue;
        }
        for (uint32_t index = 0; index < batch.itemCount; ++index) {
            drawItem(list.items()[batch.firstItem + index], false);
        }
    }
}

void ForwardRenderer::renderWireframePass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                                          const RenderScene& scene) {
    if (!m_wireframe) {
        return;
    }
    if (m_resources == nullptr || !m_materialSystem.ensureWireframeBuffers(*m_resources, scene)) {
        return;
    }
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Wireframe, 0, 0});
    if (!program.valid()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());

    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    for (const DrawItem& item : m_wireframeDrawList.items()) {
        if (item.meshIndex >= meshes.size() || item.materialIndex >= scene.materials.size()) {
            continue;
        }
        const FrameSettingsField visibility =
            item.transparent ? FrameSettingsField::TransparentObjects : FrameSettingsField::OpaqueObjects;
        if (!m_frameSettings.isEnabled(visibility)) {
            continue;
        }
        const GpuMesh& mesh = meshes[item.meshIndex];
        if (!mesh.wireframeIndexBuffer.valid() || mesh.wireframeIndexCount == 0) {
            continue;
        }

        encoder.setState(gfx::state::kWireframe);
        encoder.setTransform(item.world.data());
        m_globalBinder.upload(m_globalUniforms);
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.wireframeIndexBuffer, 0, mesh.wireframeIndexCount);
        encoder.submit(view, program);
    }
}

void ForwardRenderer::renderSpritePass(
    gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer, const RenderScene& scene,
    gfx::TextureHandle sceneDepth, const PlanarLightFrame* planarFrame,
    const std::vector<std::array<gfx::TextureHandle, kMaxPlanarLightStyles>>* styleTextures) {
    if (m_resources == nullptr || scene.sprites.empty()) {
        return;
    }
    const gfx::ProgramHandle unlitProgram =
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Sprite, 0, 0});
    if (!unlitProgram.valid()) {
        return;
    }
    const gfx::ProgramHandle litProgram =
        planarFrame != nullptr
            ? m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SpritePlanarLit, 0, 0})
            : gfx::ProgramHandle{};
    const bool planarActive = planarFrame != nullptr && planarFrame->active && styleTextures != nullptr &&
                              litProgram.valid();

    const SortedSprites sortedSprites =
        planarActive ? planarFrame->sortedSprites
                     : sortSpritesForRender(scene.sprites, m_viewState.cameraPosition());
    if (sortedSprites.drawable.empty() && sortedSprites.maskSources.empty()) {
        return;
    }
    const std::vector<const Sprite*>& sorted = sortedSprites.drawable;
    const std::vector<const Sprite*>& maskSources = sortedSprites.maskSources;
    const auto sameSpriteBindings = [](const Sprite& lhs, const Sprite& rhs) {
        return lhs.secondaryMask == rhs.secondaryMask &&
               lhs.secondaryImageIndices == rhs.secondaryImageIndices &&
               lhs.maskMode == rhs.maskMode && lhs.maskDepth == rhs.maskDepth;
    };

    std::vector<int> runForSprite;
    std::vector<std::uint8_t> runHasStyle;
    if (planarActive) {
        runForSprite.assign(sorted.size(), -1);
        runHasStyle.assign(planarFrame->runs.runs.size(), 0);
        for (std::size_t runIndex = 0; runIndex < planarFrame->runs.runs.size(); ++runIndex) {
            if (runIndex >= styleTextures->size()) {
                continue;
            }
            bool hasStyle = false;
            for (const gfx::TextureHandle styleTexture : (*styleTextures)[runIndex]) {
                hasStyle = hasStyle || styleTexture.valid();
            }
            if (!hasStyle) {
                continue;
            }
            runHasStyle[runIndex] = 1;
            const PlanarLightRun& run = planarFrame->runs.runs[runIndex];
            const std::size_t begin = std::min<std::size_t>(run.spriteBegin, sorted.size());
            const std::size_t end = std::min<std::size_t>(run.spriteEnd, sorted.size());
            for (std::size_t index = begin; index < end; ++index) {
                runForSprite[index] = static_cast<int>(runIndex);
            }
        }
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());
    m_globalBinder.upload(m_globalUniforms);
    encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_MSAA | BGFX_STATE_DEPTH_TEST_LEQUAL |
                     BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA,
                                                    BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA));
    encoder.setStencil(BGFX_STENCIL_NONE);

    const gfx::UniformHandle sampler = m_materialSystem.samplers().baseColorMap;
    if (!sampler.valid()) {
        return;
    }
    if (maskSources.empty() && sceneDepth.valid() && m_depthSourceSampler.valid()) {
        encoder.setTexture(1, m_depthSourceSampler, sceneDepth, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    }

    if (!maskSources.empty()) {
        encoder.setViewClear(view, BGFX_CLEAR_STENCIL, 0, 1.0f, 0);
        encoder.setState(BGFX_STATE_DEPTH_TEST_ALWAYS | BGFX_STATE_MSAA);
        encoder.setStencil(gfx::state::kSpriteMaskWrite, gfx::state::kSpriteMaskWrite);
        for (const Sprite* sprite : maskSources) {
            const gfx::TextureHandle texture =
                m_materialSystem.imageTexture(scene, sprite->imageIndex, true, false);
            if (!texture.valid()) {
                continue;
            }
            bgfx::TransientVertexBuffer vertexBuffer{};
            bgfx::TransientIndexBuffer indexBuffer{};
            if (bgfx::getAvailTransientVertexBuffer(4, kSpritePassLayout) < 4 ||
                bgfx::getAvailTransientIndexBuffer(6, true) < 6) {
                continue;
            }
            bgfx::allocTransientVertexBuffer(&vertexBuffer, 4, kSpritePassLayout);
            bgfx::allocTransientIndexBuffer(&indexBuffer, 6, true);
            if (vertexBuffer.data == nullptr || indexBuffer.data == nullptr) {
                continue;
            }
            auto* vertices = reinterpret_cast<SpritePassVertex*>(vertexBuffer.data);
            auto* indices = reinterpret_cast<std::uint32_t*>(indexBuffer.data);
            writeSpriteQuad(vertices, indices, *sprite, 0, true, 0);
            encoder.setTexture(0, sampler, texture, BGFX_SAMPLER_UVW_CLAMP);
            bgfx::setVertexBuffer(0, &vertexBuffer);
            bgfx::setIndexBuffer(&indexBuffer);
            encoder.submit(view, unlitProgram);
        }
        encoder.setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_MSAA |
                         BGFX_STATE_DEPTH_TEST_LEQUAL |
                         BGFX_STATE_BLEND_FUNC_SEPARATE(
                             BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA,
                             BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA));
        encoder.setStencil(BGFX_STENCIL_NONE);
    }

    for (std::size_t begin = 0; begin < sorted.size();) {
        const int runIndex = planarActive ? runForSprite[begin] : -1;
        const bool usePlanar = planarActive && runIndex >= 0 &&
                               static_cast<std::size_t>(runIndex) < runHasStyle.size() &&
                               runHasStyle[static_cast<std::size_t>(runIndex)] != 0;
        const int imageIndex = sorted[begin]->imageIndex;
        std::size_t end = begin;
        while (end < sorted.size() && sorted[end]->imageIndex == imageIndex &&
               sameSpriteBindings(*sorted[begin], *sorted[end]) &&
               (!planarActive || runForSprite[end] == runIndex)) {
            ++end;
        }
        const std::uint32_t count = static_cast<std::uint32_t>(end - begin);
        const gfx::TextureHandle texture = m_materialSystem.imageTexture(scene, imageIndex, true, false);
        if (!texture.valid()) {
            begin = end;
            continue;
        }
        std::uint32_t boundSecondaryMask = 0;
        for (std::size_t slot = 0; slot < kMaxSpriteSecondaryTextures; ++slot) {
            if ((sorted[begin]->secondaryMask & (std::uint32_t{1} << slot)) == 0U) {
                continue;
            }
            const std::int32_t secondaryIndex = sorted[begin]->secondaryImageIndices[slot];
            if (secondaryIndex < 0) {
                continue;
            }
            const gfx::TextureHandle secondaryTexture =
                m_materialSystem.imageTexture(scene, secondaryIndex, false, false);
            if (!secondaryTexture.valid() || !m_spriteSecondarySamplers[slot].valid()) {
                continue;
            }
            encoder.setTexture(static_cast<std::uint8_t>(2U + slot), m_spriteSecondarySamplers[slot], secondaryTexture,
                               BGFX_SAMPLER_UVW_CLAMP);
            boundSecondaryMask |= std::uint32_t{1} << slot;
        }
        const std::uint32_t vertexCount = count * 4u;
        const std::uint32_t indexCount = count * 6u;
        if (bgfx::getAvailTransientVertexBuffer(vertexCount, kSpritePassLayout) < vertexCount ||
            bgfx::getAvailTransientIndexBuffer(indexCount, true) < indexCount) {
            begin = end;
            continue;
        }
        bgfx::TransientVertexBuffer vertexBuffer{};
        bgfx::TransientIndexBuffer indexBuffer{};
        bgfx::allocTransientVertexBuffer(&vertexBuffer, vertexCount, kSpritePassLayout);
        bgfx::allocTransientIndexBuffer(&indexBuffer, indexCount, true);
        if (vertexBuffer.data == nullptr || indexBuffer.data == nullptr) {
            begin = end;
            continue;
        }
        auto* vertices = reinterpret_cast<SpritePassVertex*>(vertexBuffer.data);
        auto* indices = reinterpret_cast<std::uint32_t*>(indexBuffer.data);
        for (std::uint32_t index = 0; index < count; ++index) {
            const Sprite& sprite = *sorted[begin + index];
            writeSpriteQuad(vertices + index * 4u, indices + index * 6u, sprite,
                            boundSecondaryMask, false, index * 4u);
        }
        if (sorted[begin]->maskMode != SpriteMaskMode::None && sorted[begin]->maskDepth > 0) {
            const std::uint32_t stencil = gfx::state::spriteMaskTestState(
                sorted[begin]->maskDepth, sorted[begin]->maskMode == SpriteMaskMode::VisibleInside);
            encoder.setStencil(stencil, stencil);
        } else {
            encoder.setStencil(BGFX_STENCIL_NONE);
        }

        if (usePlanar) {
            const auto& runStyleTextures = (*styleTextures)[static_cast<std::size_t>(runIndex)];
            gfx::TextureHandle fallback;
            for (const gfx::TextureHandle styleTexture : runStyleTextures) {
                if (styleTexture.valid()) {
                    fallback = styleTexture;
                    break;
                }
            }
            for (std::size_t styleIndex = 0; styleIndex < kMaxPlanarLightStyles; ++styleIndex) {
                const bool styleActive = runStyleTextures[styleIndex].valid();
                const gfx::TextureHandle styleTexture =
                    styleActive ? runStyleTextures[styleIndex] : fallback;
                if (styleTexture.valid() && m_planarStyleSamplers[styleIndex].valid()) {
                    encoder.setTexture(static_cast<std::uint8_t>(10U + styleIndex),
                                       m_planarStyleSamplers[styleIndex], styleTexture, BGFX_SAMPLER_UVW_CLAMP);
                }
                Vec4 styleParams(0.0f, 0.0f, 0.0f, 0.0f);
                if (styleActive) {
                    const PlanarLightStyle& style = scene.planarLightStyles[styleIndex];
                    const Vec2 factors = planarBlendFactors(style.blendMode);
                    styleParams = Vec4(factors.x, factors.y, static_cast<float>(style.maskChannel), 0.0f);
                }
                if (m_planarStyleUniforms[styleIndex].valid()) {
                    encoder.setUniform(m_planarStyleUniforms[styleIndex], &styleParams);
                }
            }
        }

        encoder.setTexture(0, sampler, texture, BGFX_SAMPLER_UVW_CLAMP);
        bgfx::setVertexBuffer(0, &vertexBuffer);
        bgfx::setIndexBuffer(&indexBuffer);
        encoder.submit(view, usePlanar ? litProgram : unlitProgram);
        begin = end;
    }
}

void ForwardRenderer::renderDebugMaterialPass(gfx::Encoder& encoder, bgfx::ViewId view,
                                              gfx::FrameBufferHandle frameBuffer, const RenderScene& scene,
                                              DebugDisplayMode debugMode) {
    if (!isMaterialDebug(debugMode) || !m_depthPrepassActive) {
        return;
    }
    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewTransform(view, m_viewState.constants().view.data(), m_viewState.constants().proj.data());

    const shader::PassId debugPass =
        debugMode == DebugDisplayMode::Albedo ? shader::PassId::DebugAlbedo : shader::PassId::DebugRoughness;
    const std::vector<GpuMesh>& meshes = m_materialSystem.meshes();
    const std::vector<GpuMaterial>& gpuMaterials = m_materialSystem.materials();
    for (const DrawItem& item : m_opaqueDrawList.items()) {
        if (item.meshIndex >= meshes.size() || item.materialIndex >= gpuMaterials.size() ||
            item.materialIndex >= scene.materials.size()) {
            continue;
        }
        const GpuMesh& mesh = meshes[item.meshIndex];
        const GpuMaterial& gpuMaterial = gpuMaterials[item.materialIndex];
        const asset::Material& material = scene.materials[item.materialIndex];
        if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid() || item.indexCount == 0) {
            continue;
        }

        const gfx::ProgramHandle program =
            m_shaderLibrary.program(shader::ProgramKey{debugPass, gpuMaterial.variantKey, 0});
        if (!program.valid()) {
            continue;
        }

        encoder.setState(debugMaterialState(material));
        encoder.setTransform(item.world.data());
        m_globalBinder.upload(m_globalUniforms);
        m_materialBinder.upload(gpuMaterial.uniforms);
        encoder.setTexture(0, m_materialSamplers.baseColorMap, gpuMaterial.baseColorTexture);
        encoder.setTexture(1, m_materialSamplers.metallicRoughnessMap, gpuMaterial.metallicRoughnessTexture);
        encoder.setTexture(2, m_materialSamplers.normalMap, gpuMaterial.normalTexture);
        encoder.setTexture(3, m_materialSamplers.occlusionMap, gpuMaterial.occlusionTexture);
        encoder.setTexture(4, m_materialSamplers.emissiveMap, gpuMaterial.emissiveTexture);
        encoder.setVertexBuffer(0, mesh.vertexBuffer);
        encoder.setIndexBuffer(mesh.indexBuffer, item.indexOffset, item.indexCount);
        encoder.submit(view, program);
    }
}

void ForwardRenderer::renderDebugGBufferPass(gfx::Encoder& encoder, bgfx::ViewId view,
                                             gfx::FrameBufferHandle frameBuffer,
                                             const std::array<gfx::TextureHandle, 5>& gbuffer, gfx::TextureHandle depth,
                                             DebugDisplayMode debugMode) {
    if (!isGbufferDebug(debugMode) || !depth.valid() || !m_fullscreenVertexBuffer.valid() ||
        !std::all_of(gbuffer.begin(), gbuffer.end(), [](gfx::TextureHandle texture) { return texture.valid(); })) {
        return;
    }
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugGBuffer, 0, 0});
    if (!program.valid()) {
        return;
    }

    encoder.setViewRect(view, 0, 0, m_viewState.renderWidth(), m_viewState.renderHeight());
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view, BGFX_CLEAR_NONE, 0x000000ff, 1.0f, 0);
    encoder.setState(gfx::state::kNoDepth);

    m_debugUniforms.clusterParams.y = gbufferDebugMode(debugMode);
    m_debugBinder.upload(m_debugUniforms);
    m_objectUniforms.lightLayerMask = Vec4(static_cast<float>(kRenderingLayersMask), 0.0f, 0.0f, 0.0f);
    m_objectBinder.upload(m_objectUniforms);
    for (std::size_t index = 0; index < 4; ++index) {
        encoder.setTexture(static_cast<uint8_t>(index), m_gbufferSamplers[index], gbuffer[index],
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    }
    encoder.setTexture(4, m_depthDebugSampler, depth, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
    encoder.setVertexBuffer(0, m_fullscreenVertexBuffer);
    encoder.submit(view, program);
}

void ForwardRenderer::renderPresentation(
    gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
    gfx::TextureHandle color, gfx::TextureHandle depth,
    gfx::TextureHandle lightData, gfx::TextureHandle lightList, gfx::TextureHandle normal,
    gfx::TextureHandle motionVector, gfx::TextureHandle depthPyramid, gfx::TextureHandle directionalShadow,
    gfx::TextureHandle punctualShadow, gfx::BufferHandle shadowContext, gfx::TextureHandle contactShadow,
    gfx::TextureHandle ssao, gfx::TextureHandle ssr, gfx::TextureHandle ssgi, gfx::TextureHandle decal0,
    gfx::BufferHandle fullscreen, DebugDisplayMode debugMode, gfx::TextureHandle exposureValue,
    gfx::TextureHandle exposureHistogram, gfx::TextureHandle colorGradingLut, gfx::TextureHandle bloom,
    gfx::TextureHandle taaHistory, gfx::TextureHandle dofCoc) {
    (void)lightList;
    gfx::ProgramHandle presentation = m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Tonemap, 0, 0});
    switch (debugMode) {
    case DebugDisplayMode::LightData: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugLightData, 0, 0});
        if (debugProgram.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::Normal: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugNormal, 0, 0});
        if (debugProgram.valid() && normal.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::MotionVectors: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugMotionVectors, 0, 0});
        if (debugProgram.valid() && motionVector.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::Depth: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugDepth, 0, 0});
        if (debugProgram.valid() && depth.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::DepthPyramid: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugDepthPyramid, 0, 0});
        if (debugProgram.valid() && depthPyramid.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::LightCluster: {
        const gfx::ProgramHandle debugProgram = lightListProgram(shader::PassId::DebugLightCluster, 0);
        if (debugProgram.valid() && lightData.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::ShadowAtlasDirectional: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugShadowAtlas, 0, 0});
        if (debugProgram.valid() && directionalShadow.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::ShadowAtlasPunctual: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugShadowAtlas, 0, 0});
        if (debugProgram.valid() && punctualShadow.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::ShadowCascade: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugShadowCascade, 0, 0});
        if (debugProgram.valid() && directionalShadow.valid() && shadowContext.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::ShadowFilter: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugShadowFilter, 0, 0});
        if (debugProgram.valid() && directionalShadow.valid() && shadowContext.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::Lightmap: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugLightmap, 0, 0});
        if (debugProgram.valid() && color.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::ReflectionProbe: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugReflectionProbe, 0, 0});
        if (debugProgram.valid() && depth.valid() && normal.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::VolumetricFog:
    case DebugDisplayMode::VolumetricFogDensity:
    case DebugDisplayMode::VolumetricFogExtinction:
    case DebugDisplayMode::VolumetricFogLightCount: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugColor, 0, 0});
        if (debugProgram.valid() && m_fogVBufferActive) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::Albedo:
    case DebugDisplayMode::Roughness:
    case DebugDisplayMode::Metallic:
    case DebugDisplayMode::AmbientOcclusion:
    case DebugDisplayMode::Emissive: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugColor, 0, 0});
        if (debugProgram.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::SSAO:
    case DebugDisplayMode::SSAORaw:
    case DebugDisplayMode::SSAOHistory: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugSSAO, 0, 0});
        if (debugProgram.valid() && ssao.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::SSR:
    case DebugDisplayMode::SSRRaw:
    case DebugDisplayMode::SSRHistory: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugSSR, 0, 0});
        if (debugProgram.valid() && ssr.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::SSGI: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugSSGI, 0, 0});
        if (debugProgram.valid() && ssgi.valid() && depthPyramid.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::SSGIRaw:
    case DebugDisplayMode::SSGIHistory: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugSSGIRaw, 0, 0});
        if (debugProgram.valid() && ssgi.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::ContactShadows: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugContactShadows, 0, 0});
        if (debugProgram.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::Decals: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugDecals, 0, 0});
        if (debugProgram.valid() && decal0.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::Exposure: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugExposure, 0, 0});
        if (debugProgram.valid() && exposureValue.valid() && exposureHistogram.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::ColorGrading: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugColorGrading, 0, 0});
        if (debugProgram.valid() && colorGradingLut.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::Bloom: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugBloom, 0, 0});
        if (debugProgram.valid() && bloom.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::TaaHistory: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugTaaHistory, 0, 0});
        if (debugProgram.valid() && taaHistory.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::Dof: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugDofCoc, 0, 0});
        if (debugProgram.valid() && dofCoc.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::Fxaa: {
        const gfx::ProgramHandle debugProgram =
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DebugFxaa, 0, 0});
        if (debugProgram.valid() && color.valid()) {
            presentation = debugProgram;
        }
        break;
    }
    case DebugDisplayMode::None:
        break;
    }
    if (!presentation.valid()) {
        return;
    }

    const bool viewportConfigured = m_backbufferViewportWidth != 0;
    const uint16_t presentationX = viewportConfigured ? m_backbufferViewportX : 0;
    const uint16_t presentationY = viewportConfigured ? m_backbufferViewportY : 0;
    const uint16_t presentationWidth = viewportConfigured ? m_backbufferViewportWidth : m_width;
    const uint16_t presentationHeight = viewportConfigured ? m_backbufferViewportHeight : m_height;
    encoder.setViewRect(view, presentationX, presentationY, presentationWidth, presentationHeight);
    encoder.setViewFrameBuffer(view, frameBuffer);
    encoder.setViewClear(view,
                         viewportConfigured && !m_backbufferViewportClear ? BGFX_CLEAR_NONE
                                                                         : BGFX_CLEAR_COLOR,
                         0x000000ff, 1.0f, 0);
    encoder.touch(view);
    encoder.setState(gfx::state::kFullscreen);
    m_globalBinder.upload(m_globalUniforms);
    m_passBinder.upload(m_passUniforms);
    if (debugMode == DebugDisplayMode::None || debugMode == DebugDisplayMode::Fxaa) {
        updatePostProcessUniforms();
        m_postProcessChain.uploadUniforms(m_postProcessUniforms);
    } else if (debugMode == DebugDisplayMode::Depth || debugMode == DebugDisplayMode::DepthPyramid ||
               debugMode == DebugDisplayMode::LightCluster) {
        m_debugBinder.upload(m_debugUniforms);
    } else if (debugMode == DebugDisplayMode::SSGI) {
        m_ssgiBinder.upload(m_ssgiUniforms);
    } else if (debugMode == DebugDisplayMode::ContactShadows) {
        gfx::generated::ContactUniforms contactUniforms = m_contactUniforms;
        contactUniforms.params4.y = m_deferredActive ? 1.0f : 0.0f;
        m_contactBinder.upload(contactUniforms);
    } else if (debugMode == DebugDisplayMode::ShadowCascade || debugMode == DebugDisplayMode::ShadowFilter) {
        gfx::generated::DebugUniforms debugUniforms = m_debugUniforms;
        debugUniforms.depthParams.z = m_deferredActive ? 1.0f : 0.0f;
        m_debugBinder.upload(debugUniforms);
    } else if (isVolumetricFogDebug(debugMode)) {
        gfx::generated::DebugUniforms debugUniforms = m_debugUniforms;
        const uint32_t sliceCount = std::max(m_fogVBufferDepth, 1u);
        const uint32_t slice = m_fogVBufferDebugSlice >= 0
                                   ? std::min(static_cast<uint32_t>(m_fogVBufferDebugSlice), sliceCount - 1u)
                                   : sliceCount / 2u;
        const gfx::TextureHandle vbuffer = m_fogVBufferLightingFilteringActive
                                                ? m_fogVBufferLightingFilteredHistory
                                                : m_fogVBufferLighting;
        bool channelReady = false;
        if (debugMode == DebugDisplayMode::VolumetricFogDensity ||
            debugMode == DebugDisplayMode::VolumetricFogExtinction) {
            channelReady = m_fogVBuffer.valid() && m_fogVBufferDensitySampler.valid();
        } else if (debugMode == DebugDisplayMode::VolumetricFogLightCount) {
            channelReady = m_fogVBufferLightCount.valid() && m_fogVBufferLightCountSampler.valid();
        } else {
            channelReady = vbuffer.valid() && m_fogVBufferSampler.valid();
        }
        debugUniforms.depthParams =
            Vec4((static_cast<float>(slice) + 0.5f) / static_cast<float>(sliceCount),
                 volumetricFogDebugChannel(debugMode), 1000.0f, channelReady ? 1.0f : 0.0f);
        debugUniforms.clusterParams.z =
            static_cast<float>(std::clamp(m_volumetricFogSettings.vBufferMaxLights, 1u, 24u));
        m_debugBinder.upload(debugUniforms);
    } else if (debugMode == DebugDisplayMode::Albedo || debugMode == DebugDisplayMode::Roughness ||
               debugMode == DebugDisplayMode::Metallic || debugMode == DebugDisplayMode::AmbientOcclusion ||
               debugMode == DebugDisplayMode::Emissive) {
        m_debugBinder.upload(m_debugUniforms);
    } else if (debugMode == DebugDisplayMode::Lightmap) {
        gfx::generated::DebugUniforms debugUniforms = m_debugUniforms;
        debugUniforms.lightmapParams = Vec4(1.0f, m_debugLightmapMask ? 1.0f : 0.0f, 0.0f, 0.0f);
        m_debugBinder.upload(debugUniforms);
    }
    switch (debugMode) {
    case DebugDisplayMode::LightData:
        encoder.setTexture(5, m_lightDataSampler, lightData, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::Normal:
        encoder.setTexture(0, m_normalSampler, normal, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::MotionVectors:
        encoder.setTexture(0, m_motionVectorSampler, motionVector, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::Depth:
        encoder.setTexture(0, m_depthDebugSampler, depth, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::DepthPyramid:
        encoder.setTexture(0, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::LightCluster: {
        const bool legacyFptl = m_debugLightClusterSlice == -2;
        gfx::generated::ClusterUniforms clusterUniforms = m_clusterUniforms;
        if (legacyFptl) {
            clusterUniforms.depthParams.w = 0.0f;
        }
        m_clusterBinder.upload(clusterUniforms);
        encoder.setTexture(1, m_depthSourceSampler, depth, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);

        encoder.setTexture(5, m_lightDataSampler, lightData, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        bindLightList(encoder, !legacyFptl);
        break;
    }
    case DebugDisplayMode::ShadowAtlasDirectional:
        encoder.setTexture(1, m_shadowAtlasSampler, directionalShadow, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::ShadowAtlasPunctual:
        encoder.setTexture(1, m_shadowAtlasSampler, punctualShadow, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::ShadowCascade:
    case DebugDisplayMode::ShadowFilter:
        encoder.setTexture(0, m_normalSampler, normal, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(1, m_depthSourceSampler, depth, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(6, m_shadowSampler, directionalShadowSamplingTexture(directionalShadow),
                           directionalShadowSamplingFlags());
        encoder.setStorageBuffer(8, shadowContext, bgfx::Access::Read);
        break;
    case DebugDisplayMode::Lightmap:
        encoder.setTexture(0, m_hdrSampler, color, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::ReflectionProbe:
        encoder.setTexture(0, m_depthDebugSampler, depth, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(1, m_normalSampler, normal, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::VolumetricFog:
    case DebugDisplayMode::VolumetricFogDensity:
    case DebugDisplayMode::VolumetricFogExtinction:
    case DebugDisplayMode::VolumetricFogLightCount: {
        encoder.setTexture(0, m_hdrSampler, color, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        if (m_fogVBuffer.valid() && m_fogVBufferDensitySampler.valid()) {
            encoder.setTexture(13, m_fogVBufferDensitySampler, m_fogVBuffer,
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        }
        if (m_fogVBufferLightCount.valid() && m_fogVBufferLightCountSampler.valid()) {
            encoder.setTexture(12, m_fogVBufferLightCountSampler, m_fogVBufferLightCount,
                               BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        }
        const gfx::TextureHandle vbuffer = m_fogVBufferLightingFilteringActive
                                                ? m_fogVBufferLightingFilteredHistory
                                                : m_fogVBufferLighting;
        if (vbuffer.valid() && m_fogVBufferSampler.valid()) {
            encoder.setTexture(14, m_fogVBufferSampler, vbuffer, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        }
        break;
    }
    case DebugDisplayMode::Albedo:
    case DebugDisplayMode::Roughness:
    case DebugDisplayMode::Metallic:
    case DebugDisplayMode::AmbientOcclusion:
    case DebugDisplayMode::Emissive:
        encoder.setTexture(0, m_hdrSampler, color, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::SSAO:
    case DebugDisplayMode::SSAORaw:
    case DebugDisplayMode::SSAOHistory:
        encoder.setTexture(0, m_ssaoInputSampler, ssao, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::SSR:
    case DebugDisplayMode::SSRRaw:
    case DebugDisplayMode::SSRHistory:
        encoder.setTexture(0, m_ssrSampler, ssr, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::SSGI:
        encoder.setTexture(0, m_ssgiSampler, ssgi, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(4, m_depthPyramidSampler, depthPyramid, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::SSGIRaw:
    case DebugDisplayMode::SSGIHistory:
        encoder.setTexture(0, m_ssgiSampler, ssgi, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::ContactShadows:
        encoder.setTexture(0, m_contactShadowSampler, contactShadow.valid() ? contactShadow : m_contactShadowFallback,
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::Decals:
        encoder.setTexture(0, m_decalSamplers[0], decal0, BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::Exposure:
        encoder.setTexture(0, m_postProcessChain.exposureSampler(), exposureValue,
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        encoder.setTexture(1, m_postProcessChain.histogramSampler(), exposureHistogram,
                           BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT);
        break;
    case DebugDisplayMode::ColorGrading:
        encoder.setTexture(1, m_postProcessChain.colorGradingLutSampler(), colorGradingLut, BGFX_SAMPLER_UVW_CLAMP);
        break;
    case DebugDisplayMode::Bloom:
        encoder.setTexture(0, m_postProcessChain.bloomSampler(), bloom, BGFX_SAMPLER_UVW_CLAMP);
        break;
    case DebugDisplayMode::TaaHistory:
        encoder.setTexture(0, m_postProcessChain.taaHistorySampler(), taaHistory, BGFX_SAMPLER_UVW_CLAMP);
        break;
    case DebugDisplayMode::Dof:
        encoder.setTexture(0, m_postProcessChain.dofCocSampler(), dofCoc, BGFX_SAMPLER_UVW_CLAMP);
        break;
    case DebugDisplayMode::Fxaa:
        encoder.setTexture(0, m_postProcessChain.ldrSampler(), color, BGFX_SAMPLER_UVW_CLAMP);
        break;
    case DebugDisplayMode::None:
        encoder.setTexture(0, m_hdrSampler, color);
        break;
    }
    encoder.setVertexBuffer(0, fullscreen);
    encoder.submit(view, presentation);
}

void ForwardRenderer::captureRealtimeProbes(RenderScene& scene, float time) {
    (void)time;
    m_probeCaptureScheduled = true;
    if (m_resources == nullptr || !m_probeCaptureEnabled) {
        return;
    }
    m_probeCaptureRequests = m_probeManager.realtimeProbes();
    if (m_probeCaptureRequests.empty()) {
        return;
    }
    if (!ensureProbeCaptureTargets(m_probeCaptureRequests.size())) {
        HBG_LOGW("probes: realtime capture targets could not be created; keeping baked textures");
        m_probeCaptureRequests.clear();
        return;
    }

    const float radius =
        scene.bounds.valid() ? std::max(length(scene.bounds.max - scene.bounds.min) * 0.5f, 0.1f) : 1.0f;
    m_probeCaptureNearClip = std::max(radius * 0.001f, 0.05f);
    m_probeCaptureFarClip = std::max(radius * 20.0f, 100.0f);
    m_probeCaptureSavedJitter = m_jitterEnabled;
    m_probeCaptureSavedScale = m_renderScale;
    m_probeCaptureSavedColorFormat = m_pipelineSettings.colorBufferFormat;
    m_jitterEnabled = false;
    m_renderScale = 1.0f;
    m_pipelineSettings.colorBufferFormat = ColorBufferFormat::R16G16B16A16F;
    m_captureProbeCount = m_probeCaptureRequests.size();
    m_probeCaptureNextFace = 0;
    m_probeCaptureTotalFaces = m_probeCaptureRequests.size() * kProbeCaptureFaceCount;
    m_probeCaptureInFlight = true;
    HBG_LOGI("probes: capturing {} realtime probe(s), {} faces at {}x{} (one face per frame)",
             m_probeCaptureRequests.size(), m_probeCaptureTotalFaces, kProbeCaptureFaceSize, kProbeCaptureFaceSize);
}

void ForwardRenderer::stepProbeCapture(RenderScene& scene, float time) {
    if (!m_probeCaptureInFlight) {
        return;
    }
    if (m_probeCaptureNextFace < m_probeCaptureTotalFaces) {
        const std::size_t job = m_probeCaptureNextFace / kProbeCaptureFaceCount;
        const std::size_t face = m_probeCaptureNextFace % kProbeCaptureFaceCount;
        const ReflectionProbe& probe = m_probeCaptureRequests[job].second;
        m_captureFaceIndex = m_probeCaptureNextFace;
        m_captureCamera = Camera{};
        m_captureCamera.world = probeCaptureFaceWorld(face, probe.position);
        m_captureCamera.yfov = 3.14159265358979323846f * 0.5f;
        m_captureCamera.aspect = 1.0f;
        m_captureCamera.nearClip = m_probeCaptureNearClip;
        m_captureCamera.farClip = m_probeCaptureFarClip;
        m_captureCamera.clearColor = m_clearColor;
        m_captureActive = true;
        renderFrame(scene, static_cast<uint16_t>(kProbeCaptureFaceSize), static_cast<uint16_t>(kProbeCaptureFaceSize),
                    time);
        m_captureActive = false;
        ++m_probeCaptureNextFace;
        if (m_probeCaptureNextFace < m_probeCaptureTotalFaces) {
            return;
        }
    }

    m_probeCaptureInFlight = false;
    m_jitterEnabled = m_probeCaptureSavedJitter;
    m_renderScale = m_probeCaptureSavedScale;
    m_pipelineSettings.colorBufferFormat = m_probeCaptureSavedColorFormat;
    m_viewState.resetHistory();
    m_postProcessChain.resetHistory();

    if (m_probeGpuConvolveEnabled && convolveProbeCaptureGpu()) {
        m_probeCaptureRequests.clear();
        releaseProbeCaptureTargets();
        return;
    }

    const uint32_t atlasWidth = static_cast<uint32_t>(m_probeCaptureTotalFaces * kProbeCaptureFaceSize);
    m_probeCaptureHalfData.resize(static_cast<std::size_t>(atlasWidth) * kProbeCaptureFaceSize * 4u);
    const bgfx::TextureHandle atlas = m_resources->native(m_probeCaptureReadback);
    m_probeCaptureReadbackFrame = bgfx::read({.handle = atlas,
                                              .width = static_cast<uint16_t>(atlasWidth),
                                              .height = static_cast<uint16_t>(kProbeCaptureFaceSize)},
                                             m_probeCaptureHalfData.data());
    m_probeCapturePending = m_probeCaptureReadbackFrame != 0;
    HBG_LOGI("probes: capture readback queued frame={} now={}", m_probeCaptureReadbackFrame, m_frameIndex);
    if (!m_probeCapturePending) {
        HBG_LOGW("probes: realtime capture readback could not be queued; keeping baked textures");
        m_probeCaptureRequests.clear();
        releaseProbeCaptureTargets();
    }
}
bool ForwardRenderer::convolveProbeCaptureGpu() {
    if (m_resources == nullptr || !m_probeCaptureAtlas.valid() || m_probeCaptureRequests.empty() ||
        !m_probeCaptureAtlasSampler.valid() || !m_probeConvolveParams.valid() || !m_probeConvolveInfo.valid()) {
        return false;
    }
    const gfx::ProgramHandle program = m_shaderLibrary.program(shader::PassId::ProbeConvolveCompute, 0, 0);
    if (!program.valid()) {
        HBG_LOGW("probes: gpu convolve program unavailable; falling back to CPU");
        return false;
    }
    std::vector<std::size_t> indices;
    indices.reserve(m_probeCaptureRequests.size());
    for (const auto& request : m_probeCaptureRequests) {
        indices.push_back(request.first);
    }
    std::string error;
    if (!m_probeManager.prepareGpuEnvironments(indices, kProbeConvolveWidth, kProbeConvolveHeight,
                                               kProbeConvolveMipCount, *m_resources, &error)) {
        HBG_LOGW("probes: gpu convolve array preparation failed: {}", error);
        return false;
    }
    const gfx::TextureHandle array = m_probeManager.textureArray();
    if (!array.valid()) {
        return false;
    }

    const auto start = std::chrono::steady_clock::now();
    gfx::Encoder encoder(*m_resources);
    encoder.setViewName(kProbeConvolveView, "Probe Convolve");
    for (std::size_t job = 0; job < m_probeCaptureRequests.size(); ++job) {
        const int layerIndex = m_probeManager.residentLayer(m_probeCaptureRequests[job].first);
        if (layerIndex < 0) {
            HBG_LOGW("probes: gpu convolve skipped non-resident probe '{}'", m_probeCaptureRequests[job].second.name);
            continue;
        }
        const uint32_t layer = static_cast<uint32_t>(layerIndex);
        const uint32_t atlasOffset = static_cast<uint32_t>(job * kProbeCaptureFaceCount * kProbeCaptureFaceSize);
        for (uint32_t mip = 0; mip < kProbeConvolveMipCount; ++mip) {
            const uint32_t mipWidth = std::max(1u, kProbeConvolveWidth >> mip);
            const uint32_t mipHeight = std::max(1u, kProbeConvolveHeight >> mip);
            const float perceptualRoughness = probeMipPerceptualRoughness(mip, kProbeConvolveMipCount - 1);
            const Vec4 params(static_cast<float>(mipWidth), static_cast<float>(mipHeight),
                              perceptualRoughness * perceptualRoughness, static_cast<float>(atlasOffset));
            const Vec4 info(static_cast<float>(kProbeCaptureFaceSize), static_cast<float>(layer),
                            static_cast<float>(mip), 0.0f);
            encoder.setUniform(m_probeConvolveParams, &params);
            encoder.setUniform(m_probeConvolveInfo, &info);
            encoder.setTexture(0, m_probeCaptureAtlasSampler, m_probeCaptureAtlas,
                               BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_POINT);
            encoder.setImage(1, array, static_cast<uint8_t>(mip), bgfx::Access::Write, gfx::TextureFormat::RGBA32F);
            encoder.dispatch(kProbeConvolveView, program, (mipWidth + 7u) / 8u, (mipHeight + 7u) / 8u, 1);
        }
    }
    const double elapsedMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    HBG_LOGI("probes: gpu convolve {} probe(s) into {}x{} mips={} in {:.2f} ms", indices.size(), kProbeConvolveWidth,
             kProbeConvolveHeight, kProbeConvolveMipCount, elapsedMs);
    return true;
}

void ForwardRenderer::pollProbeCapture() {
    if (!m_probeCapturePending || m_frameIndex < m_probeCaptureReadbackFrame + 1) {
        return;
    }
    m_probeCapturePending = false;
    if (m_probeCaptureRequests.empty() || m_probeCaptureHalfData.empty() || m_resources == nullptr) {
        releaseProbeCaptureTargets();
        return;
    }

    const uint32_t faceSize = kProbeCaptureFaceSize;
    const uint32_t atlasWidth = static_cast<uint32_t>(m_captureProbeCount * kProbeCaptureFaceCount * faceSize);
    const auto start = std::chrono::steady_clock::now();
    std::vector<std::pair<std::size_t, EnvironmentImage>> updates;
    updates.reserve(m_probeCaptureRequests.size());
    std::string error;
    for (std::size_t job = 0; job < m_probeCaptureRequests.size(); ++job) {
        asset::ImageAsset strip;
        strip.name = m_probeCaptureRequests[job].second.name;
        strip.width = faceSize * static_cast<uint32_t>(kProbeCaptureFaceCount);
        strip.height = faceSize;
        strip.format = gfx::TextureFormat::RGBA32F;
        strip.pixels.resize(static_cast<std::size_t>(strip.width) * strip.height * 4u * sizeof(float));
        float* pixels = reinterpret_cast<float*>(strip.pixels.data());
        for (uint32_t face = 0; face < kProbeCaptureFaceCount; ++face) {
            for (uint32_t y = 0; y < faceSize; ++y) {
                for (uint32_t x = 0; x < faceSize; ++x) {
                    const std::size_t sourceX =
                        static_cast<std::size_t>(job * kProbeCaptureFaceCount + face) * faceSize + x;
                    const std::size_t sourceBase = (static_cast<std::size_t>(y) * atlasWidth + sourceX) * 4u;
                    const std::size_t targetX = static_cast<std::size_t>(face) * faceSize + x;
                    const std::size_t targetBase = (static_cast<std::size_t>(y) * strip.width + targetX) * 4u;
                    for (uint32_t channel = 0; channel < 4u; ++channel) {
                        pixels[targetBase + channel] = halfToFloat(m_probeCaptureHalfData[sourceBase + channel]);
                    }
                }
            }
        }

        EnvironmentImage environment;
        if (!EnvironmentProcessor::build(strip, 0.0f, environment, &error)) {
            HBG_LOGW("probes: realtime capture build failed for '{}': {}", m_probeCaptureRequests[job].second.name,
                     error);
            continue;
        }
        double average[3] = {0.0, 0.0, 0.0};
        std::size_t sampleCount = 0;
        const std::vector<float>& baseMip = environment.mips[0];
        for (std::size_t texel = 0; texel + 3 < baseMip.size(); texel += 4) {
            average[0] += baseMip[texel + 0];
            average[1] += baseMip[texel + 1];
            average[2] += baseMip[texel + 2];
            ++sampleCount;
        }
        const double inverseSamples = sampleCount > 0 ? 1.0 / static_cast<double>(sampleCount) : 0.0;
        HBG_LOGI("probes: capture '{}' env {}x{} mips={} avg=({:.3f},{:.3f},{:.3f})",
                 m_probeCaptureRequests[job].second.name, environment.width, environment.height, environment.mipCount,
                 average[0] * inverseSamples, average[1] * inverseSamples, average[2] * inverseSamples);
        updates.emplace_back(m_probeCaptureRequests[job].first, std::move(environment));
    }

    if (!updates.empty() && !m_probeManager.replaceEnvironments(updates, *m_resources, &error)) {
        HBG_LOGW("probes: realtime environment upload failed: {}", error);
    }
    const double elapsedMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    HBG_LOGI("probes: realtime capture applied for {} of {} probe(s) in {:.2f} ms", updates.size(),
             m_probeCaptureRequests.size(), elapsedMs);

    m_probeCaptureRequests.clear();
    releaseProbeCaptureTargets();
}

bool ForwardRenderer::ensureProbeCaptureTargets(std::size_t probeCount) {
    if (m_resources == nullptr || probeCount == 0) {
        return false;
    }
    const uint32_t width = static_cast<uint32_t>(probeCount * kProbeCaptureFaceCount * kProbeCaptureFaceSize);
    const gfx::Texture* current = m_resources->texture(m_probeCaptureAtlas);
    if (current != nullptr && current->desc().width == width && current->desc().height == kProbeCaptureFaceSize) {
        return m_probeCaptureKeepalive.valid() && m_probeCaptureReadback.valid();
    }

    releaseProbeCaptureTargets();
    gfx::TextureDesc atlasDesc;
    atlasDesc.width = static_cast<uint16_t>(width);
    atlasDesc.height = static_cast<uint16_t>(kProbeCaptureFaceSize);
    atlasDesc.format = gfx::TextureFormat::RGBA16F;
    atlasDesc.flags = BGFX_TEXTURE_BLIT_DST | BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    atlasDesc.name = "probes.realtimeCaptureAtlas";
    m_probeCaptureAtlas = m_resources->createTexture(atlasDesc);
    if (!m_probeCaptureAtlas.valid()) {
        return false;
    }
    gfx::TextureDesc readbackDesc = atlasDesc;
    readbackDesc.flags = BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK | BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    readbackDesc.name = "probes.realtimeCaptureReadback";
    m_probeCaptureReadback = m_resources->createTexture(readbackDesc);
    if (!m_probeCaptureReadback.valid()) {
        return false;
    }

    gfx::TextureDesc keepaliveDesc;
    keepaliveDesc.width = 1;
    keepaliveDesc.height = 1;
    keepaliveDesc.format = gfx::TextureFormat::RGBA8;
    keepaliveDesc.renderTarget = true;
    keepaliveDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    keepaliveDesc.name = "probes.realtimeCaptureKeepalive";
    m_probeCaptureKeepalive = m_resources->createTexture(keepaliveDesc);
    if (!m_probeCaptureKeepalive.valid()) {
        releaseProbeCaptureTargets();
        return false;
    }
    return true;
}

void ForwardRenderer::releaseProbeCaptureTargets() {
    if (m_resources != nullptr) {
        if (m_probeCaptureAtlas.valid()) {
            m_resources->destroyTexture(m_probeCaptureAtlas);
        }
        if (m_probeCaptureKeepalive.valid()) {
            m_resources->destroyTexture(m_probeCaptureKeepalive);
        }
        if (m_probeCaptureReadback.valid()) {
            m_resources->destroyTexture(m_probeCaptureReadback);
        }
    }
    m_probeCaptureAtlas = {};
    m_probeCaptureReadback = {};
    m_probeCaptureKeepalive = {};
    m_captureColorTexture = {};
    m_probeCaptureHalfData.clear();
}

void ForwardRenderer::setExternalVideoPassCallback(ExternalVideoPassCallback callback) {
    m_externalVideoPassCallback = std::move(callback);
}

void ForwardRenderer::setExternalDebugPassCallback(ExternalDebugPassCallback callback) {
    m_externalDebugPassCallback = std::move(callback);
}

void ForwardRenderer::setExternalDynamicMeshPassCallback(ExternalDynamicMeshPassCallback callback) {
    m_externalDynamicMeshPassCallback = std::move(callback);
}

void ForwardRenderer::setExternalTerrainSplatPassCallback(
    ExternalTerrainSplatPassCallback callback) {
    m_externalTerrainSplatPassCallback = std::move(callback);
}

void ForwardRenderer::render(RenderScene& scene, uint16_t width, uint16_t height, float time) {
    if (!m_valid || width == 0 || height == 0) {
        return;
    }
    if (m_probeCaptureEnabled) {
        pollProbeCapture();
        if (!m_probeCaptureScheduled) {
            captureRealtimeProbes(scene, time);
        }
        if (m_probeCaptureInFlight) {
            stepProbeCapture(scene, time);
            return;
        }
    }
    renderFrame(scene, width, height, time);
}

void ForwardRenderer::renderFrame(RenderScene& scene, uint16_t width, uint16_t height, float time) {

    if (!m_valid || width == 0 || height == 0) {
        return;
    }
    if (width != m_width || height != m_height) {
        resize(width, height);
    }
    pollClusterStatsReadback();
    pollFogVBufferReadback();
    pollVirtualTextureFeedbackReadback();
    pollStandardVirtualTextureFeedbackReadback();

    syncTaaJitter();
    m_shadowDrawnItems = 0;
    m_shadowCulledItems = 0;
    m_contactShadowWidth = 0;
    m_contactShadowHeight = 0;
    m_gpuLightListActive = false;
    m_gpuLightListPasses = 0;
    m_gpuSkinningActive = false;
    m_gpuSkinningMeshes = 0;
    m_gpuSkinningVertices = 0;
    m_gpuSkinningDispatches = 0;
    m_gpuMorphActive = false;
    m_gpuMorphMeshes = 0;
    m_gpuMorphVertices = 0;
    m_gpuMorphDispatches = 0;
    m_materialSystem.pollGpuDeformBounds(m_frameIndex);
    const bgfx::Caps* caps = bgfx::getCaps();
    const bool gpuSkinningUsable =
        m_gpuSkinningEnabled && caps != nullptr && (caps->supported & BGFX_CAPS_COMPUTE) != 0 &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Skinning, 0, 0}).valid() &&
        m_skinParamsUniform.valid();
    if (m_gpuSkinningEnabled && !gpuSkinningUsable && !m_gpuSkinningWarningLogged) {
        HBG_LOGW(
            "gpu skinning requested but compute support or the skinning shader is unavailable; using the CPU path");
        m_gpuSkinningWarningLogged = true;
    }
    m_materialSystem.setGpuSkinningEnabled(gpuSkinningUsable);
    if (m_resources != nullptr) {
        if (!m_materialSystem.sync(*m_resources, scene)) {
            HBG_LOGE("forward renderer: scene asset sync failed");
            return;
        }
        m_graphMaterialSystem.poll(*m_resources, scene);
    }
        m_materialSystem.updateDeformedMeshes(scene);
    if (m_resources != nullptr) {
        std::string vtError;
        if (!m_virtualTextureCache.sync(*m_resources, scene, &vtError) && !m_virtualTextureErrorLogged) {
            HBG_LOGW("standard virtual texture cache sync failed: {}", vtError);
            m_virtualTextureErrorLogged = true;
        }
    }
    if (gpuSkinningUsable) {
        m_gpuSkinningMeshes = static_cast<uint32_t>(m_materialSystem.gpuSkinMeshes().size());
        m_gpuSkinningActive = m_gpuSkinningMeshes != 0;
        m_gpuMorphMeshes = m_materialSystem.gpuMorphMeshCount();
        m_gpuMorphActive = m_gpuMorphMeshes != 0;
    }
    if (m_resources != nullptr) {
        ensureWaterFoamTexture(*m_resources, scene);
        ensureWaterFoamMaskTexture(*m_resources, scene);
        ensureWaterMaskTexture(*m_resources, scene);
        ensureWaterLargeCurrentTexture(*m_resources, scene);
        ensureWaterRipplesCurrentTexture(*m_resources, scene);
      }
      updateCamera(scene, width, height);
    ensureLightListTexture(m_viewState.renderWidth(), m_viewState.renderHeight());
    if (m_gpuLightListEnabled) {
        ensureLightBigTileTexture(m_viewState.renderWidth(), m_viewState.renderHeight());
    }
    ensureClusterLightListTextures(m_viewState.renderWidth(), m_viewState.renderHeight());
    if (m_gpuLightListEnabled && m_gpuLightListBufferEnabled) {
        ensureLightListBuffers(m_viewState.renderWidth(), m_viewState.renderHeight());
    }
    ensureLitVariantTileResources(m_viewState.renderWidth(), m_viewState.renderHeight());
    ensureVfx(scene);
    m_vfxHasShadowCasters = m_vfxActive && m_vfxRuntime != nullptr && m_vfxRuntime->hasShadowOutputs();
    m_shadowManager.setCacheSuppressed(m_vfxHasShadowCasters ||
                                       m_debugDisplayMode == DebugDisplayMode::ShadowAtlasPunctual);
    updateLights(scene);
    const GpuLightData& selectedLightData = m_lightBuilder.data();
    m_litLightFlags = 0;
    if (selectedLightData.directionalCount > 0) {
        m_litLightFlags |= kLitLightDirectional;
    }
    if (selectedLightData.punctualCount > 0) {
        m_litLightFlags |= kLitLightPunctual;
    }
    if (selectedLightData.areaCount > 0) {
        m_litLightFlags |= kLitLightArea;
    }
    if (m_shadowsEnabled && shadowsActive() &&
        (m_passUniforms.lightCounts.w > 0.0f || selectedLightData.shadowedCount > 0)) {
        m_litLightFlags |= kLitLightShadows;
    }
    const float deltaTime = m_hasLastRenderTime ? std::max(time - m_lastRenderTime, 0.0f) : 1.0f / 60.0f;
    m_lastRenderTime = time;
    m_hasLastRenderTime = true;
    m_globalUniforms.time = Vec4(time, deltaTime, static_cast<float>(m_frameIndex), 0.0f);
    updateVfx(scene, deltaTime);
    prepareVfxClusterLighting();
    buildDrawLists(scene);
    updateShadowGpuData(scene);
    m_depthPrepassActive =
        m_depthPrepassActive && m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Prepass, 0, 0}).valid();
    if (m_frameIndex == 0) {
        HBG_LOGI("draw lists: opaque={} ({} batches, {} filtered, {} culled), forwardOnly={}, transparent={} "
                 "({} batches, {} filtered, {} culled), transparent_backface={}, prepass={}, gbuffer={}, motion={}, "
                 "transparent_motion={}, transparent_prepass={}, shadow={}, wireframe={}",
                 m_opaqueDrawList.size(), m_opaqueDrawList.batches().size(), m_opaqueDrawList.filteredCount(),
                 m_opaqueDrawList.culledCount(), m_forwardOpaqueDrawList.size(), m_transparentDrawList.size(),
                 m_transparentDrawList.batches().size(), m_transparentDrawList.filteredCount(),
                 m_transparentDrawList.culledCount(), m_transparentBackfaceDrawList.size(), m_prepassDrawList.size(),
                 m_gbufferDrawList.size(), m_motionVectorDrawList.size(), m_transparentMotionVectorDrawList.size(),
                 m_transparentDepthPrepassDrawList.size(), m_shadowDrawList.size(), m_wireframeDrawList.size());
        HBG_LOGI("transparent queues: active={} pre_refraction={} refraction={} pre_prepass={} "
                 "refraction_prepass={}",
                 transparentRefractionActive() ? "true" : "false", m_transparentPreRefractionDrawList.size(),
                 m_transparentRefractionDrawList.size(), m_transparentPreRefractionDepthPrepassDrawList.size(),
                 m_transparentRefractionDepthPrepassDrawList.size());
    }

    const uint16_t renderWidth = m_viewState.renderWidth();
    const uint16_t renderHeight = m_viewState.renderHeight();
    ensureVirtualTextureFeedback(renderWidth, renderHeight);
    const bool opaqueObjects = m_frameSettings.isEnabled(FrameSettingsField::OpaqueObjects);
    const bool depthPrepass = opaqueObjects && !m_prepassDrawList.empty();
    const bool motionVectors = motionVectorsActive();

    bool deferred = m_frameSettings.litShaderMode() == LitShaderMode::Deferred;
    if (deferred) {
        const char* reason = deferredUnavailableReason();
        if (reason != nullptr) {
            if (!m_deferredFallbackLogged) {
                HBG_LOGW("deferred unavailable: {}; falling back to forward", reason);
                m_deferredFallbackLogged = true;
            }
            deferred = false;
        } else if (!ensureGBufferTextures(renderWidth, renderHeight)) {
            if (!m_deferredFallbackLogged) {
                HBG_LOGW("deferred unavailable: GBuffer target creation failed; falling back to forward");
                m_deferredFallbackLogged = true;
            }
            deferred = false;
        }
    }
    m_litVariantsActive = false;
    m_usedLitVariantMask = 0;
    if (deferred && m_litVariantsEnabled) {
        bool allVariantsValid = true;
        for (uint32_t variant = 0; variant < kLitVariantCount; ++variant) {
            if (!lightListProgram(shader::PassId::DeferredLightingVariant, variant).valid()) {
                allVariantsValid = false;
                break;
            }
        }
        m_litVariantsActive = allVariantsValid;
        if (!allVariantsValid && m_frameIndex == 0 && !m_litVariantsWarningLogged) {
            HBG_LOGW("29 Lit variants requested but one or more deferred variant programs are unavailable; "
                     "falling back to the monolithic deferred path");
            m_litVariantsWarningLogged = true;
        }
    }
    if (deferred && m_frameIndex == 0) {
        HBG_LOGI("deferred foundation active: {}x{} GBuffer with {} targets (litVariants={})", renderWidth,
                 renderHeight, m_gbufferTextures.size(), m_litVariantsActive ? "true" : "false");
    }

    if (!m_viewIdBaseApplied) {
        m_renderGraph.setViewIdBase(m_viewIdBase, m_backbufferViewId);
        m_viewIdBaseApplied = true;
    }
    m_renderGraph.beginFrame(renderWidth, renderHeight, m_frameIndex);

    gfx::TextureDesc colorDesc;
    colorDesc.width = renderWidth;
    colorDesc.height = renderHeight;
    colorDesc.format = (m_litVariantTilesEnabled || m_debugDisplayMode == DebugDisplayMode::Lightmap)
                           ? gfx::TextureFormat::RGBA16F
                           : selectHdrFormat();
    colorDesc.renderTarget = true;
    colorDesc.computeWrite = m_litVariantTilesEnabled;
    colorDesc.flags = BGFX_SAMPLER_UVW_CLAMP;
    colorDesc.name = "forward.hdrColor";
    const RenderGraphTextureHandle color = m_renderGraph.createTexture(colorDesc, "Forward HDR Color");

    gfx::TextureDesc depthDesc;
    depthDesc.width = renderWidth;
    depthDesc.height = renderHeight;
    depthDesc.format = selectDepthFormat();
    depthDesc.depthStencil = true;
    depthDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    depthDesc.name = "forward.depth";
    const RenderGraphTextureHandle depth = m_renderGraph.createTexture(depthDesc, "Forward Depth");

    RenderGraphTextureHandle transparentPreRefractionDepth;
    RenderGraphTextureHandle transparentPreRefractionColor;
    RenderGraphTextureHandle transparentRefractionSourceColor;
    m_refractionColorPyramidMipCount = 1;
    if (transparentRefractionActive()) {
        gfx::TextureDesc preRefractionDepthDesc = depthDesc;
        preRefractionDepthDesc.name = "forward.preRefractionDepth";
        transparentPreRefractionDepth =
            m_renderGraph.createTexture(preRefractionDepthDesc, "Transparent PreRefraction Depth");
        gfx::TextureDesc preRefractionColorDesc = colorDesc;
        preRefractionColorDesc.format = gfx::TextureFormat::RGBA16F;
        preRefractionColorDesc.name = "forward.preRefractionColor";
        transparentPreRefractionColor =
            m_renderGraph.createTexture(preRefractionColorDesc, "Transparent PreRefraction Color");
        if (refractionRoughnessActive()) {
            m_refractionColorPyramidMipCount = colorPyramidMipCount(renderWidth, renderHeight);
        }
        gfx::TextureDesc refractionSourceDesc = colorDesc;
        refractionSourceDesc.format = gfx::TextureFormat::RGBA16F;
        refractionSourceDesc.mipCount = m_refractionColorPyramidMipCount;
        refractionSourceDesc.name = "forward.refractionSourceColor";
        transparentRefractionSourceColor =
            m_renderGraph.createTexture(refractionSourceDesc, "Transparent Refraction Source Color");
    }

    RenderGraphTextureHandle distortionTarget;
    RenderGraphTextureHandle distortionSourceColor;
    RenderGraphTextureHandle colorPyramid;
    m_colorPyramidMipCount = 1;
    if (distortionActive()) {
        gfx::TextureDesc distortionDesc = colorDesc;
        distortionDesc.format = gfx::TextureFormat::RGBA16F;
        distortionDesc.computeWrite = false;
        distortionDesc.name = "forward.distortion";
        distortionTarget = m_renderGraph.createTexture(distortionDesc, "Transparent Distortion");

        if (roughDistortionActive()) {
            m_colorPyramidMipCount = colorPyramidMipCount(renderWidth, renderHeight);
            gfx::TextureDesc pyramidDesc = colorDesc;
            pyramidDesc.mipCount = m_colorPyramidMipCount;
            pyramidDesc.computeWrite = false;
            pyramidDesc.name = "forward.colorPyramid";
            colorPyramid = m_renderGraph.createTexture(pyramidDesc, "Color Pyramid");
        }
        if (!colorPyramid.valid()) {
            gfx::TextureDesc distortionSourceDesc = colorDesc;
            distortionSourceDesc.format = gfx::TextureFormat::RGBA16F;
            distortionSourceDesc.computeWrite = false;
            distortionSourceDesc.name = "forward.distortionSourceColor";
            distortionSourceColor =
                m_renderGraph.createTexture(distortionSourceDesc, "Transparent Distortion Source Color");
        }
    }

    RenderGraphTextureHandle normal;
    if (depthPrepass && !deferred) {
        gfx::TextureDesc normalDesc;
        normalDesc.width = renderWidth;
        normalDesc.height = renderHeight;
        normalDesc.format = selectNormalFormat();
        normalDesc.renderTarget = true;
        normalDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        normalDesc.name = "prepass.normal";
        normal = m_renderGraph.createTexture(normalDesc, "Normal Buffer");
    }

    RenderGraphTextureHandle motionVector;
    if (motionVectors) {
        gfx::TextureDesc motionDesc;
        motionDesc.width = renderWidth;
        motionDesc.height = renderHeight;
        motionDesc.format = selectMotionVectorFormat();
        motionDesc.renderTarget = true;
        motionDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        motionDesc.name = "prepass.motionVectors";
        motionVector = m_renderGraph.createTexture(motionDesc, "Motion Vectors");
    }

    RenderGraphTextureHandle depthPyramid;
    m_gpuDrivenRequested = m_pipelineSettings.supportGpuDrivenGeometry;
    m_depthPyramidMipCount = depthPrepass ? depthPyramidMipCount(renderWidth, renderHeight) : 0;
    m_depthPyramidComputeActive = depthPrepass && depthPyramidComputeSupported();
    if (depthPrepass && m_pipelineSettings.supportDepthPyramidCompute && !m_depthPyramidComputeActive &&
        !m_depthPyramidComputeWarningLogged) {
        HBG_LOGW("depth pyramid compute is unsupported by the device or shader pack; using the raster path");
        m_depthPyramidComputeWarningLogged = true;
    }
    if (depthPrepass) {
        gfx::TextureDesc pyramidDesc;
        pyramidDesc.width = renderWidth;
        pyramidDesc.height = renderHeight;
        pyramidDesc.mipCount = depthPyramidMipCount(renderWidth, renderHeight);
        pyramidDesc.format = selectDepthPyramidFormat();
        pyramidDesc.renderTarget = true;
        pyramidDesc.computeWrite = m_depthPyramidComputeActive;
        pyramidDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        pyramidDesc.name = "prepass.depthPyramid";
        depthPyramid = m_renderGraph.createTexture(pyramidDesc, "Depth Pyramid");
    }

    RenderGraphTextureHandle hiZDepthPyramid;
    RenderGraphTextureHandle hiZHistoryPyramid;
    m_depthPyramidMaxComputeActive =
        depthPrepass && depthPyramidMaxComputeSupported() && selectDepthPyramidFormat() == gfx::TextureFormat::R32F;
    if (m_depthPyramidMaxComputeActive &&
        !ensureGpuDrivenHiZTextures(renderWidth, renderHeight, static_cast<uint8_t>(m_depthPyramidMipCount))) {
        m_depthPyramidMaxComputeActive = false;
    }
    if (m_depthPyramidMaxComputeActive) {
        hiZDepthPyramid = m_renderGraph.importTexture(m_hiZPyramidTextures[m_hiZPyramidIndex], "Hi-Z Depth Pyramid");
        if (m_hiZHistoryValid) {
            hiZHistoryPyramid =
                m_renderGraph.importTexture(m_hiZPyramidTextures[1u - m_hiZPyramidIndex], "Hi-Z Depth Pyramid History");
        }
        if (!hiZDepthPyramid.valid()) {
            m_depthPyramidMaxComputeActive = false;
            m_hiZHistoryValid = false;
        }
    } else {
        m_hiZHistoryValid = false;
        m_gpuDrivenPrepassActive = false;
    }
    if (m_gpuDrivenRequested && !m_depthPyramidMaxComputeActive && !m_gpuDrivenWarningLogged) {
        HBG_LOGW("gpu-driven geometry: Hi-Z depth pyramid is unavailable; using CPU draw lists");
        m_gpuDrivenWarningLogged = true;
    }
    updateGpuDrivenData(scene, deferred, depthPrepass);
    m_gpuDrivenPrepassActive = m_depthPyramidMaxComputeActive && m_hiZHistoryValid && m_gpuDrivenPrepass.active &&
                               m_gpuDrivenPrepassSecond.active;

    const RenderGraphTextureHandle lightData = m_renderGraph.importTexture(m_lightDataTexture, "Light Data");
    RenderGraphTextureHandle lightList;
    if (m_lightListTexture.valid()) {
        lightList = m_renderGraph.importTexture(m_lightListTexture, "Light List");
    }
    RenderGraphTextureHandle clusterLightList;
    if (m_clusterTexture.valid()) {
        clusterLightList = m_renderGraph.importTexture(m_clusterTexture, "Cluster Light List");
    }
    RenderGraphTextureHandle lightScreenBounds;
    if (m_lightScreenBoundsTexture.valid()) {
        lightScreenBounds = m_renderGraph.importTexture(m_lightScreenBoundsTexture, "Light Screen Bounds");
    }
    RenderGraphTextureHandle lightBigTile;
    if (m_lightBigTileTexture.valid()) {
        lightBigTile = m_renderGraph.importTexture(m_lightBigTileTexture, "Light Big Tile List");
    }
    RenderGraphBufferHandle lightScreenBoundsBuffer;
    RenderGraphBufferHandle lightBigTileBuffer;
    RenderGraphBufferHandle lightFptlBuffer;
    RenderGraphBufferHandle lightClusterBuffer;
    RenderGraphBufferHandle lightIndirectArgs;
    if (m_lightScreenBoundsBuffer.valid()) {
        lightScreenBoundsBuffer = m_renderGraph.importBuffer(m_lightScreenBoundsBuffer, "Light Bounds Buffer");
    }
    if (m_lightBigTileBuffer.valid()) {
        lightBigTileBuffer = m_renderGraph.importBuffer(m_lightBigTileBuffer, "Light Big Tile Buffer");
    }
    if (m_lightFptlBuffer.valid()) {
        lightFptlBuffer = m_renderGraph.importBuffer(m_lightFptlBuffer, "Light FPTL Buffer");
    }
    if (m_lightClusterBuffer.valid()) {
        lightClusterBuffer = m_renderGraph.importBuffer(m_lightClusterBuffer, "Light Cluster Buffer");
    }
    if (m_lightIndirectArgsBuffer.valid()) {
        lightIndirectArgs = m_renderGraph.importBuffer(m_lightIndirectArgsBuffer, "Light Indirect Args");
    }
    RenderGraphTextureHandle litTileFeatureFlags;
    if (m_litVariantTilesEnabled && m_litTileFeatureFlagsTexture.valid()) {
        litTileFeatureFlags = m_renderGraph.importTexture(m_litTileFeatureFlagsTexture, "Lit Tile Feature Flags");
    }
    RenderGraphBufferHandle litIndirectArgs;
    if (m_litVariantTilesEnabled && m_litIndirectArgsBuffer.valid()) {
        litIndirectArgs = m_renderGraph.importBuffer(m_litIndirectArgsBuffer, "Lit Variant Indirect Args");
    }
    const RenderGraphTextureHandle directionalShadow =
        m_renderGraph.importTexture(m_shadowManager.activeDirectionalTexture(), "Directional Shadow Atlas");
    const RenderGraphTextureHandle cachedDirectionalShadow =
        m_shadowManager.directionalMixedCached()
            ? m_renderGraph.importTexture(m_shadowManager.cachedDirectionalTexture(), "Cached Directional Shadow Atlas")
            : RenderGraphTextureHandle{};
    const gfx::TextureHandle activePunctualShadow = m_shadowManager.activePunctualTexture();
    const RenderGraphTextureHandle punctualShadow =
        m_renderGraph.importTexture(activePunctualShadow, "Punctual Shadow Atlas");
    const RenderGraphTextureHandle areaShadow =
        m_renderGraph.importTexture(m_shadowManager.activeAreaTexture(), "Area Shadow Atlas");

    const RenderGraphBufferHandle shadowContext =
        m_renderGraph.importBuffer(m_shadowManager.contextBuffer(), "Shadow Context");
    RenderGraphTextureHandle environment;
    RenderGraphTextureHandle skyEnvironment;
    if (m_skyManager.valid()) {
        environment = m_renderGraph.importTexture(m_skyManager.texture(), "Environment IBL");
        skyEnvironment = m_renderGraph.importTexture(m_skyManager.skyTexture(), "Sky Environment");
    }
    const RenderGraphBufferHandle fullscreen =
        m_renderGraph.importBuffer(m_fullscreenVertexBuffer, "Fullscreen Triangle");
    RenderGraphBufferHandle shadowRequestBuffer;
    RenderGraphBufferHandle shadowCasterBuffer;
    RenderGraphBufferHandle shadowBatchBuffer;
    RenderGraphBufferHandle shadowInstanceBuffer;
    RenderGraphBufferHandle shadowIndirectBuffer;
    RenderGraphBufferHandle shadowStatsBuffer;
    if (m_shadowGpuCullingActive) {
        shadowRequestBuffer = m_renderGraph.importBuffer(m_shadowRequestBuffer, "Shadow Requests");
        shadowCasterBuffer = m_renderGraph.importBuffer(m_shadowCasterBuffer, "Shadow Casters");
        shadowBatchBuffer = m_renderGraph.importBuffer(m_shadowBatchBuffer, "Shadow Batches");
        shadowInstanceBuffer = m_renderGraph.importBuffer(m_shadowInstanceBuffer, "Shadow Instances");
        shadowIndirectBuffer = m_renderGraph.importBuffer(m_shadowIndirectBuffer, "Shadow Indirect Args");
        shadowStatsBuffer = m_renderGraph.importBuffer(m_shadowStatsBuffer, "Shadow Cull Stats");
    }

    RenderGraphBufferHandle gpuDrivenForwardInput;
    RenderGraphBufferHandle gpuDrivenForwardVisible;
    RenderGraphBufferHandle gpuDrivenForwardBatches;
    RenderGraphBufferHandle gpuDrivenForwardIndirect;
    RenderGraphBufferHandle gpuDrivenForwardDrawRecords;
    RenderGraphBufferHandle gpuDrivenForwardCount;
    RenderGraphBufferHandle gpuDrivenGbufferInput;
    RenderGraphBufferHandle gpuDrivenGbufferVisible;
    RenderGraphBufferHandle gpuDrivenGbufferBatches;
    RenderGraphBufferHandle gpuDrivenGbufferIndirect;
    RenderGraphBufferHandle gpuDrivenGbufferDrawRecords;
    RenderGraphBufferHandle gpuDrivenGbufferCount;
    RenderGraphBufferHandle gpuDrivenTransparentInput;
    RenderGraphBufferHandle gpuDrivenTransparentVisible;
    RenderGraphBufferHandle gpuDrivenTransparentBatches;
    RenderGraphBufferHandle gpuDrivenTransparentIndirect;
    RenderGraphBufferHandle gpuDrivenTransparentDrawRecords;
    RenderGraphBufferHandle gpuDrivenTransparentCount;
    RenderGraphBufferHandle gpuDrivenTransparentSortedVisible;
    RenderGraphBufferHandle gpuDrivenTransparentSortedIndirect;
    RenderGraphBufferHandle gpuDrivenPrepassInput;
    RenderGraphBufferHandle gpuDrivenPrepassVisible;
    RenderGraphBufferHandle gpuDrivenPrepassBatches;
    RenderGraphBufferHandle gpuDrivenPrepassIndirect;
    RenderGraphBufferHandle gpuDrivenPrepassDrawRecords;
    RenderGraphBufferHandle gpuDrivenPrepassCount;
    RenderGraphBufferHandle gpuDrivenPrepassSecondInput;
    RenderGraphBufferHandle gpuDrivenPrepassSecondVisible;
    RenderGraphBufferHandle gpuDrivenPrepassSecondBatches;
    RenderGraphBufferHandle gpuDrivenPrepassSecondIndirect;
    RenderGraphBufferHandle gpuDrivenPrepassSecondDrawRecords;
    RenderGraphBufferHandle gpuDrivenPrepassSecondCount;
    if (m_gpuDrivenForward.active) {
        gpuDrivenForwardInput = m_renderGraph.importBuffer(m_gpuDrivenForward.input, "GPU-Driven Forward Input");
        gpuDrivenForwardVisible = m_renderGraph.importBuffer(m_gpuDrivenForward.visible, "GPU-Driven Forward Visible");
        gpuDrivenForwardBatches = m_renderGraph.importBuffer(m_gpuDrivenForward.batches, "GPU-Driven Forward Batches");
        gpuDrivenForwardIndirect =
            m_renderGraph.importBuffer(m_gpuDrivenForward.indirect, "GPU-Driven Forward Indirect");
        gpuDrivenForwardDrawRecords =
            m_renderGraph.importBuffer(m_gpuDrivenForward.drawRecords, "GPU-Driven Forward Draw Records");
        gpuDrivenForwardCount = m_renderGraph.importBuffer(m_gpuDrivenForward.count, "GPU-Driven Forward Count");
    }
    if (m_gpuDrivenGbuffer.active) {
        gpuDrivenGbufferInput = m_renderGraph.importBuffer(m_gpuDrivenGbuffer.input, "GPU-Driven GBuffer Input");
        gpuDrivenGbufferVisible = m_renderGraph.importBuffer(m_gpuDrivenGbuffer.visible, "GPU-Driven GBuffer Visible");
        gpuDrivenGbufferBatches = m_renderGraph.importBuffer(m_gpuDrivenGbuffer.batches, "GPU-Driven GBuffer Batches");
        gpuDrivenGbufferIndirect =
            m_renderGraph.importBuffer(m_gpuDrivenGbuffer.indirect, "GPU-Driven GBuffer Indirect");
        gpuDrivenGbufferDrawRecords =
            m_renderGraph.importBuffer(m_gpuDrivenGbuffer.drawRecords, "GPU-Driven GBuffer Draw Records");
        gpuDrivenGbufferCount = m_renderGraph.importBuffer(m_gpuDrivenGbuffer.count, "GPU-Driven GBuffer Count");
    }
    if (m_gpuDrivenTransparent.active) {
        gpuDrivenTransparentInput =
            m_renderGraph.importBuffer(m_gpuDrivenTransparent.input, "GPU-Driven Transparent Input");
        gpuDrivenTransparentVisible =
            m_renderGraph.importBuffer(m_gpuDrivenTransparent.visible, "GPU-Driven Transparent Visible");
        gpuDrivenTransparentBatches =
            m_renderGraph.importBuffer(m_gpuDrivenTransparent.batches, "GPU-Driven Transparent Batches");
        gpuDrivenTransparentIndirect =
            m_renderGraph.importBuffer(m_gpuDrivenTransparent.indirect, "GPU-Driven Transparent Indirect");
        gpuDrivenTransparentDrawRecords =
            m_renderGraph.importBuffer(m_gpuDrivenTransparent.drawRecords, "GPU-Driven Transparent Draw Records");
        gpuDrivenTransparentCount =
            m_renderGraph.importBuffer(m_gpuDrivenTransparent.count, "GPU-Driven Transparent Count");
        if (m_gpuDrivenTransparent.sorted) {
            gpuDrivenTransparentSortedVisible = m_renderGraph.importBuffer(m_gpuDrivenTransparent.sortedVisible,
                                                                           "GPU-Driven Transparent Sorted Visible");
            gpuDrivenTransparentSortedIndirect = m_renderGraph.importBuffer(m_gpuDrivenTransparent.sortedIndirect,
                                                                            "GPU-Driven Transparent Sorted Indirect");
        }
    }
    if (m_gpuDrivenPrepass.active) {
        gpuDrivenPrepassInput = m_renderGraph.importBuffer(m_gpuDrivenPrepass.input, "GPU-Driven Prepass Input");
        gpuDrivenPrepassVisible = m_renderGraph.importBuffer(m_gpuDrivenPrepass.visible, "GPU-Driven Prepass Visible");
        gpuDrivenPrepassBatches = m_renderGraph.importBuffer(m_gpuDrivenPrepass.batches, "GPU-Driven Prepass Batches");
        gpuDrivenPrepassIndirect =
            m_renderGraph.importBuffer(m_gpuDrivenPrepass.indirect, "GPU-Driven Prepass Indirect");
        gpuDrivenPrepassDrawRecords =
            m_renderGraph.importBuffer(m_gpuDrivenPrepass.drawRecords, "GPU-Driven Prepass Draw Records");
        gpuDrivenPrepassCount = m_renderGraph.importBuffer(m_gpuDrivenPrepass.count, "GPU-Driven Prepass Count");
    }
    if (m_gpuDrivenPrepassSecond.active) {
        gpuDrivenPrepassSecondInput =
            m_renderGraph.importBuffer(m_gpuDrivenPrepassSecond.input, "GPU-Driven Prepass Retest Input");
        gpuDrivenPrepassSecondVisible =
            m_renderGraph.importBuffer(m_gpuDrivenPrepassSecond.visible, "GPU-Driven Prepass Retest Visible");
        gpuDrivenPrepassSecondBatches =
            m_renderGraph.importBuffer(m_gpuDrivenPrepassSecond.batches, "GPU-Driven Prepass Retest Batches");
        gpuDrivenPrepassSecondIndirect =
            m_renderGraph.importBuffer(m_gpuDrivenPrepassSecond.indirect, "GPU-Driven Prepass Retest Indirect");
        gpuDrivenPrepassSecondDrawRecords =
            m_renderGraph.importBuffer(m_gpuDrivenPrepassSecond.drawRecords, "GPU-Driven Prepass Retest Draw Records");
        gpuDrivenPrepassSecondCount =
            m_renderGraph.importBuffer(m_gpuDrivenPrepassSecond.count, "GPU-Driven Prepass Retest Count");
    }

    FramePassResources resources;
    resources.color = color;
    if (m_vtFeedback.valid()) {
        resources.vtFeedback = m_renderGraph.importTexture(m_vtFeedback, "VT Feedback");
    }
    if (m_vtFeedbackSecondary.valid()) {
        resources.vtFeedbackSecondary = m_renderGraph.importTexture(m_vtFeedbackSecondary, "VT Feedback Secondary");
    }
    if (m_vtFeedbackTertiary.valid()) {
        resources.vtFeedbackTertiary = m_renderGraph.importTexture(m_vtFeedbackTertiary, "VT Feedback Tertiary");
    }
    resources.depth = depth;
    resources.distortionTarget = distortionTarget;
    resources.distortionSourceColor = distortionSourceColor;
    resources.colorPyramid = colorPyramid;
    resources.transparentPreRefractionDepth = transparentPreRefractionDepth;
    resources.transparentPreRefractionColor = transparentPreRefractionColor;
    resources.transparentRefractionSourceColor = transparentRefractionSourceColor;
    resources.normal = normal;
    resources.motionVector = motionVector;
    resources.depthPyramid = depthPyramid;
    resources.hiZDepthPyramid = hiZDepthPyramid;
    resources.hiZHistoryPyramid = hiZHistoryPyramid;
    resources.lightData = lightData;
    resources.lightList = lightList;
    resources.clusterLightList = clusterLightList;
    resources.lightScreenBounds = lightScreenBounds;
    resources.lightBigTile = lightBigTile;
    resources.lightScreenBoundsBuffer = lightScreenBoundsBuffer;
    resources.lightBigTileBuffer = lightBigTileBuffer;
    resources.lightFptlBuffer = lightFptlBuffer;
    resources.lightClusterBuffer = lightClusterBuffer;
    resources.lightIndirectArgs = lightIndirectArgs;
    resources.litTileFeatureFlags = litTileFeatureFlags;
    resources.litIndirectArgs = litIndirectArgs;
    resources.shadowRequestBuffer = shadowRequestBuffer;
    resources.shadowCasterBuffer = shadowCasterBuffer;
    resources.shadowBatchBuffer = shadowBatchBuffer;
    resources.shadowInstanceBuffer = shadowInstanceBuffer;
    resources.shadowIndirectBuffer = shadowIndirectBuffer;
    resources.shadowStatsBuffer = shadowStatsBuffer;
    resources.gpuDrivenForwardInput = gpuDrivenForwardInput;
    resources.gpuDrivenForwardVisible = gpuDrivenForwardVisible;
    resources.gpuDrivenForwardBatches = gpuDrivenForwardBatches;
    resources.gpuDrivenForwardIndirect = gpuDrivenForwardIndirect;
    resources.gpuDrivenForwardDrawRecords = gpuDrivenForwardDrawRecords;
    resources.gpuDrivenForwardCount = gpuDrivenForwardCount;
    resources.gpuDrivenGbufferInput = gpuDrivenGbufferInput;
    resources.gpuDrivenGbufferVisible = gpuDrivenGbufferVisible;
    resources.gpuDrivenGbufferBatches = gpuDrivenGbufferBatches;
    resources.gpuDrivenGbufferIndirect = gpuDrivenGbufferIndirect;
    resources.gpuDrivenGbufferDrawRecords = gpuDrivenGbufferDrawRecords;
    resources.gpuDrivenGbufferCount = gpuDrivenGbufferCount;
    resources.gpuDrivenTransparentInput = gpuDrivenTransparentInput;
    resources.gpuDrivenTransparentVisible = gpuDrivenTransparentVisible;
    resources.gpuDrivenTransparentBatches = gpuDrivenTransparentBatches;
    resources.gpuDrivenTransparentIndirect = gpuDrivenTransparentIndirect;
    resources.gpuDrivenTransparentDrawRecords = gpuDrivenTransparentDrawRecords;
    resources.gpuDrivenTransparentCount = gpuDrivenTransparentCount;
    resources.gpuDrivenTransparentSortedVisible = gpuDrivenTransparentSortedVisible;
    resources.gpuDrivenTransparentSortedIndirect = gpuDrivenTransparentSortedIndirect;
    resources.gpuDrivenPrepassInput = gpuDrivenPrepassInput;
    resources.gpuDrivenPrepassVisible = gpuDrivenPrepassVisible;
    resources.gpuDrivenPrepassBatches = gpuDrivenPrepassBatches;
    resources.gpuDrivenPrepassIndirect = gpuDrivenPrepassIndirect;
    resources.gpuDrivenPrepassDrawRecords = gpuDrivenPrepassDrawRecords;
    resources.gpuDrivenPrepassCount = gpuDrivenPrepassCount;
    resources.gpuDrivenPrepassSecondInput = gpuDrivenPrepassSecondInput;
    resources.gpuDrivenPrepassSecondVisible = gpuDrivenPrepassSecondVisible;
    resources.gpuDrivenPrepassSecondBatches = gpuDrivenPrepassSecondBatches;
    resources.gpuDrivenPrepassSecondIndirect = gpuDrivenPrepassSecondIndirect;
    resources.gpuDrivenPrepassSecondDrawRecords = gpuDrivenPrepassSecondDrawRecords;
    resources.gpuDrivenPrepassSecondCount = gpuDrivenPrepassSecondCount;
    resources.directionalShadow = directionalShadow;
    resources.punctualShadow = punctualShadow;
    resources.areaShadow = areaShadow;
    resources.shadowContext = shadowContext;
    resources.environment = environment;
    resources.skyEnvironment = skyEnvironment;
    resources.fullscreen = fullscreen;
    if (deferred) {
        constexpr std::array<const char*, 5> kGBufferNames = {
            "GBuffer Base Color", "GBuffer Material", "GBuffer Normal", "GBuffer Emissive", "GBuffer Advanced",
        };
        for (std::size_t index = 0; index < resources.gbuffer.size(); ++index) {
            resources.gbuffer[index] = m_renderGraph.importTexture(m_gbufferTextures[index], kGBufferNames[index]);
        }
    }
    if (m_depthPrepassActive && m_lightmapSet.valid() && !m_bakedGIDrawList.empty() && bakedGIProgramsReady()) {
        gfx::TextureDesc bakedDesc;
        bakedDesc.width = renderWidth;
        bakedDesc.height = renderHeight;
        bakedDesc.format = gfx::TextureFormat::RGBA16F;
        bakedDesc.renderTarget = true;
        bakedDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        bakedDesc.name = "gbuffer.bakedIndirect";
        resources.bakedIndirect = m_renderGraph.createTexture(bakedDesc, "Baked Indirect");
    }

    const bool decalsRequested = deferred && !scene.decals.empty() &&
                                 m_frameSettings.isEnabled(FrameSettingsField::Decals) &&
                                 m_pipelineSettings.supportDecals;
    const bool decalsAvailable =
        decalsRequested && depth.valid() && depthPyramid.valid() && fullscreen.valid() &&
        ensureDecalTextures(renderWidth, renderHeight) &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::GBufferDecals, 0, 0}).valid() &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::Decal, 0, 0}).valid() &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::DecalClear, 0, 0}).valid();
    if (decalsAvailable) {
        constexpr std::array<const char*, 4> kDBufferNames = {
            "DBuffer Albedo",
            "DBuffer Normal",
            "DBuffer Material",
            "DBuffer Blend",
        };
        for (std::size_t index = 0; index < resources.decal.size(); ++index) {
            resources.decal[index] = m_renderGraph.importTexture(m_decalTextures[index], kDBufferNames[index]);
        }
        if (m_frameIndex == 0) {
            HBG_LOGI("decals: {} static box decals, DBuffer {}x{} (4RT)", scene.decals.size(), renderWidth,
                     renderHeight);
        }
    } else if (decalsRequested) {
        if (!m_decalFallbackLogged) {
            HBG_LOGW("decals requested but unavailable (programs or depth resources missing)");
            m_decalFallbackLogged = true;
        }
        releaseDecalTextures();
    }

    const bool ssaoRequested =
        deferred && m_frameSettings.isEnabled(FrameSettingsField::SSAO) && m_pipelineSettings.supportSSAO;
    const bool ssaoAvailable = ssaoRequested && depthPyramid.valid() && resources.gbuffer[2].valid() &&
                               resources.fullscreen.valid() &&
                               m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAO, 0, 0}).valid() &&
                               m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAOBlur, 0, 0}).valid() &&
                               m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAOUpsample, 0, 0}).valid();
    updateSsaoUniforms(ssaoAvailable);
    const bool ssrRequested = deferred && m_frameSettings.isEnabled(FrameSettingsField::SSR) &&
                              m_pipelineSettings.supportSSR && m_ssrSettings.enabled && m_ssrSettings.intensity > 0.0f;
    const bool ssrAvailable = ssrRequested && color.valid() && depth.valid() && depthPyramid.valid() &&
                              resources.gbuffer[2].valid() && resources.gbuffer[0].valid() &&
                              resources.gbuffer[1].valid() && fullscreen.valid() &&
                              lightListProgram(shader::PassId::DeferredLighting).valid() &&
                              m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSR, 0, 0}).valid() &&
                              m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSRComposite, 0, 0}).valid();
    updateSsrUniforms(ssrAvailable);
    const bool ssgiRequested = deferred && m_frameSettings.isEnabled(FrameSettingsField::SSGI) &&
                               m_pipelineSettings.supportSSGI && m_ssgiSettings.enabled &&
                               m_ssgiSettings.intensity > 0.0f;
    const bool ssgiAvailable = ssgiRequested && color.valid() && depth.valid() && depthPyramid.valid() &&
                               resources.gbuffer[0].valid() && resources.gbuffer[1].valid() &&
                               resources.gbuffer[2].valid() && fullscreen.valid() &&
                               lightListProgram(shader::PassId::DeferredLighting).valid() &&
                               m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGI, 0, 0}).valid() &&
                               m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGIDenoise, 0, 0}).valid() &&
                               m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGIComposite, 0, 0}).valid();
    updateSsgiUniforms(ssgiAvailable);
    m_ssgiTemporalActive = false;
    if (ssgiAvailable) {
        const std::array<uint16_t, 2> resolution =
            ssgiResolution(renderWidth, renderHeight, m_ssgiSettings.halfResolution);
        gfx::TextureDesc ssgiDesc;
        ssgiDesc.width = resolution[0];
        ssgiDesc.height = resolution[1];
        ssgiDesc.format = selectHdrFormat();
        ssgiDesc.renderTarget = true;
        ssgiDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        ssgiDesc.name = "ssgi.raw";
        resources.ssgiRaw = m_renderGraph.createTexture(ssgiDesc, "SSGI Trace");
        gfx::TextureDesc denoiseDesc = ssgiDesc;
        denoiseDesc.name = "ssgi.denoise";
        resources.ssgi = m_renderGraph.createTexture(denoiseDesc, "SSGI Denoise");

        if (m_ssgiSettings.temporalAccumulation && resources.motionVector.valid() &&
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSGITemporal, 0, 0}).valid()) {
            m_ssgiTemporalActive = ensureSsgiHistory(resolution[0], resolution[1]);
        }
        if (!m_ssgiTemporalActive) {
            m_ssgiHistoryValid = false;
        } else if (m_frameIndex == 0) {
            HBG_LOGI("ssgi: temporal enabled, history={}x{}", resolution[0], resolution[1]);
        }
        if (m_frameIndex == 0) {
            HBG_LOGI("ssgi: trace {}x{}, rays={}, steps={}, maxDistance={}, falloff={}, thickness={}", resolution[0],
                     resolution[1], m_ssgiSettings.rayCount, m_ssgiSettings.maxSteps, m_ssgiSettings.maxDistance,
                     m_ssgiSettings.falloff, m_ssgiSettings.thickness);
        }
    } else {
        m_ssgiHistoryValid = false;
    }
    m_ssrTemporalActive = false;
    if (ssrAvailable && m_ssrSettings.temporalAccumulation && resources.motionVector.valid() &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSRTemporal, 0, 0}).valid()) {
        m_ssrTemporalActive = ensureSsrHistory(renderWidth, renderHeight);
    }
    if (!m_ssrTemporalActive) {
        m_ssrHistoryValid = false;
    } else if (m_frameIndex == 0) {
        HBG_LOGI("ssr: temporal enabled, weight={}, history={}x{}", m_ssrSettings.temporalWeight, m_ssrHistoryWidth,
                 m_ssrHistoryHeight);
    }
    if (ssrAvailable) {
        gfx::TextureDesc ssrDesc;
        ssrDesc.width = renderWidth;
        ssrDesc.height = renderHeight;
        ssrDesc.format = m_ssrTemporalActive ? gfx::TextureFormat::RGBA16F : selectHdrFormat();
        ssrDesc.renderTarget = true;
        ssrDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        ssrDesc.name = "ssr.trace";
        resources.ssr = m_renderGraph.createTexture(ssrDesc, "SSR Trace");
        if (m_frameIndex == 0) {
            HBG_LOGI("ssr: {}x{}, steps={}, maxDistance={}, thickness={}, roughnessFade={}, edgeFade={}, "
                     "format={}",
                     renderWidth, renderHeight, m_ssrSettings.maxSteps, m_ssrSettings.maxDistance,
                     m_ssrSettings.thickness, m_ssrSettings.roughnessFade, m_ssrSettings.edgeFade,
                     gfx::textureFormatName(ssrDesc.format));
        }
    }
    m_ssaoTemporalActive = false;
    if (ssaoAvailable) {
        const std::array<uint16_t, 2> resolution =
            ssaoResolution(renderWidth, renderHeight, m_ssaoSettings.halfResolution);
        const gfx::TextureFormat format = selectSsaoFormat();

        const bool ssaoTemporalRequested =
            m_ssaoSettings.temporalAccumulation && resources.motionVector.valid() &&
            m_shaderLibrary.program(shader::ProgramKey{shader::PassId::SSAOTemporal, 0, 0}).valid();
        if (ssaoTemporalRequested) {
            if (ensureSsaoHistory(resolution[0], resolution[1])) {
                m_ssaoTemporalActive = true;
            } else if (!m_ssaoTemporalFallbackLogged) {
                HBG_LOGW("ssao: temporal history is unavailable; falling back to spatial SSAO");
                m_ssaoTemporalFallbackLogged = true;
            }
        }

        gfx::TextureDesc rawDesc;
        rawDesc.width = resolution[0];
        rawDesc.height = resolution[1];
        rawDesc.format = format;
        rawDesc.renderTarget = true;
        rawDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        rawDesc.name = "ssao.raw";
        resources.ssaoRaw = m_renderGraph.createTexture(rawDesc, "SSAO Raw");

        gfx::TextureDesc blurDesc = rawDesc;
        blurDesc.name = "ssao.blur";
        resources.ssaoBlur = m_renderGraph.createTexture(blurDesc, "SSAO Blur");

        gfx::TextureDesc fullDesc;
        fullDesc.width = renderWidth;
        fullDesc.height = renderHeight;
        fullDesc.format = format;
        fullDesc.renderTarget = true;
        fullDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
        fullDesc.name = "ssao.full";
        resources.ssao = m_renderGraph.createTexture(fullDesc, "SSAO");
        if (m_frameIndex == 0) {
            HBG_LOGI("ssao: trace {}x{}, upsample {}x{}, steps={}, radius={}, intensity={}, temporal={}", resolution[0],
                     resolution[1], renderWidth, renderHeight, m_ssaoSettings.stepCount, m_ssaoSettings.radius,
                     m_ssaoSettings.intensity, m_ssaoTemporalActive ? "true" : "false");
        }
    }
    if (!m_ssaoTemporalActive) {
        m_ssaoHistoryValid = false;
    }

    DebugDisplayMode debugMode = m_debugDisplayMode;
    const auto hasProgram = [this](shader::PassId pass) {
        return m_shaderLibrary.program(shader::ProgramKey{pass, 0, 0}).valid();
    };
    switch (debugMode) {
    case DebugDisplayMode::LightData:
        if (!hasProgram(shader::PassId::DebugLightData)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::Normal:
        if ((!normal.valid() && !(deferred && resources.gbuffer[2].valid())) ||
            !hasProgram(shader::PassId::DebugNormal)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::ReflectionProbe:
        if (!depth.valid() || (!normal.valid() && !(deferred && resources.gbuffer[2].valid())) ||
            !hasProgram(shader::PassId::DebugReflectionProbe)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::VolumetricFog:
    case DebugDisplayMode::VolumetricFogDensity:
    case DebugDisplayMode::VolumetricFogExtinction:
    case DebugDisplayMode::VolumetricFogLightCount:
        if (!m_volumetricFogActive || !m_fogVBufferActive || !hasProgram(shader::PassId::DebugColor)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::MotionVectors:
        if (!motionVector.valid() || !hasProgram(shader::PassId::DebugMotionVectors)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::Depth:
        if (!depth.valid() || !hasProgram(shader::PassId::DebugDepth)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::DepthPyramid:
        if (!depthPyramid.valid() || !hasProgram(shader::PassId::DebugDepthPyramid)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::LightCluster: {
        const bool listAvailable = m_gpuLightListBufferActive ? resources.lightFptlBuffer.valid() : lightList.valid();
        const bool clusterAvailable =
            m_gpuLightListBufferActive ? resources.lightClusterBuffer.valid() : m_clusterTexture.valid();
        if (!depth.valid() || !lightListProgram(shader::PassId::DebugLightCluster).valid() ||
            (m_debugLightClusterSlice == -2
                 ? !listAvailable
                 : (!m_lightClusterEnabled || !clusterAvailable || m_clusterUniforms.depthParams.w <= 0.5f))) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    }
    case DebugDisplayMode::ShadowAtlasDirectional:
        if (!shadowsActive() || !directionalShadow.valid() || m_shadowManager.directionalRequestCount() == 0 ||
            !hasProgram(shader::PassId::DebugShadowAtlas)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::ShadowAtlasPunctual:
        if (!shadowsActive() || !punctualShadow.valid() || m_shadowManager.punctualRequestCount() == 0 ||
            !hasProgram(shader::PassId::DebugShadowAtlas)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::ShadowCascade:
        if (!shadowsActive() || !directionalShadow.valid() || !resources.shadowContext.valid() ||
            m_shadowManager.directionalRequestCount() == 0 ||
            (!normal.valid() && !(deferred && resources.gbuffer[2].valid())) ||
            !hasProgram(shader::PassId::DebugShadowCascade)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::ShadowFilter:
        if (!shadowsActive() || !directionalShadow.valid() || !resources.shadowContext.valid() ||
            m_shadowManager.directionalRequestCount() == 0 ||
            (!normal.valid() && !(deferred && resources.gbuffer[2].valid())) ||
            !hasProgram(shader::PassId::DebugShadowFilter)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::Albedo:
    case DebugDisplayMode::Roughness:
        if (deferred) {
            if (!std::all_of(resources.gbuffer.begin(), resources.gbuffer.end(),
                             [](RenderGraphTextureHandle texture) { return texture.valid(); }) ||
                !resources.depth.valid() || !resources.fullscreen.valid() ||
                !hasProgram(shader::PassId::DebugGBuffer) || !hasProgram(shader::PassId::DebugColor)) {
                debugMode = DebugDisplayMode::None;
            }
        } else if (!m_depthPrepassActive || m_opaqueDrawList.empty() ||
                   !hasProgram(debugMode == DebugDisplayMode::Albedo ? shader::PassId::DebugAlbedo
                                                                     : shader::PassId::DebugRoughness) ||
                   !hasProgram(shader::PassId::DebugColor)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::Metallic:
    case DebugDisplayMode::AmbientOcclusion:
    case DebugDisplayMode::Emissive:
        if (!deferred ||
            !std::all_of(resources.gbuffer.begin(), resources.gbuffer.end(),
                         [](RenderGraphTextureHandle texture) { return texture.valid(); }) ||
            !resources.depth.valid() || !resources.fullscreen.valid() || !hasProgram(shader::PassId::DebugGBuffer) ||
            !hasProgram(shader::PassId::DebugColor)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::SSAO:
        if (!resources.ssao.valid() || !hasProgram(shader::PassId::DebugSSAO)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::SSAORaw:
        if (!resources.ssaoRaw.valid() || !hasProgram(shader::PassId::DebugSSAO)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::SSAOHistory:
        if (!m_ssaoTemporalActive || m_ssaoHistoryFrame == 0 || !hasProgram(shader::PassId::DebugSSAO)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::SSR:
        if (!resources.ssr.valid() || !hasProgram(shader::PassId::DebugSSR)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::SSRRaw:
        if (!resources.ssr.valid() || !hasProgram(shader::PassId::DebugSSR)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::SSRHistory:
        if (!m_ssrTemporalActive || m_ssrHistoryFrame == 0 || !hasProgram(shader::PassId::DebugSSR)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::SSGI:
        if (!resources.ssgi.valid() || !resources.depthPyramid.valid() || !resources.gbuffer[2].valid() ||
            !hasProgram(shader::PassId::DebugSSGI)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::SSGIRaw:
        if (!resources.ssgiRaw.valid() || !hasProgram(shader::PassId::DebugSSGIRaw)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::SSGIHistory:
        if (!m_ssgiTemporalActive || m_ssgiHistoryFrame == 0 || !hasProgram(shader::PassId::DebugSSGIRaw)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::Decals:
        if (!resources.decal[0].valid() || !hasProgram(shader::PassId::DebugDecals)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::Exposure:
        if (!m_postProcessChain.exposureTexture().valid() || !m_postProcessChain.histogramTexture().valid() ||
            !hasProgram(shader::PassId::DebugExposure)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::Bloom:
        if (!hasProgram(shader::PassId::DebugBloom)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::TaaHistory:
        if (!hasProgram(shader::PassId::DebugTaaHistory)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::Dof:
        if (!hasProgram(shader::PassId::DebugDofCoc)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::Fxaa:
        if (!hasProgram(shader::PassId::DebugFxaa)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::Lightmap:
        if (!resources.color.valid() || !resources.depth.valid() || !hasProgram(shader::PassId::DebugLightmap)) {
            debugMode = DebugDisplayMode::None;
        }
        break;
    case DebugDisplayMode::None:
        break;
    }

    m_deferredActive = deferred;
    m_advancedLightingActive = false;
    const bool materialDebug = !deferred && isMaterialDebug(debugMode);
    if (debugMode == DebugDisplayMode::ShadowAtlasDirectional) {
        addShadowAtlasClearPass(m_renderGraph, directionalShadow, m_shadowManager.directionalAtlasSize());
    } else if (debugMode == DebugDisplayMode::ShadowAtlasPunctual) {
        addShadowAtlasClearPass(m_renderGraph, punctualShadow, m_shadowManager.punctualAtlasSize());
    }
    const bool clearShadowAtlases = m_frameIndex == 0;
    addGpuSkinningPass(m_renderGraph);
    addGpuDeformBoundsPass(m_renderGraph);
    addShadowAtlasClearPass(m_renderGraph, directionalShadow, m_shadowManager.directionalAtlasSize(),
                            clearShadowAtlases);
    addShadowAtlasClearPass(m_renderGraph, punctualShadow, m_shadowManager.punctualAtlasSize(), clearShadowAtlases);
    addShadowAtlasClearPass(m_renderGraph, areaShadow, m_shadowManager.areaAtlasSize(), clearShadowAtlases);
    addGpuShadowCullPass(m_renderGraph, resources);
    addVfxSimulationPass(m_renderGraph);
    addShadowPass(m_renderGraph, directionalShadow, cachedDirectionalShadow, punctualShadow, areaShadow, scene);
    addAreaEvsmMomentPasses(m_renderGraph, areaShadow);
    addShadowMomentPasses(m_renderGraph, directionalShadow);
    addClearPass(m_renderGraph, color, depth, materialDebug || (deferred && isGbufferDebug(debugMode)));
    const bool gpuPrepass =
        m_gpuDrivenPrepassActive && resources.hiZDepthPyramid.valid() && resources.hiZHistoryPyramid.valid() &&
        resources.gpuDrivenPrepassInput.valid() && resources.gpuDrivenPrepassBatches.valid() &&
        resources.gpuDrivenPrepassVisible.valid() && resources.gpuDrivenPrepassIndirect.valid() &&
        resources.gpuDrivenPrepassDrawRecords.valid() && resources.gpuDrivenPrepassCount.valid() &&
        resources.gpuDrivenPrepassSecondInput.valid() && resources.gpuDrivenPrepassSecondBatches.valid() &&
        resources.gpuDrivenPrepassSecondVisible.valid() && resources.gpuDrivenPrepassSecondIndirect.valid() &&
        resources.gpuDrivenPrepassSecondDrawRecords.valid() && resources.gpuDrivenPrepassSecondCount.valid();
    m_gpuDrivenPrepassActive = gpuPrepass;
    if (gpuPrepass) {
        addGpuDrivenCullingPass(m_renderGraph, m_gpuDrivenPrepass, resources.gpuDrivenPrepassInput,
                                resources.gpuDrivenPrepassBatches, resources.gpuDrivenPrepassVisible,
                                resources.gpuDrivenPrepassIndirect, resources.gpuDrivenPrepassDrawRecords,
                                resources.gpuDrivenPrepassCount, resources.hiZHistoryPyramid,
                                resources.gpuDrivenPrepassSecondIndirect, "GPU-Driven Prepass Culling", false);
        addGpuDrivenPrepassPass(m_renderGraph, m_gpuDrivenPrepass, normal, depth, resources.gpuDrivenPrepassIndirect,
                                scene, deferred, true, "Forward Depth Prepass First Phase");
        addDepthPyramidMaxPasses(m_renderGraph, depth, hiZDepthPyramid);
        addGpuDrivenCullingPass(m_renderGraph, m_gpuDrivenPrepassSecond, resources.gpuDrivenPrepassSecondInput,
                                resources.gpuDrivenPrepassSecondBatches, resources.gpuDrivenPrepassSecondVisible,
                                resources.gpuDrivenPrepassSecondIndirect, resources.gpuDrivenPrepassSecondDrawRecords,
                                resources.gpuDrivenPrepassSecondCount, resources.hiZDepthPyramid,
                                resources.gpuDrivenPrepassIndirect, "GPU-Driven Prepass Retest Culling", true);
        addGpuDrivenPrepassPass(m_renderGraph, m_gpuDrivenPrepassSecond, normal, depth,
                                resources.gpuDrivenPrepassSecondIndirect, scene, deferred, false,
                                "Forward Depth Prepass Second Phase");
        addDepthPyramidMaxPasses(m_renderGraph, depth, hiZDepthPyramid);
    } else {
        addPrepassPass(m_renderGraph, normal, depth, scene, deferred);
        addDepthPyramidMaxPasses(m_renderGraph, depth, hiZDepthPyramid);
    }
    addDepthPyramidPasses(m_renderGraph, depth, depthPyramid);
    addGpuDrivenCullingPasses(m_renderGraph, resources);
    addObjectsMotionVectorsPass(m_renderGraph, motionVector, depth, scene);
    addCameraMotionVectorsPass(m_renderGraph, motionVector, depth, depthPyramid);
    addGpuLightListPasses(m_renderGraph, resources);
    if (deferred) {
        recordDeferredFrame(m_renderGraph, resources, scene, debugMode, materialDebug);
    } else {
        recordForwardFrame(m_renderGraph, resources, scene, debugMode, materialDebug);
    }
    addExternalVideoPass(m_renderGraph, resources);
    addExternalDynamicMeshPass(m_renderGraph, resources);
    addExternalTerrainSplatPass(m_renderGraph, resources);
    if ((debugMode == DebugDisplayMode::SSAOHistory && !resources.ssaoHistoryPrevious.valid()) ||
        (debugMode == DebugDisplayMode::SSRHistory && !resources.ssrHistoryPrevious.valid()) ||
        (debugMode == DebugDisplayMode::SSGIHistory && !resources.ssgiHistoryPrevious.valid()) ||
        (debugMode == DebugDisplayMode::SSRRaw && !resources.ssrRaw.valid()) ||
        (debugMode == DebugDisplayMode::SSGIRaw && !resources.ssgiRaw.valid())) {
        debugMode = DebugDisplayMode::None;
    }

    RenderGraphTextureHandle fogColor;
    const bool fogRequested =
        m_volumetricFogSettings.active() && m_frameSettings.isEnabled(FrameSettingsField::AtmosphericScattering) &&
        m_frameSettings.isEnabled(FrameSettingsField::Volumetrics) && m_pipelineSettings.supportVolumetrics;
    const bool fogAvailable =
fogRequested && (debugMode == DebugDisplayMode::None || isVolumetricFogDebug(debugMode)) &&
        color.valid() && depth.valid() &&
        resources.fullscreen.valid() && lightListProgram(shader::PassId::VolumetricFog).valid() &&
        m_shaderLibrary.program(shader::ProgramKey{shader::PassId::VolumetricFogComposite, 0, 0}).valid();
    m_volumetricFogActive = fogAvailable;
    m_volumetricFogSteps = fogAvailable ? m_volumetricFogSettings.stepCount : 0;
    if (fogAvailable) {
        fogColor = addVolumetricFogPass(m_renderGraph, resources, color, scene);
        m_volumetricFogActive = fogColor.valid();
        m_volumetricFogSteps = fogColor.valid() ? m_volumetricFogSettings.stepCount : 0;
        if (!fogColor.valid() && !m_volumetricFogLogged) {
            HBG_LOGW("volumetric fog: pass was not recorded");
            m_volumetricFogLogged = true;
        }
    } else if (fogRequested && debugMode == DebugDisplayMode::None && !m_volumetricFogLogged) {
        HBG_LOGW("volumetric fog: shader unavailable; skipping fog");
        m_volumetricFogLogged = true;
    }
    if (!fogColor.valid()) {
        m_volumetricFogWidth = 0;
        m_volumetricFogHeight = 0;
        m_volumetricFogTemporalActive = false;
        m_volumetricFogPunctualLights = 0;
        m_volumetricFogLocalVolumes = 0;
        m_volumetricFogLocalMasks = 0;
        m_fogHistoryValid = false;
        m_fogVBufferFilteredHistoryValid = false;
    }
    RenderGraphTextureHandle postProcessSource = fogColor.valid() ? fogColor : color;
    m_waterActive = false;
    const bool waterRequested = m_pipelineSettings.supportWater &&
                                m_frameSettings.isEnabled(FrameSettingsField::Water) &&
                                m_frameSettings.isEnabled(FrameSettingsField::Refraction) && scene.water.active() &&
                                debugMode == DebugDisplayMode::None;
    if (waterRequested) {
        const RenderGraphTextureHandle waterColor =
            addWaterAbsorptionPass(m_renderGraph, resources, postProcessSource, scene);
        m_waterActive = waterColor.valid();
        if (waterColor.valid()) {
            postProcessSource = waterColor;
        } else if (!m_waterWarningLogged) {
            HBG_LOGW("water absorption: pass was not recorded");
            m_waterWarningLogged = true;
        }
    }

    if (m_captureActive && m_probeCaptureKeepalive.valid()) {
        const RenderGraphTextureHandle keepalive =
            m_renderGraph.importTexture(m_probeCaptureKeepalive, "Probe Capture Keepalive");
        if (keepalive.valid()) {
            RenderGraphBuilder capture = m_renderGraph.addRasterPass("Probe Capture Source");
            capture.readTexture(postProcessSource);
            capture.setColorAttachment(keepalive);
            capture.setViewSize(1, 1);
            capture.allowCulling(false);
            capture.setRenderFunc([this, postProcessSource](RenderGraphContext& context) {
                m_captureColorTexture = context.texture(postProcessSource);
            });
        }
    }

    const auto postProcessStart = std::chrono::steady_clock::now();
    bool postProcessRecorded = false;
    RenderGraphTextureHandle presentationColor = postProcessSource;
    PostProcessOutput postProcessOutput{};
    if (debugMode == DebugDisplayMode::None || debugMode == DebugDisplayMode::Exposure ||
        debugMode == DebugDisplayMode::ColorGrading || debugMode == DebugDisplayMode::Bloom ||
        debugMode == DebugDisplayMode::TaaHistory || debugMode == DebugDisplayMode::Dof ||
        debugMode == DebugDisplayMode::Fxaa) {
        PostProcessInputs postProcessInputs;
        postProcessInputs.color = postProcessSource;
        postProcessInputs.fullscreen = resources.fullscreen;
        postProcessInputs.depth = depth;
        postProcessInputs.depthPyramid = depthPyramid;
        postProcessInputs.motionVectors = motionVector;
        postProcessInputs.normal = normal;
        postProcessInputs.stencil = depth;
        postProcessInputs.renderWidth = renderWidth;
        postProcessInputs.renderHeight = renderHeight;
        postProcessInputs.targetWidth = width;
        postProcessInputs.targetHeight = height;
        postProcessInputs.renderScale = m_renderScale;
        postProcessInputs.taaJitter = m_viewState.taaJitter();
        postProcessInputs.deltaSeconds = deltaTime;
        postProcessInputs.frameIndex = m_frameIndex;
        postProcessInputs.historyValid = m_viewState.historyValid();
        postProcessInputs.forceColorGradingLut = debugMode == DebugDisplayMode::ColorGrading;
        postProcessInputs.forceBloom = debugMode == DebugDisplayMode::Bloom;
        postProcessInputs.forceDof = debugMode == DebugDisplayMode::Dof;
        postProcessInputs.dofCocOnly = debugMode == DebugDisplayMode::Dof;
        postProcessInputs.hdrOutput = m_hdrOutputEnabled;
        postProcessInputs.paperWhiteNits = m_hdrPaperWhiteNits;
        postProcessInputs.maxLuminanceNits = m_hdrMaxLuminanceNits;
        postProcessInputs.hdrOverlay = m_hdrOverlay;
        postProcessOutput = m_postProcessChain.record(m_renderGraph, postProcessInputs);
        presentationColor = postProcessOutput.color;
        postProcessRecorded = true;
    }
    if (debugMode == DebugDisplayMode::Exposure && !m_postProcessChain.exposureActive()) {
        HBG_LOGW("exposure debug view requires Automatic or Histogram exposure");
        debugMode = DebugDisplayMode::None;
    }
    if (debugMode == DebugDisplayMode::ColorGrading && !m_postProcessChain.colorGradingLutTexture().valid()) {
        HBG_LOGW("color grading debug view requires an active color grading path");
        debugMode = DebugDisplayMode::None;
    }
    if (debugMode == DebugDisplayMode::Bloom && !postProcessOutput.bloomActive) {
        HBG_LOGW("bloom debug view requires bloom support and a renderable frame");
        debugMode = DebugDisplayMode::None;
    }
    if (debugMode == DebugDisplayMode::TaaHistory && !postProcessOutput.taaActive) {
        HBG_LOGW("TAA history debug view requires --aa=taa/--taa and a renderable frame");
        debugMode = DebugDisplayMode::None;
    }
    if (debugMode == DebugDisplayMode::Dof && !postProcessOutput.dofActive) {
        HBG_LOGW("DOF debug view requires a renderable frame with depth");
        debugMode = DebugDisplayMode::None;
    }
    if (debugMode == DebugDisplayMode::Fxaa && !postProcessOutput.fxaaActive) {
        HBG_LOGW("FXAA debug view requires --aa=fxaa/--fxaa and a renderable frame");
        debugMode = DebugDisplayMode::None;
    }

    addExternalDebugPass(m_renderGraph, resources, presentationColor);
    if (debugMode == DebugDisplayMode::None && (postProcessOutput.usedUber || postProcessOutput.requiresFinalCopy || m_hdrOutputEnabled)) {
        const bool viewportConfigured = m_backbufferViewportWidth != 0;
        const uint16_t viewportX = viewportConfigured ? m_backbufferViewportX : 0;
        const uint16_t viewportY = viewportConfigured ? m_backbufferViewportY : 0;
        const uint16_t viewportWidth = viewportConfigured ? m_backbufferViewportWidth : 0;
        const uint16_t viewportHeight = viewportConfigured ? m_backbufferViewportHeight : 0;
        if (!m_postProcessChain.addFinalPass(m_renderGraph, presentationColor, resources.fullscreen, width, height,
                                             m_backbufferTarget, viewportX, viewportY, viewportWidth,
                                             viewportHeight, m_backbufferViewportClear)) {
            HBG_LOGE("forward renderer: failed to add the Uber final pass");
        }
    } else {
        addPresentationPass(m_renderGraph, resources, presentationColor, debugMode, postProcessOutput.bloom,
                            postProcessOutput.taaHistory, postProcessOutput.dofCoc);
    }

    const bool postProcessWork = postProcessOutput.effectsActive || m_postProcessChain.exposureActive() ||
                                 postProcessOutput.usedUber || postProcessOutput.bloomActive ||
                                 postProcessOutput.taaActive || postProcessOutput.dofActive ||
                                 postProcessOutput.motionBlurActive || postProcessOutput.fxaaActive;
    if (postProcessRecorded && postProcessWork) {
        const auto postProcessEnd = std::chrono::steady_clock::now();
        m_postProcessWallTotalMs +=
            std::chrono::duration<double, std::milli>(postProcessEnd - postProcessStart).count();
        ++m_postProcessWallFrames;
    }

    gfx::Encoder encoder(*m_resources);
    bool graphExecuted = false;
    if (!m_renderGraph.execute(encoder, *m_resources)) {
        HBG_LOGE("forward renderer: render graph execution failed: {}", m_renderGraph.lastError());
    } else {
        graphExecuted = true;
        if (m_frameIndex == 0 || (m_postProcessChain.taaActive() && m_frameIndex == 1)) {
            const RenderGraphDiagnostics& diagnostics = m_renderGraph.diagnostics();
            HBG_LOGI("render graph: {} recorded, {} live, {} culled; transient textures={}, pooled={}, framebuffers={}",
                     diagnostics.recordedPasses, diagnostics.livePasses, diagnostics.culledPasses,
                     diagnostics.transientTextures, diagnostics.pooledTextures, diagnostics.framebuffers);
            HBG_LOGI("gpu light list: requested={} active={} fallback={} passes={} cpu_ms={:.3f} bounds={}x{} "
                     "bigTile={}x{} fptl={}x{}",
                     m_gpuLightListEnabled ? "true" : "false", m_gpuLightListActive ? "true" : "false",
                     m_gpuLightListEnabled && !m_gpuLightListActive ? "true" : "false", m_gpuLightListPasses,
                     m_lightListCpuMs, kMaxGpuLights * 2u, 1,
                     LightListBuilder::bigTileTextureWidthFor(renderWidth, m_lightListTextureCapacity),
                     LightListBuilder::bigTileTextureHeightFor(renderHeight),
                     LightListBuilder::textureWidthFor(renderWidth, m_lightListTextureCapacity),
                     LightListBuilder::textureHeightFor(renderHeight));
            HBG_LOGI("postprocess diagnostics: active={} compute={} history={} passes={} profile='{}' exposure={} "
                     "exposure_active={} exposure_applied={} exposure_history={} taa_active={} taa_history={} "
                     "taa_frames={} dof_active={} dof_coc={}x{} dof_taps={} fxaa_active={} "
                     "ssao_temporal={} ssao_history={} ssao_frames={} ssr_temporal={} ssr_history={} "
                     "ssr_frames={} ssgi_temporal={} ssgi_history={} ssgi_frames={}",
                     (m_postProcessChain.effectsActive() || m_postProcessChain.exposureActive()) ? "true" : "false",
                     m_postProcessChain.computeSupported() ? "true" : "false",
                     m_postProcessChain.historyValid() ? "true" : "false", m_postProcessChain.postProcessPassCount(),
                     m_postProcessChain.profile().name.c_str(), exposureModeName(m_postProcessSettings.exposureMode),
                     m_postProcessChain.exposureActive() ? "true" : "false",
                     m_postProcessChain.exposureApplied() ? "true" : "false",
                     m_postProcessChain.exposureHistoryValid() ? "true" : "false",
                     m_postProcessChain.taaActive() ? "true" : "false",
                     m_postProcessChain.taaHistoryValid() ? "true" : "false", m_postProcessChain.taaHistoryFrameCount(),
                     m_postProcessChain.dofActive() ? "true" : "false", m_postProcessChain.dofCocWidth(),
                     m_postProcessChain.dofCocHeight(), m_postProcessChain.dofTapCount(),
                     m_postProcessChain.fxaaActive() ? "true" : "false", m_ssaoTemporalActive ? "true" : "false",
                     m_ssaoHistoryValid ? "true" : "false", m_ssaoHistoryFrame, m_ssrTemporalActive ? "true" : "false",
                     m_ssrHistoryValid ? "true" : "false", m_ssrHistoryFrame, m_ssgiTemporalActive ? "true" : "false",
                     m_ssgiHistoryValid ? "true" : "false", m_ssgiHistoryFrame);
            if (deferred) {
                const char* separator = "";
                std::string order;
                for (const std::string& name : m_renderGraph.passNames()) {
                    order += separator;
                    order += name;
                    separator = " -> ";
                }
                HBG_LOGI("deferred pass order: {}", order);
                HBG_LOGI(
                    "deferred diagnostics: GBuffer MRT=5, advanced={}, depth={}, stencil={}, color={}; SSAO={} SSR={} "
                    "SSGI={} Decals={} Probes={} ({} selected/{} loaded); live passes={}, culled={}",
                    m_advancedLightingActive ? "true" : "false", gfx::textureFormatName(selectDepthFormat()),
                    selectDepthFormat() == gfx::TextureFormat::D24S8 ? "true" : "false",
                    gfx::textureFormatName(selectHdrFormat()),
                    m_frameSettings.isEnabled(FrameSettingsField::SSAO) && m_pipelineSettings.supportSSAO,
                    m_frameSettings.isEnabled(FrameSettingsField::SSR) && m_pipelineSettings.supportSSR,
                    m_frameSettings.isEnabled(FrameSettingsField::SSGI) && m_pipelineSettings.supportSSGI,
                    m_frameSettings.isEnabled(FrameSettingsField::Decals) && m_pipelineSettings.supportDecals,
                    m_frameSettings.isEnabled(FrameSettingsField::ReflectionProbe), m_probeManager.selectedCount(),
                    m_probeManager.loadedCount(), diagnostics.livePasses, diagnostics.culledPasses);
            }
        }
    }

    if (graphExecuted && m_captureActive && m_captureColorTexture.valid() && m_probeCaptureAtlas.valid()) {
        const uint16_t faceSize = static_cast<uint16_t>(kProbeCaptureFaceSize);
        const uint16_t x = static_cast<uint16_t>(m_captureFaceIndex * kProbeCaptureFaceSize);
        const bgfx::TextureHandle source = m_resources->native(m_captureColorTexture);
        const bgfx::TextureHandle destination = m_resources->native(m_probeCaptureAtlas);
        const bgfx::TextureHandle readback = m_resources->native(m_probeCaptureReadback);
        if (bgfx::isValid(source) && bgfx::isValid(destination)) {
            bgfx::blit(kProbeCaptureBlitView,
                       {.handle = destination, .x = x, .y = 0, .width = faceSize, .height = faceSize},
                       {.handle = source, .x = 0, .y = 0, .width = faceSize, .height = faceSize});
            if (bgfx::isValid(readback)) {
                bgfx::blit(kProbeCaptureBlitView,
                           {.handle = readback, .x = x, .y = 0, .width = faceSize, .height = faceSize},
                           {.handle = source, .x = 0, .y = 0, .width = faceSize, .height = faceSize});
            }
            bgfx::touch(kProbeCaptureBlitView);
        }
        m_captureColorTexture = {};
    }

    if (graphExecuted) {
        m_materialSystem.submitGpuDeformBoundsReadback();
        submitClusterStatsReadback();
        submitFogVBufferReadback(scene);
        submitVirtualTextureFeedbackReadback(renderWidth, renderHeight);
        submitStandardVirtualTextureFeedbackReadback();
        if (m_depthPyramidMaxComputeActive && m_hiZPyramidTextures[0].valid() && m_hiZPyramidTextures[1].valid()) {
            m_hiZPyramidIndex ^= 1u;
            m_hiZHistoryValid = true;
        } else {
            m_hiZHistoryValid = false;
        }
    }
    m_postProcessChain.endFrame();
    ++m_frameIndex;
}

void ForwardRenderer::shutdown(gfx::ResourceManager& resources) {
    m_valid = false;
    releaseProbeCaptureTargets();
    m_probeCaptureScheduled = false;
    m_probeCapturePending = false;
    m_probeCaptureRequests.clear();
    releaseVfx();
    m_volumetricFogActive = false;
    m_waterActive = false;
    m_waterWarningLogged = false;
    m_volumetricFogSteps = 0;
    m_volumetricFogWidth = 0;
    m_volumetricFogHeight = 0;
    m_volumetricFogTemporalActive = false;
    m_volumetricFogPunctualLights = 0;
    m_volumetricFogLocalVolumes = 0;
    m_volumetricFogLocalMasks = 0;
    releaseVolumetricFogHistory();
    releaseVolumetricFogVBuffer();
    releaseLocalFogMaskTextures(resources);
    releaseWaterFoamTexture(resources);
    releaseWaterFoamMaskTexture(resources);
    releaseWaterMaskTexture(resources);
    releaseWaterLargeCurrentTexture(resources);
    if (m_vtFeedbackReadbackPending) {
        for (uint32_t attempt = 0; attempt < 4 && m_vtFeedbackReadbackPending; ++attempt) {
            bgfx::frame();
            m_vtFeedbackReadbackPending =
                std::all_of(m_vtFeedbackReadbackData.begin(), m_vtFeedbackReadbackData.end(),
                            [](uint8_t value) { return value == 0xcdu; });
        }
    }
    releaseVirtualTextureFeedback();
    releaseStandardVirtualTextureFeedback();
    m_virtualTextureCache.shutdown(resources);
    m_renderGraph.shutdown(resources);
    m_postProcessChain.shutdown(resources);
    releaseGBufferTextures();
    releaseDecalTextures();
    releaseLitVariantTileResources();
    releaseShadowGpuBuffers();
    releaseGpuDrivenDrawData(m_gpuDrivenForward);
    releaseGpuDrivenDrawData(m_gpuDrivenGbuffer);
    releaseGpuDrivenDrawData(m_gpuDrivenTransparent);
    releaseGpuDrivenDrawData(m_gpuDrivenPrepass);
    releaseGpuDrivenDrawData(m_gpuDrivenPrepassSecond);
    releaseGpuDrivenHiZTextures();
    m_lightmapSet.destroy(resources);
    if (m_lightmapSampler.valid()) {
        resources.destroyUniform(m_lightmapSampler);
        m_lightmapSampler = {};
    }
    if (m_vtPageTableSampler.valid()) {
        resources.destroyUniform(m_vtPageTableSampler);
        m_vtPageTableSampler = {};
    }
    m_shaderLibrary.shutdown(resources);
    m_graphMaterialSystem.shutdown(resources);
    m_materialSystem.shutdown(resources);
    m_shadowManager.shutdown(resources);
    m_skyManager.shutdown(resources);
    m_probeManager.shutdown(resources);

    if (m_environmentFallback.valid()) {
        resources.destroyTexture(m_environmentFallback);
        m_environmentFallback = {};
    }
    if (m_environmentSampler.valid()) {
        resources.destroyUniform(m_environmentSampler);
        m_environmentSampler = {};
    }
    if (m_probeArraySampler.valid()) {
        resources.destroyUniform(m_probeArraySampler);
        m_probeArraySampler = {};
    }
    if (m_probeCaptureAtlasSampler.valid()) {
        resources.destroyUniform(m_probeCaptureAtlasSampler);
        m_probeCaptureAtlasSampler = {};
    }
    if (m_probeConvolveParams.valid()) {
        resources.destroyUniform(m_probeConvolveParams);
        m_probeConvolveParams = {};
    }
    if (m_probeConvolveInfo.valid()) {
        resources.destroyUniform(m_probeConvolveInfo);
        m_probeConvolveInfo = {};
    }
    if (m_cookieAtlasSampler.valid()) {
        resources.destroyUniform(m_cookieAtlasSampler);
        m_cookieAtlasSampler = {};
    }
    if (m_probeArrayFallback.valid()) {
        resources.destroyTexture(m_probeArrayFallback);
        m_probeArrayFallback = {};
    }
    if (m_cookieAtlasTexture.valid()) {
        resources.destroyTexture(m_cookieAtlasTexture);
        m_cookieAtlasTexture = {};
    }
    m_cookieAtlasUploaded = false;
    if (m_cookieAtlasFallback.valid()) {
        resources.destroyTexture(m_cookieAtlasFallback);
        m_cookieAtlasFallback = {};
    }
    releaseSsaoHistory();
    releaseSsrHistory();
    releaseSsgiHistory();
    if (m_ssaoFallback.valid()) {
        resources.destroyTexture(m_ssaoFallback);
        m_ssaoFallback = {};
    }
    if (m_bakedIndirectFallback.valid()) {
        resources.destroyTexture(m_bakedIndirectFallback);
        m_bakedIndirectFallback = {};
    }
    if (m_contactShadowFallback.valid()) {
        resources.destroyTexture(m_contactShadowFallback);
        m_contactShadowFallback = {};
    }
    if (m_ssaoSampler.valid()) {
        resources.destroyUniform(m_ssaoSampler);
        m_ssaoSampler = {};
    }
    if (m_bakedIndirectSampler.valid()) {
        resources.destroyUniform(m_bakedIndirectSampler);
        m_bakedIndirectSampler = {};
    }
    if (m_refractionSourceDepthSampler.valid()) {
        resources.destroyUniform(m_refractionSourceDepthSampler);
        m_refractionSourceDepthSampler = {};
    }
    if (m_refractionPreColorSampler.valid()) {
        resources.destroyUniform(m_refractionPreColorSampler);
        m_refractionPreColorSampler = {};
    }
    if (m_bakedGICompositeModeUniform.valid()) {
        resources.destroyUniform(m_bakedGICompositeModeUniform);
        m_bakedGICompositeModeUniform = {};
    }
    if (m_waterParamsUniform.valid()) {
        resources.destroyUniform(m_waterParamsUniform);
        m_waterParamsUniform = {};
    }
    if (m_waterExtinctionUniform.valid()) {
        resources.destroyUniform(m_waterExtinctionUniform);
        m_waterExtinctionUniform = {};
    }
    if (m_waterScatteringUniform.valid()) {
        resources.destroyUniform(m_waterScatteringUniform);
        m_waterScatteringUniform = {};
    }
    if (m_waterSurfaceUniform.valid()) {
        resources.destroyUniform(m_waterSurfaceUniform);
        m_waterSurfaceUniform = {};
    }
    if (m_waterSurfaceColorUniform.valid()) {
        resources.destroyUniform(m_waterSurfaceColorUniform);
        m_waterSurfaceColorUniform = {};
    }
    if (m_waterSurfaceWaveUniform.valid()) {
        resources.destroyUniform(m_waterSurfaceWaveUniform);
        m_waterSurfaceWaveUniform = {};
    }
    if (m_waterSurfaceRefractionUniform.valid()) {
        resources.destroyUniform(m_waterSurfaceRefractionUniform);
        m_waterSurfaceRefractionUniform = {};
    }
    if (m_waterSurfaceFadeUniform.valid()) {
        resources.destroyUniform(m_waterSurfaceFadeUniform);
        m_waterSurfaceFadeUniform = {};
    }
    if (m_waterWindUniform.valid()) {
        resources.destroyUniform(m_waterWindUniform);
        m_waterWindUniform = {};
    }
    if (m_waterCausticsUniform.valid()) {
        resources.destroyUniform(m_waterCausticsUniform);
        m_waterCausticsUniform = {};
    }
    if (m_waterFoamUniform.valid()) {
        resources.destroyUniform(m_waterFoamUniform);
        m_waterFoamUniform = {};
    }
    if (m_waterFoamColorUniform.valid()) {
        resources.destroyUniform(m_waterFoamColorUniform);
        m_waterFoamColorUniform = {};
    }
    if (m_waterFoam2Uniform.valid()) {
        resources.destroyUniform(m_waterFoam2Uniform);
        m_waterFoam2Uniform = {};
    }
    if (m_waterFoamSampler.valid()) {
        resources.destroyUniform(m_waterFoamSampler);
        m_waterFoamSampler = {};
    }
    if (m_waterFoamFallback.valid()) {
        resources.destroyTexture(m_waterFoamFallback);
        m_waterFoamFallback = {};
    }
    if (m_waterFoamMaskUniform.valid()) {
        resources.destroyUniform(m_waterFoamMaskUniform);
        m_waterFoamMaskUniform = {};
    }
    if (m_waterFoamMaskSampler.valid()) {
        resources.destroyUniform(m_waterFoamMaskSampler);
        m_waterFoamMaskSampler = {};
    }
    if (m_waterFoamMaskFallback.valid()) {
        resources.destroyTexture(m_waterFoamMaskFallback);
        m_waterFoamMaskFallback = {};
    }
    if (m_waterMaskUniform.valid()) {
        resources.destroyUniform(m_waterMaskUniform);
        m_waterMaskUniform = {};
    }
    if (m_waterMaskRemapUniform.valid()) {
        resources.destroyUniform(m_waterMaskRemapUniform);
        m_waterMaskRemapUniform = {};
    }
    if (m_waterMaskSampler.valid()) {
        resources.destroyUniform(m_waterMaskSampler);
        m_waterMaskSampler = {};
    }
    if (m_waterMaskFallback.valid()) {
        resources.destroyTexture(m_waterMaskFallback);
        m_waterMaskFallback = {};
    }
    if (m_waterLargeCurrentUniform.valid()) {
        resources.destroyUniform(m_waterLargeCurrentUniform);
        m_waterLargeCurrentUniform = {};
    }
    if (m_waterLargeCurrentParamsUniform.valid()) {
        resources.destroyUniform(m_waterLargeCurrentParamsUniform);
        m_waterLargeCurrentParamsUniform = {};
    }
    if (m_waterLargeCurrentSampler.valid()) {
        resources.destroyUniform(m_waterLargeCurrentSampler);
        m_waterLargeCurrentSampler = {};
    }
    if (m_waterLargeCurrentFallback.valid()) {
        resources.destroyTexture(m_waterLargeCurrentFallback);
        m_waterLargeCurrentFallback = {};
    }
    if (m_waterRipplesCurrentUniform.valid()) {
        resources.destroyUniform(m_waterRipplesCurrentUniform);
        m_waterRipplesCurrentUniform = {};
    }
    if (m_waterRipplesCurrentParamsUniform.valid()) {
        resources.destroyUniform(m_waterRipplesCurrentParamsUniform);
        m_waterRipplesCurrentParamsUniform = {};
    }
    if (m_waterRipplesCurrentSampler.valid()) {
        resources.destroyUniform(m_waterRipplesCurrentSampler);
        m_waterRipplesCurrentSampler = {};
    }
    releaseWaterRipplesCurrentTexture(resources);
    if (m_waterCurrentUniform.valid()) {
        resources.destroyUniform(m_waterCurrentUniform);
        m_waterCurrentUniform = {};
    }
    if (m_waterCurrentDecalUniform.valid()) {
        resources.destroyUniform(m_waterCurrentDecalUniform);
        m_waterCurrentDecalUniform = {};
    }
    if (m_waterBandsUniform.valid()) {
        resources.destroyUniform(m_waterBandsUniform);
        m_waterBandsUniform = {};
    }
    if (m_waterBandFadeUniform.valid()) {
        resources.destroyUniform(m_waterBandFadeUniform);
        m_waterBandFadeUniform = {};
    }
    if (m_waterBandFade2Uniform.valid()) {
        resources.destroyUniform(m_waterBandFade2Uniform);
        m_waterBandFade2Uniform = {};
    }
    if (m_contactShadowSampler.valid()) {
        resources.destroyUniform(m_contactShadowSampler);
        m_contactShadowSampler = {};
    }
    if (m_ssaoInputSampler.valid()) {
        resources.destroyUniform(m_ssaoInputSampler);
        m_ssaoInputSampler = {};
    }
    if (m_ssaoHistorySampler.valid()) {
        resources.destroyUniform(m_ssaoHistorySampler);
        m_ssaoHistorySampler = {};
    }
    if (m_ssrSampler.valid()) {
        resources.destroyUniform(m_ssrSampler);
        m_ssrSampler = {};
    }
    if (m_ssrHistorySampler.valid()) {
        resources.destroyUniform(m_ssrHistorySampler);
        m_ssrHistorySampler = {};
    }
    if (m_ssgiSampler.valid()) {
        resources.destroyUniform(m_ssgiSampler);
        m_ssgiSampler = {};
    }
    if (m_ssgiRawSampler.valid()) {
        resources.destroyUniform(m_ssgiRawSampler);
        m_ssgiRawSampler = {};
    }
    if (m_ssgiHistorySampler.valid()) {
        resources.destroyUniform(m_ssgiHistorySampler);
        m_ssgiHistorySampler = {};
    }
    if (m_ssgiHistoryDepthSampler.valid()) {
        resources.destroyUniform(m_ssgiHistoryDepthSampler);
        m_ssgiHistoryDepthSampler = {};
    }
    if (m_ssgiHistoryNormalSampler.valid()) {
        resources.destroyUniform(m_ssgiHistoryNormalSampler);
        m_ssgiHistoryNormalSampler = {};
    }
    if (m_lightDataTexture.valid()) {
        resources.destroyTexture(m_lightDataTexture);
        m_lightDataTexture = {};
    }
    if (m_lightDataSampler.valid()) {
        resources.destroyUniform(m_lightDataSampler);
        m_lightDataSampler = {};
    }
    releaseLightListTexture();
    releaseLightBigTileTexture();
    releaseClusterLightListTextures();
    releaseClusterStatsReadbackTexture();
    releaseLightListBuffers();
    m_clusterStatsReadbackPending = false;
    m_clusterStatsReadbackRequested = false;
    m_clusterStatsReadbackFrame = 0;
    m_clusterStatsReferenceValid = false;
    if (m_lightScreenBoundsTexture.valid()) {
        resources.destroyTexture(m_lightScreenBoundsTexture);
        m_lightScreenBoundsTexture = {};
    }
    if (m_lightViewRowsTexture.valid()) {
        resources.destroyTexture(m_lightViewRowsTexture);
        m_lightViewRowsTexture = {};
    }
    if (m_lightListSampler.valid()) {
        resources.destroyUniform(m_lightListSampler);
        m_lightListSampler = {};
    }
    if (m_lightScreenBoundsSampler.valid()) {
        resources.destroyUniform(m_lightScreenBoundsSampler);
        m_lightScreenBoundsSampler = {};
    }
    if (m_lightBigTileSampler.valid()) {
        resources.destroyUniform(m_lightBigTileSampler);
        m_lightBigTileSampler = {};
    }
    if (m_lightViewRowsSampler.valid()) {
        resources.destroyUniform(m_lightViewRowsSampler);
        m_lightViewRowsSampler = {};
    }
    if (m_shadowSampler.valid()) {
        resources.destroyUniform(m_shadowSampler);
        m_shadowSampler = {};
    }
    if (m_shadowPunctualSampler.valid()) {
        resources.destroyUniform(m_shadowPunctualSampler);
        m_shadowPunctualSampler = {};
    }
    if (m_shadowPointSampler.valid()) {
        resources.destroyUniform(m_shadowPointSampler);
        m_shadowPointSampler = {};
    }
    if (m_shadowPointPunctualSampler.valid()) {
        resources.destroyUniform(m_shadowPointPunctualSampler);
        m_shadowPointPunctualSampler = {};
    }
    if (m_shadowCopySampler.valid()) {
        resources.destroyUniform(m_shadowCopySampler);
        m_shadowCopySampler = {};
    }
    if (m_shadowCopyParamsUniform.valid()) {
        resources.destroyUniform(m_shadowCopyParamsUniform);
        m_shadowCopyParamsUniform = {};
    }
    if (m_shadowMomentSlotUniform.valid()) {
        resources.destroyUniform(m_shadowMomentSlotUniform);
        m_shadowMomentSlotUniform = {};
    }
    if (m_shadowMomentParamsUniform.valid()) {
        resources.destroyUniform(m_shadowMomentParamsUniform);
        m_shadowMomentParamsUniform = {};
    }
    if (m_skinParamsUniform.valid()) {
        resources.destroyUniform(m_skinParamsUniform);
        m_skinParamsUniform = {};
    }
    if (m_deformBoundsParamsUniform.valid()) {
        resources.destroyUniform(m_deformBoundsParamsUniform);
        m_deformBoundsParamsUniform = {};
    }
    if (m_gpuDrivenParamsUniform.valid()) {
        resources.destroyUniform(m_gpuDrivenParamsUniform);
        m_gpuDrivenParamsUniform = {};
    }
    if (m_gpuDrivenCullModeUniform.valid()) {
        resources.destroyUniform(m_gpuDrivenCullModeUniform);
        m_gpuDrivenCullModeUniform = {};
    }
    if (m_gpuSortParamsUniform.valid()) {
        resources.destroyUniform(m_gpuSortParamsUniform);
        m_gpuSortParamsUniform = {};
    }
    if (m_bindlessMaterialUniform.valid()) {
        resources.destroyUniform(m_bindlessMaterialUniform);
        m_bindlessMaterialUniform = {};
    }
    if (m_shadowMomentDepthSampler.valid()) {
        resources.destroyUniform(m_shadowMomentDepthSampler);
        m_shadowMomentDepthSampler = {};
    }
    if (m_shadowMomentSampler.valid()) {
        resources.destroyUniform(m_shadowMomentSampler);
        m_shadowMomentSampler = {};
    }
    if (m_shadowMomentSatFallback.valid()) {
        resources.destroyTexture(m_shadowMomentSatFallback);
        m_shadowMomentSatFallback = {};
    }
    if (m_depthSourceSampler.valid()) {
        resources.destroyUniform(m_depthSourceSampler);
        m_depthSourceSampler = {};
    }
    for (gfx::UniformHandle& sampler : m_spriteSecondarySamplers) {
        if (sampler.valid()) {
            resources.destroyUniform(sampler);
            sampler = {};
        }
    }
    if (m_normalSampler.valid()) {
        resources.destroyUniform(m_normalSampler);
        m_normalSampler = {};
    }
    if (m_motionVectorSampler.valid()) {
        resources.destroyUniform(m_motionVectorSampler);
        m_motionVectorSampler = {};
    }
    if (m_depthPyramidSampler.valid()) {
        resources.destroyUniform(m_depthPyramidSampler);
        m_depthPyramidSampler = {};
    }
    if (m_depthDebugSampler.valid()) {
        resources.destroyUniform(m_depthDebugSampler);
        m_depthDebugSampler = {};
    }
    if (m_shadowAtlasSampler.valid()) {
        resources.destroyUniform(m_shadowAtlasSampler);
        m_shadowAtlasSampler = {};
    }
    if (m_fogSourceSampler.valid()) {
        resources.destroyUniform(m_fogSourceSampler);
        m_fogSourceSampler = {};
    }
    if (m_fogHistorySampler.valid()) {
        resources.destroyUniform(m_fogHistorySampler);
        m_fogHistorySampler = {};
    }
    if (m_fogVBufferSampler.valid()) {
        resources.destroyUniform(m_fogVBufferSampler);
        m_fogVBufferSampler = {};
    }
    if (m_fogVBufferDensitySampler.valid()) {
        resources.destroyUniform(m_fogVBufferDensitySampler);
        m_fogVBufferDensitySampler = {};
    }
    if (m_fogVBufferLightCountSampler.valid()) {
        resources.destroyUniform(m_fogVBufferLightCountSampler);
        m_fogVBufferLightCountSampler = {};
    }
    if (m_fogVBufferHistorySampler.valid()) {
        resources.destroyUniform(m_fogVBufferHistorySampler);
        m_fogVBufferHistorySampler = {};
    }
    if (m_fogVBufferSurfaceSampler.valid()) {
        resources.destroyUniform(m_fogVBufferSurfaceSampler);
        m_fogVBufferSurfaceSampler = {};
    }
    if (m_fogVBufferSurfaceHistorySampler.valid()) {
        resources.destroyUniform(m_fogVBufferSurfaceHistorySampler);
        m_fogVBufferSurfaceHistorySampler = {};
    }
    if (m_fogLowResSampler.valid()) {
        resources.destroyUniform(m_fogLowResSampler);
        m_fogLowResSampler = {};
    }
    if (m_planarColorUniform.valid()) {
        resources.destroyUniform(m_planarColorUniform);
        m_planarColorUniform = {};
    }
    if (m_planarParamsUniform.valid()) {
        resources.destroyUniform(m_planarParamsUniform);
        m_planarParamsUniform = {};
    }
    if (m_planarPointUniform.valid()) {
        resources.destroyUniform(m_planarPointUniform);
        m_planarPointUniform = {};
    }
    if (m_planarPositionUniform.valid()) {
        resources.destroyUniform(m_planarPositionUniform);
        m_planarPositionUniform = {};
    }
    if (m_planarNormalParamsUniform.valid()) {
        resources.destroyUniform(m_planarNormalParamsUniform);
        m_planarNormalParamsUniform = {};
    }
    if (m_planarNormalSampler.valid()) {
        resources.destroyUniform(m_planarNormalSampler);
        m_planarNormalSampler = {};
    }
    if (m_planarCookieUniform.valid()) {
        resources.destroyUniform(m_planarCookieUniform);
        m_planarCookieUniform = {};
    }
    if (m_planarCookieParamsUniform.valid()) {
        resources.destroyUniform(m_planarCookieParamsUniform);
        m_planarCookieParamsUniform = {};
    }
    if (m_planarCookieSampler.valid()) {
        resources.destroyUniform(m_planarCookieSampler);
        m_planarCookieSampler = {};
    }
    if (m_planarShadowParamsUniform.valid()) {
        resources.destroyUniform(m_planarShadowParamsUniform);
        m_planarShadowParamsUniform = {};
    }
    if (m_planarShadowSampler.valid()) {
        resources.destroyUniform(m_planarShadowSampler);
        m_planarShadowSampler = {};
    }
    if (m_planarModelUniform.valid()) {
        resources.destroyUniform(m_planarModelUniform);
        m_planarModelUniform = {};
    }
    if (m_planarWorldToLightUniform.valid()) {
        resources.destroyUniform(m_planarWorldToLightUniform);
        m_planarWorldToLightUniform = {};
    }
    for (gfx::UniformHandle& sampler : m_planarStyleSamplers) {
        if (sampler.valid()) {
            resources.destroyUniform(sampler);
        }
        sampler = {};
    }
    for (gfx::UniformHandle& uniform : m_planarStyleUniforms) {
        if (uniform.valid()) {
            resources.destroyUniform(uniform);
        }
        uniform = {};
    }
    for (gfx::UniformHandle& sampler : m_fogMaskSamplers) {
        if (sampler.valid()) {
            resources.destroyUniform(sampler);
        }
        sampler = {};
    }
    for (gfx::UniformHandle& sampler : m_gbufferSamplers) {
        if (sampler.valid()) {
            resources.destroyUniform(sampler);
        }
        sampler = {};
    }
    for (gfx::TextureHandle& texture : m_decalFallbackTextures) {
        if (texture.valid()) {
            resources.destroyTexture(texture);
        }
        texture = {};
    }
    for (gfx::UniformHandle& sampler : m_decalSamplers) {
        if (sampler.valid()) {
            resources.destroyUniform(sampler);
        }
        sampler = {};
    }
    if (m_decalAlbedoSampler.valid()) {
        resources.destroyUniform(m_decalAlbedoSampler);
        m_decalAlbedoSampler = {};
    }
    if (m_decalNormalSampler.valid()) {
        resources.destroyUniform(m_decalNormalSampler);
        m_decalNormalSampler = {};
    }
    if (m_decalMaskSampler.valid()) {
        resources.destroyUniform(m_decalMaskSampler);
        m_decalMaskSampler = {};
    }
    if (m_fullscreenVertexBuffer.valid()) {
        resources.destroyBuffer(m_fullscreenVertexBuffer);
        m_fullscreenVertexBuffer = {};
    }
    if (m_hdrSampler.valid()) {
        resources.destroyUniform(m_hdrSampler);
        m_hdrSampler = {};
    }

    m_globalBinder.shutdown(resources);
    m_passBinder.shutdown(resources);
    m_clusterBinder.shutdown(resources);
    m_ssaoBinder.shutdown(resources);
    m_ssrBinder.shutdown(resources);
    m_ssgiBinder.shutdown(resources);
    m_decalBinder.shutdown(resources);
    m_materialBinder.shutdown(resources);
    m_objectBinder.shutdown(resources);
    m_prepassBinder.shutdown(resources);
    m_environmentBinder.shutdown(resources);
    m_probeBinder.shutdown(resources);
    m_debugBinder.shutdown(resources);
    m_fogBinder.shutdown(resources);
    m_contactBinder.shutdown(resources);
    m_virtualTextureBinder.shutdown(resources);
    m_opaqueDrawList.clear();
    m_forwardOpaqueDrawList.clear();
    m_bakedGIDrawList.clear();
    m_transparentDrawList.clear();
    m_transparentPreRefractionDrawList.clear();
    m_transparentRefractionDrawList.clear();
    m_transparentBackfaceDrawList.clear();
    m_shadowDrawList.clear();
    m_shadowStaticDrawList.clear();
    m_shadowDynamicDrawList.clear();
    m_prepassDrawList.clear();
    m_motionVectorDrawList.clear();
    m_transparentDepthPrepassDrawList.clear();
    m_transparentPreRefractionDepthPrepassDrawList.clear();
    m_transparentRefractionDepthPrepassDrawList.clear();
    m_transparentMotionVectorDrawList.clear();
    m_wireframeDrawList.clear();
    m_resources = nullptr;
}

} // namespace hbg::render
