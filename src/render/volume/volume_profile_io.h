#pragma once

#include "render/volume/volume_profile.h"

#include <memory>
#include <string>
#include <string_view>

namespace hbg::render {

// A Volume profile file is a partial post-process profile: only the groups/keys present in the
// JSON become overrides, everything else keeps the stack default. Color grading accepts the
// legacy combined `colorGrading` group and the HDRP-style split groups (`whiteBalance`,
// `channelMixer`, `liftGammaGain`, `shadowsMidtonesHighlights`, `splitToning`,
// `colorAdjustments`). Example:
// {
//   "name": "interior",
//   "tonemapping": "aces",
//   "bloom": { "enabled": true, "intensity": 0.6 },
//   "colorAdjustments": { "contrast": 20.0 }
// }
std::shared_ptr<VolumeProfile> parseVolumeProfile(std::string_view json, std::string& error);
std::shared_ptr<VolumeProfile> loadVolumeProfile(const std::string& path, std::string& error);

} // namespace hbg::render