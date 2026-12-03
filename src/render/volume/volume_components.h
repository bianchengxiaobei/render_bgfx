#pragma once

#include "render/postprocess/post_process_settings.h"
#include "render/volume/volume_component.h"

#include <vector>

namespace hbg::render {

// One VolumeComponent per post-process settings group. Parameter names are the JSON keys used
// by config/postprocess.json, so a Volume profile file is a partial post-process profile.

struct ExposureVolume : VolumeComponent {
    EnumParameter<ExposureMode> mode{"mode", ExposureMode::Fixed};
    FloatParameter fixedEv100{"fixedEv100", -1.2630344f};
    FloatParameter compensation{"compensation", 0.0f};
    FloatParameter limitMin{"limitMin", -1.0f};
    FloatParameter limitMax{"limitMax", 14.0f};
    FloatParameter debugExposure{"debugExposure", 0.0f};
    EnumParameter<MeteringMode> metering{"metering", MeteringMode::CenterWeighted};
    FloatParameter adaptationSpeedDarkToLight{"adaptationSpeedDarkToLight", 1.0f};
    FloatParameter adaptationSpeedLightToDark{"adaptationSpeedLightToDark", 1.0f};
    FloatParameter histogramMinPercentile{"histogramMinPercentile", 0.40f};
    FloatParameter histogramMaxPercentile{"histogramMaxPercentile", 0.90f};
    Vector3Parameter proceduralCenter{"proceduralCenter", Vec3(0.5f, 0.5f, 0.0f)};
    Vector3Parameter proceduralRadii{"proceduralRadii", Vec3(0.5f, 0.5f, 0.0f)};
    FloatParameter proceduralSoftness{"proceduralSoftness", 0.5f};

    ExposureVolume();

    void from(const PostProcessSettings& settings);
    void bake(PostProcessSettings& settings) const;
};

struct TonemappingVolume : VolumeComponent {
    EnumParameter<TonemappingMode> tonemapping{"tonemapping", TonemappingMode::ACES};

    TonemappingVolume();

    void from(const PostProcessSettings& settings);
    void bake(PostProcessSettings& settings) const;
};

struct BloomVolume : VolumeComponent {
    BoolParameter enabled{"enabled", false};
    FloatParameter threshold{"threshold", 0.0f};
    FloatParameter intensity{"intensity", 0.0f};
    FloatParameter scatter{"scatter", 0.7f};
    ColorParameter tint{"tint", Vec3(1.0f, 1.0f, 1.0f)};
    BoolParameter highQualityPrefiltering{"highQualityPrefiltering", false};
    BoolParameter highQualityFiltering{"highQualityFiltering", true};
    IntParameter resolution{"resolution", 2u};

    BloomVolume();

    void from(const BloomSettings& settings);
    void bake(BloomSettings& settings) const;
};

// HDRP splits color grading into seven independent components so different Volumes can override
// different parts (WhiteBalance.cs, ChannelMixer.cs, LiftGammaGain.cs,
// ShadowsMidtonesHighlights.cs, SplitToning.cs, ColorAdjustments.cs). `colorGrading` is kept as
// the legacy combined group; its `enabled` flag gates the LUT while its other keys are mapped
// onto the split components by the profile parser.
struct ColorGradingVolume : VolumeComponent {
    BoolParameter enabled{"enabled", false};

    ColorGradingVolume();

    void from(const ColorGradingSettings& settings);
    void bake(ColorGradingSettings& settings) const;
};

// WhiteBalance.cs: temperature/tint are percentages in [-100, 100].
struct WhiteBalanceVolume : VolumeComponent {
    FloatParameter temperature{"temperature", 0.0f};
    FloatParameter tint{"tint", 0.0f};

    WhiteBalanceVolume();

