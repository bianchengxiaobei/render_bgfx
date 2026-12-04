#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "binary.h"
#include "codegen.h"
#include "runtime_asset.h"
#include "vfx/asset.h"
#include "vfx/compiler.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr std::uint32_t kHeaderSize = 64u;

std::string readText(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream contents;
    contents << file.rdbuf();
    return contents.str();
}

std::uint16_t readU16(const std::vector<std::byte>& bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(bytes[offset]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[offset + 1]) << 8u);
}

float halfToFloat(std::uint16_t half) {
    const std::uint32_t sign = static_cast<std::uint32_t>(half & 0x8000u) << 16u;
    const std::uint32_t exponent = (half >> 10u) & 0x1fu;
    const std::uint32_t mantissa = half & 0x03ffu;
    if (exponent == 0u) {
        if (mantissa == 0u) {
            return 0.0f;
        }
        const float value = std::ldexp(static_cast<float>(mantissa), -24);
        return sign != 0u ? -value : value;
    }
    if (exponent == 31u) {
        return std::bit_cast<float>(sign | 0x7f800000u | (mantissa << 13u));
    }
    return std::bit_cast<float>(sign | ((exponent + 112u) << 23u) | (mantissa << 13u));
}

std::uint32_t readU32(const std::vector<std::byte>& bytes, std::size_t offset) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) {
        value |= static_cast<std::uint32_t>(bytes[offset + i]) << (i * 8u);
    }
    return value;
}

std::uint64_t readU64(const std::vector<std::byte>& bytes, std::size_t offset) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(bytes[offset + i]) << (i * 8u);
    }
    return value;
}

std::uint64_t fnv1a64(const std::vector<std::byte>& bytes, std::size_t begin) {
    std::uint64_t hash = 1469598103934665603ull;
    for (std::size_t i = begin; i < bytes.size(); ++i) {
        hash ^= static_cast<std::uint8_t>(bytes[i]);
        hash *= 1099511628211ull;
    }
    return hash;
}

std::vector<std::byte> makeBlob(std::string_view bytes) {
    std::vector<std::byte> result(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        result[i] = static_cast<std::byte>(static_cast<unsigned char>(bytes[i]));
    }
    return result;
}

std::vector<std::vector<vfx::detail::BinaryBlob>> makeBlobs(
    const vfx::detail::CompiledAsset& asset) {
    std::vector<std::vector<vfx::detail::BinaryBlob>> result;
    const auto appendBlobs = [&](const vfx::detail::KernelProgram& kernel) {
        std::vector<vfx::detail::BinaryBlob> blobs;
        for (const vfx::ShaderBackend backend : {vfx::ShaderBackend::Dxbc, vfx::ShaderBackend::Spirv}) {
            vfx::detail::BinaryBlob blob;
            blob.stage = kernel.shader.stage;
            blob.backend = backend;
            blob.data = backend == vfx::ShaderBackend::Dxbc ? makeBlob("DXBC-test")
                                                             : makeBlob("\x03\x02\x23\x07");
            blobs.push_back(std::move(blob));
        }
        result.push_back(std::move(blobs));
    };
    for (const vfx::detail::CompiledSystem& system : asset.systems) {
        for (const vfx::detail::KernelProgram& kernel : system.kernels) {
            appendBlobs(kernel);
        }
    }
    for (const vfx::detail::KernelProgram& kernel : asset.globalKernels) {
        appendBlobs(kernel);
    }
    return result;
}

std::filesystem::path sourcePath() {
#ifdef VFX_SOURCE_DIR
    return std::filesystem::path(VFX_SOURCE_DIR);
#else
    return std::filesystem::path(".");
#endif
}

std::string environmentValue(const char* name) {
#ifdef _WIN32
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) {
        return {};
    }
    std::string result(value);
    free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value == nullptr ? std::string{} : std::string(value);
#endif
}

} // namespace

TEST_CASE("vfx compiler emits GPU event kernels and binary metadata") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/vfx_event.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(asset.error.empty());
    REQUIRE(asset.systems.size() == 2u);
    REQUIRE(asset.eventLinks.size() == 1u);
    CHECK(asset.systems[0].eventOut == 0);
    CHECK(asset.systems[1].eventIn == 0);
    CHECK(asset.eventLinks[0].producerSystem == 0u);
    CHECK(asset.eventLinks[0].consumerSystem == 1u);
    CHECK(asset.eventLinks[0].capacity == 64u);
    CHECK(asset.eventLinks[0].payload.size() == 2u);
    CHECK(asset.eventLinks[0].receives.size() == 2u);
    CHECK(asset.eventBufferSize == (5u + 64u + 64u * 16u) * 4u);
    REQUIRE(asset.globalKernels.size() == 2u);
    CHECK(asset.globalKernels[0].task == vfx::detail::KernelTask::EventReset);
    CHECK(asset.globalKernels[1].task == vfx::detail::KernelTask::EventPrefix);
    CHECK(asset.globalKernels[1].shader.source.find("vfxEventPrefix") != std::string::npos);

    const auto findKernel = [](const vfx::detail::CompiledSystem& system,
                               vfx::detail::KernelTask task) -> const vfx::detail::KernelProgram* {
        for (const vfx::detail::KernelProgram& kernel : system.kernels) {
            if (kernel.task == task) {
                return &kernel;
            }
        }
        return nullptr;
    };
    const auto* update = findKernel(asset.systems[0], vfx::detail::KernelTask::Update);
    const auto* init = findKernel(asset.systems[1], vfx::detail::KernelTask::Init);
    REQUIRE(update != nullptr);
    REQUIRE(init != nullptr);
    CHECK(update->shader.source.find("s_vfxEvents") != std::string::npos);
    CHECK(update->shader.source.find("vfxWasAlive") != std::string::npos);
    CHECK(update->shader.source.find("vfxEventCount") != std::string::npos);
    CHECK(init->shader.source.find("eventCount") != std::string::npos);
    CHECK(init->shader.source.find("eventBase") != std::string::npos);
    CHECK(init->shader.source.find("vfxEventValue") != std::string::npos);

    const auto blobs = makeBlobs(asset);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary =
        vfx::detail::writeAssetBinary(asset, blobs, options, error);
    REQUIRE(error.empty());
    std::string parseError;
    const std::shared_ptr<const vfx::Asset> decoded = vfx::parseAssetBinary(binary, parseError);
    INFO(parseError);
    REQUIRE(decoded != nullptr);
    REQUIRE(decoded->eventLinks.size() == 1u);
    CHECK(decoded->eventBufferSize == asset.eventBufferSize);
    CHECK(decoded->eventLinks[0].bufferOffsetWords == 0u);
    CHECK(decoded->eventLinks[0].payload.size() == 2u);
    CHECK(decoded->eventLinks[0].receives.size() == 2u);
    bool sawReset = false;
    bool sawPrefix = false;
    for (const vfx::AssetProgram& program : decoded->programs) {
        if (program.global && program.task == 12u) {
            sawReset = true;
        }
        if (program.global && program.task == 11u) {
            sawPrefix = true;
        }
    }
    CHECK(sawReset);
    CHECK(sawPrefix);
}

TEST_CASE("vfx compiler emits CPU event metadata and copy program") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/vfx_cpu_event.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    INFO(asset.error);
    REQUIRE(asset.error.empty());
    REQUIRE(asset.systems.size() == 1u);
    REQUIRE(asset.eventLinks.size() == 1u);
    const vfx::detail::CompiledEventLink& link = asset.eventLinks[0];
    CHECK(link.cpu);
    CHECK(link.producerSystem == 0xffffffffu);
    CHECK(link.consumerSystem == 0u);
    CHECK(link.payload.size() == 2u);
    CHECK(link.receives.size() == 2u);
    REQUIRE(asset.globalKernels.size() == 3u);
    CHECK(asset.globalKernels[0].task == vfx::detail::KernelTask::EventCopy);
    CHECK(asset.globalKernels[1].task == vfx::detail::KernelTask::EventReset);
    CHECK(asset.globalKernels[2].task == vfx::detail::KernelTask::EventPrefix);
    CHECK(asset.globalKernels[0].shader.source.find("s_vfxCpuEvents") != std::string::npos);

    const auto blobs = makeBlobs(asset);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary =
        vfx::detail::writeAssetBinary(asset, blobs, options, error);
    REQUIRE(error.empty());
    std::string parseError;
    const std::shared_ptr<const vfx::Asset> decoded = vfx::parseAssetBinary(binary, parseError);
    INFO(parseError);
    REQUIRE(decoded != nullptr);
    REQUIRE(decoded->eventLinks.size() == 1u);
    CHECK(decoded->eventLinks[0].cpu);
    CHECK(decoded->eventLinks[0].producerSystem == 0xffffffffu);
    REQUIRE(decoded->eventLinks[0].payload.size() == 2u);
    for (const vfx::AssetEventPayload& payload : decoded->eventLinks[0].payload) {
        CHECK(static_cast<int>(payload.type) == static_cast<int>(vfx::AttributeType::Float3));
        CHECK(payload.slot < 4u);
    }
}

TEST_CASE("vfx compiler compiles trigger_event count and validates receivers") {
    const std::string json = R"json({
      "version": 1, "name": "TriggerEvent",
      "systems": [
        {"name": "A", "capacity": 16, "space": "world",
         "spawner": {"rate": 0, "bursts": [{"time": 0.0, "count": 4}]},
         "init": {"blocks": [{"type": "set_position_box", "center": [1,2,3], "size": [0,0,0]}]},
         "update": {"blocks": [{"type": "age"}, {"type": "trigger_event", "event": "born", "count": 2}]},
         "events": {"emit": [{"name": "born", "attributes": {"position": {"op": "attr", "name": "position"}}}]},
         "outputs": [{}]},
        {"name": "B", "capacity": 16,
         "spawner": {"rate": 0, "bursts": []},
         "update": {"blocks": [{"type": "age"}]},
         "events": {"receive": [{"name": "born", "attributes": {"position": "position"}}]},
         "outputs": [{}]}
      ]
    })json";
    vfx::ParseResult parsed = vfx::parseGraphJson(json);
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    INFO(asset.error);
    REQUIRE(asset.error.empty());
    REQUIRE(asset.systems.size() == 2u);
    const auto& update = asset.systems[0].kernels[3].shader.source;
    CHECK(update.find("max(2.0, 0.0)") != std::string::npos);

    auto invalid = vfx::parseGraphJson(json);
    REQUIRE(invalid.ok());
    vfx::Value missing;
    missing.kind = vfx::Value::Kind::String;
    missing.string = "missing";
    invalid.graph->systems[1].events.receive[0].attributes.object[0].second = missing;
    vfx::detail::CompiledAsset invalidAsset = vfx::detail::generatePrograms(std::move(invalid.graph));
    CHECK(invalidAsset.error.find("unknown emit attribute") != std::string::npos);
}

TEST_CASE("vfx compiler generates the minimal kernel plan") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/minimal_unlit.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(asset.error.empty());
    REQUIRE(asset.graph != nullptr);
    REQUIRE(asset.systems.size() == 1u);
    const vfx::detail::CompiledSystem& system = asset.systems.front();
    CHECK(system.layout.capacity == 64u);
    CHECK(system.layout.strideWords == 27u);
    CHECK(system.usage.writes.count("position") == 1u);
    CHECK(system.usage.writes.count("velocity") == 1u);
    CHECK(system.usage.writes.count("color") == 1u);
    CHECK(system.usage.writes.count("age") == 1u);
    CHECK(system.usage.writes.count("alive") == 1u);
    CHECK(system.kernels.size() == 8u);
    CHECK(system.outputs.size() == 1u);
    CHECK(system.kernels[0].task == vfx::detail::KernelTask::Spawner);
    CHECK(system.kernels[1].task == vfx::detail::KernelTask::DeadListInit);
    CHECK(system.kernels[2].task == vfx::detail::KernelTask::Init);
    CHECK(system.kernels[3].task == vfx::detail::KernelTask::Update);
    CHECK(system.kernels[4].task == vfx::detail::KernelTask::OutputUpdate);
    CHECK(system.kernels[5].task == vfx::detail::KernelTask::FillIndirect);
    CHECK(system.kernels[6].task == vfx::detail::KernelTask::OutputVertex);
    CHECK(system.kernels[7].task == vfx::detail::KernelTask::OutputFragment);
    CHECK(system.kernels[6].shader.source.find("% 6u") != std::string::npos);
    CHECK(system.kernels[2].shader.source.find("NUM_THREADS(64, 1, 1)") != std::string::npos);
    CHECK(system.kernels[2].shader.source.find("set_position_box") == std::string::npos);
    CHECK(system.kernels[2].shader.source.find("a_position") != std::string::npos);
    CHECK(system.kernels[3].shader.source.find("a_age = a_age + VFX_DT") != std::string::npos);
    CHECK(system.kernels[3].shader.source.find("a_alive = false") != std::string::npos);
    CHECK(system.kernels[0].shader.bindings.size() == 3u);
    CHECK(system.kernels[0].shader.source.find("uint(u_vfx_params.z + 0.5)") != std::string::npos);
    CHECK(system.kernels[2].shader.source.find("rawLoadUint(s_vfxSpawnCount, 0u)") != std::string::npos);
    CHECK(system.kernels[2].shader.bindings.size() == 3u);
    CHECK(system.kernels[4].shader.bindings.size() == 4u);
    CHECK(system.kernels[4].shader.source.find("s_vfxRenderKVP") != std::string::npos);
    CHECK(system.kernels[4].shader.source.find("kvpOffset") != std::string::npos);
    CHECK(system.kernels[5].shader.bindings.size() == 3u);
    CHECK(system.kernels[5].shader.source.find("s_vfxRenderKVP") != std::string::npos);
    CHECK(system.kernels[5].shader.source.find("u_vfxInstanceParams") != std::string::npos);
    CHECK(system.kernels[5].shader.source.find("particleChunks * effectInstances") !=
          std::string::npos);
    CHECK(system.kernels[6].shader.bindings[0].stage == 12u);
    CHECK(system.kernels[6].shader.bindings[1].stage == 13u);
    CHECK(system.kernels[6].shader.source.find("s_vfxInstances") != std::string::npos);
    CHECK(system.kernels[6].shader.source.find("u_vfxInstanceParams") != std::string::npos);
}

TEST_CASE("vfx compiler generates force and turbulence update code") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/forces_1024.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(asset.error.empty());
    REQUIRE(asset.systems.size() == 1u);
    const std::string& update = asset.systems[0].kernels[3].shader.source;
    CHECK(update.find("vfxCurlNoise3D") != std::string::npos);
    CHECK(update.find("vfxValueNoise2D") != std::string::npos);
    CHECK(update.find("drag *= a_size * a_size * a_scale.x * a_scale.y") != std::string::npos);
    CHECK(update.find("(forceValue - a_velocity) * min(1.0") != std::string::npos);
    CHECK(update.find("(fieldValue - a_velocity) * min(1.0") != std::string::npos);
    CHECK(update.find("fieldPosition") != std::string::npos);
}

TEST_CASE("vfx compiler generates plane and sphere collision code") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/collision_1024.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(asset.error.empty());
    REQUIRE(asset.systems.size() == 1u);
    const std::string& update = asset.systems[0].kernels[3].shader.source;
    CHECK(update.find("const vec3 collisionNormalRaw") != std::string::npos);
    CHECK(update.find("collisionDistanceA") != std::string::npos);
    CHECK(update.find("collisionDiscriminant") != std::string::npos);
    CHECK(update.find("(1.0 + collisionRestitution)") != std::string::npos);
    CHECK(update.find("a_position = collisionHitPos") != std::string::npos);
}

TEST_CASE("vfx compiler supports collision kill and stick modes") {
    const std::string json = R"json({
      "version": 1, "name": "CollisionModes", "properties": [],
      "systems": [{"name": "Main", "capacity": 64,
        "update": {"blocks": [
          {"type": "collision_plane", "normal": [0, 1, 0], "distance": 0.0, "mode": "kill"},
          {"type": "collision_sphere", "center": [0, 0, 0], "radius": 1.0, "mode": "stick"}
        ]},
        "outputs": [{}]}]}
    )json";
    vfx::ParseResult parsed = vfx::parseGraphJson(json);
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(asset.error.empty());
    const std::string& update = asset.systems[0].kernels[3].shader.source;
    CHECK(update.find("a_alive = false") != std::string::npos);
    CHECK(update.find("a_velocity = vec3(0.0, 0.0, 0.0)") != std::string::npos);
}

