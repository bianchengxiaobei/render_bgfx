#include "render/scene/planar_light_run.h"
#include "render/scene/render_scene.h"
#include "render/scene/sprite_sort.h"

#include <doctest/doctest.h>

#include <vector>

using namespace hbg;
using namespace hbg::render;

namespace {

Sprite makeSprite(int sortingLayer, int sortingOrder, int rendererPriority, const Vec3& position,
                  int imageIndex = 0) {
    Sprite sprite;
    sprite.imageIndex = imageIndex;
    sprite.size = Vec2(1.0f, 1.0f);
    sprite.world.values[12] = position.x;
    sprite.world.values[13] = position.y;
    sprite.world.values[14] = position.z;
    sprite.sortingLayer = sortingLayer;
    sprite.sortingOrder = sortingOrder;
    sprite.rendererPriority = rendererPriority;
    return sprite;
}

PlanarLight makeLight(int sortingLayer, std::uint16_t lightLayerMask = 0xffffu, int blendStyle = 0,
                      int lightOrder = 0) {
    PlanarLight light;
    light.targetSortingLayers[0] = sortingLayer;
    light.targetSortingLayerCount = 1;
    light.lightLayerMask = lightLayerMask;
    light.blendStyle = blendStyle;
    light.lightOrder = lightOrder;
    return light;
}

PlanarShadowCaster makeCaster(int sortingLayer, std::uint16_t lightLayerMask = 0xffffu) {
    PlanarShadowCaster caster;
    caster.targetSortingLayers[0] = sortingLayer;
    caster.targetSortingLayerCount = 1;
    caster.lightLayerMask = lightLayerMask;
    return caster;
}

std::vector<const Sprite*> sortedPointers(const std::vector<Sprite>& sprites) {
    std::vector<const Sprite*> result;
    result.reserve(sprites.size());
    for (const Sprite& sprite : sprites) {
        result.push_back(&sprite);
    }
    return result;
}

} // namespace

TEST_CASE("sprite sorting keeps layer order and splits masks") {
    std::vector<Sprite> sprites;
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 2.0f)));
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 1.0f)));
    sprites.push_back(makeSprite(0, 0, 0, Vec3(0.0f, 0.0f, 0.0f)));
    sprites.push_back(makeSprite(2, 0, 0, Vec3(0.0f, 0.0f, -1.0f)));
    sprites.push_back(makeSprite(1, -1, 0, Vec3(0.0f, 0.0f, 0.0f)));
    sprites.push_back(makeSprite(1, 0, 2, Vec3(0.0f, 0.0f, 0.0f)));
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 0.0f)));
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 0.0f), -1));
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 0.0f), 0));
    sprites.back().maskSource = true;
    sprites.back().size = Vec2(2.0f, 2.0f);

    const SortedSprites sorted = sortSpritesForRender(sprites, Vec3(0.0f, 0.0f, 0.0f));
    REQUIRE(sorted.drawable.size() == 7);
    CHECK(sorted.maskSources.size() == 1);
    CHECK(sorted.drawable[0] == &sprites[2]);
    CHECK(sorted.drawable[1] == &sprites[4]);
    CHECK(sorted.drawable[2] == &sprites[5]);
    CHECK(sorted.drawable[3] == &sprites[0]);
    CHECK(sorted.drawable[4] == &sprites[1]);
    CHECK(sorted.drawable[5] == &sprites[6]);
    CHECK(sorted.drawable[6] == &sprites[3]);
}

TEST_CASE("planar light runs group contiguous sprites by effective lighting") {
    RenderScene scene;
    scene.planarLights.push_back(makeLight(1, 0xffffu, 0, 2));
    scene.planarLights.push_back(makeLight(1, 0xffffu, 1, 1));
    scene.planarLightStyles[0].enabled = true;
    scene.planarLightStyles[1].enabled = true;

    std::vector<Sprite> sprites;
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 0.0f)));
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 1.0f)));
    sprites.push_back(makeSprite(2, 0, 0, Vec3(0.0f, 0.0f, 2.0f)));

    const PlanarLightRuns runs = buildPlanarLightRuns(scene, sortedPointers(sprites));
    REQUIRE(runs.runs.size() == 1);
    CHECK(runs.runs[0].spriteBegin == 0);
    CHECK(runs.runs[0].spriteEnd == 2);
    CHECK(runs.runs[0].lightIndices == std::vector<std::uint32_t>{1, 0});
    CHECK(runs.runs[0].activeStyleMask == 0x3u);
    CHECK(runs.stats.runCount == 1);
    CHECK(runs.stats.litSpriteCount == 2);
    CHECK(runs.stats.unlitSpriteCount == 1);
}

