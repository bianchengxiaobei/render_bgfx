#include "render/volume/volume_profile_io.h"

#include "render/postprocess/post_process_profile.h"
#include "render/volume/volume_components.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <string_view>

namespace hbg::render {
namespace {

using Json = nlohmann::json;

constexpr const char* kDirectGroups[] = {
    "exposure", "bloom", "vignette", "taa", "depthOfField", "motionBlur", "fxaa",
};

constexpr const char* kGradingGroups[] = {
    "colorGrading", "whiteBalance", "channelMixer", "liftGammaGain",
    "shadowsMidtonesHighlights", "splitToning", "colorAdjustments",
};

constexpr const char* kComponentGroups[] = {
    "exposure", "bloom", "colorGrading", "whiteBalance", "channelMixer", "liftGammaGain",
    "shadowsMidtonesHighlights", "splitToning", "colorAdjustments", "vignette", "taa",
    "depthOfField", "motionBlur", "fxaa",
};

// Marks every parameter named after a JSON key as overridden. `highQuality` is the legacy
// bloom alias and maps to both high-quality flags (same as readBloom).
void markOverrides(VolumeComponent& component, const Json& group) {
    if (!group.is_object()) {
        return;
    }

    for (auto it = group.begin(); it != group.end(); ++it) {
        if (it.key() == "active") {
            continue;
        }
        if (it.key() == "highQuality" && std::string_view(component.typeName) == "bloom") {
            if (VolumeParameterBase* parameter = component.find("highQualityPrefiltering")) {
                parameter->overrideState = true;
            }
            if (VolumeParameterBase* parameter = component.find("highQualityFiltering")) {
                parameter->overrideState = true;
            }
            continue;
        }
        if (VolumeParameterBase* parameter = component.find(it.key())) {
            parameter->overrideState = true;
        }
    }
}

void markKeys(VolumeComponent& component, const Json& group, std::initializer_list<const char*> keys) {
    if (!group.is_object()) {
        return;
    }
    for (const char* key : keys) {
        if (!group.contains(key)) {
            continue;
        }
        if (VolumeParameterBase* parameter = component.find(key)) {
            parameter->overrideState = true;
        }
    }
}

void markParam(VolumeComponent& component, const char* name) {
    if (VolumeParameterBase* parameter = component.find(name)) {
        parameter->overrideState = true;
    }
}

bool readComponentActive(const Json& group, std::string& error, const char* groupName) {
    if (!group.is_object()) {
        error = std::string(groupName) + " must be an object";
        return false;
    }
    const auto active = group.find("active");
    if (active != group.end() && !active->is_boolean()) {
        error = std::string(groupName) + ".active must be a boolean";
        return false;
    }
    return true;
}

bool componentActive(const Json& root, const char* groupName) {
    const auto group = root.find(groupName);
    if (group == root.end() || !group->is_object()) {
        return true;
    }
    const auto active = group->find("active");
    return active == group->end() || active->get<bool>();
}

bool checkKeys(const Json& group, std::initializer_list<const char*> allowed, std::string& error,
               const std::string& path) {
    for (auto it = group.begin(); it != group.end(); ++it) {
        bool known = false;
        for (const char* key : allowed) {
            if (it.key() == key) {
                known = true;
                break;
            }
        }
        if (!known) {
            error = path + ": unknown key '" + it.key() + "'";
            return false;
        }
    }
    return true;
}

bool readVec3(const Json& value, Vec3& out, bool allow4, std::string& error, const std::string& path) {
    if (!value.is_array()) {
        error = path + " must be an array";
        return false;
    }
    const std::size_t expected = allow4 ? 4 : 3;
    if (value.size() != 3 && value.size() != expected) {
        error = path + " must have 3 components";
        return false;
    }
    for (std::size_t i = 0; i < 3; ++i) {
        if (!value[i].is_number()) {
            error = path + " components must be numbers";
            return false;
        }
    }
    out = Vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>());
    return true;
}

bool readVec3Field(const Json& group, const char* key, Vec3& out, bool allow4, std::string& error,
                   const std::string& path) {
    const auto it = group.find(key);
    if (it == group.end()) {
        return true;
    }
    return readVec3(*it, out, allow4, error, path + "." + key);
}

bool readFloatField(const Json& group, const char* key, float& out, std::string& error, const std::string& path) {
    const auto it = group.find(key);
    if (it == group.end()) {
        return true;
    }
    if (!it->is_number()) {
        error = path + "." + key + " must be a number";
        return false;
    }
    out = it->get<float>();
    return true;
}

Json toJson(const Vec3& value) { return Json::array({value.x, value.y, value.z}); }

bool mergeChannelMixer(const Json& group, Json& grading, std::string& error) {
    static const char* const kRowKeys[3][3] = {
        {"redOutRedIn", "redOutGreenIn", "redOutBlueIn"},
        {"greenOutRedIn", "greenOutGreenIn", "greenOutBlueIn"},
        {"blueOutRedIn", "blueOutGreenIn", "blueOutBlueIn"},
    };
    static const char* const kFlatKeys[3] = {"channelMixerRed", "channelMixerGreen", "channelMixerBlue"};
    static const Vec3 kDefaults[3] = {Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)};