TEST_CASE("vfx compiler supports property expressions in turbulence") {
    const std::string json = R"json({
      "version": 1, "name": "TurbulenceExpressions",
      "properties": [{"name": "TurbulenceIntensity", "type": "float", "default": 1.0}],
      "systems": [{"name": "Main", "capacity": 64,
        "spawner": {"rate": 0, "bursts": [{"time": 0.0, "count": 1}]},
        "update": {"blocks": [
          {"type": "turbulence", "intensity": {"op": "property", "name": "TurbulenceIntensity"}}
        ]},
        "outputs": [{}]}]
    })json";
    vfx::ParseResult parsed = vfx::parseGraphJson(json);
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(asset.error.empty());
    REQUIRE(asset.systems.size() == 1u);
    const std::string& update = asset.systems[0].kernels[3].shader.source;
    CHECK(update.find("u_vfxProp_TurbulenceIntensity") != std::string::npos);
    CHECK(update.find("vfxCurlNoise3D") != std::string::npos);
}

TEST_CASE("vfx binary writer emits deterministic sections and hashes") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/minimal_unlit.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(asset.error.empty());
    const auto blobs = makeBlobs(asset);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary = vfx::detail::writeAssetBinary(asset, blobs, options, error);
    REQUIRE(error.empty());
    REQUIRE(binary.size() >= kHeaderSize);
    CHECK(binary[0] == std::byte{'V'});
    CHECK(binary[1] == std::byte{'F'});
    CHECK(binary[2] == std::byte{'X'});
    CHECK(binary[3] == std::byte{'B'});
    CHECK(readU16(binary, 4) == 6u);
    CHECK(readU16(binary, 6) == kHeaderSize);
    CHECK(readU32(binary, 8) == 1u);
    const std::uint32_t sectionCount = readU32(binary, 12);
    CHECK(sectionCount == 9u);
    CHECK(readU64(binary, 16) == fnv1a64(binary, kHeaderSize));
    CHECK(readU32(binary, 24) == 0x00010000u);

    const auto section = [&](std::uint32_t id) {
        for (std::uint32_t i = 0; i < sectionCount; ++i) {
            const std::size_t offset = kHeaderSize + i * 16u;
            if (readU32(binary, offset) == id) {
                return std::array<std::uint32_t, 2>{readU32(binary, offset + 4u), readU32(binary, offset + 8u)};
            }
        }
        return std::array<std::uint32_t, 2>{0u, 0u};
    };

    const auto [stringsOffset, stringsSize] = section(1);
    const std::string strings(reinterpret_cast<const char*>(binary.data() + stringsOffset), stringsSize);
    CHECK(strings.find("MinimalUnlit") != std::string::npos);
    CHECK(strings.find("Sparks") != std::string::npos);
    CHECK(strings.find("Tint") != std::string::npos);

    const auto [propertiesOffset, propertiesSize] = section(2);
    CHECK(readU32(binary, propertiesOffset) == 2u);
    CHECK(propertiesSize == 4u + 2u * 32u);

    const auto [systemsOffset, systemsSize] = section(4);
    CHECK(readU32(binary, systemsOffset) == 1u);
    CHECK(systemsSize == 4u + 64u + 16u);

    const auto [buffersOffset, buffersSize] = section(5);
    CHECK(readU32(binary, buffersOffset) == 9u);
    CHECK(buffersSize == 4u + 9u * 24u);

    const auto [kernelsOffset, kernelsSize] = section(6);
    CHECK(readU32(binary, kernelsOffset) == 16u);
    CHECK(kernelsSize > 16u * 44u);

    const auto [bindingsOffset, bindingsSize] = section(7);
    CHECK(readU32(binary, bindingsOffset) > 0u);
    CHECK(bindingsSize >= 4u + readU32(binary, bindingsOffset) * 8u);

    const auto [outputsOffset, outputsSize] = section(8);
    CHECK(readU32(binary, outputsOffset) == 1u);
    CHECK(outputsSize == 4u + 32u);

    const auto [eventsOffset, eventsSize] = section(9);
    CHECK(readU32(binary, eventsOffset) == 0u);
    CHECK(eventsSize == 8u);

    const std::vector<std::byte> again = vfx::detail::writeAssetBinary(asset, blobs, options, error);
    CHECK(error.empty());
    CHECK(again == binary);
    const std::vector<std::byte> dxbcMagic = makeBlob("DXBC-test");
    CHECK(std::search(binary.begin(), binary.end(), dxbcMagic.begin(), dxbcMagic.end()) != binary.end());
}

TEST_CASE("vfx binary asset roundtrips through the reader") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/minimal_unlit.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(compiled.error.empty());
    const auto blobs = makeBlobs(compiled);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary = vfx::detail::writeAssetBinary(compiled, blobs, options, error);
    REQUIRE(error.empty());

    std::string parseError;
    const std::shared_ptr<const vfx::Asset> asset = vfx::parseAssetBinary(binary, parseError);
    INFO(parseError);
    REQUIRE(asset != nullptr);
    CHECK(asset->name == "MinimalUnlit");
    REQUIRE(asset->properties.size() == 2u);
    CHECK(asset->properties[0].name == "Tint");
    CHECK(static_cast<int>(asset->properties[0].type) == static_cast<int>(vfx::PropertyType::Color));
    CHECK(asset->properties[1].name == "Size");
    CHECK(static_cast<int>(asset->properties[1].type) == static_cast<int>(vfx::PropertyType::Float));
    REQUIRE(asset->systems.size() == 1u);
    CHECK(asset->systems[0].name == "Sparks");
    CHECK(asset->systems[0].requestedCapacity == 64u);
    CHECK(asset->systems[0].capacity == 64u);
    CHECK(asset->systems[0].spawnerRate == doctest::Approx(40.0f));
    REQUIRE(asset->systems[0].bursts.size() == 1u);
    CHECK(asset->systems[0].bursts[0].count == 8u);
    CHECK(asset->systems[0].buffers.size() == 9u);
    REQUIRE(asset->systems[0].buffers[7].kind == 7u);
    CHECK(asset->systems[0].buffers[7].size == (64u + 1u) * 8u);
    CHECK(asset->systems[0].buffers[7].stride == 8u);
    REQUIRE(asset->systems[0].buffers[8].kind == 8u);
    CHECK(asset->systems[0].buffers[8].size == 64u * 8u);
    CHECK(asset->systems[0].buffers[8].stride == 8u);
    CHECK(asset->systems[0].kernelCount == 8u);
    REQUIRE(asset->programs.size() == 7u);
    CHECK(asset->programs[0].task == 0u);
    CHECK(asset->programs[6].output);
    CHECK(static_cast<int>(asset->programs[6].blend) == static_cast<int>(vfx::BlendMode::Additive));
    CHECK(asset->programs[6].generateMotionVector);
    for (const vfx::AssetBuffer& buffer : asset->systems[0].buffers) {
        CHECK(buffer.size > 0u);
        CHECK(buffer.stride > 0u);
    }
    const std::shared_ptr<const vfx::Asset> second = vfx::parseAssetBinary(binary, parseError);
    REQUIRE(second != nullptr);
    CHECK(second->name == asset->name);
    CHECK(second->properties.size() == asset->properties.size());
    CHECK(second->systems.size() == asset->systems.size());
    CHECK(second->programs.size() == asset->programs.size());
}

TEST_CASE("vfx binary preserves ribbon UV mode flags") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/ribbon_visual.vfx.json");
    REQUIRE(parsed.ok());
    parsed.graph->systems[0].outputs[0].ribbonTiling =
        vfx::RibbonTilingMode::RepeatPerSegment;
    parsed.graph->systems[0].outputs[0].ribbonSwapUV = true;
    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(compiled.error.empty());
    const auto blobs = makeBlobs(compiled);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary =
        vfx::detail::writeAssetBinary(compiled, blobs, options, error);
    REQUIRE(error.empty());
    std::string parseError;
    const std::shared_ptr<const vfx::Asset> asset = vfx::parseAssetBinary(binary, parseError);
    INFO(parseError);
    REQUIRE(asset != nullptr);
    bool foundOutput = false;
    for (const vfx::AssetProgram& program : asset->programs) {
        if (!program.output) {
            continue;
        }
        foundOutput = true;
        CHECK(program.ribbon);
        CHECK(static_cast<int>(program.ribbonTiling) ==
              static_cast<int>(vfx::RibbonTilingMode::RepeatPerSegment));
        CHECK(program.ribbonSwapUV);
    }
    CHECK(foundOutput);
}

TEST_CASE("vfx compiler preserves asset culling flags") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/minimal_unlit.vfx.json");
    REQUIRE(parsed.ok());
    parsed.graph->cullingFlags = vfx::kCullSimulation | vfx::kCullBoundsUpdate;
    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(compiled.error.empty());
    const auto blobs = makeBlobs(compiled);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary = vfx::detail::writeAssetBinary(compiled, blobs, options, error);
    REQUIRE(error.empty());
    REQUIRE(binary.size() >= kHeaderSize);

    const std::uint32_t sectionCount = readU32(binary, 12);
    CHECK(sectionCount == 10u);
    bool foundCulling = false;
    for (std::uint32_t i = 0; i < sectionCount; ++i) {
        const std::size_t offset = kHeaderSize + i * 16u;
        if (readU32(binary, offset) == 12u) {
            foundCulling = true;
            const std::uint32_t sectionOffset = readU32(binary, offset + 4u);
            const std::uint32_t sectionSize = readU32(binary, offset + 8u);
            CHECK(sectionSize == 4u);
            CHECK(readU32(binary, sectionOffset) ==
                  (vfx::kCullSimulation | vfx::kCullBoundsUpdate));
        }
    }
    CHECK(foundCulling);

    std::string parseError;
    const std::shared_ptr<const vfx::Asset> decoded = vfx::parseAssetBinary(binary, parseError);
    INFO(parseError);
    REQUIRE(decoded != nullptr);
    CHECK(decoded->cullingFlags == (vfx::kCullSimulation | vfx::kCullBoundsUpdate));
}

TEST_CASE("vfx compiler preserves the output motion vector gate") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/shadow_visual.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(compiled.error.empty());
    REQUIRE(compiled.systems.size() == 1u);
    REQUIRE(compiled.systems[0].desc->outputs.size() == 1u);
    CHECK_FALSE(compiled.systems[0].desc->outputs[0].generateMotionVector);
    REQUIRE(compiled.systems[0].outputs.size() == 1u);
    CHECK_FALSE(compiled.systems[0].outputs[0].generateMotionVector);

    const auto blobs = makeBlobs(compiled);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary =
        vfx::detail::writeAssetBinary(compiled, blobs, options, error);
    REQUIRE(error.empty());
    const std::shared_ptr<const vfx::Asset> asset = vfx::parseAssetBinary(binary, error);
    INFO(error);
    REQUIRE(asset != nullptr);
    bool foundOutput = false;
    for (const vfx::AssetProgram& program : asset->programs) {
        if (program.output) {
            foundOutput = true;
            CHECK_FALSE(program.generateMotionVector);
        }
    }
    CHECK(foundOutput);
}

TEST_CASE("vfx compiler preserves output sort priority") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/minimal_unlit.vfx.json");
    REQUIRE(parsed.ok());
    REQUIRE(parsed.graph->systems.size() == 1u);
    REQUIRE(parsed.graph->systems[0].outputs.size() == 1u);
    parsed.graph->systems[0].outputs[0].sortPriority = -7;
    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(compiled.error.empty());
    REQUIRE(compiled.systems.size() == 1u);
    REQUIRE(compiled.systems[0].outputs.size() == 1u);
    CHECK(compiled.systems[0].outputs[0].sortPriority == -7);

    const auto blobs = makeBlobs(compiled);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary = vfx::detail::writeAssetBinary(compiled, blobs, options, error);
    REQUIRE(error.empty());
    std::size_t outputsOffset = 0;
    std::uint32_t outputsSize = 0;
    const std::uint32_t sectionCount = readU32(binary, 12u);
    for (std::uint32_t i = 0; i < sectionCount; ++i) {
        const std::size_t entry = kHeaderSize + static_cast<std::size_t>(i) * 16u;
        if (readU32(binary, entry) == 8u) {
            outputsOffset = readU32(binary, entry + 4u);
            outputsSize = readU32(binary, entry + 8u);
        }
    }
    REQUIRE(outputsOffset != 0u);
    REQUIRE(outputsSize == 4u + 32u);
    CHECK(readU32(binary, outputsOffset) == 1u);
    CHECK(static_cast<std::int32_t>(readU32(binary, outputsOffset + 4u + 28u)) == -7);

    std::string parseError;
    const std::shared_ptr<const vfx::Asset> asset = vfx::parseAssetBinary(binary, parseError);
    INFO(parseError);
    REQUIRE(asset != nullptr);
    bool foundOutput = false;
    for (const vfx::AssetProgram& program : asset->programs) {
        if (program.output) {
            foundOutput = true;
            CHECK(program.sortPriority == -7);
        }
    }
    CHECK(foundOutput);
}

TEST_CASE("vfx compiler preserves per-output sort direction") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/minimal_unlit.vfx.json");
    REQUIRE(parsed.ok());
    REQUIRE(parsed.graph->systems.size() == 1u);
    REQUIRE(parsed.graph->systems[0].outputs.size() == 1u);
    vfx::SystemDesc& system = parsed.graph->systems[0];
    system.sort = vfx::SortDesc{vfx::SortMode::Distance, vfx::SortOrder::Descending};
    system.outputs[0].sort = vfx::SortDesc{vfx::SortMode::Distance, vfx::SortOrder::Ascending};
    system.outputs[0].sortOrder = vfx::SortOrder::Ascending;
    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(compiled.error.empty());
    REQUIRE(compiled.systems.size() == 1u);
    REQUIRE(compiled.systems[0].outputs.size() == 1u);
    CHECK(static_cast<int>(compiled.systems[0].outputs[0].sortOrder) ==
          static_cast<int>(vfx::SortOrder::Ascending));
    CHECK(compiled.systems[0].outputs[0].vertex.source.find("s_vfxRenderCount") !=
          std::string::npos);
    CHECK(compiled.systems[0].outputs[0].vertex.source.find(
              "drawParticle = renderCount - 1u - drawParticle") != std::string::npos);
    bool foundCountBinding = false;
    for (const vfx::detail::KernelBinding& binding :
         compiled.systems[0].outputs[0].vertex.bindings) {
        if (binding.stage == 14u &&
            binding.index == static_cast<std::uint32_t>(vfx::detail::BufferKind::RenderCount)) {
            foundCountBinding = true;
        }
    }
    CHECK(foundCountBinding);

    const auto blobs = makeBlobs(compiled);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary = vfx::detail::writeAssetBinary(compiled, blobs, options, error);
    REQUIRE(error.empty());
    std::size_t outputsOffset = 0;
    const std::uint32_t sectionCount = readU32(binary, 12u);
    for (std::uint32_t i = 0; i < sectionCount; ++i) {
        const std::size_t entry = kHeaderSize + static_cast<std::size_t>(i) * 16u;
        if (readU32(binary, entry) == 8u) {
            outputsOffset = readU32(binary, entry + 4u);
        }
    }
    REQUIRE(outputsOffset != 0u);
    CHECK(static_cast<std::uint8_t>(binary[outputsOffset + 4u + 11u]) ==
          static_cast<std::uint8_t>(vfx::SortOrder::Ascending));

    std::string parseError;
    const std::shared_ptr<const vfx::Asset> asset = vfx::parseAssetBinary(binary, parseError);
    INFO(parseError);
    REQUIRE(asset != nullptr);
    bool foundOutput = false;
    for (const vfx::AssetProgram& program : asset->programs) {
        if (program.output) {
            foundOutput = true;
            CHECK(static_cast<int>(program.sortOrder) ==
                  static_cast<int>(vfx::SortOrder::Ascending));
        }
    }
    CHECK(foundOutput);
}

