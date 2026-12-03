#include "render/postprocess/post_process_profile.h"
#include "render/postprocess/post_process_settings.h"
#include "render/volume/volume.h"
#include "render/volume/volume_collection.h"
#include "render/volume/volume_components.h"
#include "render/volume/volume_manager.h"
#include "render/volume/volume_profile_io.h"
#include "render/volume/volume_stack.h"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <string>

using namespace hbg;
using namespace hbg::render;

namespace {

std::shared_ptr<VolumeProfile> makeBloomProfile(float intensity, bool overrideEnabled, bool overrideIntensity,
                                                bool enabled = true) {
    auto profile = std::make_shared<VolumeProfile>();
    profile->name = "test";
    auto bloom = std::make_unique<BloomVolume>();
    bloom->enabled.value = enabled;
    bloom->enabled.overrideState = overrideEnabled;
    bloom->intensity.value = intensity;
    bloom->intensity.overrideState = overrideIntensity;
    profile->add(std::move(bloom));
    return profile;
}

RenderVolume makeGlobalVolume(std::shared_ptr<const VolumeProfile> profile, float priority = 0.0f,
                              float weight = 1.0f, uint32_t layerMask = 0xffffffffu) {
    RenderVolume volume;
    volume.name = "global";
    volume.isGlobal = true;
    volume.priority = priority;
    volume.weight = weight;
    volume.layerMask = layerMask;
    volume.profile = std::move(profile);
    return volume;
}

RenderVolume makeLocalBoxVolume(std::shared_ptr<const VolumeProfile> profile, float blendDistance = 0.0f) {
    RenderVolume volume;
    volume.name = "local";
    volume.isGlobal = false;
    volume.blendDistance = blendDistance;
    volume.shape = VolumeShape::Box;
    volume.center = Vec3(0.0f, 0.0f, 0.0f);
    volume.size = Vec3(2.0f, 2.0f, 2.0f);
    volume.profile = std::move(profile);
    return volume;
}

PostProcessSettings evaluate(const std::vector<RenderVolume>& volumes, const Vec3& trigger,
                             uint32_t layerMask = 0xffffffffu) {
    PostProcessSettings defaults;
    VolumeStack stack;
    stack.setDefaultSettings(defaults);
    stack.resetToDefault();

    VolumeManager manager;
    manager.setVolumes(volumes);
    manager.update(stack, trigger, layerMask, false);

    PostProcessSettings result;
    stack.bake(result);
    return result;
}

} // namespace

TEST_CASE("volume parameter override state gates blending") {
    PostProcessSettings defaults;
    VolumeStack stack;
    stack.setDefaultSettings(defaults);
    stack.resetToDefault();

    auto profile = std::make_shared<VolumeProfile>();
    auto bloom = std::make_unique<BloomVolume>();
    bloom->enabled.value = true;
    bloom->enabled.overrideState = true;
    bloom->intensity.value = 0.8f;
    bloom->intensity.overrideState = false; // must be ignored
    profile->add(std::move(bloom));

    VolumeManager manager;
    manager.setVolumes({makeGlobalVolume(profile)});
    manager.update(stack, Vec3(0.0f, 0.0f, 0.0f), 0xffffffffu, false);

    PostProcessSettings result;
    stack.bake(result);
    CHECK(result.bloom.enabled);
    CHECK(result.bloom.intensity == doctest::Approx(defaults.bloom.intensity));
    CHECK(result.bloom.threshold == doctest::Approx(defaults.bloom.threshold));
}

TEST_CASE("volume weight interpolates linearly") {
    auto profile = makeBloomProfile(1.0f, true, true);

    PostProcessSettings full = evaluate({makeGlobalVolume(profile, 0.0f, 1.0f)}, Vec3(0.0f, 0.0f, 0.0f));
    PostProcessSettings half = evaluate({makeGlobalVolume(profile, 0.0f, 0.5f)}, Vec3(0.0f, 0.0f, 0.0f));

    CHECK(full.bloom.intensity == doctest::Approx(1.0f));
    CHECK(half.bloom.intensity == doctest::Approx(0.5f));
}