    for (int row = 0; row < 3; ++row) {
        bool touched = false;
        for (int column = 0; column < 3; ++column) {
            touched = touched || group.contains(kRowKeys[row][column]);
        }
        if (!touched) {
            continue;
        }

        Vec3 value = kDefaults[row];
        const auto existing = grading.find(kFlatKeys[row]);
        if (existing != grading.end() &&
            !readVec3(*existing, value, false, error, std::string("colorGrading.") + kFlatKeys[row])) {
            return false;
        }

        float components[3] = {value.x, value.y, value.z};
        for (int column = 0; column < 3; ++column) {
            float percent = 0.0f;
            if (!readFloatField(group, kRowKeys[row][column], percent, error, "channelMixer")) {
                return false;
            }
            if (group.contains(kRowKeys[row][column])) {
                components[column] = percent / 100.0f;
            }
        }
        grading[kFlatKeys[row]] = Json::array({components[0], components[1], components[2]});
    }
    return true;
}

bool mergeShadowsMidtonesHighlights(const Json& group, Json& grading, std::string& error) {
    Vec3 shadows(1.0f, 1.0f, 1.0f);
    Vec3 midtones(1.0f, 1.0f, 1.0f);
    Vec3 highlights(1.0f, 1.0f, 1.0f);
    Vec4 limits(0.0f, 0.5f, 0.5f, 1.0f);

    if (!readVec3Field(group, "shadows", shadows, true, error, "shadowsMidtonesHighlights") ||
        !readVec3Field(group, "midtones", midtones, true, error, "shadowsMidtonesHighlights") ||
        !readVec3Field(group, "highlights", highlights, true, error, "shadowsMidtonesHighlights")) {
        return false;
    }

    if (group.contains("shadows") || group.contains("midtones") || group.contains("highlights")) {
        grading["shadows"] = toJson(shadows);
        grading["midtones"] = toJson(midtones);
        grading["highlights"] = toJson(highlights);
    }

    if (!group.contains("shadowsStart") && !group.contains("shadowsEnd") && !group.contains("highlightsStart") &&
        !group.contains("highlightsEnd")) {
        return true;
    }

    const auto existing = grading.find("shadowsMidtonesHighlightsLimits");
    if (existing != grading.end()) {
        if (!existing->is_array() || existing->size() != 4) {
            error = "colorGrading.shadowsMidtonesHighlightsLimits must have 4 components";
            return false;
        }
        for (int i = 0; i < 4; ++i) {
            if (!(*existing)[i].is_number()) {
                error = "colorGrading.shadowsMidtonesHighlightsLimits components must be numbers";
                return false;
            }
            (&limits.x)[i] = (*existing)[i].get<float>();
        }
    }

    if (!readFloatField(group, "shadowsStart", limits.x, error, "shadowsMidtonesHighlights") ||
        !readFloatField(group, "shadowsEnd", limits.y, error, "shadowsMidtonesHighlights") ||
        !readFloatField(group, "highlightsStart", limits.z, error, "shadowsMidtonesHighlights") ||
        !readFloatField(group, "highlightsEnd", limits.w, error, "shadowsMidtonesHighlights")) {
        return false;
    }

    grading["shadowsMidtonesHighlightsLimits"] = Json::array({limits.x, limits.y, limits.z, limits.w});
    return true;
}

