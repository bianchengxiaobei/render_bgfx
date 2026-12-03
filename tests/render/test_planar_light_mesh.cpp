#include "render/scene/planar_light_mesh.h"
#include "render/scene/render_scene.h"

#include <doctest/doctest.h>

#include <vector>

using namespace hbg;
using namespace hbg::render;

TEST_CASE("planar point light mesh is a local quad") {
    PlanarLight light;
    light.shape = PlanarLightShape::Point;
    light.pointOuterRadius = 2.0f;

    const PlanarLightMesh mesh = buildPlanarPointLightMesh(light);
    REQUIRE(mesh.vertices.size() == 4);
    REQUIRE(mesh.indices.size() == 6);
    CHECK(mesh.bounds.min == Vec3(-2.0f, -2.0f, 0.0f));
    CHECK(mesh.bounds.max == Vec3(2.0f, 2.0f, 0.0f));
    CHECK(mesh.vertices[0].position == Vec3(-2.0f, -2.0f, 0.0f));
    CHECK(mesh.vertices[2].position == Vec3(2.0f, 2.0f, 0.0f));
}

TEST_CASE("planar sprite light mesh maps pivot and uv rect") {
    const PlanarLightMesh mesh =
        buildPlanarSpriteLightMesh(Vec2(2.0f, 4.0f), Vec2(0.5f, 0.5f), Vec4(0.25f, 0.5f, 0.75f, 1.0f));
    REQUIRE(mesh.vertices.size() == 4);
    REQUIRE(mesh.indices.size() == 6);
    CHECK(mesh.vertices[0].position == Vec3(-1.0f, -2.0f, 0.0f));
    CHECK(mesh.vertices[1].position == Vec3(1.0f, -2.0f, 0.0f));
    CHECK(mesh.vertices[2].position == Vec3(1.0f, 2.0f, 0.0f));
    CHECK(mesh.vertices[3].position == Vec3(-1.0f, 2.0f, 0.0f));
    CHECK(mesh.vertices[0].uv == Vec2(0.25f, 1.0f));
    CHECK(mesh.vertices[2].uv == Vec2(0.75f, 0.5f));
}

TEST_CASE("planar freeform light mesh triangulates and extrudes falloff ring") {
    const std::vector<Vec2> path = {
        Vec2(0.0f, 0.0f), Vec2(2.0f, 0.0f), Vec2(2.0f, 2.0f), Vec2(0.0f, 2.0f),
    };
    const PlanarLightMesh mesh = buildPlanarFreeformLightMesh(path, 0.5f);
    REQUIRE(mesh.vertices.size() == 8);
    REQUIRE(mesh.indices.size() == 30);
    CHECK(mesh.vertices[4].position.x == doctest::Approx(-0.5f));
    CHECK(mesh.vertices[4].position.y == doctest::Approx(-0.5f));
    CHECK(mesh.vertices[5].position.x == doctest::Approx(2.5f));
    CHECK(mesh.vertices[5].position.y == doctest::Approx(-0.5f));
    CHECK(mesh.vertices[6].position.x == doctest::Approx(2.5f));
    CHECK(mesh.vertices[6].position.y == doctest::Approx(2.5f));
    CHECK(mesh.vertices[7].position.x == doctest::Approx(-0.5f));
    CHECK(mesh.vertices[7].position.y == doctest::Approx(2.5f));
    CHECK(mesh.vertices[4].color.w == 0.0f);
    CHECK(mesh.vertices[0].color.w == 1.0f);
    CHECK(mesh.bounds.min.x == doctest::Approx(-0.5f));
    CHECK(mesh.bounds.min.y == doctest::Approx(-0.5f));
    CHECK(mesh.bounds.max.x == doctest::Approx(2.5f));
    CHECK(mesh.bounds.max.y == doctest::Approx(2.5f));
}

TEST_CASE("planar freeform light mesh handles concave paths and winding") {
    const std::vector<Vec2> clockwise = {
        Vec2(0.0f, 0.0f), Vec2(0.0f, 2.0f), Vec2(1.0f, 2.0f),
        Vec2(1.0f, 1.0f), Vec2(2.0f, 1.0f), Vec2(2.0f, 0.0f),
    };
    const PlanarLightMesh mesh = buildPlanarFreeformLightMesh(clockwise, 0.5f);
    REQUIRE(mesh.vertices.size() == 12);
    REQUIRE(mesh.indices.size() == 48);
    CHECK(mesh.bounds.min.x == doctest::Approx(-0.5f));
    CHECK(mesh.bounds.min.y == doctest::Approx(-0.5f));
    CHECK(mesh.bounds.max.x == doctest::Approx(2.5f));
    CHECK(mesh.bounds.max.y == doctest::Approx(2.5f));
}

TEST_CASE("planar freeform light mesh rejects degenerate paths") {
    CHECK(buildPlanarFreeformLightMesh({}, 0.5f).empty());
    CHECK(buildPlanarFreeformLightMesh({Vec2(0.0f, 0.0f), Vec2(1.0f, 0.0f)}, 0.5f).empty());
    CHECK(buildPlanarFreeformLightMesh({Vec2(0.0f, 0.0f), Vec2(1.0f, 0.0f), Vec2(2.0f, 0.0f)}, 0.5f).empty());
}

TEST_CASE("planar light mesh append records scene offsets") {
    RenderScene scene;
    PlanarLight light;
    light.pointOuterRadius = 1.0f;
    const PlanarLightMesh mesh = buildPlanarPointLightMesh(light);

    appendPlanarLightMesh(scene, light, mesh);
    CHECK(light.vertexOffset == 0);
    CHECK(light.vertexCount == 4);
    CHECK(light.indexOffset == 0);
    CHECK(light.indexCount == 6);
    CHECK(scene.planarLightVertices.size() == 4);
    CHECK(scene.planarLightIndices.size() == 6);

    appendPlanarLightMesh(scene, light, mesh);
    CHECK(light.vertexOffset == 4);
    CHECK(light.indexOffset == 6);
    CHECK(scene.planarLightVertices.size() == 8);
    CHECK(scene.planarLightIndices.size() == 12);
    CHECK(scene.planarLightIndices[0] == 0);
    CHECK(scene.planarLightIndices[6] == 4);
}

