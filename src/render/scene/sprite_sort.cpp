#include "render/scene/sprite_sort.h"

#include <algorithm>

namespace hbg::render {
namespace {

float spriteDistanceSquared(const Sprite& sprite, const Vec3& cameraPosition) {
    const Vec3 position = sprite.customSortPosition
                              ? sprite.sortPosition
                              : Vec3(sprite.world.values[12], sprite.world.values[13], sprite.world.values[14]);
    const Vec3 delta{position.x - cameraPosition.x, position.y - cameraPosition.y, position.z - cameraPosition.z};
    return delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
}

} // namespace

SortedSprites sortSpritesForRender(const std::vector<Sprite>& sprites, const Vec3& cameraPosition) {
    SortedSprites result;
    result.drawable.reserve(sprites.size());
    for (const Sprite& sprite : sprites) {
        if (sprite.imageIndex < 0 || sprite.size.x <= 0.0f || sprite.size.y <= 0.0f) {
            continue;
        }
        if (sprite.maskSource) {
            result.maskSources.push_back(&sprite);
        } else {
            result.drawable.push_back(&sprite);
        }
    }

    std::stable_sort(result.drawable.begin(), result.drawable.end(),
                     [&cameraPosition](const Sprite* lhs, const Sprite* rhs) {
                         if (lhs->sortingLayer != rhs->sortingLayer) {
                             return lhs->sortingLayer < rhs->sortingLayer;
                         }
                         if (lhs->sortingOrder != rhs->sortingOrder) {
                             return lhs->sortingOrder < rhs->sortingOrder;
                         }
                         if (lhs->rendererPriority != rhs->rendererPriority) {
                             return lhs->rendererPriority > rhs->rendererPriority;
                         }
                         return spriteDistanceSquared(*lhs, cameraPosition) >
                                spriteDistanceSquared(*rhs, cameraPosition);
                     });
    return result;
}

} // namespace hbg::render