TEST_CASE("vfx compiler chunks output draws by 2048 particles") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/minimal_unlit.vfx.json");
    REQUIRE(parsed.ok());
    REQUIRE(parsed.graph->systems.size() == 1u);
    REQUIRE(parsed.graph->systems[0].outputs.size() == 1u);

    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    INFO(compiled.error);
    REQUIRE(compiled.error.empty());
    REQUIRE(compiled.systems.size() == 1u);
    REQUIRE(compiled.systems[0].outputs.size() == 1u);

    const vfx::detail::OutputProgram& output = compiled.systems[0].outputs[0];
    CHECK(output.vertex.source.find("gl_InstanceID") != std::string::npos);
    CHECK(output.vertex.source.find("particleChunk = uint(gl_InstanceID) - instanceIndex * particleChunks") !=
          std::string::npos);
    CHECK(output.vertex.source.find("particleChunk * 2048u") != std::string::npos);
    CHECK(output.vertex.source.find("linearParticle < renderCount && instanceActive") !=
          std::string::npos);
    CHECK(output.vertex.source.find("u_vfxInstanceParams") != std::string::npos);
    CHECK(output.vertex.source.find("u_vfxInstanceParams.w > 0.5") != std::string::npos);
    CHECK(output.vertex.source.find("rawLoadUint(s_vfxInstances") != std::string::npos);
    CHECK(output.vertex.source.find("u_vfxInstanceParams.z + 0.5") != std::string::npos);
    CHECK(output.vertex.source.find("effectInstance * 32u") != std::string::npos);

    bool foundCountBinding = false;
    for (const vfx::detail::KernelBinding& binding : output.vertex.bindings) {
        if (binding.stage == 14u &&
            binding.index == static_cast<std::uint32_t>(vfx::detail::BufferKind::RenderCount)) {
            foundCountBinding = true;
        }
    }
    CHECK(foundCountBinding);

    bool foundFillIndirect = false;
    for (const vfx::detail::KernelProgram& kernel : compiled.systems[0].kernels) {
        if (kernel.task != vfx::detail::KernelTask::FillIndirect) {
            continue;
        }
        foundFillIndirect = true;
        CHECK(kernel.shader.source.find("particlesPerInstance = 2048u") != std::string::npos);
        CHECK(kernel.shader.source.find("min(count, particlesPerInstance) *") !=
              std::string::npos);
        CHECK(kernel.shader.source.find("verticesPerParticle == 0u ? 6u : verticesPerParticle") !=
              std::string::npos);
        CHECK(kernel.shader.source.find("u_vfxIndirectVertices") != std::string::npos);
        CHECK(kernel.shader.source.find("/ particlesPerInstance") != std::string::npos);
    }
    CHECK(foundFillIndirect);
}

TEST_CASE("vfx compiler emits extra sort pipelines for per-output criteria") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/minimal_unlit.vfx.json");
    REQUIRE(parsed.ok());
    REQUIRE(parsed.graph->systems.size() == 1u);
    vfx::SystemDesc& system = parsed.graph->systems[0];
    system.sort = vfx::SortDesc{vfx::SortMode::Distance, vfx::SortOrder::Ascending};
    system.outputs[0].sort = vfx::SortDesc{vfx::SortMode::Distance, vfx::SortOrder::Ascending};
    vfx::OutputDesc second = system.outputs[0];
    second.sort = vfx::SortDesc{vfx::SortMode::YoungestInFront, vfx::SortOrder::Ascending};
    system.outputs.push_back(second);

    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    INFO(compiled.error);
    REQUIRE(compiled.error.empty());
    REQUIRE(compiled.systems.size() == 1u);
    REQUIRE(compiled.systems[0].outputs.size() == 2u);
    CHECK(static_cast<int>(compiled.systems[0].outputs[0].sortMode) ==
          static_cast<int>(vfx::SortMode::Distance));
    CHECK(static_cast<int>(compiled.systems[0].outputs[1].sortMode) ==
          static_cast<int>(vfx::SortMode::YoungestInFront));

    const auto& kernels = compiled.systems[0].kernels;
    REQUIRE(kernels.size() == 14u);
    CHECK(kernels[4].task == vfx::detail::KernelTask::OutputUpdate);
    CHECK(static_cast<int>(kernels[4].sortMode) == static_cast<int>(vfx::SortMode::None));
    CHECK(kernels[4].shader.source.find("u_vfxSortCameraPos") != std::string::npos);
    CHECK(kernels[4].shader.source.find("u_global_cameraPos") == std::string::npos);
    CHECK(kernels[5].task == vfx::detail::KernelTask::SortBitonic);
    CHECK(kernels[7].task == vfx::detail::KernelTask::SortReset);
    CHECK(static_cast<int>(kernels[7].sortMode) == static_cast<int>(vfx::SortMode::YoungestInFront));
    CHECK(kernels[8].task == vfx::detail::KernelTask::OutputUpdate);
    CHECK(static_cast<int>(kernels[8].sortMode) == static_cast<int>(vfx::SortMode::YoungestInFront));
    CHECK(kernels[8].shader.source.find("attributes.Load_age()") != std::string::npos);
    CHECK(kernels[9].task == vfx::detail::KernelTask::SortBitonic);
    CHECK(static_cast<int>(kernels[9].sortMode) == static_cast<int>(vfx::SortMode::YoungestInFront));

    const auto blobs = makeBlobs(compiled);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary =
        vfx::detail::writeAssetBinary(compiled, blobs, options, error);
    REQUIRE(error.empty());
    std::string parseError;
    const std::shared_ptr<const vfx::Asset> asset = vfx::parseAssetBinary(binary, parseError);
    INFO(parseError);
    REQUIRE(asset != nullptr);
    bool sawReset = false;
    bool sawYoungestUpdate = false;
    for (const vfx::AssetProgram& program : asset->programs) {
        if (program.task == static_cast<std::uint8_t>(vfx::detail::KernelTask::SortReset)) {
            sawReset = true;
        }
        if (program.task == static_cast<std::uint8_t>(vfx::detail::KernelTask::OutputUpdate) &&
            static_cast<int>(program.sortMode) == static_cast<int>(vfx::SortMode::YoungestInFront)) {
            sawYoungestUpdate = true;
        }
    }
    CHECK(sawReset);
    CHECK(sawYoungestUpdate);
}

TEST_CASE("vfx compiler round trips camera depth and youngest sort modes") {
    for (const vfx::SortMode mode : {vfx::SortMode::CameraDepth, vfx::SortMode::YoungestInFront}) {
        vfx::ParseResult parsed =
            vfx::loadGraphFile(sourcePath() / "tests/assets/minimal_unlit.vfx.json");
        REQUIRE(parsed.ok());
        REQUIRE(parsed.graph->systems.size() == 1u);
        REQUIRE(parsed.graph->systems[0].outputs.size() == 1u);
        parsed.graph->systems[0].sort.mode = mode;
        parsed.graph->systems[0].sort.order = vfx::SortOrder::Ascending;
        parsed.graph->systems[0].outputs[0].sort = vfx::SortDesc{mode, vfx::SortOrder::Ascending};
        vfx::detail::CompiledAsset compiled =
            vfx::detail::generatePrograms(std::move(parsed.graph));
        REQUIRE(compiled.error.empty());

        const auto blobs = makeBlobs(compiled);
        vfx::CompileOptions options;
        std::string error;
        const std::vector<std::byte> binary =
            vfx::detail::writeAssetBinary(compiled, blobs, options, error);
        REQUIRE(error.empty());
        std::string parseError;
        const std::shared_ptr<const vfx::Asset> asset = vfx::parseAssetBinary(binary, parseError);
        INFO(parseError);
        REQUIRE(asset != nullptr);
        REQUIRE(asset->systems.size() == 1u);
        CHECK(static_cast<int>(asset->systems[0].sortMode) == static_cast<int>(mode));
        bool foundOutput = false;
        for (const vfx::AssetProgram& program : asset->programs) {
            if (program.output) {
                foundOutput = true;
                CHECK(static_cast<int>(program.sortMode) == static_cast<int>(mode));
            }
        }
        CHECK(foundOutput);
    }
}

TEST_CASE("vfx compiler emits automatic bounds kernels and preserves the mode") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/auto_bounds.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(compiled.error.empty());
    REQUIRE(compiled.systems.size() == 1u);
    REQUIRE(compiled.systems[0].desc->bounds.mode == vfx::BoundsMode::Automatic);
    CHECK(compiled.systems[0].desc->bounds.padding.x == doctest::Approx(0.25f));
    CHECK(compiled.systems[0].desc->bounds.padding.y == doctest::Approx(0.5f));
    CHECK(compiled.systems[0].desc->bounds.padding.z == doctest::Approx(0.75f));
    const vfx::detail::CompiledSystem& system = compiled.systems[0];
    REQUIRE(system.kernels.size() == 10u);
    CHECK(system.kernels[4].task == vfx::detail::KernelTask::BoundsInit);
    CHECK(system.kernels[5].task == vfx::detail::KernelTask::Bounds);
    CHECK(system.kernels[6].task == vfx::detail::KernelTask::OutputUpdate);
    CHECK(system.kernels[4].shader.source.find("s_vfxBounds[0] = 0xffffffffu") != std::string::npos);
    CHECK(system.kernels[5].shader.source.find("atomicMin(s_vfxBounds[0]") != std::string::npos);
    CHECK(system.kernels[5].shader.source.find("vfxFloatFlip") != std::string::npos);
    CHECK(system.kernels[5].shader.source.find("length(scale.xy)") != std::string::npos);
    CHECK(system.kernels[5].shader.source.find("length(scale)") == std::string::npos);
    CHECK(system.kernels[5].shader.source.find("u_vfxBoundsParams") != std::string::npos);
    CHECK(system.kernels[5].shader.source.find("u_vfxBoundsRight") != std::string::npos);
    CHECK(system.kernels[5].shader.source.find("u_vfxBoundsUp") != std::string::npos);
    CHECK(system.kernels[5].shader.source.find("abs(billboardRight) * abs(scale.x)") !=
          std::string::npos);
    CHECK(system.kernels[5].shader.source.find("const float angle = rawLoadFloat") !=
          std::string::npos);

    const auto blobs = makeBlobs(compiled);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary = vfx::detail::writeAssetBinary(compiled, blobs, options, error);
    REQUIRE(error.empty());
    const std::shared_ptr<const vfx::Asset> asset = vfx::parseAssetBinary(binary, error);
    INFO(error);
    REQUIRE(asset != nullptr);
    REQUIRE(asset->systems.size() == 1u);
    CHECK(asset->systems[0].boundsMode == vfx::BoundsMode::Automatic);
    CHECK(asset->systems[0].boundsPadding.x == doctest::Approx(0.25f));
    CHECK(asset->systems[0].boundsPadding.y == doctest::Approx(0.5f));
    CHECK(asset->systems[0].boundsPadding.z == doctest::Approx(0.75f));
    CHECK(asset->programs.size() == 9u);
}

TEST_CASE("vfx compiler bakes LUTs and binds curve texture stages") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/curve_unlit.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(compiled.error.empty());
    const vfx::detail::CompiledSystem& system = compiled.systems.front();
    REQUIRE(system.kernels.size() >= 4u);
    const std::string& initSource = system.kernels[2].shader.source;
    const std::string& updateSource = system.kernels[3].shader.source;
    CHECK(initSource.find("SAMPLER2D(s_vfxCurveLut, 9)") != std::string::npos);
    CHECK(initSource.find("SAMPLER2D(s_vfxGradientLut, 10)") != std::string::npos);
    CHECK(updateSource.find("texture2DLod(s_vfxCurveLut") != std::string::npos);
    CHECK(updateSource.find("texture2DLod(s_vfxGradientLut") != std::string::npos);

    bool curveBinding = false;
    bool gradientBinding = false;
    for (const vfx::detail::KernelBinding& binding : system.kernels[3].shader.bindings) {
        if (binding.kind != vfx::detail::BindingKind::Texture) {
            continue;
        }
        if (binding.stage == 9u && binding.index == 3u) {
            curveBinding = true;
        }
        if (binding.stage == 10u && binding.index == 4u) {
            gradientBinding = true;
        }
    }
    CHECK(curveBinding);
    CHECK(gradientBinding);

    const auto blobs = makeBlobs(compiled);
    vfx::CompileOptions options;
    std::string error;
    const std::vector<std::byte> binary = vfx::detail::writeAssetBinary(compiled, blobs, options, error);
    REQUIRE(error.empty());
    std::string parseError;
    const std::shared_ptr<const vfx::Asset> asset = vfx::parseAssetBinary(binary, parseError);
    INFO(parseError);
    REQUIRE(asset != nullptr);
    REQUIRE(asset->properties.size() == 5u);
    const std::vector<std::byte>& curve = asset->properties[3].lut;
    const std::vector<std::byte>& gradient = asset->properties[4].lut;
    REQUIRE(curve.size() == 256u * 8u);
    REQUIRE(gradient.size() == 256u * 8u);
    CHECK(halfToFloat(readU16(curve, 0u)) == doctest::Approx(0.2f).epsilon(0.001));
    CHECK(halfToFloat(readU16(curve, 255u * 8u)) == doctest::Approx(0.0f));
    CHECK(halfToFloat(readU16(curve, 127u * 8u)) == doctest::Approx(0.9968627f).epsilon(0.001));
    CHECK(halfToFloat(readU16(gradient, 0u)) == doctest::Approx(1.0f));
    CHECK(halfToFloat(readU16(gradient, 2u)) == doctest::Approx(1.0f));
    CHECK(halfToFloat(readU16(gradient, 4u)) == doctest::Approx(1.0f));
    CHECK(halfToFloat(readU16(gradient, 6u)) == doctest::Approx(1.0f));
    CHECK(halfToFloat(readU16(gradient, 255u * 8u)) == doctest::Approx(1.0f));
    CHECK(halfToFloat(readU16(gradient, 255u * 8u + 2u)) == doctest::Approx(0.0f));
    CHECK(halfToFloat(readU16(gradient, 255u * 8u + 4u)) == doctest::Approx(0.0f));
    CHECK(halfToFloat(readU16(gradient, 255u * 8u + 6u)) == doctest::Approx(0.0f));
}

TEST_CASE("vfx compiler applies curve wrap modes when sampling curves") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/curve_unlit.vfx.json");
    REQUIRE(parsed.ok());
    const auto curve = std::find_if(parsed.graph->properties.begin(), parsed.graph->properties.end(),
                                    [](const vfx::Property& property) {
                                        return property.name == "SizeCurve";
                                    });
    REQUIRE(curve != parsed.graph->properties.end());
    curve->preWrapMode = vfx::CurveWrapMode::Loop;
    curve->postWrapMode = vfx::CurveWrapMode::PingPong;

    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    INFO(compiled.error);
    REQUIRE(compiled.error.empty());
    for (const vfx::detail::KernelProgram& kernel : compiled.systems[0].kernels) {
        if (kernel.task != vfx::detail::KernelTask::Init) {
            continue;
        }
        CHECK(kernel.shader.source.find("float vfxWrapCurve_SizeCurve(float t)") !=
              std::string::npos);
        CHECK(kernel.shader.source.find("if (t < 0.0) t = fract(t);") != std::string::npos);
        CHECK(kernel.shader.source.find(
                  "else if (t > 1.0) t = 1.0 - abs(fract(t * 0.5) * 2.0 - 1.0);") !=
              std::string::npos);
        CHECK(kernel.shader.source.find("vfxWrapCurve_SizeCurve(t)") != std::string::npos);
        return;
    }
    FAIL_CHECK("init kernel was not generated");
}
TEST_CASE("vfx compiler samples curve and gradient LUTs from expressions") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/data/expressions.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset compiled = vfx::detail::generatePrograms(std::move(parsed.graph));
    REQUIRE(compiled.error.empty());
    const vfx::detail::CompiledSystem& system = compiled.systems.front();
    REQUIRE(system.kernels.size() >= 4u);
    CHECK(system.kernels[2].shader.source.find("texture2DLod(s_vfxGradientLut") != std::string::npos);
    CHECK(system.kernels[3].shader.source.find("texture2DLod(s_vfxCurveLut") != std::string::npos);
    CHECK(system.kernels[2].shader.bindings.size() == 5u);
    CHECK(system.kernels[3].shader.bindings.size() == 4u);
}