// Maps the legacy flat `colorGrading` keys onto the matching split component.
void markLegacyGrading(VolumeComponent& component, const Json& legacy) {
    if (!legacy.is_object()) {
        return;
    }
    const std::string_view typeName(component.typeName);
    if (typeName == "whiteBalance") {
        markKeys(component, legacy, {"temperature", "tint"});
    } else if (typeName == "channelMixer") {
        if (legacy.contains("channelMixerRed")) {
            markParam(component, "redOutRedIn");
            markParam(component, "redOutGreenIn");
            markParam(component, "redOutBlueIn");
        }
        if (legacy.contains("channelMixerGreen")) {
            markParam(component, "greenOutRedIn");
            markParam(component, "greenOutGreenIn");
            markParam(component, "greenOutBlueIn");
        }
        if (legacy.contains("channelMixerBlue")) {
            markParam(component, "blueOutRedIn");
            markParam(component, "blueOutGreenIn");
            markParam(component, "blueOutBlueIn");
        }
    } else if (typeName == "liftGammaGain") {
        markKeys(component, legacy, {"lift", "gamma", "gain"});
    } else if (typeName == "shadowsMidtonesHighlights") {
        markKeys(component, legacy, {"shadows", "midtones", "highlights"});
        if (legacy.contains("shadowsMidtonesHighlightsLimits")) {
            markParam(component, "shadowsStart");
            markParam(component, "shadowsEnd");
            markParam(component, "highlightsStart");
            markParam(component, "highlightsEnd");
        }
    } else if (typeName == "splitToning") {
        if (legacy.contains("splitShadows")) {
            markParam(component, "shadows");
        }
        if (legacy.contains("splitHighlights")) {
            markParam(component, "highlights");
        }
        if (legacy.contains("splitBalance")) {
            markParam(component, "balance");
        }
    } else if (typeName == "colorAdjustments") {
        markKeys(component, legacy, {"postExposure", "contrast", "colorFilter", "hueShift", "saturation"});
    }
}

template <typename Component>
std::unique_ptr<Component> makeGradingComponent(const PostProcessSettings& settings, bool active) {
    auto component = std::make_unique<Component>();
    component->from(settings.colorGrading);
    component->active = active;
    return component;
}

} // namespace