TEST_CASE("local volume uses blendDistance squared-distance falloff") {
    auto profile = makeBloomProfile(1.0f, true, true);

    // Box spans [-1, 1] on each axis, blend distance 2 => blendDistSqr = 4.
    PostProcessSettings inside = evaluate({makeLocalBoxVolume(profile, 2.0f)}, Vec3(0.5f, 0.0f, 0.0f));
    CHECK(inside.bloom.intensity == doctest::Approx(1.0f));

    // One unit outside the box => closestDistanceSqr = 1 => interp = 1 - 1/4 = 0.75.
    PostProcessSettings nearEdge = evaluate({makeLocalBoxVolume(profile, 2.0f)}, Vec3(2.0f, 0.0f, 0.0f));
    CHECK(nearEdge.bloom.intensity == doctest::Approx(0.75f));

    // Exactly at the blend distance => no influence (strict '>' comparison).
    PostProcessSettings atEdge = evaluate({makeLocalBoxVolume(profile, 2.0f)}, Vec3(3.0f, 0.0f, 0.0f));
    CHECK(atEdge.bloom.intensity == doctest::Approx(0.0f));

    // Beyond the blend distance => no influence.
    PostProcessSettings outside = evaluate({makeLocalBoxVolume(profile, 2.0f)}, Vec3(5.0f, 0.0f, 0.0f));
    CHECK(outside.bloom.intensity == doctest::Approx(0.0f));
}

TEST_CASE("local volume with zero blend distance has full influence inside") {
    auto profile = makeBloomProfile(1.0f, true, true);

    PostProcessSettings inside = evaluate({makeLocalBoxVolume(profile, 0.0f)}, Vec3(0.0f, 0.0f, 0.0f));
    CHECK(inside.bloom.intensity == doctest::Approx(1.0f));

    PostProcessSettings outside = evaluate({makeLocalBoxVolume(profile, 0.0f)}, Vec3(2.0f, 0.0f, 0.0f));
    CHECK(outside.bloom.intensity == doctest::Approx(0.0f));
}

TEST_CASE("sphere volume closest distance follows the ellipsoid extents") {
    auto profile = makeBloomProfile(1.0f, true, true);
    RenderVolume volume = makeLocalBoxVolume(profile, 1.0f);
    volume.shape = VolumeShape::Sphere;
    volume.size = Vec3(2.0f, 2.0f, 2.0f); // radius 1

    // 1.5 units from center => 0.5 outside => distSqr = 0.25 => interp = 0.75.
    PostProcessSettings result = evaluate({volume}, Vec3(1.5f, 0.0f, 0.0f));
    CHECK(result.bloom.intensity == doctest::Approx(0.75f));
}

TEST_CASE("volumes apply in ascending priority order") {
    auto low = std::make_shared<VolumeProfile>();
    {
        auto bloom = std::make_unique<BloomVolume>();
        bloom->enabled.value = true;
        bloom->enabled.overrideState = true;
        bloom->intensity.value = 0.2f;
        bloom->intensity.overrideState = true;
        low->add(std::move(bloom));
    }
    // High priority overrides intensity only; enabled must survive from the low volume.
    auto high = makeBloomProfile(0.6f, false, true);

    PostProcessSettings result =
        evaluate({makeGlobalVolume(high, 1.0f), makeGlobalVolume(low, 0.0f)}, Vec3(0.0f, 0.0f, 0.0f));
    CHECK(result.bloom.enabled);
    CHECK(result.bloom.intensity == doctest::Approx(0.6f));
}

