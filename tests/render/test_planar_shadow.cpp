#include "render/scene/planar_shadow.h"

#include <doctest/doctest.h>

#include <vector>

using namespace hbg;
using namespace hbg::render;

TEST_CASE("planar shadow mesh triangulates the caster and extrudes silhouette edges") {
    const std::vector<Vec2> outline = {
        Vec2(-1.0f, -1.0f),
        Vec2(1.0f, -1.0f),
        Vec2(1.0f, 1.0f),
        Vec2(-1.0f, 1.0f),
    };

    const PlanarShadowMesh mesh = buildPlanarShadowMesh(outline, Vec2(-3.0f, 0.0f), 10.0f);
    REQUIRE(mesh.fillVertices.size() == 4);
    REQUIRE(mesh.fillIndices.size() == 6);
    REQUIRE(!mesh.volumeIndices.empty());
    REQUIRE(mesh.volumeVertices.size() % 4 == 0);

    for (const Vec3& vertex : mesh.volumeVertices) {
        CHECK(vertex.z == 0.0f);
        CHECK(vertex.x >= -3.0f);
    }
}

TEST_CASE("planar shadow mesh normalizes clockwise outlines") {
    const std::vector<Vec2> clockwise = {
        Vec2(-1.0f, -1.0f),
        Vec2(-1.0f, 1.0f),
        Vec2(1.0f, 1.0f),
        Vec2(1.0f, -1.0f),
    };
    const std::vector<Vec2> counterClockwise = {
        Vec2(-1.0f, -1.0f),
        Vec2(1.0f, -1.0f),
        Vec2(1.0f, 1.0f),
        Vec2(-1.0f, 1.0f),
    };

    const PlanarShadowMesh clockwiseMesh = buildPlanarShadowMesh(clockwise, Vec2(-3.0f, 0.0f), 10.0f);
    const PlanarShadowMesh counterClockwiseMesh =
        buildPlanarShadowMesh(counterClockwise, Vec2(-3.0f, 0.0f), 10.0f);
    CHECK(clockwiseMesh.fillVertices.size() == counterClockwiseMesh.fillVertices.size());
    CHECK(clockwiseMesh.fillIndices.size() == counterClockwiseMesh.fillIndices.size());
    CHECK(clockwiseMesh.volumeVertices.size() == counterClockwiseMesh.volumeVertices.size());
}

TEST_CASE("planar shadow mesh rejects degenerate or invalid outlines") {
    CHECK(buildPlanarShadowMesh({Vec2(0.0f, 0.0f), Vec2(1.0f, 0.0f)}, Vec2(0.0f, 0.0f), 5.0f).empty());
    CHECK(buildPlanarShadowMesh(
              {Vec2(0.0f, 0.0f), Vec2(1.0f, 0.0f), Vec2(2.0f, 0.0f)}, Vec2(0.0f, 0.0f), 5.0f)
              .empty());
    CHECK(buildPlanarShadowMesh(
              {Vec2(-1.0f, -1.0f), Vec2(1.0f, -1.0f), Vec2(1.0f, 1.0f), Vec2(-1.0f, 1.0f)},
              Vec2(0.0f, 0.0f), 0.0f)
              .fillIndices.size() == 6);
}

TEST_CASE("planar shadow volume reaches the requested light radius") {
    const std::vector<Vec2> outline = {
        Vec2(1.0f, -1.0f),
        Vec2(3.0f, -1.0f),
        Vec2(3.0f, 1.0f),
        Vec2(1.0f, 1.0f),
    };
    const PlanarShadowMesh mesh = buildPlanarShadowMesh(outline, Vec2(0.0f, 0.0f), 7.0f);
    REQUIRE(!mesh.volumeVertices.empty());
    float maximumX = 0.0f;
    for (const Vec3& vertex : mesh.volumeVertices) {
        maximumX = vertex.x > maximumX ? vertex.x : maximumX;
    }
    CHECK(maximumX > 6.4f);
    CHECK(maximumX < 7.1f);
}