TEST_CASE("vfx compiler emits lit output shaders") {
    constexpr std::string_view json = R"json({
      "version": 1, "name": "Lit",
      "properties": [
        {"name": "Metallic", "type": "float", "default": 0.25},
        {"name": "Roughness", "type": "float", "default": 0.35}
      ],
      "systems": [{"name": "Main", "capacity": 64,
        "init": {"blocks": [{"type": "set_size", "size": 0.5}]},
        "outputs": [{"type": "quad", "lit": true, "blend": "alpha",
                     "metallic": "Metallic", "roughness": 0.6}]}]
    })json";
    vfx::ParseResult parsed = vfx::parseGraphJson(json, "lit.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    INFO(asset.error);
    REQUIRE(asset.error.empty());
    const vfx::detail::CompiledSystem& system = asset.systems.front();
    REQUIRE(system.outputs.size() == 1u);
    const vfx::detail::OutputProgram& output = system.outputs.front();
    CHECK(output.lit);
    CHECK(output.metallicProperty == "Metallic");
    CHECK(output.roughnessProperty.empty());
    CHECK(output.roughness == doctest::Approx(0.6));
    CHECK(output.fragment.source.find("#define HBG_CONTACT_SHADOW_TEXTURE 1") != std::string::npos);
    CHECK(output.fragment.source.find("hbgEvaluateLightLoop") != std::string::npos);
    CHECK(output.fragment.source.find("hbgSampleDirectionalShadow") != std::string::npos);
    CHECK(output.fragment.source.find("uniform vec4 u_vfxProp_Metallic") != std::string::npos);
    CHECK(output.fragment.source.find("surfaceData.metallic = hbgSaturate((u_vfxProp_Metallic.x))") !=
          std::string::npos);
    CHECK(output.fragment.source.find("surfaceData.perceptualRoughness = hbgSaturate(0.6") !=
          std::string::npos);
    CHECK(output.fragment.source.find("HBG_SHADOW_POINT_SAMPLER") == std::string::npos);
    CHECK(output.fragment.source.find("HBG_SHADOW_AREA_SAMPLER") == std::string::npos);
    REQUIRE(output.fragment.bindings.size() == 1u);
    CHECK(output.fragment.bindings[0].stage == 0u);
    REQUIRE(output.vertex.bindings.size() == 3u);
    CHECK(output.vertex.bindings[0].stage == 12u);
    CHECK(output.vertex.bindings[1].stage == 13u);
    CHECK(output.vertex.bindings[2].stage == 14u);

    const std::string shaderc = environmentValue("VFX_TEST_SHADERC");
    const std::string bgfxSource = environmentValue("VFX_TEST_BGFX_SOURCE");
    const std::string shaderPack = environmentValue("VFX_TEST_SHADER_PACK");
    if (!shaderc.empty() && !bgfxSource.empty() && !shaderPack.empty()) {
        vfx::CompileOptions options;
        options.shaderc = shaderc;
        options.bgfxSource = bgfxSource;
        options.shaderPack = shaderPack;
        const vfx::CompileResult result = vfx::compileGraph(json, options, "lit.vfx.json");
        INFO(result.error);
        REQUIRE(result.ok());
        CHECK(result.binary.size() > kHeaderSize);
        CHECK(readU32(result.binary, 12) == 9u);
    }
}

TEST_CASE("vfx compiler emits soft particle output shaders") {
    constexpr std::string_view json = R"json({
      "version": 1, "name": "Soft",
      "systems": [{"name": "Main", "capacity": 64,
        "init": {"blocks": [{"type": "set_size", "size": 0.5}]},
        "outputs": [{"type": "quad", "lit": true, "blend": "alpha",
                     "softParticles": true, "softDistance": 0.75}]}]
    })json";
    vfx::ParseResult parsed = vfx::parseGraphJson(json, "soft.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    INFO(asset.error);
    REQUIRE(asset.error.empty());
    const vfx::detail::OutputProgram& output = asset.systems.front().outputs.front();
    CHECK(output.softParticles);
    CHECK(output.softDistance == doctest::Approx(0.75f));
    REQUIRE(output.fragment.bindings.size() == 2u);
    CHECK(output.fragment.bindings[1].kind == vfx::detail::BindingKind::Texture);
    CHECK(output.fragment.bindings[1].stage == 4u);
    CHECK(output.fragment.bindings[1].index == vfx::kSceneDepthBindingIndex);
    CHECK(output.fragment.source.find("SAMPLER2D(s_vfxSceneDepth, 4)") != std::string::npos);
    CHECK(output.fragment.source.find("u_vfxSoftParams") != std::string::npos);
    CHECK(output.fragment.source.find("u_global_invViewProj") != std::string::npos);
    CHECK(output.fragment.source.find("surfaceData.alpha *= softFade") != std::string::npos);

    constexpr std::string_view unlitJson = R"json({
      "version": 1, "name": "SoftUnlit",
      "systems": [{"name": "Main", "capacity": 64,
        "outputs": [{"type": "quad", "blend": "additive",
                     "softParticles": true, "softDistance": 0.4}]}]
    })json";
    vfx::ParseResult unlitParsed = vfx::parseGraphJson(unlitJson, "soft_unlit.vfx.json");
    REQUIRE(unlitParsed.ok());
    vfx::detail::CompiledAsset unlitAsset =
        vfx::detail::generatePrograms(std::move(unlitParsed.graph));
    INFO(unlitAsset.error);
    REQUIRE(unlitAsset.error.empty());
    const vfx::detail::OutputProgram& unlitOutput = unlitAsset.systems.front().outputs.front();
    CHECK(unlitOutput.fragment.source.find("#include \"common/common.sc\"") != std::string::npos);
    CHECK(unlitOutput.fragment.source.find("color *= softFade") != std::string::npos);

    const std::string shaderc = environmentValue("VFX_TEST_SHADERC");
    const std::string bgfxSource = environmentValue("VFX_TEST_BGFX_SOURCE");
    const std::string shaderPack = environmentValue("VFX_TEST_SHADER_PACK");
    if (!shaderc.empty() && !bgfxSource.empty() && !shaderPack.empty()) {
        vfx::CompileOptions options;
        options.shaderc = shaderc;
        options.bgfxSource = bgfxSource;
        options.shaderPack = shaderPack;
        const vfx::CompileResult result = vfx::compileGraph(json, options, "soft.vfx.json");
        INFO(result.error);
        REQUIRE(result.ok());
        CHECK(result.binary.size() > kHeaderSize);
    }
}

TEST_CASE("vfx compiler reports unsupported V1 features with paths") {
    const std::string sorted = R"json({
      "version": 1, "name": "Sorted", "properties": [],
      "systems": [{"name": "Main", "capacity": 64,
        "sort": {"mode": "distance", "order": "ascending"},
        "outputs": [{"type": "quad", "sort": "distance"}]}]
    })json";
    vfx::ParseResult sortedParsed = vfx::parseGraphJson(sorted);
    REQUIRE(sortedParsed.ok());
    vfx::detail::CompiledAsset sortedAsset =
        vfx::detail::generatePrograms(std::move(sortedParsed.graph));
    REQUIRE(sortedAsset.error.empty());
    REQUIRE(sortedAsset.systems.size() == 1u);
    const vfx::detail::CompiledSystem& sortedSystem = sortedAsset.systems.front();
    REQUIRE(sortedSystem.kernels.size() == 9u);
    CHECK(sortedSystem.kernels[5].task == vfx::detail::KernelTask::SortBitonic);
    CHECK(sortedSystem.kernels[6].task == vfx::detail::KernelTask::FillIndirect);
    CHECK(sortedSystem.kernels[5].shader.source.find("sortLess") != std::string::npos);
    CHECK(sortedSystem.kernels[5].shader.source.find("SHARED float s_sortKeys") !=
          std::string::npos);
    CHECK(sortedSystem.kernels[4].shader.source.find("u_global_cameraPos") != std::string::npos);
    CHECK(sortedSystem.kernels[4].shader.source.find("rawStoreFloat(s_vfxRenderKVP") !=
          std::string::npos);
    CHECK(static_cast<int>(sortedSystem.outputs.front().sortMode) ==
          static_cast<int>(vfx::SortMode::Distance));

    const std::string merged = R"json({
      "version": 1, "name": "Merged", "properties": [],
      "systems": [{"name": "Main", "capacity": 8192,
        "sort": {"mode": "distance", "order": "descending"},
        "outputs": [{"type": "quad", "sort": "distance"}]}]
    })json";
    vfx::ParseResult mergedParsed = vfx::parseGraphJson(merged);
    REQUIRE(mergedParsed.ok());
    vfx::detail::CompiledAsset mergedAsset =
        vfx::detail::generatePrograms(std::move(mergedParsed.graph));
    REQUIRE(mergedAsset.error.empty());
    const vfx::detail::CompiledSystem& mergedSystem = mergedAsset.systems.front();
    REQUIRE(mergedSystem.kernels.size() == 10u);
    CHECK(mergedSystem.kernels[5].task == vfx::detail::KernelTask::SortPrepass);
    CHECK(mergedSystem.kernels[5].groups[0] == 1u);
    CHECK(mergedSystem.kernels[6].task == vfx::detail::KernelTask::SortMerge);
    CHECK(mergedSystem.kernels[6].groups[0] == 128u);
    CHECK(mergedSystem.kernels[6].shader.source.find("loadSource") != std::string::npos);
    CHECK(mergedSystem.kernels[6].shader.source.find("sortLess") != std::string::npos);
    CHECK(mergedSystem.kernels[5].shader.source.find("u_vfx_ids.z") != std::string::npos);

    const std::string custom = R"json({
      "version": 1, "name": "CustomSort", "properties": [],
      "attributes": [{"name": "sortKey", "type": "float"}],
      "systems": [{"name": "Main", "capacity": 64,
        "sort": {"mode": "custom", "order": "descending"},
        "outputs": [{"type": "quad", "sort": "custom"}]}]
    })json";
    vfx::ParseResult customParsed = vfx::parseGraphJson(custom);
    REQUIRE(customParsed.ok());
    vfx::detail::CompiledAsset customAsset =
        vfx::detail::generatePrograms(std::move(customParsed.graph));
    REQUIRE(customAsset.error.empty());
    CHECK(customAsset.systems.front().kernels[4].shader.source.find("attributes.Load_sortKey()") !=
          std::string::npos);

    const std::string depth = R"json({
      "version": 1, "name": "DepthSort", "properties": [],
      "systems": [{"name": "Main", "capacity": 64,
        "sort": {"mode": "cameraDepth", "order": "ascending"},
        "outputs": [{"type": "quad", "sort": "cameraDepth"}]}]
    })json";
    vfx::ParseResult depthParsed = vfx::parseGraphJson(depth);
    REQUIRE(depthParsed.ok());
    vfx::detail::CompiledAsset depthAsset =
        vfx::detail::generatePrograms(std::move(depthParsed.graph));
    REQUIRE(depthAsset.error.empty());
    const vfx::detail::CompiledSystem& depthSystem = depthAsset.systems.front();
    CHECK(depthSystem.kernels[4].shader.source.find("u_global_invView") != std::string::npos);
    CHECK(depthSystem.kernels[4].shader.source.find("cameraForward") != std::string::npos);
    CHECK(static_cast<int>(depthSystem.outputs.front().sortMode) ==
          static_cast<int>(vfx::SortMode::CameraDepth));

    const std::string youngest = R"json({
      "version": 1, "name": "YoungestSort", "properties": [],
      "systems": [{"name": "Main", "capacity": 64,
        "sort": {"mode": "youngest", "order": "ascending"},
        "outputs": [{"type": "quad", "sort": "youngest"}]}]
    })json";
    vfx::ParseResult youngestParsed = vfx::parseGraphJson(youngest);
    REQUIRE(youngestParsed.ok());
    vfx::detail::CompiledAsset youngestAsset =
        vfx::detail::generatePrograms(std::move(youngestParsed.graph));
    REQUIRE(youngestAsset.error.empty());
    const vfx::detail::CompiledSystem& youngestSystem = youngestAsset.systems.front();
    CHECK(youngestSystem.kernels[4].shader.source.find("attributes.Load_age()") !=
          std::string::npos);
    CHECK(static_cast<int>(youngestSystem.outputs.front().sortMode) ==
          static_cast<int>(vfx::SortMode::YoungestInFront));

    const std::string missingCustom = R"json({
      "version": 1, "name": "MissingCustomSort", "properties": [],
      "systems": [{"name": "Main", "capacity": 64,
        "sort": {"mode": "custom", "order": "ascending"},
        "outputs": [{"type": "quad", "sort": "custom"}]}]
    })json";
    vfx::ParseResult missingParsed = vfx::parseGraphJson(missingCustom);
    REQUIRE(missingParsed.ok());
    vfx::detail::CompiledAsset missingAsset =
        vfx::detail::generatePrograms(std::move(missingParsed.graph));
    CHECK(missingAsset.error.find("systems[0].sort.mode") != std::string::npos);
}

TEST_CASE("vfx compileGraph requires an explicit shader toolchain") {
    const vfx::CompileResult result = vfx::compileGraph("{}", vfx::CompileOptions{});
    CHECK_FALSE(result.ok());
    CHECK(result.error.find("shaderc") != std::string::npos);
}

TEST_CASE("vfx compileGraph bakes and checks a minimal asset when tooling is available") {
    const std::string shaderc = environmentValue("VFX_TEST_SHADERC");
    const std::string bgfxSource = environmentValue("VFX_TEST_BGFX_SOURCE");
    if (shaderc.empty() || bgfxSource.empty()) {
        return;
    }
    vfx::CompileOptions options;
    options.shaderc = shaderc;
    options.bgfxSource = bgfxSource;
    const vfx::CompileResult result =
        vfx::compileGraphFile(sourcePath() / "tests/assets/minimal_unlit.vfx.json", options);
    REQUIRE(result.ok());
    REQUIRE(result.binary.size() > kHeaderSize);
    CHECK(result.binary[0] == std::byte{'V'});
    CHECK(result.binary[1] == std::byte{'F'});
    CHECK(result.binary[2] == std::byte{'X'});
    CHECK(result.binary[3] == std::byte{'B'});
    CHECK(readU16(result.binary, 4) == 6u);
    CHECK(readU16(result.binary, 6) == kHeaderSize);
    CHECK(readU32(result.binary, 12) == 9u);

    std::size_t kernelsOffset = 0;
    std::size_t kernelsSize = 0;
    for (std::uint32_t i = 0; i < readU32(result.binary, 12); ++i) {
        const std::size_t table = kHeaderSize + i * 16u;
        if (readU32(result.binary, table) == 6u) {
            kernelsOffset = readU32(result.binary, table + 4u);
            kernelsSize = readU32(result.binary, table + 8u);
            break;
        }
    }
    REQUIRE(kernelsOffset != 0u);
    const std::uint32_t kernelCount = readU32(result.binary, kernelsOffset);
    CHECK(kernelCount == 16u);
    std::uint32_t dxbcCount = 0;
    std::uint32_t spirvCount = 0;
    for (std::uint32_t i = 0; i < kernelCount; ++i) {
        const std::size_t record = kernelsOffset + 4u + i * 44u;
        const auto backend = static_cast<vfx::ShaderBackend>(static_cast<std::uint8_t>(result.binary[record + 6u]));
        const std::uint32_t blobOffset = readU32(result.binary, record + 28u);
        const std::uint32_t blobSize = readU32(result.binary, record + 32u);
        CHECK(blobOffset + blobSize <= kernelsSize);
        REQUIRE(blobSize > 4u);
        const std::byte* blob = result.binary.data() + kernelsOffset + blobOffset;
        const auto stage = static_cast<vfx::ShaderStage>(static_cast<std::uint8_t>(result.binary[record + 5u]));
        const char expectedPrefix = stage == vfx::ShaderStage::Compute
                                        ? 'C'
                                        : stage == vfx::ShaderStage::Vertex ? 'V' : 'F';
        CHECK(static_cast<std::uint8_t>(blob[0]) == static_cast<std::uint8_t>(expectedPrefix));
        CHECK(static_cast<std::uint8_t>(blob[1]) == static_cast<std::uint8_t>('S'));
        CHECK(static_cast<std::uint8_t>(blob[2]) == static_cast<std::uint8_t>('H'));
        if (backend == vfx::ShaderBackend::Dxbc) {
            ++dxbcCount;
        } else {
            ++spirvCount;
        }
    }
    CHECK(dxbcCount == 8u);
    CHECK(spirvCount == 8u);
    const std::string binaryText(reinterpret_cast<const char*>(result.binary.data()), result.binary.size());
    CHECK(binaryText.find("Unity") == std::string::npos);
    CHECK(binaryText.find("C:/") == std::string::npos);
}