TEST_CASE("equal priority volumes keep registration order") {
    auto first = makeBloomProfile(0.3f, true, true);
    auto second = makeBloomProfile(0.7f, true, true);

    const RenderVolume a = makeGlobalVolume(first, 0.0f);
    const RenderVolume b = makeGlobalVolume(second, 0.0f);

    CHECK(evaluate({a, b}, Vec3(0.0f, 0.0f, 0.0f)).bloom.intensity == doctest::Approx(0.7f));
    CHECK(evaluate({b, a}, Vec3(0.0f, 0.0f, 0.0f)).bloom.intensity == doctest::Approx(0.3f));
}

TEST_CASE("layer mask and weight zero skip volumes") {
    auto profile = makeBloomProfile(1.0f, true, true);

    CHECK(evaluate({makeGlobalVolume(profile, 0.0f, 1.0f, 0x2u)}, Vec3(0.0f, 0.0f, 0.0f), 0x1u).bloom.intensity ==
          doctest::Approx(0.0f));
    CHECK(evaluate({makeGlobalVolume(profile, 0.0f, 1.0f, 0x1u)}, Vec3(0.0f, 0.0f, 0.0f), 0x1u).bloom.intensity ==
          doctest::Approx(1.0f));
    CHECK(evaluate({makeGlobalVolume(profile, 0.0f, 0.0f)}, Vec3(0.0f, 0.0f, 0.0f)).bloom.intensity ==
          doctest::Approx(0.0f));
}

TEST_CASE("removing all volumes resets the stack to defaults") {
    auto profile = makeBloomProfile(1.0f, true, true);

    PostProcessSettings defaults;
    VolumeStack stack;
    stack.setDefaultSettings(defaults);
    stack.resetToDefault();

    VolumeManager manager;
    manager.setVolumes({makeGlobalVolume(profile)});
    manager.update(stack, Vec3(0.0f, 0.0f, 0.0f), 0xffffffffu, false);

    PostProcessSettings blended;
    stack.bake(blended);
    CHECK(blended.bloom.intensity == doctest::Approx(1.0f));

    manager.setVolumes({});
    manager.update(stack, Vec3(0.0f, 0.0f, 0.0f), 0xffffffffu, false);
    manager.update(stack, Vec3(0.0f, 0.0f, 0.0f), 0xffffffffu, false);

    PostProcessSettings reset;
    stack.bake(reset);
    CHECK(reset.bloom.intensity == doctest::Approx(defaults.bloom.intensity));
    CHECK_FALSE(reset.bloom.enabled);
}

TEST_CASE("baseline bake is bit-identical to the default profile") {
    PostProcessProfile profile = baselinePostProcessProfile();
    PostProcessSettings defaults = profile.settings;

    VolumeStack stack;
    stack.setDefaultSettings(defaults);
    stack.resetToDefault();

    PostProcessSettings baked;
    stack.bake(baked);

    CHECK(baked.exposureMode == defaults.exposureMode);
    CHECK(baked.fixedEv100 == doctest::Approx(defaults.fixedEv100));
    CHECK(baked.tonemapping == defaults.tonemapping);
    CHECK(baked.metering == defaults.metering);
    CHECK(baked.bloom.enabled == defaults.bloom.enabled);
    CHECK(baked.bloom.threshold == doctest::Approx(defaults.bloom.threshold));
    CHECK(baked.bloom.highQualityFiltering == defaults.bloom.highQualityFiltering);
    CHECK(baked.colorGrading.enabled == defaults.colorGrading.enabled);
    CHECK(baked.vignette.smoothness == doctest::Approx(defaults.vignette.smoothness));
    CHECK(baked.taa.quality == defaults.taa.quality);
    CHECK(baked.depthOfField.farFocusEnd == doctest::Approx(defaults.depthOfField.farFocusEnd));
    CHECK(baked.motionBlur.sampleCount == defaults.motionBlur.sampleCount);
    CHECK(baked.fxaa.enabled == defaults.fxaa.enabled);
}

