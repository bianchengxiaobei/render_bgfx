#pragma once

#include "core/math.h"
#include "render/scene/sprite.h"

#include <vector>

namespace hbg::render {

struct SortedSprites {
    std::vector<const Sprite*> drawable;
    std::vector<const Sprite*> maskSources;
};

SortedSprites sortSpritesForRender(const std::vector<Sprite>& sprites, const Vec3& cameraPosition);

} // namespace hbg::render