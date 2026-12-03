#include "render/scene/planar_light_style.h"
#include "render/scene/render_scene.h"

#include <doctest/doctest.h>

using namespace hbg;
using namespace hbg::render;

namespace {

PlanarLight makeStyleLight(PlanarLightShape shape, int style, std::uint32_t vertexCount = 4,
                           std::uint32_t indexCount = 6) {
    PlanarLight light;
    light.shape = shape;
    light.blendStyle = style;
    light.vertexCount = vertexCount;
    light.indexCount = indexCount;
    light.world = Mat4::identity();
    return light;
}

} // namespace

TEST_CASE("planar style passes use per-style global clear and local draw order") {
    RenderScene scene;
    scene.planarLightStyles[0].enabled = true;
    scene.planarLightStyles[1].enabled = true;

    PlanarLight global = makeStyleLight(PlanarLightShape::Global, 0, 0, 0);
    global.color = Vec4(0.5f, 0.25f, 0.1f, 0.5f);
    global.intensity = 0.5f;
    scene.planarLights.push_back(global);
    scene.planarLights.push_back(makeStyleLight(PlanarLightShape::Point, 0));
    scene.planarLights.push_back(makeStyleLight(PlanarLightShape::Freeform, 1));
    scene.planarLights.push_back(makeStyleLight(PlanarLightShape::Point, 0, 0, 0));

    PlanarLightRun run;
    run.activeStyleMask = 0x3u;
    run.lightIndices = {0, 1, 2, 3};
    const std::vector<PlanarLightStylePass> passes = buildPlanarLightStylePasses(scene, run);
    REQUIRE(passes.size() == 2);
    CHECK(passes[0].styleIndex == 0);
    CHECK(passes[0].clearColor == Vec4(0.25f, 0.125f, 0.05f, 0.25f));
    CHECK(passes[0].lightIndices == std::vector<std::uint32_t>{1});
    CHECK(passes[1].styleIndex == 1);
    CHECK(passes[1].clearColor == Vec4(0.0f, 0.0f, 0.0f, 1.0f));
    CHECK(passes[1].lightIndices == std::vector<std::uint32_t>{2});
}

TEST_CASE("planar style passes skip disabled and inactive styles") {
    RenderScene scene;
    scene.planarLightStyles[0].enabled = true;
    scene.planarLightStyles[1].enabled = false;
    scene.planarLights.push_back(makeStyleLight(PlanarLightShape::Point, 0));
    scene.planarLights.push_back(makeStyleLight(PlanarLightShape::Point, 1));

    PlanarLightRun run;
    run.activeStyleMask = 0x3u;
    run.lightIndices = {0, 1};
    const std::vector<PlanarLightStylePass> passes = buildPlanarLightStylePasses(scene, run);
    REQUIRE(passes.size() == 1);
    CHECK(passes[0].styleIndex == 0);
    CHECK(passes[0].lightIndices == std::vector<std::uint32_t>{0});

    run.activeStyleMask = 0;
    CHECK(buildPlanarLightStylePasses(scene, run).empty());
}

TEST_CASE("planar style passes keep only the first matching global light") {
    RenderScene scene;
    scene.planarLightStyles[0].enabled = true;
    PlanarLight first = makeStyleLight(PlanarLightShape::Global, 0, 0, 0);
    first.color = Vec4(0.2f, 0.4f, 0.6f, 1.0f);
    PlanarLight second = makeStyleLight(PlanarLightShape::Global, 0, 0, 0);
    second.color = Vec4(1.0f, 1.0f, 1.0f, 1.0f);
    scene.planarLights.push_back(first);
    scene.planarLights.push_back(second);

    PlanarLightRun run;
    run.activeStyleMask = 0x1u;
    run.lightIndices = {0, 1};
    const std::vector<PlanarLightStylePass> passes = buildPlanarLightStylePasses(scene, run);
    REQUIRE(passes.size() == 1);
    CHECK(passes[0].clearColor == Vec4(0.2f, 0.4f, 0.6f, 1.0f));
    CHECK(passes[0].lightIndices.empty());
}