TEST_CASE("vfx compileGraph bakes force and turbulence shaders when tooling is available") {
    const std::string shaderc = environmentValue("VFX_TEST_SHADERC");
    const std::string bgfxSource = environmentValue("VFX_TEST_BGFX_SOURCE");
    if (shaderc.empty() || bgfxSource.empty()) {
        return;
    }
    vfx::CompileOptions options;
    options.shaderc = shaderc;
    options.bgfxSource = bgfxSource;
    const vfx::CompileResult result =
        vfx::compileGraphFile(sourcePath() / "tests/assets/forces_1024.vfx.json", options);
    REQUIRE(result.ok());
    CHECK(result.binary.size() > kHeaderSize);
    CHECK(readU32(result.binary, 12) == 9u);
}


TEST_CASE("vfx compiler expands subgraphs to equivalent kernels") {
    constexpr std::string_view withSubgraphs = R"json(
    {
      "version": 1,
      "name": "SubgraphEquivalence",
      "subgraphs": [
        {
          "name": "BlendColor",
          "inputs": [
            {"name": "Color", "type": "vector3", "default": [0.25, 0.5, 1.0]},
            {"name": "Offset", "type": "vector3", "default": [0.125, 0.25, 0.0]}
          ],
          "outputs": [
            {"name": "Result", "type": "vector3",
             "value": {"op": "add", "a": {"op": "input", "name": "Color"},
                       "b": {"op": "input", "name": "Offset"}}}
          ]
        },
        {
          "name": "Fall",
          "inputs": [
            {"name": "Gravity", "type": "vector3", "default": [0, -9.81, 0]},
            {"name": "Drag", "type": "float", "default": 0.25}
          ],
          "outputs": [],
          "update": {"blocks": [
            {"type": "gravity", "gravity": {"op": "input", "name": "Gravity"}},
            {"type": "drag", "drag": {"op": "input", "name": "Drag"}},
            {"type": "integrate"}
          ]}
        }
      ],
      "systems": [{
        "name": "Main",
        "capacity": 64,
        "init": {"blocks": [
          {"type": "set_color", "color": {"op": "subgraph", "name": "BlendColor",
            "args": {"Color": [0.25, 0.5, 1.0]}}}
        ]},
        "update": {"blocks": [
          {"type": "subgraph", "name": "Fall", "args": {"Gravity": [0, -4, 0]}},
          {"type": "age"}
        ]},
        "outputs": [{"type": "quad", "lit": false, "blend": "alpha"}]
      }]
    }
    )json";
    constexpr std::string_view flattened = R"json(
    {
      "version": 1,
      "name": "SubgraphEquivalence",
      "systems": [{
        "name": "Main",
        "capacity": 64,
        "init": {"blocks": [
          {"type": "set_color", "color": [0.375, 0.75, 1.0]}
        ]},
        "update": {"blocks": [
          {"type": "gravity", "gravity": [0, -4, 0]},
          {"type": "drag", "drag": 0.25},
          {"type": "integrate"},
          {"type": "age"}
        ]},
        "outputs": [{"type": "quad", "lit": false, "blend": "alpha"}]
      }]
    }
    )json";

    vfx::ParseResult nested = vfx::parseGraphJson(withSubgraphs);
    vfx::ParseResult direct = vfx::parseGraphJson(flattened);
    REQUIRE(nested.ok());
    REQUIRE(direct.ok());
    vfx::detail::CompiledAsset nestedAsset = vfx::detail::generatePrograms(std::move(nested.graph));
    vfx::detail::CompiledAsset directAsset = vfx::detail::generatePrograms(std::move(direct.graph));
    INFO(nestedAsset.error);
    INFO(directAsset.error);
    REQUIRE(nestedAsset.error.empty());
    REQUIRE(directAsset.error.empty());
    REQUIRE(nestedAsset.systems.size() == 1u);
    REQUIRE(directAsset.systems.size() == 1u);
    const vfx::detail::CompiledSystem& nestedSystem = nestedAsset.systems[0];
    const vfx::detail::CompiledSystem& directSystem = directAsset.systems[0];
    REQUIRE(nestedSystem.kernels.size() == directSystem.kernels.size());
    for (std::size_t i = 0; i < nestedSystem.kernels.size(); ++i) {
        CHECK(nestedSystem.kernels[i].shader.source == directSystem.kernels[i].shader.source);
        CHECK(nestedSystem.kernels[i].shader.varyings == directSystem.kernels[i].shader.varyings);
    }
    REQUIRE(nestedSystem.outputs.size() == directSystem.outputs.size());
    CHECK(nestedSystem.outputs[0].vertex.source == directSystem.outputs[0].vertex.source);
    CHECK(nestedSystem.outputs[0].fragment.source == directSystem.outputs[0].fragment.source);
}

TEST_CASE("vfx compiler emits custom HLSL inside a scoped kernel block") {
    constexpr std::string_view json = R"json(
    {"version":1,"name":"CustomHLSL",
     "properties":[{"name":"Scale","type":"float","default":2.0}],
     "systems":[{"name":"Main","capacity":8,
       "init":{"blocks":[
         {"type":"custom_hlsl","code":"VFX_SET_ATTR(position, float3(0.0, 1.0, 0.0));",
          "writes":["position"]}]},
       "update":{"blocks":[
         {"type":"custom_hlsl",
          "code":"VFX_SET_ATTR(position, VFX_ATTR(position) + float3(0.0, VFX_DT, 0.0) * VFX_PROP(Scale));",
          "reads":["position"],"writes":["position"]},
         {"type":"age"}]},
       "outputs":[{}]}]}
    )json";
    vfx::ParseResult parsed = vfx::parseGraphJson(json);
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    INFO(asset.error);
    REQUIRE(asset.error.empty());
    REQUIRE(asset.systems.size() == 1u);
    const vfx::detail::CompiledSystem& system = asset.systems[0];
    CHECK(system.usage.writes.count("position") == 1u);
    CHECK(system.usage.reads.count("position") == 1u);

    const vfx::detail::KernelProgram* init = nullptr;
    const vfx::detail::KernelProgram* update = nullptr;
    for (const vfx::detail::KernelProgram& kernel : system.kernels) {
        if (kernel.task == vfx::detail::KernelTask::Init) {
            init = &kernel;
        } else if (kernel.task == vfx::detail::KernelTask::Update) {
            update = &kernel;
        }
    }
    REQUIRE(init != nullptr);
    REQUIRE(update != nullptr);
    CHECK(init->shader.source.find("VFX_SET_ATTR(position, float3(0.0, 1.0, 0.0));") !=
          std::string::npos);
    CHECK(update->shader.source.find("VFX_ATTR(position) + float3(0.0, VFX_DT, 0.0) * VFX_PROP(Scale)") !=
          std::string::npos);
    CHECK(update->shader.source.find("#define VFX_SET_ATTR(name, value) a_##name = (value)") !=
          std::string::npos);
    CHECK(update->shader.source.find("#define VFX_PROP_Scale") != std::string::npos);
    CHECK(update->shader.source.find("custom_hlsl") == std::string::npos);
}

TEST_CASE("vfx compileGraphFile bakes subgraph and custom HLSL fixtures for both backends when tooling is available") {
    const std::string shaderc = environmentValue("VFX_TEST_SHADERC");
    const std::string bgfxSource = environmentValue("VFX_TEST_BGFX_SOURCE");
    if (shaderc.empty() || bgfxSource.empty()) {
        return;
    }
    vfx::CompileOptions options;
    options.shaderc = shaderc;
    options.bgfxSource = bgfxSource;
    for (const char* name : {"subgraph_visual", "custom_hlsl_visual"}) {
        INFO(name);
        const vfx::CompileResult result =
            vfx::compileGraphFile(sourcePath() / "tests/assets" / (std::string(name) + ".vfx.json"), options);
        REQUIRE(result.ok());
        REQUIRE(result.binary.size() > kHeaderSize);
        CHECK(result.binary[0] == std::byte{'V'});
        CHECK(result.binary[1] == std::byte{'F'});
        CHECK(result.binary[2] == std::byte{'X'});
        CHECK(result.binary[3] == std::byte{'B'});
        CHECK(readU16(result.binary, 4) == 6u);
        CHECK(readU32(result.binary, 12) == 9u);
        const std::string binaryText(reinterpret_cast<const char*>(result.binary.data()),
                                     result.binary.size());
        CHECK(binaryText.find("C:/") == std::string::npos);
    }
}

TEST_CASE("vfx compileGraph bakes custom HLSL for both backends when tooling is available") {
    const std::string shaderc = environmentValue("VFX_TEST_SHADERC");
    const std::string bgfxSource = environmentValue("VFX_TEST_BGFX_SOURCE");
    if (shaderc.empty() || bgfxSource.empty()) {
        return;
    }
    constexpr std::string_view json = R"json(
    {"version":1,"name":"CustomHLSLBake",
     "systems":[{"name":"Main","capacity":8,
       "init":{"blocks":[{"type":"custom_hlsl",
         "code":"VFX_SET_ATTR(position, float3(0.0, 1.0, 0.0));","writes":["position"]}]},
       "update":{"blocks":[{"type":"custom_hlsl",
         "code":"VFX_SET_ATTR(position, VFX_ATTR(position) + float3(0.0, VFX_DT, 0.0));",
         "reads":["position"],"writes":["position"]},{"type":"age"}]},
       "outputs":[{}]}]}
    )json";
    vfx::CompileOptions options;
    options.shaderc = shaderc;
    options.bgfxSource = bgfxSource;
    const vfx::CompileResult result = vfx::compileGraph(json, options);
    REQUIRE(result.ok());
    REQUIRE(result.binary.size() > kHeaderSize);
    CHECK(readU32(result.binary, 12) == 9u);
}
TEST_CASE("vfx compiler emits mesh and ribbon geometry") {
    vfx::ParseResult mesh =
        vfx::loadGraphFile(sourcePath() / "tests/assets/mesh_visual.vfx.json");
    REQUIRE(mesh.ok());
    vfx::detail::CompiledAsset compiledMesh =
        vfx::detail::generatePrograms(std::move(mesh.graph));
    INFO(compiledMesh.error);
    REQUIRE(compiledMesh.error.empty());
    REQUIRE(compiledMesh.systems.size() == 1u);
    REQUIRE(compiledMesh.systems[0].outputs.size() == 1u);
    const vfx::detail::OutputProgram& meshOutput = compiledMesh.systems[0].outputs[0];
    CHECK(meshOutput.vertexCount == 36u);
    CHECK_FALSE(meshOutput.ribbon);
    CHECK(meshOutput.vertex.source.find("localVertex = vertexID % 36u") != std::string::npos);
    CHECK(meshOutput.vertex.source.find("rotated + position") != std::string::npos);
    CHECK(meshOutput.vertex.source.find("vfxOutputTransformPosition") != std::string::npos);
    CHECK(meshOutput.vertex.source.find("faceNormal") != std::string::npos);
    CHECK(meshOutput.vertex.source.find("u_vfxParticleBand") != std::string::npos);

    vfx::ParseResult ribbon =
        vfx::loadGraphFile(sourcePath() / "tests/assets/ribbon_visual.vfx.json");
    REQUIRE(ribbon.ok());
    vfx::detail::CompiledAsset compiledRibbon =
        vfx::detail::generatePrograms(std::move(ribbon.graph));
    INFO(compiledRibbon.error);
    REQUIRE(compiledRibbon.error.empty());
    REQUIRE(compiledRibbon.systems.size() == 1u);
    REQUIRE(compiledRibbon.systems[0].outputs.size() == 1u);
    const vfx::detail::OutputProgram& ribbonOutput = compiledRibbon.systems[0].outputs[0];
    CHECK(ribbonOutput.vertexCount == 12u);
    CHECK(ribbonOutput.ribbon);
    CHECK(compiledRibbon.systems[0].layout.strideWords == 30u);
    CHECK(compiledRibbon.systems[0].layout.find(vfx::kRibbonHistoryAttribute) != nullptr);
    CHECK(ribbonOutput.vertex.source.find("attributes.Load_oldPosition()") != std::string::npos);
    CHECK(ribbonOutput.vertex.source.find("attributes.Load___vfxRibbonHistory()") != std::string::npos);
    CHECK(ribbonOutput.vertex.source.find("ribbonSegment") != std::string::npos);
    CHECK(ribbonOutput.vertex.source.find("vfxRibbonSide") != std::string::npos);
    CHECK(ribbonOutput.vertex.source.find("u_vfxParticleBand") != std::string::npos);
    const auto findKernelTask = [](const vfx::detail::CompiledSystem& system,
                                   vfx::detail::KernelTask task) {
        return std::find_if(system.kernels.begin(), system.kernels.end(),
                            [task](const vfx::detail::KernelProgram& kernel) {
                                return kernel.task == task;
                            });
    };
    const auto ribbonInit = findKernelTask(compiledRibbon.systems[0],
                                           vfx::detail::KernelTask::Init);
    const auto ribbonUpdate = findKernelTask(compiledRibbon.systems[0],
                                             vfx::detail::KernelTask::Update);
    REQUIRE(ribbonInit != compiledRibbon.systems[0].kernels.end());
    REQUIRE(ribbonUpdate != compiledRibbon.systems[0].kernels.end());
    CHECK(ribbonInit->shader.source.find("a___vfxRibbonHistory = a_position") !=
          std::string::npos);
    CHECK(ribbonUpdate->shader.source.find("a___vfxRibbonHistory = a_oldPosition") !=
          std::string::npos);

    vfx::ParseResult ribbonUV =
        vfx::loadGraphFile(sourcePath() / "tests/assets/ribbon_visual.vfx.json");
    REQUIRE(ribbonUV.ok());
    ribbonUV.graph->systems[0].outputs[0].ribbonTiling =
        vfx::RibbonTilingMode::RepeatPerSegment;
    ribbonUV.graph->systems[0].outputs[0].ribbonSwapUV = true;
    vfx::detail::CompiledAsset compiledRibbonUV =
        vfx::detail::generatePrograms(std::move(ribbonUV.graph));
    INFO(compiledRibbonUV.error);
    REQUIRE(compiledRibbonUV.error.empty());
    const std::string& uvSource = compiledRibbonUV.systems[0].outputs[0].vertex.source;
    CHECK(uvSource.find("ribbonBaseUV = vec2(corner.x, corner.y)") != std::string::npos);
    CHECK(uvSource.find("1.0 - ribbonBaseUV.y") != std::string::npos);

    vfx::ParseResult shadowMesh =
        vfx::loadGraphFile(sourcePath() / "tests/assets/mesh_visual.vfx.json");
    REQUIRE(shadowMesh.ok());
    shadowMesh.graph->systems[0].outputs[0].castShadows = true;
    shadowMesh.graph->systems[0].outputs[0].generateMotionVector = true;
    vfx::detail::CompiledAsset shadowCompiled =
        vfx::detail::generatePrograms(std::move(shadowMesh.graph));
    INFO(shadowCompiled.error);
    REQUIRE(shadowCompiled.error.empty());
    CHECK(shadowCompiled.systems[0].outputs[0].castShadows);
    CHECK(shadowCompiled.systems[0].outputs[0].generateMotionVector);

    vfx::ParseResult shadowRibbon =
        vfx::loadGraphFile(sourcePath() / "tests/assets/ribbon_visual.vfx.json");
    REQUIRE(shadowRibbon.ok());
    shadowRibbon.graph->systems[0].outputs[0].castShadows = true;
    vfx::detail::CompiledAsset shadowRibbonCompiled =
        vfx::detail::generatePrograms(std::move(shadowRibbon.graph));
    INFO(shadowRibbonCompiled.error);
    REQUIRE(shadowRibbonCompiled.error.empty());
    CHECK(shadowRibbonCompiled.systems[0].outputs[0].castShadows);
}

