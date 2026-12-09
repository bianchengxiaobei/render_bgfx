#pragma once

#include "render/scene/light.h"
#include "render/shadows/contact_shadow.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace hbg::render {

constexpr uint32_t kMaxDirectionalCascades = 4;
constexpr uint32_t kDefaultShadowRequests = 64;
constexpr uint32_t kMaxShadowRequests = 128;
constexpr uint32_t kDefaultShadowAtlasSize = 2048;
constexpr uint32_t kDefaultAreaShadowAtlasSize = 1024;
constexpr uint32_t kDefaultAreaShadowResolution = 512;
constexpr float kEvsmLog2e = 1.4426950408889634f;
constexpr float kEvsmMinExponent = 5.0f;
constexpr float kEvsmMaxExponent = 42.0f;
constexpr float kEvsmMinLeakBias = 0.0f;
constexpr float kEvsmMaxLeakBias = 1.0f;
constexpr float kEvsmMinVarianceBias = 0.0f;
constexpr float kEvsmMaxVarianceBias = 0.001f;
constexpr uint32_t kEvsmMinBlurPasses = 0;
constexpr uint32_t kEvsmMaxBlurPasses = 8;

enum class ShadowFilter : uint8_t {
    Off,
    Pcf3x3,
    Pcf5x5,
    Pcf7x7,
    Pcss,
    Evsm,
    Vsm,
    Msm,
    Ims,
};

enum class ShadowAtlasFormat : uint8_t {
    Auto,
    D24S8,
    D32F,
    D16,
};

struct ShadowAtlasFormatSupport {
    bool d24s8 = false;
    bool d32f = false;
    bool d16 = false;
};

struct ShadowSettings {
    float maxDistance = 200.0f;
    uint32_t cascadeCount = kMaxDirectionalCascades;
    std::array<float, kMaxDirectionalCascades> cascadeSplits{0.10f, 0.25f, 0.50f, 1.0f};
    float cascadeFade = 0.10f;

    ShadowFilter directionalFilter = ShadowFilter::Pcf7x7;
    ShadowFilter punctualFilter = ShadowFilter::Pcf5x5;
    ShadowFilter areaFilter = ShadowFilter::Pcss;

    uint32_t directionalResolution = 1024;
    uint32_t pointResolution = 256;
    uint32_t spotResolution = 512;
    uint32_t areaResolution = kDefaultAreaShadowResolution;
    uint32_t atlasSize = kDefaultShadowAtlasSize;
    uint32_t areaAtlasSize = kDefaultAreaShadowAtlasSize;
    ShadowAtlasFormat atlasFormat = ShadowAtlasFormat::Auto;
    uint32_t maxRequests = kDefaultShadowRequests;
    float normalBias = 0.2f;
    float slopeBias = 0.5f;
    float shadowNearPlane = 0.1f;
    float directionalLightAngle = 1.0f;
    float directionalMaxDepthBias = 0.001f;
    uint32_t imsKernelSize = 5;
    float softness = 0.5f;
    uint32_t blockerSamples = 16;
    uint32_t filterSamples = 24;
    float minFilterSize = 0.01f;
    bool microShadows = false;
    float microShadowOpacity = 1.0f;
    ContactShadowSettings contactShadows;
    bool cachedDirectionalShadows = false;
    bool cachedDirectionalMixedShadows = true;
    bool cachedPunctualShadows = false;
    bool cachedAreaShadows = false;

    float shadowDimmer = 1.0f;
    float shadowFadeDistance = 10000.0f;
    Vec3 shadowTint{0.0f, 0.0f, 0.0f};
};

const char* shadowFilterName(ShadowFilter filter);
bool parseShadowFilter(std::string_view text, ShadowFilter& filter);
uint32_t shadowFilterTapMode(ShadowFilter filter);
const char* shadowAtlasFormatName(ShadowAtlasFormat format);
bool parseShadowAtlasFormat(std::string_view text, ShadowAtlasFormat& format);
// Selects a framebuffer-capable atlas format. A supported explicit override wins;
// otherwise the policy order D24S8 -> D32F -> D16 is applied. Returns false when
// none of the formats are available.
bool selectShadowAtlasFormat(ShadowAtlasFormat requested, const ShadowAtlasFormatSupport& support,
                             ShadowAtlasFormat& selected);
const char* shadowUpdateModeName(ShadowUpdateMode mode);
bool parseShadowUpdateMode(std::string_view text, ShadowUpdateMode& mode);
void sanitizeLightShadowSettings(LightShadowSettings& settings);
LightShadowSettings resolveLightShadow(const Light& light, const ShadowSettings& settings);

void sanitizeShadowSettings(ShadowSettings& settings);
void computeShadowFade(float distance, float border, float& scale, float& bias);
bool parseShadowSettings(std::string_view json, ShadowSettings& settings, std::string& error);
bool loadShadowSettings(const std::string& path, ShadowSettings& settings, std::string& error);
std::string shadowSettingsToJson(const ShadowSettings& settings);

} // namespace hbg::render
