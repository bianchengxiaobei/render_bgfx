#pragma once

#include "asset/animation.h"
#include "asset/material.h"
#include "asset/mesh.h"
#include "asset/texture_loader.h"
#include "core/bounds.h"
#include "core/math.h"
#include "render/atmosphere/local_fog_volume.h"
#include "render/pipeline/frame_settings.h"
#include "render/scene/decal.h"
#include "render/scene/light.h"
#include "render/scene/planar_light.h"
#include "render/scene/reflection_probe.h"
#include "render/scene/render_object.h"
#include "render/scene/scene_sky.h"
#include "render/scene/sprite.h"
#include "render/scene/virtual_texture.h"
#include "render/water/water_settings.h"
#include "render/volume/volume.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace hbg::render {

struct LightmapAtlasSource {
    std::string file;
    uint32_t size = 0;
    uint32_t layers = 3;
    std::string format = "rgba16f";
};

struct Camera {
    enum class Projection : uint8_t { Perspective, Orthographic };

    std::string name;
    int nodeIndex = -1;
    Projection projection = Projection::Perspective;
    Mat4 world = Mat4::identity();
    float yfov = 1.0471975512f;
    float aspect = 1.7777778f;
    float nearClip = 0.1f;
    float farClip = 1000.0f;
    float xmag = 1.0f;
    float ymag = 1.0f;
    Vec4 clearColor{0.0627f, 0.0627f, 0.0941f, 1.0f};
    std::uint32_t cullingMask = 0xffffffffu;
    bool hasCustomFrameSettings = false;
    FrameSettings frameSettings;
    FrameSettingsOverrideMask frameSettingsMask;
};

enum class VfxPropertyKind : uint8_t {
    Float,
    Vector2,
    Vector3,
    Vector4,
    Color,
};

struct VfxPropertyValue {
    std::string name;
    VfxPropertyKind kind = VfxPropertyKind::Float;
    std::array<float, 4> values{};
};

struct VfxFogSettings {
    bool enabled = false;
    Vec3 albedo{1.0f, 1.0f, 1.0f};
    float meanFreePath = 10.0f;
    float edgeFade = 0.2f;
    LocalFogFalloff falloff = LocalFogFalloff::Linear;
    float boundsPadding = 0.25f;
    float distanceFadeStart = 10000.0f;
    float distanceFadeEnd = 10000.0f;
};

void sanitizeVfxFogSettings(VfxFogSettings& settings);
bool sameVfxFogSettings(const VfxFogSettings& left, const VfxFogSettings& right);
LocalFogVolume makeVfxFogVolume(const VfxFogSettings& settings, const Bounds& bounds);

struct VfxInstance {
    std::string name;
    std::filesystem::path asset;
    Vec3 position{};
    Vec3 rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    bool hasWorldTransform = false;
    Mat4 worldTransform = Mat4::identity();
    bool enabled = true;
    bool playOnAwake = true;
    float playRate = 1.0f;
    uint32_t randomSeed = 0;
    std::vector<VfxPropertyValue> properties;
    VfxFogSettings fog;
};

Mat4 vfxInstanceWorld(const VfxInstance& instance);

bool applyCameraFrameSettingsOverrides(std::vector<Camera>& cameras,
                                       const std::vector<FrameSettingsCameraOverride>& overrides,
                                       std::string* error = nullptr);

struct RenderScene {
    std::string sourcePath;
    std::vector<asset::Mesh> meshes;
    std::vector<std::uint64_t> meshIds;
    std::vector<asset::Material> materials;
    std::vector<std::uint64_t> materialIds;
    std::vector<asset::ImageAsset> images;
    std::vector<std::uint64_t> imageIds;
    std::vector<VirtualTexture> virtualTextures;
    std::vector<std::uint64_t> imageRevisions;
    std::vector<RenderObject> objects;
    std::vector<Sprite> sprites;
    std::array<PlanarLightStyle, kMaxPlanarLightStyles> planarLightStyles{};
    std::vector<PlanarLight> planarLights;
    std::vector<PlanarLightVertex> planarLightVertices;
    std::vector<std::uint32_t> planarLightIndices;
    std::vector<PlanarShadowCaster> planarShadowCasters;
    std::vector<Vec2> planarShadowPoints;
    std::vector<asset::SceneNode> nodes;
    std::vector<asset::Skin> skins;
    std::vector<asset::AnimationClip> animations;
    std::vector<Light> lights;
    std::vector<LocalFogVolume> localFogVolumes;
    std::vector<RenderVolume> volumes;
    std::vector<Decal> decals;
    std::vector<ReflectionProbe> probes;
    std::vector<VfxInstance> vfxInstances;
    std::vector<Camera> cameras;
    std::vector<LightmapAtlasSource> lightmapAtlases;
    std::filesystem::path lightmapBaseDirectory;
    SceneSky sky;
    WaterSettings water;
    Bounds bounds;
    std::uint64_t assetRevision = 0;

    bool hasLightmap() const { return !lightmapAtlases.empty(); }
    void recomputeBounds();
};

} // namespace hbg::render