TEST_CASE("volume profile JSON marks only present keys as overrides") {
    std::string error;
    auto profile = parseVolumeProfile(R"({
        "name": "interior",
        "tonemapping": "neutral",
        "bloom": { "enabled": true, "intensity": 0.4 }
    })",
                                      error);
    REQUIRE(profile.get() != nullptr);
    CHECK(error.empty());
    CHECK(profile->name == "interior");

    const auto* tonemapping = static_cast<const TonemappingVolume*>(profile->find("tonemapping"));
    REQUIRE(tonemapping != nullptr);
    CHECK(tonemapping->tonemapping.value == TonemappingMode::Neutral);
    CHECK(tonemapping->tonemapping.overrideState);

    const auto* bloom = static_cast<const BloomVolume*>(profile->find("bloom"));
    REQUIRE(bloom != nullptr);
    CHECK(bloom->enabled.overrideState);
    CHECK(bloom->intensity.overrideState);
    CHECK(bloom->intensity.value == doctest::Approx(0.4f));
    CHECK_FALSE(bloom->threshold.overrideState);
    CHECK_FALSE(bloom->scatter.overrideState);
    CHECK(profile->find("colorGrading") == nullptr);
}

TEST_CASE("volume profile JSON rejects unknown keys and honours active flag") {
    std::string error;
    CHECK(parseVolumeProfile(R"({ "bloom": { "bogus": 1 } })", error).get() == nullptr);
    CHECK(error.find("unknown key") != std::string::npos);

    error.clear();
    auto profile = parseVolumeProfile(R"({ "bloom": { "active": false, "enabled": true } })", error);
    REQUIRE(profile.get() != nullptr);
    const auto* bloom = static_cast<const BloomVolume*>(profile->find("bloom"));
    REQUIRE(bloom != nullptr);
    CHECK_FALSE(bloom->active);
    CHECK(bloom->enabled.overrideState);
}

TEST_CASE("inactive volume component does not override the stack") {
    auto profile = std::make_shared<VolumeProfile>();
    auto bloom = std::make_unique<BloomVolume>();
    bloom->active = false;
    bloom->enabled.value = true;
    bloom->enabled.overrideState = true;
    bloom->intensity.value = 1.0f;
    bloom->intensity.overrideState = true;
    profile->add(std::move(bloom));

    PostProcessSettings result = evaluate({makeGlobalVolume(profile)}, Vec3(0.0f, 0.0f, 0.0f));
    CHECK_FALSE(result.bloom.enabled);
    CHECK(result.bloom.intensity == doctest::Approx(0.0f));
}

TEST_CASE("volume manager reports applied volume statistics") {
    auto profile = makeBloomProfile(1.0f, true, true);

    VolumeStack stack;
    stack.setDefaultSettings(PostProcessSettings{});
    VolumeManager manager;
    manager.setVolumes({makeGlobalVolume(profile, 3.0f)});
    manager.update(stack, Vec3(0.0f, 0.0f, 0.0f), 0xffffffffu, false);

    CHECK(manager.stats().evaluatedVolumes == 1);
    CHECK(manager.stats().appliedVolumes == 1);
    CHECK(manager.stats().highestPriority == doctest::Approx(3.0f));
    CHECK(manager.stats().highestPriorityName == "global");
}