TEST_CASE("vfx compiler emits multi-segment ribbon history") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/ribbon_segments_visual.vfx.json");
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset compiled =
        vfx::detail::generatePrograms(std::move(parsed.graph));
    INFO(compiled.error);
    REQUIRE(compiled.error.empty());
    REQUIRE(compiled.systems.size() == 1u);
    REQUIRE(compiled.systems[0].outputs.size() == 1u);
    const vfx::detail::OutputProgram& output = compiled.systems[0].outputs[0];
    CHECK(output.vertexCount == 42u);
    CHECK(output.ribbon);
    CHECK(compiled.systems[0].layout.strideWords == 45u);
    CHECK(compiled.systems[0].layout.find(vfx::ribbonHistoryAttributeName(0)) != nullptr);
    CHECK(compiled.systems[0].layout.find(vfx::ribbonHistoryAttributeName(5)) != nullptr);
    CHECK(compiled.systems[0].layout.find(vfx::ribbonHistoryAttributeName(6)) == nullptr);
    CHECK(output.vertex.source.find("attributes.Load___vfxRibbonHistory5()") !=
          std::string::npos);
    CHECK(output.vertex.source.find("ribbonP7") != std::string::npos);
    CHECK(output.vertex.source.find("ribbonSide7") != std::string::npos);
    CHECK(output.vertex.source.find("/ 7.0, corner.y") != std::string::npos);

    const auto findKernelTask = [](const vfx::detail::CompiledSystem& system,
                                   vfx::detail::KernelTask task) {
        return std::find_if(system.kernels.begin(), system.kernels.end(),
                            [task](const vfx::detail::KernelProgram& kernel) {
                                return kernel.task == task;
                            });
    };
    const auto init = findKernelTask(compiled.systems[0], vfx::detail::KernelTask::Init);
    const auto update = findKernelTask(compiled.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(init != compiled.systems[0].kernels.end());
    REQUIRE(update != compiled.systems[0].kernels.end());
    CHECK(init->shader.source.find("a___vfxRibbonHistory5 = a_position") !=
          std::string::npos);
    CHECK(update->shader.source.find("a___vfxRibbonHistory5 = a___vfxRibbonHistory4") !=
          std::string::npos);
    CHECK(update->shader.source.find("a___vfxRibbonHistory = a_oldPosition") !=
          std::string::npos);

    vfx::ParseResult customUV =
        vfx::loadGraphFile(sourcePath() / "tests/assets/ribbon_custom_uv.vfx.json");
    REQUIRE(customUV.ok());
    vfx::detail::CompiledAsset compiledCustomUV =
        vfx::detail::generatePrograms(std::move(customUV.graph));
    INFO(compiledCustomUV.error);
    REQUIRE(compiledCustomUV.error.empty());
    const vfx::detail::OutputProgram& customOutput = compiledCustomUV.systems[0].outputs[0];
    CHECK(customOutput.vertexCount == 18u);
    CHECK(static_cast<int>(customOutput.ribbonTiling) ==
          static_cast<int>(vfx::RibbonTilingMode::Custom));
    CHECK(customOutput.vertex.source.find("uniform vec4 u_vfxProp_UOffset;") !=
          std::string::npos);
    CHECK(customOutput.vertex.source.find("vec2((u_vfxProp_UOffset.x), corner.y)") !=
          std::string::npos);
    CHECK(customOutput.ribbonTexCoord == doctest::Approx(0.0f));
    CHECK(customOutput.ribbonTexCoordProperty == "UOffset");

    vfx::ParseResult customConstant =
        vfx::loadGraphFile(sourcePath() / "tests/assets/ribbon_custom_uv.vfx.json");
    REQUIRE(customConstant.ok());
    customConstant.graph->systems[0].outputs[0].ribbonTexCoordProperty.clear();
    customConstant.graph->systems[0].outputs[0].ribbonTexCoord = 0.75f;
    vfx::detail::CompiledAsset compiledCustomConstant =
        vfx::detail::generatePrograms(std::move(customConstant.graph));
    INFO(compiledCustomConstant.error);
    REQUIRE(compiledCustomConstant.error.empty());
    CHECK(compiledCustomConstant.systems[0]
              .outputs[0]
              .vertex.source.find("vec2(0.75, corner.y)") != std::string::npos);

    vfx::ParseResult uvScale =
        vfx::loadGraphFile(sourcePath() / "tests/assets/uv_scale_visual.vfx.json");
    REQUIRE(uvScale.ok());
    vfx::detail::CompiledAsset compiledUVScale =
        vfx::detail::generatePrograms(std::move(uvScale.graph));
    INFO(compiledUVScale.error);
    REQUIRE(compiledUVScale.error.empty());
    const vfx::detail::OutputProgram& uvOutput = compiledUVScale.systems[0].outputs[0];
    CHECK(static_cast<int>(uvOutput.uvMode) ==
          static_cast<int>(vfx::UVMode::ScaleAndBias));
    CHECK(uvOutput.vertex.source.find("uniform vec4 u_vfxProp_UVScale;") !=
          std::string::npos);
    CHECK(uvOutput.vertex.source.find("uniform vec4 u_vfxProp_UVBias;") !=
          std::string::npos);
    CHECK(uvOutput.vertex.source.find(
              "v_uv = v_uv * (u_vfxProp_UVScale.xy) + (u_vfxProp_UVBias.xy);") !=
          std::string::npos);    CHECK(uvOutput.uvScaleProperty == "UVScale");
    CHECK(uvOutput.uvBiasProperty == "UVBias");

    vfx::ParseResult flipbook =
        vfx::loadGraphFile(sourcePath() / "tests/assets/flipbook_visual.vfx.json");
    REQUIRE(flipbook.ok());
    vfx::detail::CompiledAsset compiledFlipbook =
        vfx::detail::generatePrograms(std::move(flipbook.graph));
    INFO(compiledFlipbook.error);
    REQUIRE(compiledFlipbook.error.empty());
    const vfx::detail::OutputProgram& flipbookOutput = compiledFlipbook.systems[0].outputs[0];
    CHECK(static_cast<int>(flipbookOutput.uvMode) ==
          static_cast<int>(vfx::UVMode::Flipbook));
    CHECK(flipbookOutput.vertex.source.find("uniform vec4 u_vfxProp_Grid;") !=
          std::string::npos);
    CHECK(flipbookOutput.vertex.source.find("attributes.Load_texIndex()") !=
          std::string::npos);
    CHECK(flipbookOutput.vertex.source.find(
              "v_uv = (flipbookTile + v_uv) / flipbookDims;") != std::string::npos);
    CHECK(compiledFlipbook.systems[0].layout.find("texIndex") != nullptr);
    CHECK(compiledFlipbook.systems[0].layout.find("texIndex")->offsetWords == 27u);
    CHECK(compiledFlipbook.systems[0].layout.find("texIndexBlend") == nullptr);
    CHECK(compiledFlipbook.systems[0].layout.strideWords == 28u);
    const auto flipbookUpdate =
        findKernelTask(compiledFlipbook.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(flipbookUpdate != compiledFlipbook.systems[0].kernels.end());
    CHECK(flipbookUpdate->shader.source.find(
              "a_texIndex = mod(flipbookStart + flipbookPhase * flipbookFrames, "
              "flipbookFrames);") != std::string::npos);

    vfx::ParseResult motionBlend = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_motion_visual.vfx.json");
    REQUIRE(motionBlend.ok());
    vfx::detail::CompiledAsset compiledMotionBlend =
        vfx::detail::generatePrograms(std::move(motionBlend.graph));
    INFO(compiledMotionBlend.error);
    REQUIRE(compiledMotionBlend.error.empty());
    const vfx::detail::OutputProgram& motionOutput =
        compiledMotionBlend.systems[0].outputs[0];
    CHECK(static_cast<int>(motionOutput.uvMode) ==
          static_cast<int>(vfx::UVMode::FlipbookMotionBlend));
    CHECK(motionOutput.flipbookShadow);
    CHECK(motionOutput.motionVectorScale == doctest::Approx(1.0f));
    CHECK(motionOutput.motionVectorScaleProperty == "MotionScale");
    CHECK(motionOutput.alphaThresholdSet);
    CHECK(motionOutput.alphaThreshold == doctest::Approx(0.5f));
    CHECK(motionOutput.alphaThresholdProperty.empty());
    CHECK(motionOutput.fragment.source.find("SAMPLER2D(s_vfxMotionMap, 1);") !=
          std::string::npos);
    CHECK(motionOutput.fragment.source.find("uniform vec4 u_vfxMotionVectorParams;") !=
          std::string::npos);
    CHECK(motionOutput.fragment.source.find("texture2D(s_vfxMotionMap, v_uv)") !=
          std::string::npos);
    CHECK(motionOutput.fragment.source.find("texture2D(s_vfxMotionMap, v_uv2)") !=
          std::string::npos);
    REQUIRE(motionOutput.fragment.bindings.size() == 2u);
    CHECK(motionOutput.fragment.bindings[1].kind == vfx::detail::BindingKind::Texture);
    CHECK(motionOutput.fragment.bindings[1].stage == 1u);
    CHECK(compiledMotionBlend.systems[0].layout.find("texIndex") != nullptr);
    CHECK(compiledMotionBlend.systems[0].layout.find("texIndexBlend") != nullptr);

    vfx::ParseResult frameRate = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_visual.vfx.json");
    REQUIRE(frameRate.ok());
    auto& frameRateBlocks = frameRate.graph->systems[0].updateBlocks;
    const auto frameRatePlay =
        std::find_if(frameRateBlocks.begin(), frameRateBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(frameRatePlay != frameRateBlocks.end());
    frameRatePlay->parameters.object.clear();
    vfx::Value mode;
    mode.kind = vfx::Value::Kind::String;
    mode.string = "frameRate";
    frameRatePlay->parameters.object.emplace_back("mode", mode);
    vfx::Value reverse;
    reverse.kind = vfx::Value::Kind::Bool;
    reverse.boolean = true;
    frameRatePlay->parameters.object.emplace_back("reverse", reverse);
    vfx::detail::CompiledAsset compiledFrameRate =
        vfx::detail::generatePrograms(std::move(frameRate.graph));
    INFO(compiledFrameRate.error);
    REQUIRE(compiledFrameRate.error.empty());
    const auto frameRateUpdate =
        findKernelTask(compiledFrameRate.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(frameRateUpdate != compiledFrameRate.systems[0].kernels.end());
    CHECK(frameRateUpdate->shader.source.find(
              "a_texIndex = mod(a_texIndex - (24.0) * VFX_DT, flipbookFrames);") !=
          std::string::npos);

    vfx::ParseResult texIndex = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_texindex_visual.vfx.json");
    REQUIRE(texIndex.ok());
    vfx::detail::CompiledAsset compiledTexIndex =
        vfx::detail::generatePrograms(std::move(texIndex.graph));
    INFO(compiledTexIndex.error);
    REQUIRE(compiledTexIndex.error.empty());
    CHECK(compiledTexIndex.systems[0].outputs[0].vertex.source.find(
              "attributes.Load_texIndex()") != std::string::npos);
    CHECK(compiledTexIndex.systems[0].layout.find("texIndex") != nullptr);
    const auto texIndexInit =
        findKernelTask(compiledTexIndex.systems[0], vfx::detail::KernelTask::Init);
    REQUIRE(texIndexInit != compiledTexIndex.systems[0].kernels.end());
    CHECK(texIndexInit->shader.source.find("a_texIndex = lerp(") != std::string::npos);

    vfx::ParseResult blend = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_blend_visual.vfx.json");
    REQUIRE(blend.ok());
    vfx::detail::CompiledAsset compiledBlend =
        vfx::detail::generatePrograms(std::move(blend.graph));
    INFO(compiledBlend.error);
    REQUIRE(compiledBlend.error.empty());
    const vfx::detail::OutputProgram& blendOutput = compiledBlend.systems[0].outputs[0];
    CHECK(blendOutput.flipbookBlend);
    CHECK(compiledBlend.systems[0].layout.find("texIndexBlend") != nullptr);
    CHECK(compiledBlend.systems[0].layout.find("texIndexBlend")->offsetWords == 28u);
    CHECK(compiledBlend.systems[0].layout.strideWords == 29u);
    CHECK(blendOutput.vertex.varyings.find("v_uv2") != std::string::npos);
    CHECK(blendOutput.vertex.varyings.find("v_frameBlend") != std::string::npos);
    CHECK(blendOutput.vertex.source.find("attributes.Load_texIndexBlend()") !=
          std::string::npos);
    CHECK(blendOutput.vertex.source.find("v_frameBlend = frac(flipbookRaw);") !=
          std::string::npos);
    CHECK(blendOutput.fragment.source.find(
              "mix(texture2D(s_vfxMain, v_uv), texture2D(s_vfxMain, v_uv2), "
              "saturate(v_frameBlend))") != std::string::npos);
    const auto blendUpdate =
        findKernelTask(compiledBlend.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(blendUpdate != compiledBlend.systems[0].kernels.end());
    CHECK(blendUpdate->shader.source.find("a_texIndexBlend = 1.0;") != std::string::npos);

    vfx::ParseResult rangeRow = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_blend_visual.vfx.json");
    REQUIRE(rangeRow.ok());
    auto& rangeRowBlocks = rangeRow.graph->systems[0].updateBlocks;
    const auto rangeRowPlay =
        std::find_if(rangeRowBlocks.begin(), rangeRowBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(rangeRowPlay != rangeRowBlocks.end());
    vfx::Value rowRange;
    rowRange.kind = vfx::Value::Kind::String;
    rowRange.string = "flipbookRow";
    rangeRowPlay->parameters.object.emplace_back("animationRange", rowRange);
    vfx::Value rowIndex;
    rowIndex.kind = vfx::Value::Kind::Number;
    rowIndex.number = 1.0;
    rangeRowPlay->parameters.object.emplace_back("index", rowIndex);
    vfx::Value rowClamp;
    rowClamp.kind = vfx::Value::Kind::Bool;
    rowClamp.boolean = true;
    rangeRowPlay->parameters.object.emplace_back("clampBlending", rowClamp);
    vfx::detail::CompiledAsset compiledRangeRow =
        vfx::detail::generatePrograms(std::move(rangeRow.graph));
    INFO(compiledRangeRow.error);
    REQUIRE(compiledRangeRow.error.empty());
    const auto rangeRowUpdate =
        findKernelTask(compiledRangeRow.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(rangeRowUpdate != compiledRangeRow.systems[0].kernels.end());
    CHECK(rangeRowUpdate->shader.source.find("const float flipbookRow = clamp(floor(") !=
          std::string::npos);
    CHECK(rangeRowUpdate->shader.source.find("const float flipbookLength = flipbookCols;") !=
          std::string::npos);
    CHECK(rangeRowUpdate->shader.source.find("const float flipbookStride = 1.0;") !=
          std::string::npos);
    CHECK(rangeRowUpdate->shader.source.find("const float flipbookHalfFrame = 0.5 /") !=
          std::string::npos);
    CHECK(rangeRowUpdate->shader.source.find(
              "a_texIndexBlend = flipbookFirst + flipbookNextOffset * flipbookStride - "
              "flipbookFrame;") != std::string::npos);

    vfx::ParseResult rangeColumn = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_blend_visual.vfx.json");
    REQUIRE(rangeColumn.ok());
    auto& rangeColumnBlocks = rangeColumn.graph->systems[0].updateBlocks;
    const auto rangeColumnPlay =
        std::find_if(rangeColumnBlocks.begin(), rangeColumnBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(rangeColumnPlay != rangeColumnBlocks.end());
    vfx::Value columnRange;
    columnRange.kind = vfx::Value::Kind::String;
    columnRange.string = "flipbookColumn";
    rangeColumnPlay->parameters.object.emplace_back("animationRange", columnRange);
    vfx::Value columnIndex;
    columnIndex.kind = vfx::Value::Kind::Number;
    columnIndex.number = 1.0;
    rangeColumnPlay->parameters.object.emplace_back("index", columnIndex);
    vfx::detail::CompiledAsset compiledRangeColumn =
        vfx::detail::generatePrograms(std::move(rangeColumn.graph));
    INFO(compiledRangeColumn.error);
    REQUIRE(compiledRangeColumn.error.empty());
    const auto rangeColumnUpdate =
        findKernelTask(compiledRangeColumn.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(rangeColumnUpdate != compiledRangeColumn.systems[0].kernels.end());
    CHECK(rangeColumnUpdate->shader.source.find("const float flipbookColumn = clamp(floor(") !=
          std::string::npos);
    CHECK(rangeColumnUpdate->shader.source.find("const float flipbookLength = flipbookRows;") !=
          std::string::npos);
    CHECK(rangeColumnUpdate->shader.source.find("const float flipbookStride = flipbookCols;") !=
          std::string::npos);

    vfx::ParseResult rangeFrames = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_range_visual.vfx.json");
    REQUIRE(rangeFrames.ok());
    vfx::detail::CompiledAsset compiledRangeFrames =
        vfx::detail::generatePrograms(std::move(rangeFrames.graph));
    INFO(compiledRangeFrames.error);
    REQUIRE(compiledRangeFrames.error.empty());
    const auto rangeFramesUpdate =
        findKernelTask(compiledRangeFrames.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(rangeFramesUpdate != compiledRangeFrames.systems[0].kernels.end());
    CHECK(rangeFramesUpdate->shader.source.find("const vec2 flipbookFrameRange = float2(1.0, 3.0);") !=
          std::string::npos);
    CHECK(rangeFramesUpdate->shader.source.find("const float flipbookRangeLast = clamp(") !=
          std::string::npos);
    CHECK(rangeFramesUpdate->shader.source.find(
              "const float flipbookLength = max(flipbookRangeLast - flipbookRangeFirst + 1.0, "
              "1.0);") != std::string::npos);
    CHECK(rangeFramesUpdate->shader.source.find("const float flipbookHalfFrame = 0.5 /") !=
          std::string::npos);

    vfx::ParseResult frameRange = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_framerange_visual.vfx.json");
    REQUIRE(frameRange.ok());
    vfx::detail::CompiledAsset compiledFrameRange =
        vfx::detail::generatePrograms(std::move(frameRange.graph));
    INFO(compiledFrameRange.error);
    REQUIRE(compiledFrameRange.error.empty());
    const auto frameRangeUpdate =
        findKernelTask(compiledFrameRange.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(frameRangeUpdate != compiledFrameRange.systems[0].kernels.end());
    CHECK(frameRangeUpdate->shader.source.find(
              "if (a_texIndex < flipbookFirst || a_texIndex >= flipbookFirst") !=
          std::string::npos);
    CHECK(frameRangeUpdate->shader.source.find(
              "flipbookNextOffset = mod(flipbookOffset + (24.0) * VFX_DT, flipbookLength);") !=
          std::string::npos);
    CHECK(frameRangeUpdate->shader.source.find("const float flipbookNextFrame = floor(") !=
          std::string::npos);
    CHECK(frameRangeUpdate->shader.source.find("const float flipbookRenderFrame = floor(") !=
          std::string::npos);
    vfx::ParseResult randomCycles = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_random_visual.vfx.json");
    REQUIRE(randomCycles.ok());
    vfx::detail::CompiledAsset compiledRandomCycles =
        vfx::detail::generatePrograms(std::move(randomCycles.graph));
    INFO(compiledRandomCycles.error);
    REQUIRE(compiledRandomCycles.error.empty());
    const auto randomCyclesUpdate =
        findKernelTask(compiledRandomCycles.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(randomCyclesUpdate != compiledRandomCycles.systems[0].kernels.end());
    CHECK(randomCyclesUpdate->shader.source.find("flipbookCycles = max((floor(") !=
          std::string::npos);
    CHECK(randomCyclesUpdate->shader.source.find("vfxRand(a_seed ^") != std::string::npos);

    vfx::ParseResult randomFrameRate = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_blend_visual.vfx.json");
    REQUIRE(randomFrameRate.ok());
    auto& randomFrameRateBlocks = randomFrameRate.graph->systems[0].updateBlocks;
    const auto randomFrameRatePlay =
        std::find_if(randomFrameRateBlocks.begin(), randomFrameRateBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(randomFrameRatePlay != randomFrameRateBlocks.end());
    randomFrameRatePlay->parameters.object.clear();
    vfx::Value randomRateMode;
    randomRateMode.kind = vfx::Value::Kind::String;
    randomRateMode.string = "frameRate";
    randomFrameRatePlay->parameters.object.emplace_back("mode", randomRateMode);
    vfx::Value randomRateKind;
    randomRateKind.kind = vfx::Value::Kind::String;
    randomRateKind.string = "random";
    randomFrameRatePlay->parameters.object.emplace_back("frameRateMode", randomRateKind);
    vfx::Value randomRateRange;
    randomRateRange.kind = vfx::Value::Kind::Array;
    vfx::Value randomRateMin;
    randomRateMin.kind = vfx::Value::Kind::Number;
    randomRateMin.number = 24.0;
    vfx::Value randomRateMax;
    randomRateMax.kind = vfx::Value::Kind::Number;
    randomRateMax.number = 30.0;
    randomRateRange.array.push_back(randomRateMin);
    randomRateRange.array.push_back(randomRateMax);
    randomFrameRatePlay->parameters.object.emplace_back("frameRate", randomRateRange);
    vfx::detail::CompiledAsset compiledRandomFrameRate =
        vfx::detail::generatePrograms(std::move(randomFrameRate.graph));
    INFO(compiledRandomFrameRate.error);
    REQUIRE(compiledRandomFrameRate.error.empty());
    const auto randomFrameRateUpdate =
        findKernelTask(compiledRandomFrameRate.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(randomFrameRateUpdate != compiledRandomFrameRate.systems[0].kernels.end());
    CHECK(randomFrameRateUpdate->shader.source.find("lerp((float2(24.0, 30.0)).x") !=
          std::string::npos);
    CHECK(randomFrameRateUpdate->shader.source.find("vfxRand(a_seed ^") != std::string::npos);

    vfx::ParseResult seedRate = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_seed_visual.vfx.json");
    REQUIRE(seedRate.ok());
    vfx::detail::CompiledAsset compiledSeedRate =
        vfx::detail::generatePrograms(std::move(seedRate.graph));
    INFO(compiledSeedRate.error);
    REQUIRE(compiledSeedRate.error.empty());
    const auto seedRateUpdate =
        findKernelTask(compiledSeedRate.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(seedRateUpdate != compiledSeedRate.systems[0].kernels.end());
    CHECK(seedRateUpdate->shader.source.find("vfxRand(a_seed ^") != std::string::npos);
    CHECK(seedRateUpdate->shader.source.find(" ^ (7u)") != std::string::npos);

    vfx::ParseResult curveFrameRate = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_curve_visual.vfx.json");
    REQUIRE(curveFrameRate.ok());
    vfx::detail::CompiledAsset compiledCurveFrameRate =
        vfx::detail::generatePrograms(std::move(curveFrameRate.graph));
    INFO(compiledCurveFrameRate.error);
    REQUIRE(compiledCurveFrameRate.error.empty());
    const auto curveFrameRateUpdate =
        findKernelTask(compiledCurveFrameRate.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(curveFrameRateUpdate != compiledCurveFrameRate.systems[0].kernels.end());
    CHECK(curveFrameRateUpdate->shader.source.find(
              "vfxSampleCurve_RateCurve(VFX_LIFETIME_RATIO)") != std::string::npos);

    vfx::ParseResult curveBySpeed = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_curve_visual.vfx.json");
    REQUIRE(curveBySpeed.ok());
    auto& curveBySpeedBlocks = curveBySpeed.graph->systems[0].updateBlocks;
    const auto curveBySpeedPlay =
        std::find_if(curveBySpeedBlocks.begin(), curveBySpeedBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(curveBySpeedPlay != curveBySpeedBlocks.end());
    curveBySpeedPlay->parameters.object.clear();
    vfx::Value bySpeedMode;
    bySpeedMode.kind = vfx::Value::Kind::String;
    bySpeedMode.string = "frameRate";
    curveBySpeedPlay->parameters.object.emplace_back("mode", bySpeedMode);
    vfx::Value bySpeedRateMode;
    bySpeedRateMode.kind = vfx::Value::Kind::String;
    bySpeedRateMode.string = "bySpeed";
    curveBySpeedPlay->parameters.object.emplace_back("frameRateMode", bySpeedRateMode);
    vfx::Value bySpeedCurve;
    bySpeedCurve.kind = vfx::Value::Kind::String;
    bySpeedCurve.string = "RateCurve";
    curveBySpeedPlay->parameters.object.emplace_back("frameRate", bySpeedCurve);
    vfx::Value bySpeedRange;
    bySpeedRange.kind = vfx::Value::Kind::Array;
    vfx::Value bySpeedMin;
    bySpeedMin.kind = vfx::Value::Kind::Number;
    bySpeedMin.number = 0.0;
    vfx::Value bySpeedMax;
    bySpeedMax.kind = vfx::Value::Kind::Number;
    bySpeedMax.number = 10.0;
    bySpeedRange.array.push_back(bySpeedMin);
    bySpeedRange.array.push_back(bySpeedMax);
    curveBySpeedPlay->parameters.object.emplace_back("speedRange", bySpeedRange);
    vfx::detail::CompiledAsset compiledCurveBySpeed =
        vfx::detail::generatePrograms(std::move(curveBySpeed.graph));
    INFO(compiledCurveBySpeed.error);
    REQUIRE(compiledCurveBySpeed.error.empty());
    const auto curveBySpeedUpdate =
        findKernelTask(compiledCurveBySpeed.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(curveBySpeedUpdate != compiledCurveBySpeed.systems[0].kernels.end());
    CHECK(curveBySpeedUpdate->shader.source.find("vfxSampleCurve_RateCurve(saturate(") !=
          std::string::npos);
    CHECK(curveBySpeedUpdate->shader.source.find("length(a_velocity)") != std::string::npos);

    vfx::ParseResult curveCustom = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_curve_visual.vfx.json");
    REQUIRE(curveCustom.ok());
    auto& curveCustomBlocks = curveCustom.graph->systems[0].updateBlocks;
    const auto curveCustomPlay =
        std::find_if(curveCustomBlocks.begin(), curveCustomBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(curveCustomPlay != curveCustomBlocks.end());
    curveCustomPlay->parameters.object.clear();
    vfx::Value customMode;
    customMode.kind = vfx::Value::Kind::String;
    customMode.string = "frameRate";
    curveCustomPlay->parameters.object.emplace_back("mode", customMode);
    vfx::Value customRateMode;
    customRateMode.kind = vfx::Value::Kind::String;
    customRateMode.string = "custom";
    curveCustomPlay->parameters.object.emplace_back("frameRateMode", customRateMode);
    curveCustomPlay->parameters.object.emplace_back("frameRate", bySpeedCurve);
    vfx::Value customSampleTime;
    customSampleTime.kind = vfx::Value::Kind::Number;
    customSampleTime.number = 0.25;
    curveCustomPlay->parameters.object.emplace_back("sampleTime", customSampleTime);
    vfx::detail::CompiledAsset compiledCurveCustom =
        vfx::detail::generatePrograms(std::move(curveCustom.graph));
    INFO(compiledCurveCustom.error);
    REQUIRE(compiledCurveCustom.error.empty());
    const auto curveCustomUpdate =
        findKernelTask(compiledCurveCustom.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(curveCustomUpdate != compiledCurveCustom.systems[0].kernels.end());
    CHECK(curveCustomUpdate->shader.source.find("vfxSampleCurve_RateCurve(saturate(0.25))") !=
          std::string::npos);

    vfx::ParseResult curveInvalid = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_curve_visual.vfx.json");
    REQUIRE(curveInvalid.ok());
    auto& curveInvalidBlocks = curveInvalid.graph->systems[0].updateBlocks;
    const auto curveInvalidPlay =
        std::find_if(curveInvalidBlocks.begin(), curveInvalidBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(curveInvalidPlay != curveInvalidBlocks.end());
    curveInvalidPlay->parameters.object.clear();
    vfx::Value invalidMode;
    invalidMode.kind = vfx::Value::Kind::String;
    invalidMode.string = "frameRate";
    curveInvalidPlay->parameters.object.emplace_back("mode", invalidMode);
    vfx::Value invalidRateMode;
    invalidRateMode.kind = vfx::Value::Kind::String;
    invalidRateMode.string = "overLifetime";
    curveInvalidPlay->parameters.object.emplace_back("frameRateMode", invalidRateMode);
    vfx::Value invalidCurve;
    invalidCurve.kind = vfx::Value::Kind::String;
    invalidCurve.string = "MissingCurve";
    curveInvalidPlay->parameters.object.emplace_back("frameRate", invalidCurve);
    vfx::detail::CompiledAsset compiledCurveInvalid =
        vfx::detail::generatePrograms(std::move(curveInvalid.graph));
    CHECK_FALSE(compiledCurveInvalid.error.empty());
    CHECK(compiledCurveInvalid.error.find("unknown curve property 'MissingCurve'") !=
          std::string::npos);

    vfx::ParseResult customCurve = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_customcurve_visual.vfx.json");
    REQUIRE(customCurve.ok());
    vfx::detail::CompiledAsset compiledCustomCurve =
        vfx::detail::generatePrograms(std::move(customCurve.graph));
    INFO(compiledCustomCurve.error);
    REQUIRE(compiledCustomCurve.error.empty());
    const auto customCurveUpdate =
        findKernelTask(compiledCustomCurve.systems[0], vfx::detail::KernelTask::Update);
    REQUIRE(customCurveUpdate != compiledCustomCurve.systems[0].kernels.end());
    CHECK(customCurveUpdate->shader.source.find(
              "vfxRemapCurve_Remap(flipbookCurveU, flipbookFrameRate * VFX_DT)") !=
          std::string::npos);
    CHECK(customCurveUpdate->shader.source.find(
              "const float startInt = floor(u);") != std::string::npos);
    CHECK(customCurveUpdate->shader.source.find(
              "a_texIndex = a_texIndex + flipbookCurveStep;") != std::string::npos);
    CHECK(customCurveUpdate->shader.source.find(
              "if (a_age <= VFX_DT) a_texIndex = flipbookFirst") != std::string::npos);
    CHECK(customCurveUpdate->shader.source.find(
              "flipbookPhase > flipbookCycles - 0.9") != std::string::npos);

    vfx::ParseResult customCurveBadMode = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_customcurve_visual.vfx.json");
    REQUIRE(customCurveBadMode.ok());
    auto& customCurveBadBlocks = customCurveBadMode.graph->systems[0].updateBlocks;
    const auto customCurveBadPlay =
        std::find_if(customCurveBadBlocks.begin(), customCurveBadBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(customCurveBadPlay != customCurveBadBlocks.end());
    customCurveBadPlay->parameters.object.clear();
    vfx::Value customBadPlayback;
    customBadPlayback.kind = vfx::Value::Kind::String;
    customBadPlayback.string = "frameRate";
    customCurveBadPlay->parameters.object.emplace_back("mode", customBadPlayback);
    vfx::Value customBadCurve;
    customBadCurve.kind = vfx::Value::Kind::String;
    customBadCurve.string = "Remap";
    customCurveBadPlay->parameters.object.emplace_back("customCurve", customBadCurve);
    vfx::detail::CompiledAsset compiledCustomCurveBadMode =
        vfx::detail::generatePrograms(std::move(customCurveBadMode.graph));
    CHECK_FALSE(compiledCustomCurveBadMode.error.empty());
    CHECK(compiledCustomCurveBadMode.error.find("requires cycles playback mode") !=
          std::string::npos);

    vfx::ParseResult rangeBadMode = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_blend_visual.vfx.json");
    REQUIRE(rangeBadMode.ok());
    auto& rangeBadBlocks = rangeBadMode.graph->systems[0].updateBlocks;
    const auto rangeBadPlay =
        std::find_if(rangeBadBlocks.begin(), rangeBadBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(rangeBadPlay != rangeBadBlocks.end());
    rangeBadPlay->parameters.object.clear();
    vfx::Value badMode;
    badMode.kind = vfx::Value::Kind::String;
    badMode.string = "frameRate";
    rangeBadPlay->parameters.object.emplace_back("mode", badMode);
    vfx::Value badRange;
    badRange.kind = vfx::Value::Kind::String;
    badRange.string = "startEndFrames";
    rangeBadPlay->parameters.object.emplace_back("animationRange", badRange);
    vfx::detail::CompiledAsset compiledRangeBadMode =
        vfx::detail::generatePrograms(std::move(rangeBadMode.graph));
    CHECK_FALSE(compiledRangeBadMode.error.empty());
    CHECK(compiledRangeBadMode.error.find("must be true for frameRate animation ranges") !=
          std::string::npos);
    vfx::ParseResult rangeClampBadMode = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_blend_visual.vfx.json");
    REQUIRE(rangeClampBadMode.ok());
    auto& rangeClampBadBlocks = rangeClampBadMode.graph->systems[0].updateBlocks;
    const auto rangeClampBadPlay =
        std::find_if(rangeClampBadBlocks.begin(), rangeClampBadBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(rangeClampBadPlay != rangeClampBadBlocks.end());
    rangeClampBadPlay->parameters.object.clear();
    vfx::Value clampBadMode;
    clampBadMode.kind = vfx::Value::Kind::String;
    clampBadMode.string = "frameRate";
    rangeClampBadPlay->parameters.object.emplace_back("mode", clampBadMode);
    vfx::Value clampBadValue;
    clampBadValue.kind = vfx::Value::Kind::Bool;
    clampBadValue.boolean = true;
    rangeClampBadPlay->parameters.object.emplace_back("clampBlending", clampBadValue);
    vfx::detail::CompiledAsset compiledRangeClampBadMode =
        vfx::detail::generatePrograms(std::move(rangeClampBadMode.graph));
    CHECK_FALSE(compiledRangeClampBadMode.error.empty());
    CHECK(compiledRangeClampBadMode.error.find("requires cycles mode") != std::string::npos);
    vfx::ParseResult badRateMode = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_blend_visual.vfx.json");
    REQUIRE(badRateMode.ok());
    auto& badRateBlocks = badRateMode.graph->systems[0].updateBlocks;
    const auto badRatePlay =
        std::find_if(badRateBlocks.begin(), badRateBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(badRatePlay != badRateBlocks.end());
    badRatePlay->parameters.object.clear();
    vfx::Value badRatePlayback;
    badRatePlayback.kind = vfx::Value::Kind::String;
    badRatePlayback.string = "frameRate";
    badRatePlay->parameters.object.emplace_back("mode", badRatePlayback);
    vfx::Value badCyclesMode;
    badCyclesMode.kind = vfx::Value::Kind::String;
    badCyclesMode.string = "random";
    badRatePlay->parameters.object.emplace_back("cyclesMode", badCyclesMode);
    vfx::detail::CompiledAsset compiledBadRateMode =
        vfx::detail::generatePrograms(std::move(badRateMode.graph));
    CHECK_FALSE(compiledBadRateMode.error.empty());
    CHECK(compiledBadRateMode.error.find("requires cycles playback mode") != std::string::npos);

    vfx::ParseResult badFrameRateMode = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_blend_visual.vfx.json");
    REQUIRE(badFrameRateMode.ok());
    auto& badFrameRateBlocks = badFrameRateMode.graph->systems[0].updateBlocks;
    const auto badFrameRatePlay =
        std::find_if(badFrameRateBlocks.begin(), badFrameRateBlocks.end(),
                     [](const vfx::Block& block) { return block.type == "flipbook_play"; });
    REQUIRE(badFrameRatePlay != badFrameRateBlocks.end());
    badFrameRatePlay->parameters.object.clear();
    vfx::Value badFrameRateKind;
    badFrameRateKind.kind = vfx::Value::Kind::String;
    badFrameRateKind.string = "random";
    badFrameRatePlay->parameters.object.emplace_back("frameRateMode", badFrameRateKind);
    vfx::detail::CompiledAsset compiledBadFrameRateMode =
        vfx::detail::generatePrograms(std::move(badFrameRateMode.graph));
    CHECK_FALSE(compiledBadFrameRateMode.error.empty());
    CHECK(compiledBadFrameRateMode.error.find("requires frameRate playback mode") !=
          std::string::npos);
    vfx::ParseResult invalidPlay = vfx::loadGraphFile(
        sourcePath() / "tests/assets/flipbook_visual.vfx.json");
    REQUIRE(invalidPlay.ok());
    invalidPlay.graph->systems[0].outputs[0].uvMode = vfx::UVMode::Default;
    vfx::detail::CompiledAsset invalidPlayCompiled =
        vfx::detail::generatePrograms(std::move(invalidPlay.graph));
    CHECK_FALSE(invalidPlayCompiled.error.empty());
    CHECK(invalidPlayCompiled.error.find(
              "flipbook_play requires a system output with uvMode 'flipbook'") !=
          std::string::npos);

    vfx::ParseResult bounds =
        vfx::loadGraphFile(sourcePath() / "tests/assets/ribbon_auto_bounds.vfx.json");
    REQUIRE(bounds.ok());
    bounds.graph->systems[0].outputs[0].ribbonSegments = 7u;
    vfx::detail::CompiledAsset compiledBounds =
        vfx::detail::generatePrograms(std::move(bounds.graph));
    INFO(compiledBounds.error);
    REQUIRE(compiledBounds.error.empty());
    const auto boundsKernel = findKernelTask(compiledBounds.systems[0],
                                             vfx::detail::KernelTask::Bounds);
    REQUIRE(boundsKernel != compiledBounds.systems[0].kernels.end());
    CHECK(boundsKernel->shader.source.find("ribbonHistory5") != std::string::npos);
    CHECK(boundsKernel->shader.source.find("const vec3 ribbonMin =") != std::string::npos);
}

TEST_CASE("vfx compiler rejects invalid ribbon segment counts") {
    vfx::ParseResult parsed =
        vfx::loadGraphFile(sourcePath() / "tests/assets/ribbon_visual.vfx.json");
    REQUIRE(parsed.ok());
    parsed.graph->systems[0].outputs[0].ribbonSegments = 1u;
    vfx::detail::CompiledAsset compiled =
        vfx::detail::generatePrograms(std::move(parsed.graph));
    CHECK_FALSE(compiled.error.empty());
    CHECK(compiled.error.find(".segments: must be in [2, 7]") != std::string::npos);
}

TEST_CASE("vfx compiler loads external mesh geometry") {
    vfx::ParseResult external =
        vfx::loadGraphFile(sourcePath() / "tests/assets/external_mesh_visual.vfx.json");
    REQUIRE(external.ok());
    vfx::detail::CompiledAsset compiled =
        vfx::detail::generatePrograms(std::move(external.graph));
    INFO(compiled.error);
    REQUIRE(compiled.error.empty());
    REQUIRE(compiled.systems.size() == 1u);
    REQUIRE(compiled.systems[0].outputs.size() == 1u);
    const vfx::detail::OutputProgram& output = compiled.systems[0].outputs[0];
    CHECK(output.vertexCount == 12u);
    CHECK(output.externalMesh);
    CHECK(output.castShadows);
    CHECK(output.generateMotionVector);
    CHECK(compiled.mesh.vertexCount == 12u);
    CHECK(compiled.mesh.bounds.valid);
    CHECK(compiled.mesh.bounds.min.x == doctest::Approx(-0.5f));
    CHECK(compiled.mesh.bounds.max.x == doctest::Approx(0.5f));
    CHECK(output.vertex.source.find("localVertex = vertexID % 12u") != std::string::npos);
    CHECK(output.vertex.source.find("s_vfxMeshVertices") != std::string::npos);
    CHECK(output.vertex.source.find("meshBase") != std::string::npos);
    const auto meshBinding = std::find_if(
        output.vertex.bindings.begin(), output.vertex.bindings.end(), [](const auto& binding) {
            return binding.kind == vfx::detail::BindingKind::Mesh;
        });
    REQUIRE(meshBinding != output.vertex.bindings.end());
    CHECK(meshBinding->stage == 11u);

    vfx::ParseResult automatic =
        vfx::loadGraphFile(sourcePath() / "tests/assets/external_mesh_visual.vfx.json");
    REQUIRE(automatic.ok());
    automatic.graph->systems[0].bounds.mode = vfx::BoundsMode::Automatic;
    vfx::detail::CompiledAsset automaticCompiled =
        vfx::detail::generatePrograms(std::move(automatic.graph));
    INFO(automaticCompiled.error);
    REQUIRE(automaticCompiled.error.empty());
    const auto bounds = std::find_if(
        automaticCompiled.systems[0].kernels.begin(),
        automaticCompiled.systems[0].kernels.end(), [](const auto& kernel) {
            return kernel.task == vfx::detail::KernelTask::Bounds;
        });
    REQUIRE(bounds != automaticCompiled.systems[0].kernels.end());
    CHECK(bounds->shader.source.find("meshCenter") != std::string::npos);
    CHECK(bounds->shader.source.find("meshHalf") != std::string::npos);
}

TEST_CASE("vfx compiler expands automatic bounds for mesh and ribbon") {
    const auto findBounds = [](const vfx::detail::CompiledAsset& compiled) {
        const auto& kernels = compiled.systems[0].kernels;
        return std::find_if(kernels.begin(), kernels.end(), [](const auto& kernel) {
            return kernel.task == vfx::detail::KernelTask::Bounds;
        });
    };

    vfx::ParseResult mesh =
        vfx::loadGraphFile(sourcePath() / "tests/assets/mesh_auto_bounds.vfx.json");
    REQUIRE(mesh.ok());
    vfx::detail::CompiledAsset compiledMesh =
        vfx::detail::generatePrograms(std::move(mesh.graph));
    INFO(compiledMesh.error);
    REQUIRE(compiledMesh.error.empty());
    const auto meshBounds = findBounds(compiledMesh);
    REQUIRE(meshBounds != compiledMesh.systems[0].kernels.end());
    CHECK(meshBounds->shader.source.find("const vec3 meshExtents") != std::string::npos);
    CHECK(meshBounds->shader.source.find("halfSize.z") != std::string::npos);

    vfx::ParseResult triangle =
        vfx::loadGraphFile(sourcePath() / "tests/assets/mesh_auto_bounds.vfx.json");
    REQUIRE(triangle.ok());
    triangle.graph->systems[0].outputs[0].mesh = "triangle";
    vfx::detail::CompiledAsset compiledTriangle =
        vfx::detail::generatePrograms(std::move(triangle.graph));
    INFO(compiledTriangle.error);
    REQUIRE(compiledTriangle.error.empty());
    const auto triangleBounds = findBounds(compiledTriangle);
    REQUIRE(triangleBounds != compiledTriangle.systems[0].kernels.end());
    CHECK(triangleBounds->shader.source.find("const vec3 meshExtents") != std::string::npos);
    CHECK(triangleBounds->shader.source.find("halfSize.z);") == std::string::npos);
    CHECK(triangleBounds->shader.source.find("0.0);") != std::string::npos);

    vfx::ParseResult ribbon =
        vfx::loadGraphFile(sourcePath() / "tests/assets/ribbon_auto_bounds.vfx.json");
    REQUIRE(ribbon.ok());
    vfx::detail::CompiledAsset compiledRibbon =
        vfx::detail::generatePrograms(std::move(ribbon.graph));
    INFO(compiledRibbon.error);
    REQUIRE(compiledRibbon.error.empty());
    const auto ribbonBounds = findBounds(compiledRibbon);
    REQUIRE(ribbonBounds != compiledRibbon.systems[0].kernels.end());
    CHECK(ribbonBounds->shader.source.find("const float ribbonWidth") != std::string::npos);
    CHECK(ribbonBounds->shader.source.find("ribbonHistory") != std::string::npos);
    CHECK(ribbonBounds->shader.source.find("ribbonHalf") != std::string::npos);

    vfx::ParseResult quad =
        vfx::loadGraphFile(sourcePath() / "tests/assets/auto_bounds.vfx.json");
    REQUIRE(quad.ok());
    vfx::detail::CompiledAsset compiledQuad =
        vfx::detail::generatePrograms(std::move(quad.graph));
    INFO(compiledQuad.error);
    REQUIRE(compiledQuad.error.empty());
    const auto quadBounds = findBounds(compiledQuad);
    REQUIRE(quadBounds != compiledQuad.systems[0].kernels.end());
    CHECK(quadBounds->shader.source.find("length(scale.xy)") != std::string::npos);
    CHECK(quadBounds->shader.source.find("u_vfxBoundsRight") != std::string::npos);
}

TEST_CASE("vfx compiler supports per-particle output UV expressions") {
    constexpr std::string_view json = R"json(
    {"version":1,"name":"PerParticleUv",
     "attributes":[
       {"name":"uvScaleAttr","type":"float2","default":[1.0,2.0]},
       {"name":"uvBiasAttr","type":"float2","default":[0.1,0.2]},
       {"name":"texCoordAttr","type":"float","default":0.25}
     ],
     "properties":[{"name":"Bias","type":"vector2","default":[0.05,0.1]}],
     "systems":[{"name":"Main","capacity":8,
       "init":{"blocks":[{"type":"set_lifetime","lifetime":1.0}]},
       "update":{"blocks":[{"type":"age"}]},
       "outputs":[{"type":"ribbon","tilingMode":"custom","uvMode":"scaleAndBias",
         "uvScale":{"op":"attr","name":"uvScaleAttr"},
         "uvBias":{"op":"add","a":{"op":"property","name":"Bias"},
                   "b":{"op":"attr","name":"uvBiasAttr"}},
         "texCoord":{"op":"mul","a":{"op":"attr","name":"texCoordAttr"},"b":2.0}}]}]}
    )json";
    vfx::ParseResult parsed = vfx::parseGraphJson(json);
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    INFO(asset.error);
    REQUIRE(asset.error.empty());
    REQUIRE(asset.systems.size() == 1u);
    REQUIRE(asset.systems[0].outputs.size() == 1u);
    const std::string& source = asset.systems[0].outputs[0].vertex.source;
    CHECK(source.find("attributes.Load_uvScaleAttr()") != std::string::npos);
    CHECK(source.find("attributes.Load_uvBiasAttr()") != std::string::npos);
    CHECK(source.find("attributes.Load_texCoordAttr()") != std::string::npos);
    CHECK(source.find("u_vfxProp_Bias.xy") != std::string::npos);
    CHECK(source.find("uniform vec4 u_vfxProp_Bias;") != std::string::npos);
}

TEST_CASE("vfx compiler rejects unsupported output UV expressions") {
    constexpr std::string_view json = R"json(
    {"version":1,"name":"BadUvExpression",
     "systems":[{"name":"Main","capacity":4,
       "init":{"blocks":[{"type":"set_lifetime","lifetime":1.0}]},
       "outputs":[{"uvMode":"scaleAndBias",
         "uvScale":{"op":"time"}}]}]}
    )json";
    vfx::ParseResult parsed = vfx::parseGraphJson(json);
    REQUIRE(parsed.ok());
    vfx::detail::CompiledAsset asset = vfx::detail::generatePrograms(std::move(parsed.graph));
    CHECK_FALSE(asset.error.empty());
    CHECK(asset.error.find("not supported in output UV slots") != std::string::npos);
}