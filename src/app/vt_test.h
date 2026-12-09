#pragma once

#include "gfx/resource_manager.h"

#include <cstdint>
#include <string>

namespace hbg {

// RM-240 standard-material virtual texture smoke: a synthetic 4K BC7+BC5
// two-layer VT, mip-resident feedback and a 1280x720 forward render.
bool runVirtualTextureTest(gfx::ResourceManager& resources, uint16_t width, uint16_t height,
                           uint32_t frames, const std::string& screenshotPath);

// RM-260 full-residency 0-diff smoke: a synthetic 1K RGBA8 single-layer VT
// with every page resident, rendered against the same mip chain as an ordinary
// texture. Writes `<screenshot>.on.png` and `<screenshot>.off.png`.
bool runVirtualTextureResidentTest(gfx::ResourceManager& resources, uint16_t width,
                                   uint16_t height, uint32_t frames,
                                   const std::string& screenshotPath);

} // namespace hbg