TEST_CASE("split color grading components bake onto the flat settings") {
    PostProcessSettings defaults;
    VolumeStack stack;
    stack.setDefaultSettings(defaults);
    stack.resetToDefault();

    auto profile = std::make_shared<VolumeProfile>();
    {
        auto whiteBalance = std::make_unique<WhiteBalanceVolume>();
        whiteBalance->temperature.value = 25.0f;
        whiteBalance->temperature.overrideState = true;
        profile->add(std::move(whiteBalance));
    }
    {
        auto channelMixer = std::make_unique<ChannelMixerVolume>();
        channelMixer->redOutGreenIn.value = 50.0f;
        channelMixer->redOutGreenIn.overrideState = true;
        profile->add(std::move(channelMixer));
    }
    {
        auto splitToning = std::make_unique<SplitToningVolume>();
        splitToning->balance.value = 50.0f;
        splitToning->balance.overrideState = true;
        profile->add(std::move(splitToning));
    }

    VolumeManager manager;
    manager.setVolumes({makeGlobalVolume(profile)});
    manager.update(stack, Vec3(0.0f, 0.0f, 0.0f), 0xffffffffu, false);

    PostProcessSettings result;
    stack.bake(result);
    CHECK(result.colorGrading.enabled);
    CHECK(result.colorGrading.temperature == doctest::Approx(25.0f));
    CHECK(result.colorGrading.channelMixerRed.x == doctest::Approx(1.0f));
    CHECK(result.colorGrading.channelMixerRed.y == doctest::Approx(0.5f));
    CHECK(result.colorGrading.channelMixerGreen.y == doctest::Approx(1.0f));
    CHECK(result.colorGrading.splitBalance == doctest::Approx(0.5f));
    CHECK(result.colorGrading.saturation == doctest::Approx(defaults.colorGrading.saturation));
}

TEST_CASE("split color grading overrides blend independently and enable the LUT") {
    auto profile = std::make_shared<VolumeProfile>();
    auto whiteBalance = std::make_unique<WhiteBalanceVolume>();
    whiteBalance->temperature.value = 40.0f;
    whiteBalance->temperature.overrideState = true;
    profile->add(std::move(whiteBalance));

    PostProcessSettings half = evaluate({makeGlobalVolume(profile, 0.0f, 0.5f)}, Vec3(0.0f, 0.0f, 0.0f));
    CHECK(half.colorGrading.enabled);
    CHECK(half.colorGrading.temperature == doctest::Approx(20.0f));

    PostProcessSettings off = evaluate({makeGlobalVolume(profile, 0.0f, 0.0f)}, Vec3(0.0f, 0.0f, 0.0f));
    CHECK_FALSE(off.colorGrading.enabled);
    CHECK(off.colorGrading.temperature == doctest::Approx(0.0f));
}

TEST_CASE("legacy colorGrading JSON maps onto the split components") {
    std::string error;
    auto profile = parseVolumeProfile(R"({
        "colorGrading": {
            "enabled": true,
            "temperature": 30.0,
            "channelMixerRed": [0.5, 0.25, 0.0],
            "lift": [0.1, 0.1, 0.1],
            "shadowsMidtonesHighlightsLimits": [0.1, 0.2, 0.6, 0.9],
            "splitBalance": 0.25,
            "contrast": 40.0
        }
    })",
                                      error);
    REQUIRE(profile.get() != nullptr);
    CHECK(error.empty());
    CHECK(profile->find("colorGrading") != nullptr);
    CHECK(profile->find("whiteBalance") != nullptr);
    CHECK(profile->find("channelMixer") != nullptr);
    CHECK(profile->find("liftGammaGain") != nullptr);
    CHECK(profile->find("shadowsMidtonesHighlights") != nullptr);
    CHECK(profile->find("splitToning") != nullptr);
    CHECK(profile->find("colorAdjustments") != nullptr);

    PostProcessSettings result = evaluate({makeGlobalVolume(profile)}, Vec3(0.0f, 0.0f, 0.0f));
    CHECK(result.colorGrading.enabled);
    CHECK(result.colorGrading.temperature == doctest::Approx(30.0f));
    CHECK(result.colorGrading.channelMixerRed.x == doctest::Approx(0.5f));
    CHECK(result.colorGrading.channelMixerRed.y == doctest::Approx(0.25f));
    CHECK(result.colorGrading.lift.x == doctest::Approx(0.1f));
    CHECK(result.colorGrading.shadowsMidtonesHighlightsLimits.x == doctest::Approx(0.1f));
    CHECK(result.colorGrading.shadowsMidtonesHighlightsLimits.z == doctest::Approx(0.6f));
    CHECK(result.colorGrading.splitBalance == doctest::Approx(0.25f));
    CHECK(result.colorGrading.contrast == doctest::Approx(40.0f));
}