    void from(const ColorGradingSettings& settings);
    void bake(ColorGradingSettings& settings) const;
};

// ChannelMixer.cs: parameters are percentages (100 == identity row); the LUT uses normalized rows.
struct ChannelMixerVolume : VolumeComponent {
    FloatParameter redOutRedIn{"redOutRedIn", 100.0f};
    FloatParameter redOutGreenIn{"redOutGreenIn", 0.0f};
    FloatParameter redOutBlueIn{"redOutBlueIn", 0.0f};
    FloatParameter greenOutRedIn{"greenOutRedIn", 0.0f};
    FloatParameter greenOutGreenIn{"greenOutGreenIn", 100.0f};
    FloatParameter greenOutBlueIn{"greenOutBlueIn", 0.0f};
    FloatParameter blueOutRedIn{"blueOutRedIn", 0.0f};
    FloatParameter blueOutGreenIn{"blueOutGreenIn", 0.0f};
    FloatParameter blueOutBlueIn{"blueOutBlueIn", 100.0f};

    ChannelMixerVolume();

    void from(const ColorGradingSettings& settings);
    void bake(ColorGradingSettings& settings) const;
};

// LiftGammaGain.cs keeps Vector4 parameters (HDRP shape); the w component is not used by the
// current LUT and always stays 0 in the default state.
struct LiftGammaGainVolume : VolumeComponent {
    Vector4Parameter lift{"lift", Vec4(0.0f, 0.0f, 0.0f, 0.0f)};
    Vector4Parameter gamma{"gamma", Vec4(1.0f, 1.0f, 1.0f, 0.0f)};
    Vector4Parameter gain{"gain", Vec4(1.0f, 1.0f, 1.0f, 0.0f)};

    LiftGammaGainVolume();

    void from(const ColorGradingSettings& settings);
    void bake(ColorGradingSettings& settings) const;
};

// ShadowsMidtonesHighlights.cs with separate limit scalars; the flat settings pack them into a Vec4.
struct ShadowsMidtonesHighlightsVolume : VolumeComponent {
    Vector4Parameter shadows{"shadows", Vec4(1.0f, 1.0f, 1.0f, 0.0f)};
    Vector4Parameter midtones{"midtones", Vec4(1.0f, 1.0f, 1.0f, 0.0f)};
    Vector4Parameter highlights{"highlights", Vec4(1.0f, 1.0f, 1.0f, 0.0f)};
    FloatParameter shadowsStart{"shadowsStart", 0.0f};
    FloatParameter shadowsEnd{"shadowsEnd", 0.5f};
    FloatParameter highlightsStart{"highlightsStart", 0.5f};
    FloatParameter highlightsEnd{"highlightsEnd", 1.0f};

    ShadowsMidtonesHighlightsVolume();

    void from(const ColorGradingSettings& settings);
    void bake(ColorGradingSettings& settings) const;
};

// SplitToning.cs: balance uses HDRP's [-100, 100] range while the flat settings store [-1, 1].
struct SplitToningVolume : VolumeComponent {
    ColorParameter shadows{"shadows", Vec3(0.5f, 0.5f, 0.5f)};
    ColorParameter highlights{"highlights", Vec3(0.5f, 0.5f, 0.5f)};
    FloatParameter balance{"balance", 0.0f};

    SplitToningVolume();

    void from(const ColorGradingSettings& settings);
    void bake(ColorGradingSettings& settings) const;
};

// ColorAdjustments.cs.
struct ColorAdjustmentsVolume : VolumeComponent {
    FloatParameter postExposure{"postExposure", 0.0f};
    FloatParameter contrast{"contrast", 0.0f};
    ColorParameter colorFilter{"colorFilter", Vec3(1.0f, 1.0f, 1.0f)};
    FloatParameter hueShift{"hueShift", 0.0f};
    FloatParameter saturation{"saturation", 0.0f};

    ColorAdjustmentsVolume();

    void from(const ColorGradingSettings& settings);
    void bake(ColorGradingSettings& settings) const;
};

struct VignetteVolume : VolumeComponent {
    Vector2Parameter center{"center", Vec2(0.5f, 0.5f)};
    FloatParameter intensity{"intensity", 0.0f};
    FloatParameter smoothness{"smoothness", 0.2f};
    FloatParameter roundness{"roundness", 1.0f};
    BoolParameter rounded{"rounded", false};
    ColorParameter color{"color", Vec3(0.0f, 0.0f, 0.0f)};
    FloatParameter opacity{"opacity", 1.0f};

