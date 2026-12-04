#pragma once

#include "vfx/device.h"
#include "vfx/graph.h"
#include "vfx/types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace vfx {

enum class AssetBindingKind : std::uint8_t {
    Buffer = 0,
    Texture = 1,
    Event = 2,
    CpuEvent = 3,
    Mesh = 4,
};

struct AssetBinding {
    AssetBindingKind kind = AssetBindingKind::Buffer;
    std::uint8_t stage = 0;
    Access access = Access::Read;
    std::uint32_t index = 0;
};

struct AssetBuffer {
    std::uint8_t kind = 0;
    std::uint32_t size = 0;
    std::uint32_t stride = 0;
};

struct AssetMesh {
    std::uint32_t vertexCount = 0;
    std::vector<std::byte> vertexData;
};

struct AssetProperty {
    std::string name;
    PropertyType type = PropertyType::Float;
    std::array<float, 4> defaultFloat{};
    std::vector<std::byte> lut;
};

struct AssetBurst {
    float time = 0.0f;
    std::uint32_t count = 0;
    float period = 0.0f;
    std::uint32_t repeat = 0;
};

struct AssetEventPayload {
    std::string name;
    std::uint32_t slot = 0;
    AttributeType type = AttributeType::Float;
    std::array<float, 4> defaultFloat{};
};

struct AssetEventReceive {
    std::string attribute;
    std::uint32_t slot = 0;
};

struct AssetEventLink {
    std::uint32_t producerSystem = 0;
    std::uint32_t consumerSystem = 0;
    std::string name;
    bool cpu = false;
    std::uint32_t capacity = 0;
    std::uint32_t bufferOffsetWords = 0;
    std::uint32_t payloadOffsetWords = 0;
    std::vector<AssetEventPayload> payload;
    std::vector<AssetEventReceive> receives;
};

struct AssetSystem {
    std::string name;
    std::uint32_t requestedCapacity = 0;
    std::uint32_t capacity = 0;
    SystemSpace space = SystemSpace::World;
    SortMode sortMode = SortMode::None;
    SortOrder sortOrder = SortOrder::Ascending;
    BoundsMode boundsMode = BoundsMode::Manual;
    Vec3 boundsPadding{};
    Bounds bounds{};
    float spawnerRate = 0.0f;
    std::vector<AssetBurst> bursts;
    std::uint32_t firstKernel = 0;
    std::uint32_t kernelCount = 0;
    std::vector<AssetBuffer> buffers;
};

struct AssetProgram {
    std::uint32_t program = 0;
    std::uint32_t system = 0;
    std::uint8_t task = 0;
    bool output = false;
    bool global = false;
    std::array<std::uint32_t, 3> groups{1, 1, 1};
    std::vector<AssetBinding> bindings;
    std::vector<AssetBinding> vertexBindings;
    std::vector<AssetBinding> fragmentBindings;
    std::array<std::vector<std::byte>, 2> computeBlobs;
    std::array<std::vector<std::byte>, 2> vertexBlobs;
    std::array<std::vector<std::byte>, 2> fragmentBlobs;
    std::uint32_t vertexCount = 6;
    bool ribbon = false;
    bool externalMesh = false;
    RibbonTilingMode ribbonTiling = RibbonTilingMode::Stretch;
    bool ribbonSwapUV = false;
    float ribbonTexCoord = 0.0f;
    std::uint32_t ribbonTexCoordProperty = kInvalidIndex;
    UVMode uvMode = UVMode::Default;
    Vec2 uvScale{1.0f, 1.0f};
    Vec2 uvBias{};
    std::uint32_t uvScaleProperty = kInvalidIndex;
    std::uint32_t uvBiasProperty = kInvalidIndex;
    bool flipbookBlend = false;
    bool flipbookShadow = false;
    std::uint32_t flipbookTexIndexOffset = kInvalidIndex;
    Vec2 flipbookSize{1.0f, 1.0f};
    std::uint32_t flipbookSizeProperty = kInvalidIndex;
    float alphaThreshold = 0.001f;
    std::uint32_t alphaThresholdProperty = kInvalidIndex;
    float motionVectorScale = 1.0f;
    std::uint32_t motionVectorScaleProperty = kInvalidIndex;
    BlendMode blend = BlendMode::Alpha;
    bool lit = false;
    bool softParticles = false;
    bool castShadows = false;
    bool generateMotionVector = true;
    std::int32_t sortPriority = 0;
    float softDistance = 0.1f;
    SortMode sortMode = SortMode::None;
    SortOrder sortOrder = SortOrder::Ascending;
    std::uint32_t textureProperty = kInvalidIndex;
};

struct Asset {
    std::string name;
    std::uint32_t cullingFlags = 0;
    std::vector<AssetProperty> properties;
    std::vector<AssetSystem> systems;
    std::vector<AssetProgram> programs;
    AssetMesh mesh;
    std::vector<AssetEventLink> eventLinks;
    std::uint32_t eventBufferSize = 0;
};

std::shared_ptr<const Asset> loadAssetBinaryFile(const std::filesystem::path& path, std::string& error);
std::shared_ptr<const Asset> parseAssetBinary(std::span<const std::byte> bytes, std::string& error);

} // namespace vfx
