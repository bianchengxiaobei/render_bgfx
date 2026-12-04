#include "render/atmosphere/volumetric_fog_settings.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <exception>
#include <fstream>
#include <iterator>

namespace hbg::render {
namespace {

using Json = nlohmann::json;

constexpr float kDefaultMeanFreePath = 400.0f;
constexpr float kDefaultBaseHeight = 0.0f;
constexpr float kDefaultMaximumHeight = 50.0f;
constexpr float kDefaultAnisotropy = 0.0f;
constexpr float kDefaultDepthExtent = 64.0f;
constexpr float kDefaultGlobalLightProbeDimmer = 1.0f;
constexpr float kDefaultResolutionScale = 0.5f;
constexpr float kDefaultTemporalHistoryWeight = 0.85f;
constexpr uint32_t kDefaultMaxPunctualLights = 8;
constexpr uint32_t kDefaultVBufferWidth = 160;
constexpr uint32_t kDefaultVBufferHeight = 90;
constexpr uint32_t kDefaultVBufferDepth = 64;
constexpr float kDefaultVBufferDepthExtent = 64.0f;
constexpr uint32_t kDefaultVBufferMaxLights = 8;
constexpr float kDefaultVBufferHistoryWeight = 0.85f;
constexpr float kDefaultVBufferBudgetMB = 64.0f;
constexpr float kDefaultCloudCoverage = 0.55f;
constexpr float kDefaultCloudExtinction = 0.08f;
constexpr float kDefaultCloudBaseHeight = 6.0f;
constexpr float kDefaultCloudTopHeight = 24.0f;
constexpr float kDefaultCloudScale = 0.08f;
constexpr float kDefaultCloudSpeed = 0.5f;

float finiteOr(float value, float fallback) {
    return std::isfinite(value) ? value : fallback;
}

bool readBool(const Json& object, const char* key, bool& value, std::string& error) {
    const auto it = object.find(key);
    if (it == object.end()) {
        return true;
    }
    if (!it->is_boolean()) {
        error = std::string(key) + " must be a boolean";
        return false;
    }
    value = it->get<bool>();
    return true;
}

bool readFloat(const Json& object, const char* key, float& value, std::string& error) {
    const auto it = object.find(key);
    if (it == object.end()) {
        return true;
    }
    if (!it->is_number()) {
        error = std::string(key) + " must be a number";
        return false;
    }
    value = it->get<float>();
    return true;
}

bool readUint(const Json& object, const char* key, uint32_t& value, std::string& error) {
    const auto it = object.find(key);
    if (it == object.end()) {
        return true;
    }
    if (!it->is_number_integer()) {
        error = std::string(key) + " must be an integer";
        return false;
    }
    const int parsed = it->get<int>();
    if (parsed < 0) {
        error = std::string(key) + " must be non-negative";
        return false;
    }
    value = static_cast<uint32_t>(parsed);
    return true;
}

bool readVec3(const Json& object, const char* key, Vec3& value, std::string& error) {
    const auto it = object.find(key);
    if (it == object.end()) {
        return true;
    }
    if (!it->is_array() || it->size() != 3 || !(*it)[0].is_number() || !(*it)[1].is_number() ||
        !(*it)[2].is_number()) {
        error = std::string(key) + " must be an array of three numbers";
        return false;
    }
    value = Vec3((*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>());
    return true;
}

bool readString(const Json& object, const char* key, std::string& value, std::string& error) {
    const auto it = object.find(key);
    if (it == object.end()) {
        return true;
    }
    if (!it->is_string()) {
        error = std::string(key) + " must be a string";
        return false;
    }
    value = it->get<std::string>();
    return true;
}

bool parsePositiveUint(std::string_view text, uint32_t& value) {
    if (text.empty()) {
        return false;
    }
    uint32_t parsed = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size() || parsed == 0) {
        return false;
    }
    value = parsed;
    return true;
}

} // namespace

const char* vBufferDepthDistributionName(VBufferDepthDistribution distribution) {
    switch (distribution) {
    case VBufferDepthDistribution::Log:
        return "log";
    case VBufferDepthDistribution::Uniform:
    default:
        return "uniform";
    }
}

bool parseVBufferDepthDistribution(std::string_view value, VBufferDepthDistribution& distribution) {
    if (value == "uniform") {
        distribution = VBufferDepthDistribution::Uniform;
        return true;
    }
    if (value == "log") {
        distribution = VBufferDepthDistribution::Log;
        return true;
    }
    return false;
}

bool parseVBufferResolution(std::string_view value, uint32_t& width, uint32_t& height, uint32_t& depth) {
    const std::size_t first = value.find_first_of("xX");
    if (first == std::string_view::npos) {
        return false;
    }
    const std::size_t second = value.find_first_of("xX", first + 1);
    if (second == std::string_view::npos) {
        return false;
    }
    uint32_t parsedWidth = 0;
    uint32_t parsedHeight = 0;
    uint32_t parsedDepth = 0;
    if (!parsePositiveUint(value.substr(0, first), parsedWidth) ||
        !parsePositiveUint(value.substr(first + 1, second - first - 1), parsedHeight) ||
        !parsePositiveUint(value.substr(second + 1), parsedDepth)) {
        return false;
    }
    width = parsedWidth;
    height = parsedHeight;
    depth = parsedDepth;
    return true;
}

bool VolumetricFogSettings::active() const {
    return enabled && std::isfinite(meanFreePath) && meanFreePath > 0.0f && std::isfinite(depthExtent) &&
           depthExtent > 0.0f && stepCount > 0 && std::isfinite(anisotropy);
}

bool VolumetricFogSettings::vBufferActive() const {
    return active() && vBuffer;
}

bool VolumetricFogSettings::cloudsActive() const {
    return active() && clouds;
}

uint64_t VolumetricFogSettings::vBufferVoxelCount() const {
    return static_cast<uint64_t>(vBufferWidth) * vBufferHeight * vBufferDepth;
}

uint64_t VolumetricFogSettings::vBufferBytes(bool withHistory) const {
    const uint64_t bytesPerVoxel = 8;
    return vBufferVoxelCount() * bytesPerVoxel * (withHistory ? 2 : 1);
}

float VolumetricFogSettings::scaleHeight() const {
    const float layerDepth = std::max(maximumHeight - baseHeight, 0.01f);
    return layerDepth * 0.144765f;
}

float VolumetricFogSettings::extinction() const {
    return 1.0f / std::max(meanFreePath, 1.0f);
}

Vec3 VolumetricFogSettings::scattering() const {
    return albedo * extinction();
}

void sanitizeVolumetricFogSettings(VolumetricFogSettings& settings) {
    settings.meanFreePath = std::clamp(finiteOr(settings.meanFreePath, kDefaultMeanFreePath), 1.0f, 1000000.0f);
    settings.albedo = Vec3(std::clamp(finiteOr(settings.albedo.x, 1.0f), 0.0f, 4.0f),
                           std::clamp(finiteOr(settings.albedo.y, 1.0f), 0.0f, 4.0f),
                           std::clamp(finiteOr(settings.albedo.z, 1.0f), 0.0f, 4.0f));
    settings.baseHeight = std::clamp(finiteOr(settings.baseHeight, kDefaultBaseHeight), -10000.0f, 10000.0f);
    settings.maximumHeight = std::clamp(finiteOr(settings.maximumHeight, kDefaultMaximumHeight),
                                        settings.baseHeight + 0.01f, 20000.0f);
    settings.anisotropy = std::clamp(finiteOr(settings.anisotropy, kDefaultAnisotropy), -0.99f, 0.99f);
    settings.depthExtent = std::clamp(finiteOr(settings.depthExtent, kDefaultDepthExtent), 0.1f, 5000.0f);
    settings.stepCount = std::clamp(settings.stepCount, 4u, 64u);
    settings.globalLightProbeDimmer =
        std::clamp(finiteOr(settings.globalLightProbeDimmer, kDefaultGlobalLightProbeDimmer), 0.0f, 2.0f);
    settings.resolutionScale =
        std::clamp(finiteOr(settings.resolutionScale, kDefaultResolutionScale), 0.25f, 1.0f);
    settings.temporalHistoryWeight = std::clamp(
        finiteOr(settings.temporalHistoryWeight, kDefaultTemporalHistoryWeight), 0.0f, 0.95f);
    settings.maxPunctualLights = std::clamp(settings.maxPunctualLights, 0u, 16u);
    settings.vBufferWidth = std::clamp(settings.vBufferWidth, 16u, 512u);
    settings.vBufferHeight = std::clamp(settings.vBufferHeight, 16u, 512u);
    settings.vBufferDepth = std::clamp(settings.vBufferDepth, 8u, 128u);
    settings.vBufferDepthExtent =
        std::clamp(finiteOr(settings.vBufferDepthExtent, kDefaultVBufferDepthExtent), 0.1f, 5000.0f);
    settings.vBufferMaxLights = std::clamp(settings.vBufferMaxLights, 0u, 32u);
    settings.vBufferHistoryWeight = std::clamp(
        finiteOr(settings.vBufferHistoryWeight, kDefaultVBufferHistoryWeight), 0.0f, 0.95f);
    settings.vBufferBudgetMB = std::clamp(finiteOr(settings.vBufferBudgetMB, kDefaultVBufferBudgetMB), 8.0f, 256.0f);
    settings.cloudCoverage = std::clamp(finiteOr(settings.cloudCoverage, kDefaultCloudCoverage), 0.0f, 1.0f);
    settings.cloudExtinction =
        std::clamp(finiteOr(settings.cloudExtinction, kDefaultCloudExtinction), 0.0f, 8.0f);
    settings.cloudBaseHeight =
        std::clamp(finiteOr(settings.cloudBaseHeight, kDefaultCloudBaseHeight), -10000.0f, 10000.0f);
    settings.cloudTopHeight = std::clamp(finiteOr(settings.cloudTopHeight, kDefaultCloudTopHeight),
                                         settings.cloudBaseHeight + 0.01f, 20000.0f);
    settings.cloudScale = std::clamp(finiteOr(settings.cloudScale, kDefaultCloudScale), 0.001f, 10.0f);
    settings.cloudSpeed = std::clamp(finiteOr(settings.cloudSpeed, kDefaultCloudSpeed), -100.0f, 100.0f);
    settings.cloudColor = Vec3(std::clamp(finiteOr(settings.cloudColor.x, 1.0f), 0.0f, 4.0f),
                               std::clamp(finiteOr(settings.cloudColor.y, 1.0f), 0.0f, 4.0f),
                               std::clamp(finiteOr(settings.cloudColor.z, 1.0f), 0.0f, 4.0f));
}

bool parseVolumetricFogSettings(std::string_view json, VolumetricFogSettings& settings, std::string& error) {
    Json root;
    try {
        root = Json::parse(json.begin(), json.end());
    } catch (const std::exception& exception) {
        error = std::string("failed to parse volumetric fog settings: ") + exception.what();
        return false;
    }
    if (!root.is_object()) {
        error = "volumetric fog settings must be a JSON object";
        return false;
    }

    std::string vBufferResolution;
    std::string vBufferDepthDistribution;

    if (!readBool(root, "enabled", settings.enabled, error) ||
        !readFloat(root, "meanFreePath", settings.meanFreePath, error) ||
        !readVec3(root, "albedo", settings.albedo, error) ||
        !readFloat(root, "baseHeight", settings.baseHeight, error) ||
        !readFloat(root, "maximumHeight", settings.maximumHeight, error) ||
        !readFloat(root, "anisotropy", settings.anisotropy, error) ||
        !readFloat(root, "depthExtent", settings.depthExtent, error) ||
        !readUint(root, "stepCount", settings.stepCount, error) ||
        !readBool(root, "directionalShadows", settings.directionalShadows, error) ||
        !readFloat(root, "globalLightProbeDimmer", settings.globalLightProbeDimmer, error) ||
        !readFloat(root, "resolutionScale", settings.resolutionScale, error) ||
        !readBool(root, "temporal", settings.temporal, error) ||
        !readFloat(root, "temporalHistoryWeight", settings.temporalHistoryWeight, error) ||
        !readBool(root, "temporalJitter", settings.temporalJitter, error) ||
        !readBool(root, "punctualLights", settings.punctualLights, error) ||
        !readBool(root, "punctualShadows", settings.punctualShadows, error) ||
        !readUint(root, "maxPunctualLights", settings.maxPunctualLights, error) ||
        !readBool(root, "localVolumes", settings.localVolumes, error) ||
        !readBool(root, "vBuffer", settings.vBuffer, error) ||
        !readString(root, "vBufferResolution", vBufferResolution, error) ||
        !readString(root, "vBufferDepthDistribution", vBufferDepthDistribution, error) ||
        !readFloat(root, "vBufferDepthExtent", settings.vBufferDepthExtent, error) ||
        !readUint(root, "vBufferMaxLights", settings.vBufferMaxLights, error) ||
        !readBool(root, "vBufferFiltering", settings.vBufferFiltering, error) ||
        !readBool(root, "vBufferTemporal", settings.vBufferTemporal, error) ||
        !readFloat(root, "vBufferHistoryWeight", settings.vBufferHistoryWeight, error) ||
        !readBool(root, "vBufferMultipleScattering", settings.vBufferMultipleScattering, error) ||
        !readBool(root, "vBufferFallbackScreenSpace", settings.vBufferFallbackScreenSpace, error) ||
        !readFloat(root, "vBufferBudgetMB", settings.vBufferBudgetMB, error) ||
        !readBool(root, "clouds", settings.clouds, error) ||
        !readFloat(root, "cloudCoverage", settings.cloudCoverage, error) ||
        !readFloat(root, "cloudExtinction", settings.cloudExtinction, error) ||
        !readFloat(root, "cloudBaseHeight", settings.cloudBaseHeight, error) ||
        !readFloat(root, "cloudTopHeight", settings.cloudTopHeight, error) ||
        !readFloat(root, "cloudScale", settings.cloudScale, error) ||
        !readFloat(root, "cloudSpeed", settings.cloudSpeed, error) ||
        !readVec3(root, "cloudColor", settings.cloudColor, error) ||
        !readBool(root, "areaLights", settings.areaLights, error) ||
        !readBool(root, "vfxFog", settings.vfxFog, error)) {
        return false;
    }

    if (!vBufferResolution.empty() &&
        !parseVBufferResolution(vBufferResolution, settings.vBufferWidth, settings.vBufferHeight,
                                settings.vBufferDepth)) {
        error = "vBufferResolution must be WxHxD with positive integers";
        return false;
    }
    if (!vBufferDepthDistribution.empty() &&
        !parseVBufferDepthDistribution(vBufferDepthDistribution, settings.vBufferDepthDistribution)) {
        error = "vBufferDepthDistribution must be 'uniform' or 'log'";
        return false;
    }

    sanitizeVolumetricFogSettings(settings);
    return true;
}

bool loadVolumetricFogSettings(const std::string& path, VolumetricFogSettings& settings, std::string& error) {
    std::ifstream file(path);
    if (!file.is_open()) {
        error = "failed to open volumetric fog settings '" + path + "'";
        return false;
    }

    std::string json((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return parseVolumetricFogSettings(json, settings, error);
}

} // namespace hbg::render