TEST_CASE("HDRP-style split grading groups parse and validate keys") {
    std::string error;
    auto profile = parseVolumeProfile(R"({
        "whiteBalance": { "temperature": -20.0, "tint": 10.0 },
        "channelMixer": { "greenOutRedIn": 25.0 },
        "shadowsMidtonesHighlights": { "shadowsEnd": 0.4, "shadows": [0.8, 0.8, 0.8, 0.0] },
        "splitToning": { "balance": 50.0 },
        "colorAdjustments": { "contrast": 15.0, "saturation": -10.0 }
    })",
                                      error);
    REQUIRE(profile.get() != nullptr);
    CHECK(error.empty());

    PostProcessSettings result = evaluate({makeGlobalVolume(profile)}, Vec3(0.0f, 0.0f, 0.0f));
    CHECK(result.colorGrading.enabled);
    CHECK(result.colorGrading.temperature == doctest::Approx(-20.0f));
    CHECK(result.colorGrading.tint == doctest::Approx(10.0f));
    CHECK(result.colorGrading.channelMixerGreen.x == doctest::Approx(0.25f));
    CHECK(result.colorGrading.shadowsMidtonesHighlightsLimits.y == doctest::Approx(0.4f));
    CHECK(result.colorGrading.shadows.x == doctest::Approx(0.8f));
    CHECK(result.colorGrading.splitBalance == doctest::Approx(0.5f));
    CHECK(result.colorGrading.contrast == doctest::Approx(15.0f));
    CHECK(result.colorGrading.saturation == doctest::Approx(-10.0f));

    error.clear();
    CHECK(parseVolumeProfile(R"({ "whiteBalance": { "bogus": 1 } })", error).get() == nullptr);
    CHECK(error.find("unknown key") != std::string::npos);

    error.clear();
    auto inactive = parseVolumeProfile(R"({ "colorAdjustments": { "active": false, "contrast": 50.0 } })", error);
    REQUIRE(inactive.get() != nullptr);
    const auto* adjustments = static_cast<const ColorAdjustmentsVolume*>(inactive->find("colorAdjustments"));
    REQUIRE(adjustments != nullptr);
    CHECK_FALSE(adjustments->active);
    CHECK(adjustments->contrast.overrideState);

    PostProcessSettings skipped = evaluate({makeGlobalVolume(inactive)}, Vec3(0.0f, 0.0f, 0.0f));
    CHECK_FALSE(skipped.colorGrading.enabled);
    CHECK(skipped.colorGrading.contrast == doctest::Approx(0.0f));
}

TEST_CASE("a Volume can disable color grading over the pipeline default") {
    PostProcessSettings defaults;
    defaults.colorGrading.enabled = true;
    defaults.colorGrading.contrast = 0.0f;

    auto profile = std::make_shared<VolumeProfile>();
    auto gate = std::make_unique<ColorGradingVolume>();
    gate->enabled.value = false;
    gate->enabled.overrideState = true;
    profile->add(std::move(gate));

    VolumeStack stack;
    stack.setDefaultSettings(defaults);
    stack.resetToDefault();
    VolumeManager manager;
    manager.setVolumes({makeGlobalVolume(profile)});
    manager.update(stack, Vec3(0.0f, 0.0f, 0.0f), 0xffffffffu, false);

    PostProcessSettings result;
    stack.bake(result);
    CHECK_FALSE(result.colorGrading.enabled);
}