    VignetteVolume();

    void from(const VignetteSettings& settings);
    void bake(VignetteSettings& settings) const;
};

struct TaaVolume : VolumeComponent {
    BoolParameter enabled{"enabled", false};
    BoolParameter upscale{"upscale", false};
    EnumParameter<TaaUpsampleInjection> injection{"injection", TaaUpsampleInjection::BeforePost};
    IntParameter quality{"quality", 3u};
    FloatParameter motionVectorRejection{"motionVectorRejection", 0.1f};
    FloatParameter velocityRejection{"velocityRejection", 0.0f};
    FloatParameter sharpening{"sharpening", 0.0f};
    FloatParameter jitterScale{"jitterScale", 1.0f};

    TaaVolume();

    void from(const TaaSettings& settings);
    void bake(TaaSettings& settings) const;
};

struct DepthOfFieldVolume : VolumeComponent {
    BoolParameter enabled{"enabled", false};
    FloatParameter focusDistance{"focusDistance", 10.0f};
    FloatParameter nearFocusStart{"nearFocusStart", 0.0f};
    FloatParameter nearFocusEnd{"nearFocusEnd", 4.0f};
    FloatParameter farFocusStart{"farFocusStart", 10.0f};
    FloatParameter farFocusEnd{"farFocusEnd", 20.0f};
    FloatParameter nearMaxBlur{"nearMaxBlur", 4.0f};
    FloatParameter farMaxBlur{"farMaxBlur", 8.0f};
    IntParameter resolution{"resolution", 2u};
    BoolParameter highQuality{"highQuality", false};

    DepthOfFieldVolume();

    void from(const DepthOfFieldSettings& settings);
    void bake(DepthOfFieldSettings& settings) const;
};

struct MotionBlurVolume : VolumeComponent {
    BoolParameter enabled{"enabled", false};
    FloatParameter intensity{"intensity", 0.5f};
    FloatParameter maximumVelocity{"maximumVelocity", 200.0f};
    FloatParameter minimumVelocity{"minimumVelocity", 2.0f};
    BoolParameter cameraMotionBlur{"cameraMotionBlur", true};
    IntParameter sampleCount{"sampleCount", 8u};
    FloatParameter depthComparisonExtent{"depthComparisonExtent", 1.0f};

    MotionBlurVolume();

    void from(const MotionBlurSettings& settings);
    void bake(MotionBlurSettings& settings) const;
};

struct FxaaVolume : VolumeComponent {
    BoolParameter enabled{"enabled", false};

    FxaaVolume();

    void from(const FxaaSettings& settings);
    void bake(FxaaSettings& settings) const;
};

// All components of one VolumeStack (or one default state). Fixed order keeps the flat
// parameter list deterministic, which the reset/blend path relies on.
struct PostProcessVolumeComponents {
    ExposureVolume exposure;
    TonemappingVolume tonemapping;
    BloomVolume bloom;
    ColorGradingVolume colorGrading;
    WhiteBalanceVolume whiteBalance;
    ChannelMixerVolume channelMixer;
    LiftGammaGainVolume liftGammaGain;
    ShadowsMidtonesHighlightsVolume shadowsMidtonesHighlights;
    SplitToningVolume splitToning;
    ColorAdjustmentsVolume colorAdjustments;
    VignetteVolume vignette;
    TaaVolume taa;
    DepthOfFieldVolume depthOfField;
    MotionBlurVolume motionBlur;
    FxaaVolume fxaa;

    PostProcessVolumeComponents();

    void registerAll(std::vector<VolumeComponent*>& out);
    void fromSettings(const PostProcessSettings& settings);
    void bake(PostProcessSettings& settings) const;

    // True when at least one split color-grading parameter was overridden by a Volume this frame.
    // A grading Volume enables the LUT even when the pipeline profile leaves colorGrading disabled.
    bool anyColorGradingOverride() const;
};

} // namespace hbg::render