TEST_CASE("planar light runs split on light layer masks and unlit sprites") {
    RenderScene scene;
    scene.planarLights.push_back(makeLight(1, 0x1u, 0, 0));
    scene.planarLights.push_back(makeLight(1, 0x2u, 0, 1));

    std::vector<Sprite> sprites;
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 0.0f)));
    sprites[0].lightLayerMask = 0x1u;
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 1.0f)));
    sprites[1].lightLayerMask = 0x2u;
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 2.0f)));
    sprites[2].lightLayerMask = 0x1u;
    sprites[2].lit = false;

    const PlanarLightRuns runs = buildPlanarLightRuns(scene, sortedPointers(sprites));
    REQUIRE(runs.runs.size() == 2);
    CHECK(runs.runs[0].spriteBegin == 0);
    CHECK(runs.runs[0].spriteEnd == 1);
    CHECK(runs.runs[0].lightIndices == std::vector<std::uint32_t>{0});
    CHECK(runs.runs[1].spriteBegin == 1);
    CHECK(runs.runs[1].spriteEnd == 2);
    CHECK(runs.runs[1].lightIndices == std::vector<std::uint32_t>{1});
    CHECK(runs.stats.litSpriteCount == 2);
    CHECK(runs.stats.unlitSpriteCount == 1);
}

TEST_CASE("planar light runs carry normal volume and shadow flags") {
    RenderScene scene;
    PlanarLight light = makeLight(1, 0xffffu, 0, 0);
    light.useNormalMap = true;
    light.shadowsEnabled = true;
    light.volumetricEnabled = true;
    light.volumeIntensity = 1.0f;
    light.volumetricShadowsEnabled = true;
    light.shadowVolumeIntensity = 0.75f;
    scene.planarLights.push_back(light);
    scene.planarShadowCasters.push_back(makeCaster(1));
    scene.planarShadowCasters.push_back(makeCaster(2));

    std::vector<Sprite> sprites;
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 0.0f)));

    const PlanarLightRuns runs = buildPlanarLightRuns(scene, sortedPointers(sprites));
    REQUIRE(runs.runs.size() == 1);
    CHECK(runs.runs[0].needsNormals);
    CHECK(runs.runs[0].hasVolume);
    CHECK(runs.runs[0].hasVolumetricShadows);
    CHECK(runs.runs[0].shadowIndices == std::vector<std::uint32_t>{0});
    CHECK(runs.stats.shadowCasterCount == 2);
}

TEST_CASE("planar light runs merge sorting layers with identical lighting") {
    RenderScene scene;
    PlanarLight light = makeLight(1, 0xffffu, 0, 0);
    light.targetSortingLayers[1] = 2;
    light.targetSortingLayerCount = 2;
    scene.planarLights.push_back(light);

    std::vector<Sprite> sprites;
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 0.0f)));
    sprites.push_back(makeSprite(2, 0, 0, Vec3(0.0f, 0.0f, 1.0f)));

    const PlanarLightRuns runs = buildPlanarLightRuns(scene, sortedPointers(sprites));
    REQUIRE(runs.runs.size() == 1);
    CHECK(runs.runs[0].spriteBegin == 0);
    CHECK(runs.runs[0].spriteEnd == 2);
}

TEST_CASE("planar light runs skip sprites without affecting lights") {
    RenderScene scene;
    scene.planarLights.push_back(makeLight(2, 0xffffu, 0, 0));

    std::vector<Sprite> sprites;
    sprites.push_back(makeSprite(1, 0, 0, Vec3(0.0f, 0.0f, 0.0f)));
    sprites.push_back(makeSprite(2, 0, 0, Vec3(0.0f, 0.0f, 1.0f)));

    const PlanarLightRuns runs = buildPlanarLightRuns(scene, sortedPointers(sprites));
    REQUIRE(runs.runs.size() == 1);
    CHECK(runs.runs[0].spriteBegin == 1);
    CHECK(runs.runs[0].spriteEnd == 2);
    CHECK(runs.stats.litSpriteCount == 1);
    CHECK(runs.stats.unlitSpriteCount == 1);
}