std::shared_ptr<VolumeProfile> parseVolumeProfile(std::string_view json, std::string& error) {
    error.clear();

    Json root;
    try {
        root = Json::parse(json.begin(), json.end());
    } catch (const Json::exception& exception) {
        error = exception.what();
        return nullptr;
    }
    if (!root.is_object()) {
        error = "volume profile must be a JSON object";
        return nullptr;
    }

    for (const char* groupName : kComponentGroups) {
        const auto group = root.find(groupName);
        if (group != root.end() && !readComponentActive(*group, error, groupName)) {
            return nullptr;
        }
    }

    // Split color-grading groups only accept HDRP component keys; `active` is Volume-only.
    if (root.contains("whiteBalance") &&
        !checkKeys(root.at("whiteBalance"), {"active", "temperature", "tint"}, error, "whiteBalance")) {
        return nullptr;
    }
    if (root.contains("channelMixer") &&
        !checkKeys(root.at("channelMixer"),
                   {"active", "redOutRedIn", "redOutGreenIn", "redOutBlueIn", "greenOutRedIn", "greenOutGreenIn",
                    "greenOutBlueIn", "blueOutRedIn", "blueOutGreenIn", "blueOutBlueIn"},
                   error, "channelMixer")) {
        return nullptr;
    }
    if (root.contains("liftGammaGain") &&
        !checkKeys(root.at("liftGammaGain"), {"active", "lift", "gamma", "gain"}, error, "liftGammaGain")) {
        return nullptr;
    }
    if (root.contains("shadowsMidtonesHighlights") &&
        !checkKeys(root.at("shadowsMidtonesHighlights"),
                   {"active", "shadows", "midtones", "highlights", "shadowsStart", "shadowsEnd", "highlightsStart",
                    "highlightsEnd"},
                   error, "shadowsMidtonesHighlights")) {
        return nullptr;
    }
    if (root.contains("splitToning") &&
        !checkKeys(root.at("splitToning"), {"active", "shadows", "highlights", "balance"}, error, "splitToning")) {
        return nullptr;
    }
    if (root.contains("colorAdjustments") &&
        !checkKeys(root.at("colorAdjustments"),
                   {"active", "postExposure", "contrast", "colorFilter", "hueShift", "saturation"}, error,
                   "colorAdjustments")) {
        return nullptr;
    }

    // Rebuild a flat post-process profile JSON: legacy groups pass through, split grading groups
    // are translated to their flat ColorGradingSettings fields.
    Json flat = Json::object();
    for (const char* groupName : kDirectGroups) {
        const auto group = root.find(groupName);
        if (group != root.end() && group->is_object()) {
            Json copy = *group;
            copy.erase("active");
            flat[groupName] = std::move(copy);
        }
    }
    if (root.contains("tonemapping")) {
        flat["tonemapping"] = root.at("tonemapping");
    }

    Json grading = Json::object();
    if (root.contains("colorGrading")) {
        grading = root.at("colorGrading");
        grading.erase("active");
    }

    if (root.contains("whiteBalance")) {
        const Json& group = root.at("whiteBalance");
        float value = 0.0f;
        if (!readFloatField(group, "temperature", value, error, "whiteBalance")) {
            return nullptr;
        }
        if (group.contains("temperature")) {
            grading["temperature"] = value;
        }
        if (!readFloatField(group, "tint", value, error, "whiteBalance")) {
            return nullptr;
        }
        if (group.contains("tint")) {
            grading["tint"] = value;
        }
    }

    if (root.contains("channelMixer") && !mergeChannelMixer(root.at("channelMixer"), grading, error)) {
        return nullptr;
    }

    if (root.contains("liftGammaGain")) {
        const Json& group = root.at("liftGammaGain");
        const char* keys[3] = {"lift", "gamma", "gain"};
        for (const char* key : keys) {
            Vec3 value(0.0f, 0.0f, 0.0f);
            if (!readVec3Field(group, key, value, true, error, "liftGammaGain")) {
                return nullptr;
            }
            if (group.contains(key)) {
                grading[key] = toJson(value);
            }
        }
    }

    if (root.contains("shadowsMidtonesHighlights") &&
        !mergeShadowsMidtonesHighlights(root.at("shadowsMidtonesHighlights"), grading, error)) {
        return nullptr;
    }

    if (root.contains("splitToning")) {
        const Json& group = root.at("splitToning");
        Vec3 shadows(0.5f, 0.5f, 0.5f);
        Vec3 highlights(0.5f, 0.5f, 0.5f);
        if (!readVec3Field(group, "shadows", shadows, true, error, "splitToning") ||
            !readVec3Field(group, "highlights", highlights, true, error, "splitToning")) {
            return nullptr;
        }
        if (group.contains("shadows")) {
            grading["splitShadows"] = toJson(shadows);
        }
        if (group.contains("highlights")) {
            grading["splitHighlights"] = toJson(highlights);
        }
        float balance = 0.0f;
        if (!readFloatField(group, "balance", balance, error, "splitToning")) {
            return nullptr;
        }
        if (group.contains("balance")) {
            grading["splitBalance"] = balance / 100.0f;
        }
    }

    if (root.contains("colorAdjustments")) {
        const Json& group = root.at("colorAdjustments");
        static const char* const kFloatKeys[] = {"postExposure", "contrast", "hueShift", "saturation"};
        for (const char* key : kFloatKeys) {
            float value = 0.0f;
            if (!readFloatField(group, key, value, error, "colorAdjustments")) {
                return nullptr;
            }
            if (group.contains(key)) {
                grading[key] = value;
            }
        }
        Vec3 filter(1.0f, 1.0f, 1.0f);
        if (!readVec3Field(group, "colorFilter", filter, true, error, "colorAdjustments")) {
            return nullptr;
        }
        if (group.contains("colorFilter")) {
            grading["colorFilter"] = toJson(filter);
        }
    }

    if (!grading.empty()) {
        flat["colorGrading"] = grading;
    }

    const std::string flatText = flat.dump();
    PostProcessProfile parsed;
    if (!parsePostProcessProfile(flatText, parsed, error)) {
        error = "volume profile: " + error;
        return nullptr;
    }

    auto profile = std::make_shared<VolumeProfile>();
    const auto name = root.find("name");
    profile->name = (name != root.end() && name->is_string()) ? name->get<std::string>() : "volume";

    if (root.contains("tonemapping")) {
        auto component = std::make_unique<TonemappingVolume>();
        component->from(parsed.settings);
        component->tonemapping.overrideState = true;
        profile->add(std::move(component));
    }

    if (root.contains("exposure")) {
        auto component = std::make_unique<ExposureVolume>();
        component->from(parsed.settings);
        component->active = componentActive(root, "exposure");
        markOverrides(*component, root.at("exposure"));
        profile->add(std::move(component));
    }
    if (root.contains("bloom")) {
        auto component = std::make_unique<BloomVolume>();
        component->from(parsed.settings.bloom);
        component->active = componentActive(root, "bloom");
        markOverrides(*component, root.at("bloom"));
        profile->add(std::move(component));
    }

    const bool hasLegacyGrading = root.contains("colorGrading");
    const bool legacyActive = hasLegacyGrading ? componentActive(root, "colorGrading") : true;
    const bool hasSplitGrading = hasLegacyGrading || root.contains("whiteBalance") || root.contains("channelMixer") ||
                                 root.contains("liftGammaGain") || root.contains("shadowsMidtonesHighlights") ||
                                 root.contains("splitToning") || root.contains("colorAdjustments");

    if (hasSplitGrading) {
        const auto gradingActive = [&](const char* groupName) {
            return legacyActive && componentActive(root, groupName);
        };
        const auto addGrading = [&](auto component, const char* splitName) {
            if (hasLegacyGrading) {
                markLegacyGrading(*component, root.at("colorGrading"));
            }
            const auto group = root.find(splitName);
            if (group != root.end()) {
                markOverrides(*component, *group);
            }
            profile->add(std::move(component));
        };

        if (hasLegacyGrading) {
            auto gate = std::make_unique<ColorGradingVolume>();
            gate->from(parsed.settings.colorGrading);
            gate->active = legacyActive;
            if (root.at("colorGrading").contains("enabled")) {
                gate->enabled.overrideState = true;
            }
            profile->add(std::move(gate));
        }

        if (hasLegacyGrading || root.contains("whiteBalance")) {
            addGrading(makeGradingComponent<WhiteBalanceVolume>(parsed.settings, gradingActive("whiteBalance")),
                       "whiteBalance");
        }
        if (hasLegacyGrading || root.contains("channelMixer")) {
            addGrading(makeGradingComponent<ChannelMixerVolume>(parsed.settings, gradingActive("channelMixer")),
                       "channelMixer");
        }
        if (hasLegacyGrading || root.contains("liftGammaGain")) {
            addGrading(
                makeGradingComponent<LiftGammaGainVolume>(parsed.settings, gradingActive("liftGammaGain")),
                "liftGammaGain");
        }
        if (hasLegacyGrading || root.contains("shadowsMidtonesHighlights")) {
addGrading(makeGradingComponent<ShadowsMidtonesHighlightsVolume>(
                           parsed.settings, gradingActive("shadowsMidtonesHighlights")),
                       "shadowsMidtonesHighlights");
        }
        if (hasLegacyGrading || root.contains("splitToning")) {
            addGrading(makeGradingComponent<SplitToningVolume>(parsed.settings, gradingActive("splitToning")),
                       "splitToning");
        }
        if (hasLegacyGrading || root.contains("colorAdjustments")) {
            addGrading(
                makeGradingComponent<ColorAdjustmentsVolume>(parsed.settings, gradingActive("colorAdjustments")),
                "colorAdjustments");
        }
    }

    if (root.contains("vignette")) {
        auto component = std::make_unique<VignetteVolume>();
        component->from(parsed.settings.vignette);
        component->active = componentActive(root, "vignette");
        markOverrides(*component, root.at("vignette"));
        profile->add(std::move(component));
    }
    if (root.contains("taa")) {
        auto component = std::make_unique<TaaVolume>();
        component->from(parsed.settings.taa);
        component->active = componentActive(root, "taa");
        markOverrides(*component, root.at("taa"));
        profile->add(std::move(component));
    }
    if (root.contains("depthOfField")) {
        auto component = std::make_unique<DepthOfFieldVolume>();
        component->from(parsed.settings.depthOfField);
        component->active = componentActive(root, "depthOfField");
        markOverrides(*component, root.at("depthOfField"));
        profile->add(std::move(component));
    }
    if (root.contains("motionBlur")) {
        auto component = std::make_unique<MotionBlurVolume>();
        component->from(parsed.settings.motionBlur);
        component->active = componentActive(root, "motionBlur");
        markOverrides(*component, root.at("motionBlur"));
        profile->add(std::move(component));
    }
    if (root.contains("fxaa")) {
        auto component = std::make_unique<FxaaVolume>();
        component->from(parsed.settings.fxaa);
        component->active = componentActive(root, "fxaa");
        markOverrides(*component, root.at("fxaa"));
        profile->add(std::move(component));
    }

    return profile;
}

std::shared_ptr<VolumeProfile> loadVolumeProfile(const std::string& path, std::string& error) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error = "failed to open '" + path + "'";
        return nullptr;
    }

    std::ostringstream contents;
    contents << stream.rdbuf();
    if (!stream.good() && !stream.eof()) {
        error = "failed to read '" + path + "'";
        return nullptr;
    }

    std::shared_ptr<VolumeProfile> profile = parseVolumeProfile(contents.str(), error);
    if (profile == nullptr) {
        error = path + ": " + error;
    }
    return profile;
}

} // namespace hbg::render
