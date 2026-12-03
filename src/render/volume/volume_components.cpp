#include "render/volume/volume_components.h"

namespace hbg::render {

ExposureVolume::ExposureVolume() : VolumeComponent("exposure") {
    registerParameters(mode, fixedEv100, compensation, limitMin, limitMax, debugExposure, metering,
                       adaptationSpeedDarkToLight, adaptationSpeedLightToDark, histogramMinPercentile,
                       histogramMaxPercentile, proceduralCenter, proceduralRadii, proceduralSoftness);
}

void ExposureVolume::from(const PostProcessSettings& settings) {
    mode.value = settings.exposureMode;
    fixedEv100.value = settings.fixedEv100;
    compensation.value = settings.compensation;
    limitMin.value = settings.limitMin;
    limitMax.value = settings.limitMax;
    debugExposure.value = settings.debugExposure;
    metering.value = settings.metering;
    adaptationSpeedDarkToLight.value = settings.adaptationSpeedDarkToLight;
    adaptationSpeedLightToDark.value = settings.adaptationSpeedLightToDark;
    histogramMinPercentile.value = settings.histogramMinPercentile;
    histogramMaxPercentile.value = settings.histogramMaxPercentile;
    proceduralCenter.value = settings.proceduralCenter;
    proceduralRadii.value = settings.proceduralRadii;
    proceduralSoftness.value = settings.proceduralSoftness;
}

void ExposureVolume::bake(PostProcessSettings& settings) const {
    settings.exposureMode = mode.value;
    settings.fixedEv100 = fixedEv100.value;
    settings.compensation = compensation.value;
    settings.limitMin = limitMin.value;
    settings.limitMax = limitMax.value;
    settings.debugExposure = debugExposure.value;
    settings.metering = metering.value;
    settings.adaptationSpeedDarkToLight = adaptationSpeedDarkToLight.value;
    settings.adaptationSpeedLightToDark = adaptationSpeedLightToDark.value;
    settings.histogramMinPercentile = histogramMinPercentile.value;
    settings.histogramMaxPercentile = histogramMaxPercentile.value;
    settings.proceduralCenter = proceduralCenter.value;
    settings.proceduralRadii = proceduralRadii.value;
    settings.proceduralSoftness = proceduralSoftness.value;
}

TonemappingVolume::TonemappingVolume() : VolumeComponent("tonemapping") {
    registerParameters(tonemapping);
}

void TonemappingVolume::from(const PostProcessSettings& settings) {
    tonemapping.value = settings.tonemapping;
}

void TonemappingVolume::bake(PostProcessSettings& settings) const {
    settings.tonemapping = tonemapping.value;
}

BloomVolume::BloomVolume() : VolumeComponent("bloom") {
    registerParameters(enabled, threshold, intensity, scatter, tint, highQualityPrefiltering, highQualityFiltering,
                       resolution);
}

void BloomVolume::from(const BloomSettings& settings) {
    enabled.value = settings.enabled;
    threshold.value = settings.threshold;
    intensity.value = settings.intensity;
    scatter.value = settings.scatter;
    tint.value = settings.tint;
    highQualityPrefiltering.value = settings.highQualityPrefiltering;
    highQualityFiltering.value = settings.highQualityFiltering;
    resolution.value = settings.resolution;
}

void BloomVolume::bake(BloomSettings& settings) const {
    settings.enabled = enabled.value;
    settings.threshold = threshold.value;
    settings.intensity = intensity.value;
    settings.scatter = scatter.value;
    settings.tint = tint.value;
    settings.highQualityPrefiltering = highQualityPrefiltering.value;
    settings.highQualityFiltering = highQualityFiltering.value;
    settings.resolution = resolution.value;
}

ColorGradingVolume::ColorGradingVolume() : VolumeComponent("colorGrading") {
    registerParameters(enabled);
}

void ColorGradingVolume::from(const ColorGradingSettings& settings) {
    enabled.value = settings.enabled;
}

void ColorGradingVolume::bake(ColorGradingSettings& settings) const {
    settings.enabled = enabled.value;
}

WhiteBalanceVolume::WhiteBalanceVolume() : VolumeComponent("whiteBalance") {
    registerParameters(temperature, tint);
}

void WhiteBalanceVolume::from(const ColorGradingSettings& settings) {
    temperature.value = settings.temperature;
    tint.value = settings.tint;
}

void WhiteBalanceVolume::bake(ColorGradingSettings& settings) const {
    settings.temperature = temperature.value;
    settings.tint = tint.value;
}

ChannelMixerVolume::ChannelMixerVolume() : VolumeComponent("channelMixer") {
    registerParameters(redOutRedIn, redOutGreenIn, redOutBlueIn, greenOutRedIn, greenOutGreenIn, greenOutBlueIn,
                       blueOutRedIn, blueOutGreenIn, blueOutBlueIn);
}

void ChannelMixerVolume::from(const ColorGradingSettings& settings) {
    redOutRedIn.value = settings.channelMixerRed.x * 100.0f;
    redOutGreenIn.value = settings.channelMixerRed.y * 100.0f;
    redOutBlueIn.value = settings.channelMixerRed.z * 100.0f;
    greenOutRedIn.value = settings.channelMixerGreen.x * 100.0f;
    greenOutGreenIn.value = settings.channelMixerGreen.y * 100.0f;
    greenOutBlueIn.value = settings.channelMixerGreen.z * 100.0f;
    blueOutRedIn.value = settings.channelMixerBlue.x * 100.0f;
    blueOutGreenIn.value = settings.channelMixerBlue.y * 100.0f;
    blueOutBlueIn.value = settings.channelMixerBlue.z * 100.0f;
}

void ChannelMixerVolume::bake(ColorGradingSettings& settings) const {
    settings.channelMixerRed = Vec3(redOutRedIn.value, redOutGreenIn.value, redOutBlueIn.value) * 0.01f;
    settings.channelMixerGreen = Vec3(greenOutRedIn.value, greenOutGreenIn.value, greenOutBlueIn.value) * 0.01f;
    settings.channelMixerBlue = Vec3(blueOutRedIn.value, blueOutGreenIn.value, blueOutBlueIn.value) * 0.01f;
}

LiftGammaGainVolume::LiftGammaGainVolume() : VolumeComponent("liftGammaGain") {
    registerParameters(lift, gamma, gain);
}

void LiftGammaGainVolume::from(const ColorGradingSettings& settings) {
    lift.value = Vec4(settings.lift.x, settings.lift.y, settings.lift.z, 0.0f);
    gamma.value = Vec4(settings.gamma.x, settings.gamma.y, settings.gamma.z, 0.0f);
    gain.value = Vec4(settings.gain.x, settings.gain.y, settings.gain.z, 0.0f);
}

void LiftGammaGainVolume::bake(ColorGradingSettings& settings) const {
    settings.lift = Vec3(lift.value.x, lift.value.y, lift.value.z);
    settings.gamma = Vec3(gamma.value.x, gamma.value.y, gamma.value.z);
    settings.gain = Vec3(gain.value.x, gain.value.y, gain.value.z);
}

ShadowsMidtonesHighlightsVolume::ShadowsMidtonesHighlightsVolume()
    : VolumeComponent("shadowsMidtonesHighlights") {
    registerParameters(shadows, midtones, highlights, shadowsStart, shadowsEnd, highlightsStart, highlightsEnd);
}

void ShadowsMidtonesHighlightsVolume::from(const ColorGradingSettings& settings) {
    shadows.value = Vec4(settings.shadows.x, settings.shadows.y, settings.shadows.z, 0.0f);
    midtones.value = Vec4(settings.midtones.x, settings.midtones.y, settings.midtones.z, 0.0f);
    highlights.value = Vec4(settings.highlights.x, settings.highlights.y, settings.highlights.z, 0.0f);
    shadowsStart.value = settings.shadowsMidtonesHighlightsLimits.x;
    shadowsEnd.value = settings.shadowsMidtonesHighlightsLimits.y;
    highlightsStart.value = settings.shadowsMidtonesHighlightsLimits.z;
    highlightsEnd.value = settings.shadowsMidtonesHighlightsLimits.w;
}

void ShadowsMidtonesHighlightsVolume::bake(ColorGradingSettings& settings) const {
    settings.shadows = Vec3(shadows.value.x, shadows.value.y, shadows.value.z);
    settings.midtones = Vec3(midtones.value.x, midtones.value.y, midtones.value.z);
    settings.highlights = Vec3(highlights.value.x, highlights.value.y, highlights.value.z);
    settings.shadowsMidtonesHighlightsLimits =
        Vec4(shadowsStart.value, shadowsEnd.value, highlightsStart.value, highlightsEnd.value);
}

SplitToningVolume::SplitToningVolume() : VolumeComponent("splitToning") {
    registerParameters(shadows, highlights, balance);
}

void SplitToningVolume::from(const ColorGradingSettings& settings) {
    shadows.value = settings.splitShadows;
    highlights.value = settings.splitHighlights;
    balance.value = settings.splitBalance * 100.0f;
}

void SplitToningVolume::bake(ColorGradingSettings& settings) const {
    settings.splitShadows = shadows.value;
    settings.splitHighlights = highlights.value;
    settings.splitBalance = balance.value / 100.0f;
}

ColorAdjustmentsVolume::ColorAdjustmentsVolume() : VolumeComponent("colorAdjustments") {
    registerParameters(postExposure, contrast, colorFilter, hueShift, saturation);
}

void ColorAdjustmentsVolume::from(const ColorGradingSettings& settings) {
    postExposure.value = settings.postExposure;
    contrast.value = settings.contrast;
    colorFilter.value = settings.colorFilter;
    hueShift.value = settings.hueShift;
    saturation.value = settings.saturation;
}

void ColorAdjustmentsVolume::bake(ColorGradingSettings& settings) const {
    settings.postExposure = postExposure.value;
    settings.contrast = contrast.value;
    settings.colorFilter = colorFilter.value;
    settings.hueShift = hueShift.value;
    settings.saturation = saturation.value;
}

VignetteVolume::VignetteVolume() : VolumeComponent("vignette") {
    registerParameters(center, intensity, smoothness, roundness, rounded, color, opacity);
}

void VignetteVolume::from(const VignetteSettings& settings) {
    center.value = settings.center;
    intensity.value = settings.intensity;
    smoothness.value = settings.smoothness;
    roundness.value = settings.roundness;
    rounded.value = settings.rounded;
    color.value = settings.color;
    opacity.value = settings.opacity;
}

void VignetteVolume::bake(VignetteSettings& settings) const {
    settings.center = center.value;
    settings.intensity = intensity.value;
    settings.smoothness = smoothness.value;
    settings.roundness = roundness.value;
    settings.rounded = rounded.value;
    settings.color = color.value;
    settings.opacity = opacity.value;
}

TaaVolume::TaaVolume() : VolumeComponent("taa") {
    registerParameters(enabled, upscale, injection, quality, motionVectorRejection, velocityRejection, sharpening,
                       jitterScale);
}

void TaaVolume::from(const TaaSettings& settings) {
    enabled.value = settings.enabled;
    upscale.value = settings.upscale;
    injection.value = settings.upscaleInjection;
    quality.value = settings.quality;
    motionVectorRejection.value = settings.motionVectorRejection;
    velocityRejection.value = settings.velocityRejection;
    sharpening.value = settings.sharpening;
    jitterScale.value = settings.jitterScale;
}

void TaaVolume::bake(TaaSettings& settings) const {
    settings.enabled = enabled.value;
    settings.upscale = upscale.value;
    settings.upscaleInjection = injection.value;
    settings.quality = quality.value;
    settings.motionVectorRejection = motionVectorRejection.value;
    settings.velocityRejection = velocityRejection.value;
    settings.sharpening = sharpening.value;
    settings.jitterScale = jitterScale.value;
}

DepthOfFieldVolume::DepthOfFieldVolume() : VolumeComponent("depthOfField") {
    registerParameters(enabled, focusDistance, nearFocusStart, nearFocusEnd, farFocusStart, farFocusEnd, nearMaxBlur,
                       farMaxBlur, resolution, highQuality);
}

void DepthOfFieldVolume::from(const DepthOfFieldSettings& settings) {
    enabled.value = settings.enabled;
    focusDistance.value = settings.focusDistance;
    nearFocusStart.value = settings.nearFocusStart;
    nearFocusEnd.value = settings.nearFocusEnd;
    farFocusStart.value = settings.farFocusStart;
    farFocusEnd.value = settings.farFocusEnd;
    nearMaxBlur.value = settings.nearMaxBlur;
    farMaxBlur.value = settings.farMaxBlur;
    resolution.value = settings.resolution;
    highQuality.value = settings.highQuality;
}

void DepthOfFieldVolume::bake(DepthOfFieldSettings& settings) const {
    settings.enabled = enabled.value;
    settings.focusDistance = focusDistance.value;
    settings.nearFocusStart = nearFocusStart.value;
    settings.nearFocusEnd = nearFocusEnd.value;
    settings.farFocusStart = farFocusStart.value;
    settings.farFocusEnd = farFocusEnd.value;
    settings.nearMaxBlur = nearMaxBlur.value;
    settings.farMaxBlur = farMaxBlur.value;
    settings.resolution = resolution.value;
    settings.highQuality = highQuality.value;
}

MotionBlurVolume::MotionBlurVolume() : VolumeComponent("motionBlur") {
    registerParameters(enabled, intensity, maximumVelocity, minimumVelocity, cameraMotionBlur, sampleCount,
                       depthComparisonExtent);
}

void MotionBlurVolume::from(const MotionBlurSettings& settings) {
    enabled.value = settings.enabled;
    intensity.value = settings.intensity;
    maximumVelocity.value = settings.maximumVelocity;
    minimumVelocity.value = settings.minimumVelocity;
    cameraMotionBlur.value = settings.cameraMotionBlur;
    sampleCount.value = settings.sampleCount;
    depthComparisonExtent.value = settings.depthComparisonExtent;
}

void MotionBlurVolume::bake(MotionBlurSettings& settings) const {
    settings.enabled = enabled.value;
    settings.intensity = intensity.value;
    settings.maximumVelocity = maximumVelocity.value;
    settings.minimumVelocity = minimumVelocity.value;
    settings.cameraMotionBlur = cameraMotionBlur.value;
    settings.sampleCount = sampleCount.value;
    settings.depthComparisonExtent = depthComparisonExtent.value;
}

FxaaVolume::FxaaVolume() : VolumeComponent("fxaa") {
    registerParameters(enabled);
}

void FxaaVolume::from(const FxaaSettings& settings) {
    enabled.value = settings.enabled;
}

void FxaaVolume::bake(FxaaSettings& settings) const {
    settings.enabled = enabled.value;
}

PostProcessVolumeComponents::PostProcessVolumeComponents() = default;

void PostProcessVolumeComponents::registerAll(std::vector<VolumeComponent*>& out) {
    out.push_back(&exposure);
    out.push_back(&tonemapping);
    out.push_back(&bloom);
    out.push_back(&colorGrading);
    out.push_back(&whiteBalance);
    out.push_back(&channelMixer);
    out.push_back(&liftGammaGain);
    out.push_back(&shadowsMidtonesHighlights);
    out.push_back(&splitToning);
    out.push_back(&colorAdjustments);
    out.push_back(&vignette);
    out.push_back(&taa);
    out.push_back(&depthOfField);
    out.push_back(&motionBlur);
    out.push_back(&fxaa);
}

void PostProcessVolumeComponents::fromSettings(const PostProcessSettings& settings) {
    exposure.from(settings);
    tonemapping.from(settings);
    bloom.from(settings.bloom);
    colorGrading.from(settings.colorGrading);
    whiteBalance.from(settings.colorGrading);
    channelMixer.from(settings.colorGrading);
    liftGammaGain.from(settings.colorGrading);
    shadowsMidtonesHighlights.from(settings.colorGrading);
    splitToning.from(settings.colorGrading);
    colorAdjustments.from(settings.colorGrading);
    vignette.from(settings.vignette);
    taa.from(settings.taa);
    depthOfField.from(settings.depthOfField);
    motionBlur.from(settings.motionBlur);
    fxaa.from(settings.fxaa);
}

void PostProcessVolumeComponents::bake(PostProcessSettings& settings) const {
    exposure.bake(settings);
    tonemapping.bake(settings);
    bloom.bake(settings.bloom);
    colorGrading.bake(settings.colorGrading);
    whiteBalance.bake(settings.colorGrading);
    channelMixer.bake(settings.colorGrading);
    liftGammaGain.bake(settings.colorGrading);
    shadowsMidtonesHighlights.bake(settings.colorGrading);
    splitToning.bake(settings.colorGrading);
    colorAdjustments.bake(settings.colorGrading);
    vignette.bake(settings.vignette);
    taa.bake(settings.taa);
    depthOfField.bake(settings.depthOfField);
    motionBlur.bake(settings.motionBlur);
    fxaa.bake(settings.fxaa);

    if (!settings.colorGrading.enabled && anyColorGradingOverride() && !colorGrading.enabled.overrideState) {
        settings.colorGrading.enabled = true;
    }
}

bool PostProcessVolumeComponents::anyColorGradingOverride() const {
    const VolumeComponent* components[] = {&whiteBalance,       &channelMixer, &liftGammaGain,
                                           &shadowsMidtonesHighlights, &splitToning,  &colorAdjustments};
    for (const VolumeComponent* component : components) {
        if (component->anyPropertyOverridden()) {
            return true;
        }
    }
    return false;
}

} // namespace hbg::render