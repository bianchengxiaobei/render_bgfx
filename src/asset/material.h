#pragma once

#include "asset/texture_sampler.h"
#include "core/math.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace hbg::asset {

constexpr int kRenderQueueOpaque = 2000;
constexpr int kRenderQueueAlphaTest = 2450;
constexpr int kRenderQueueTransparent = 3000;

enum class AlphaMode : uint8_t { Opaque, Mask, Blend };
enum class MaterialType : uint8_t { Lit, Unlit };

enum MaterialFeature : uint32_t {
    MaterialFeatureNone = 0,
    MaterialFeatureClearCoat = 1u << 0,
    MaterialFeatureTransmission = 1u << 1,
    MaterialFeatureIor = 1u << 2,
    MaterialFeatureIridescence = 1u << 3,
    MaterialFeatureAnisotropy = 1u << 4,
    MaterialFeatureEmissiveStrength = 1u << 5,
    MaterialFeatureSubsurface = 1u << 6,
};

struct TextureRef {
    int imageIndex = -1;
    int uvSet = 0;
    TextureSampler sampler;

    bool valid() const { return imageIndex >= 0; }
};

struct GraphGradientKey {
    float time = 0.0f;
    std::array<float, 4> color{};
};

struct GraphPropertyOverride {
    std::string refName;
    std::array<float, 16> values{};
    uint8_t count = 0;
    std::vector<GraphGradientKey> gradientKeys;
};

struct GraphTextureOverride {
    std::string refName;
    TextureRef texture;
    std::vector<int> imageIndices;
};

struct GraphKeywordOverride {
    std::string refName;
    std::string value;
};

struct Material {
    std::string name;
    MaterialType type = MaterialType::Lit;
    AlphaMode alphaMode = AlphaMode::Opaque;
    bool doubleSided = false;
    bool transparentBackface = false;
    bool distortionEnabled = false;
    bool distortionOnly = false;
    bool distortionDepthTest = true;
    int distortionBlendMode = 0;
    uint32_t features = MaterialFeatureNone;
    int renderQueue = kRenderQueueOpaque;

    Vec4 baseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    float metallic = 1.0f;
    float roughness = 1.0f;
    Vec3 emissiveFactor{0.0f, 0.0f, 0.0f};
    float emissiveStrength = 1.0f;
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    float alphaCutoff = 0.5f;

    TextureRef baseColorTexture;
    TextureRef metallicRoughnessTexture;
    TextureRef normalTexture;
    TextureRef occlusionTexture;
    TextureRef emissiveTexture;
    TextureRef distortionTexture;
    // Index into RenderScene::virtualTextures. -1 keeps the standard texture
    // path; >= 0 selects the dedicated virtual-texture forward pass.
    int virtualTexture = -1;

    std::string diffusionProfile;
    bool maskMapPacked = true;

    std::filesystem::path graphShader;
    std::vector<GraphPropertyOverride> graphProperties;
    std::vector<GraphTextureOverride> graphTextures;
    std::vector<GraphKeywordOverride> graphKeywords;

    bool hasGraphShader() const { return !graphShader.empty(); }

    float clearCoat = 0.0f;
    float clearCoatRoughness = 0.03f;
    float clearCoatNormalScale = 1.0f;
    float transmission = 0.0f;
    float thickness = 0.0f;
    float ior = 1.5f;
    float iridescence = 0.0f;
    float iridescenceIor = 1.3f;
    float iridescenceThickness = 0.0f;
    float anisotropy = 0.0f;
    float anisotropyRotation = 0.0f;
    float subsurfaceMask = 0.0f;
    float distortionScale = 1.0f;
    float distortionVectorScale = 2.0f;
    float distortionVectorBias = -1.0f;
    float distortionBlurScale = 1.0f;
    float distortionBlurRemapMin = 0.0f;
    float distortionBlurRemapMax = 1.0f;
};

struct MaterialKey {
    uint32_t type = 0;
    uint32_t alphaMode = 0;
    uint32_t features = 0;
    bool doubleSided = false;
    bool transparentBackface = false;
    bool distortionEnabled = false;
    bool distortionOnly = false;
    bool distortionDepthTest = true;
    int distortionBlendMode = 0;
    int renderQueue = 0;
    Vec4 baseColorFactor;
    float metallic = 0.0f;
    float roughness = 0.0f;
    Vec3 emissiveFactor;
    float emissiveStrength = 0.0f;
    float normalScale = 0.0f;
    float occlusionStrength = 0.0f;
    float alphaCutoff = 0.0f;
    float clearCoat = 0.0f;
    float clearCoatRoughness = 0.0f;
    float clearCoatNormalScale = 0.0f;
    float transmission = 0.0f;
    float thickness = 0.0f;
    float ior = 0.0f;
    float iridescence = 0.0f;
    float iridescenceIor = 0.0f;
    float iridescenceThickness = 0.0f;
    float anisotropy = 0.0f;
    float anisotropyRotation = 0.0f;
    float subsurfaceMask = 0.0f;
    float distortionScale = 0.0f;
    float distortionVectorScale = 0.0f;
    float distortionVectorBias = 0.0f;
    float distortionBlurScale = 0.0f;
    float distortionBlurRemapMin = 0.0f;
    float distortionBlurRemapMax = 0.0f;
    int distortionImage = -1;
    int distortionUv = 0;
    int virtualTexture = -1;
    int baseColorImage = -1;
    int baseColorUv = 0;
    int metallicRoughnessImage = -1;
    int metallicRoughnessUv = 0;
    int normalImage = -1;
    int normalUv = 0;
    int occlusionImage = -1;
    int occlusionUv = 0;
    int emissiveImage = -1;
    int emissiveUv = 0;
    uint32_t baseColorSampler = 0;
    uint32_t metallicRoughnessSampler = 0;
    uint32_t normalSampler = 0;
    uint32_t occlusionSampler = 0;
    uint32_t emissiveSampler = 0;
    uint32_t distortionSampler = 0;

    bool operator==(const MaterialKey&) const = default;
};

struct MaterialKeyHash {
    std::size_t operator()(const MaterialKey& key) const;
};

MaterialKey makeMaterialKey(const Material& material);

} // namespace hbg::asset