TEST_CASE("default profiles blend into the stack default state in order") {
    auto global = makeBloomProfile(0.25f, false, true);
    auto quality = makeBloomProfile(0.5f, false, true);
    auto custom = makeBloomProfile(0.75f, true, false);

    VolumeDefaultProfiles profiles;
    profiles.global = global;
    profiles.quality = quality;
    profiles.custom.push_back(custom);

    VolumeManager manager;
    manager.setDefaultProfiles(profiles);

    VolumeStack stack;
    stack.setDefaultSettings(PostProcessSettings{});
    manager.applyDefaultProfiles(stack);
    stack.resetToDefault();

    PostProcessSettings baked;
    stack.bake(baked);
    CHECK(baked.bloom.intensity == doctest::Approx(0.5f));
    CHECK(baked.bloom.enabled);

    // Scene volumes still override the default state; removing them falls back to the profiles.
    auto sceneProfile = makeBloomProfile(0.1f, false, true);
    manager.setVolumes({makeGlobalVolume(sceneProfile)});
    manager.update(stack, Vec3(0.0f, 0.0f, 0.0f), 0xffffffffu, false);
    PostProcessSettings blended;
    stack.bake(blended);
    CHECK(blended.bloom.intensity == doctest::Approx(0.1f));

    manager.setVolumes({});
    manager.update(stack, Vec3(0.0f, 0.0f, 0.0f), 0xffffffffu, false);
    PostProcessSettings reset;
    stack.bake(reset);
    CHECK(reset.bloom.intensity == doctest::Approx(0.5f));
    CHECK(reset.bloom.enabled);
}

TEST_CASE("default profiles ignore inactive components") {
    auto profile = std::make_shared<VolumeProfile>();
    auto bloom = std::make_unique<BloomVolume>();
    bloom->active = false;
    bloom->enabled.value = true;
    bloom->enabled.overrideState = true;
    profile->add(std::move(bloom));

    VolumeDefaultProfiles profiles;
    profiles.global = profile;

    VolumeManager manager;
    manager.setDefaultProfiles(profiles);

    VolumeStack stack;
    stack.setDefaultSettings(PostProcessSettings{});
    manager.applyDefaultProfiles(stack);
    stack.resetToDefault();

    PostProcessSettings baked;
    stack.bake(baked);
    CHECK_FALSE(baked.bloom.enabled);
}

TEST_CASE("default grading profile enables the LUT unless the gate is explicit") {
    std::string error;
    auto gradingDefault = parseVolumeProfile(R"({ "colorAdjustments": { "contrast": 25.0 } })", error);
    REQUIRE(gradingDefault.get() != nullptr);

    VolumeDefaultProfiles profiles;
    profiles.global = gradingDefault;

    VolumeManager manager;
    manager.setDefaultProfiles(profiles);

    VolumeStack stack;
    stack.setDefaultSettings(PostProcessSettings{});
    manager.applyDefaultProfiles(stack);
    stack.resetToDefault();

    PostProcessSettings baked;
    stack.bake(baked);
    CHECK(baked.colorGrading.enabled);
    CHECK(baked.colorGrading.contrast == doctest::Approx(25.0f));

    auto disabledDefault =
        parseVolumeProfile(R"({ "colorGrading": { "enabled": false }, "colorAdjustments": { "contrast": 25.0 } })",
                           error);
    REQUIRE(disabledDefault.get() != nullptr);

    VolumeDefaultProfiles disabledProfiles;
    disabledProfiles.global = disabledDefault;

    VolumeManager disabledManager;
    disabledManager.setDefaultProfiles(disabledProfiles);

    VolumeStack disabledStack;
    disabledStack.setDefaultSettings(PostProcessSettings{});
    disabledManager.applyDefaultProfiles(disabledStack);
    disabledStack.resetToDefault();

    PostProcessSettings disabledBaked;
    disabledStack.bake(disabledBaked);
    CHECK_FALSE(disabledBaked.colorGrading.enabled);
    CHECK(disabledBaked.colorGrading.contrast == doctest::Approx(25.0f));
}