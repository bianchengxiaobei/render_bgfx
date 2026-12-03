#include "render/scene/reflection_probe.h"

#include <doctest/doctest.h>

#include <array>
#include <vector>

using namespace hbg;
using namespace hbg::render;

TEST_CASE("reflection probe box transform follows local axes") {
    ReflectionProbe probe;
    probe.position = Vec3(1.0f, 2.0f, 3.0f);
    probe.boxExtents = Vec3(2.0f, 3.0f, 4.0f);

    const Mat4 toWorld = probeToWorld(probe);
    CHECK(transformPoint(toWorld, Vec3(0.0f, 0.0f, 0.0f)) == Vec3(1.0f, 2.0f, 3.0f));
    CHECK(transformPoint(toWorld, Vec3(1.0f, 0.0f, 0.0f)) == Vec3(2.0f, 2.0f, 3.0f));
    CHECK(transformPoint(toWorld, Vec3(0.0f, 1.0f, 0.0f)) == Vec3(1.0f, 3.0f, 3.0f));
    CHECK(transformPoint(toWorld, Vec3(0.0f, 0.0f, 1.0f)) == Vec3(1.0f, 2.0f, 4.0f));

    CHECK(probeContainsWorld(probe, Vec3(1.0f, 2.0f, 3.0f)));
    CHECK(probeContainsWorld(probe, Vec3(2.9f, 4.9f, 6.9f)));
    CHECK_FALSE(probeContainsWorld(probe, Vec3(3.1f, 2.0f, 3.0f)));
    CHECK_FALSE(probeContainsWorld(probe, Vec3(1.0f, 5.1f, 3.0f)));
}

TEST_CASE("reflection probe rotation turns the local box axes") {
    ReflectionProbe probe;
    probe.rotation = Vec3(0.0f, 90.0f, 0.0f);
    probe.boxExtents = Vec3(2.0f, 1.0f, 1.0f);

    const Mat4 toWorld = probeToWorld(probe);
    CHECK(transformPoint(toWorld, Vec3(0.0f, 0.0f, 1.0f)).x == doctest::Approx(1.0f));
    CHECK(transformPoint(toWorld, Vec3(0.0f, 0.0f, 1.0f)).z == doctest::Approx(0.0f));
    CHECK(probeContainsWorld(probe, Vec3(0.9f, 0.0f, 0.0f)));
    CHECK_FALSE(probeContainsWorld(probe, Vec3(1.1f, 0.0f, 0.0f)));
    CHECK(probeContainsWorld(probe, Vec3(0.0f, 0.0f, 1.9f)));
    CHECK_FALSE(probeContainsWorld(probe, Vec3(0.0f, 0.0f, 2.1f)));
}

TEST_CASE("reflection probe influence fades at the box edges") {
    ReflectionProbe probe;
    probe.boxExtents = Vec3(1.0f, 1.0f, 1.0f);
    probe.blendDistance = 0.5f;

    CHECK(probeInfluenceWeight(probe, Vec3(0.0f, 0.0f, 0.0f)) == doctest::Approx(1.0f));
    CHECK(probeInfluenceWeight(probe, Vec3(0.75f, 0.0f, 0.0f)) == doctest::Approx(0.5f));
    CHECK(probeInfluenceWeight(probe, Vec3(1.0f, 0.0f, 0.0f)) == doctest::Approx(0.0f));
    CHECK(probeInfluenceWeight(probe, Vec3(1.1f, 0.0f, 0.0f)) == doctest::Approx(0.0f));
}

TEST_CASE("reflection probe selection picks the nearest two influencing probes") {
    std::vector<ReflectionProbe> probes(4);
    for (ReflectionProbe& probe : probes) {
        probe.boxExtents = Vec3(2.0f, 2.0f, 2.0f);
        probe.image = 0;
    }
    probes[0].position = Vec3(0.5f, 0.0f, 0.0f);
    probes[1].position = Vec3(-0.5f, 0.0f, 0.0f);
    probes[2].position = Vec3(0.0f, 0.0f, 1.5f);
    probes[3].position = Vec3(0.0f, 0.0f, 0.0f);
    probes[3].enabled = false;

    const auto selected = selectReflectionProbes(probes, Vec3(0.0f, 0.0f, 0.0f));
    CHECK(selected[0] == 0);
    CHECK(selected[1] == 1);
}

TEST_CASE("reflection probe selection ignores probes beyond the supported count") {
std::vector<ReflectionProbe> probes(17);
    for (std::size_t index = 0; index < probes.size(); ++index) {
        probes[index].boxExtents = Vec3(100.0f, 100.0f, 100.0f);
        probes[index].image = 0;
        probes[index].position = Vec3(static_cast<float>(index + 1), 0.0f, 0.0f);
    }
    probes[16].position = Vec3(0.1f, 0.0f, 0.0f);

    const auto selected = selectReflectionProbes(probes, Vec3(0.0f, 0.0f, 0.0f));
    CHECK(selected[0] == 0);
    CHECK(selected[1] == 1);
    CHECK(selected[2] == 2);
    CHECK(selected[3] == 3);
}

TEST_CASE("reflection probe selection fills four importance ordered slots") {
    std::vector<ReflectionProbe> probes(4);
    for (std::size_t index = 0; index < probes.size(); ++index) {
        probes[index].boxExtents = Vec3(100.0f, 100.0f, 100.0f);
        probes[index].image = 0;
        probes[index].importance = static_cast<int>(index) + 1;
        probes[index].position = Vec3(static_cast<float>(4 - index), 0.0f, 0.0f);
    }

    const auto selected = selectReflectionProbes(probes, Vec3(0.0f, 0.0f, 0.0f));
    CHECK(selected[0] == 3);
    CHECK(selected[1] == 2);
    CHECK(selected[2] == 1);
    CHECK(selected[3] == 0);
}

TEST_CASE("reflection probe selection returns no probe outside influence") {
    std::vector<ReflectionProbe> probes(1);
    probes[0].boxExtents = Vec3(1.0f, 1.0f, 1.0f);
    probes[0].image = 0;
    probes[0].position = Vec3(10.0f, 0.0f, 0.0f);

    const auto selected = selectReflectionProbes(probes, Vec3(0.0f, 0.0f, 0.0f));
    CHECK(selected[0] == -1);
    CHECK(selected[1] == -1);
}

TEST_CASE("reflection probe fade weight follows the HDRP linear fade") {
    ReflectionProbe probe;
    probe.position = Vec3(0.0f, 0.0f, 0.0f);
    probe.fadeDistance = 10.0f;

    CHECK(probeFadeWeight(probe, Vec3(0.0f, 0.0f, 0.0f)) == doctest::Approx(1.0f));
    CHECK(probeFadeWeight(probe, Vec3(9.0f, 0.0f, 0.0f)) == doctest::Approx(1.0f));
    CHECK(probeFadeWeight(probe, Vec3(9.5f, 0.0f, 0.0f)) == doctest::Approx(0.5f));
    CHECK(probeFadeWeight(probe, Vec3(10.0f, 0.0f, 0.0f)) == doctest::Approx(0.0f));
    CHECK(probeFadeWeight(probe, Vec3(11.0f, 0.0f, 0.0f)) == doctest::Approx(0.0f));

    probe.weight = 0.5f;
    CHECK(probeFadeWeight(probe, Vec3(0.0f, 0.0f, 0.0f)) == doctest::Approx(0.5f));
    probe.fadeDistance = 0.0f;
    CHECK(probeFadeWeight(probe, Vec3(100.0f, 0.0f, 0.0f)) == doctest::Approx(0.5f));
}

TEST_CASE("reflection probe importance outranks camera distance") {
    std::vector<ReflectionProbe> probes(2);
    for (ReflectionProbe& probe : probes) {
        probe.boxExtents = Vec3(100.0f, 100.0f, 100.0f);
        probe.image = 0;
    }
    probes[0].position = Vec3(10.0f, 0.0f, 0.0f);
    probes[0].importance = 5;
    probes[1].position = Vec3(0.5f, 0.0f, 0.0f);
    probes[1].importance = 1;

    const auto selected = selectReflectionProbes(probes, Vec3(0.0f, 0.0f, 0.0f));
    CHECK(selected[0] == 0);
    CHECK(selected[1] == 1);
}

TEST_CASE("reflection probe selection skips faded out and zero weight probes") {
    std::vector<ReflectionProbe> probes(2);
    for (ReflectionProbe& probe : probes) {
        probe.boxExtents = Vec3(100.0f, 100.0f, 100.0f);
        probe.image = 0;
    }
    probes[0].fadeDistance = 1.0f;
    probes[1].weight = 0.0f;

    const auto selected = selectReflectionProbes(probes, Vec3(5.0f, 0.0f, 0.0f));
    CHECK(selected[0] == -1);
    CHECK(selected[1] == -1);
}

TEST_CASE("reflection probe sanitize clamps HDRP lighting settings") {
    ReflectionProbe probe;
    probe.importance = 40000;
    probe.weight = -2.0f;
    probe.fadeDistance = -5.0f;
    probe.blendDistance = -1.0f;
    probe.intensity = -3.0f;
    probe.boxExtents = Vec3(0.0f, 0.0f, 0.0f);

    sanitizeReflectionProbe(probe);
    CHECK(probe.importance == 32767);
    CHECK(probe.weight == doctest::Approx(0.0f));
    CHECK(probe.fadeDistance == doctest::Approx(0.0f));
    CHECK(probe.blendDistance == doctest::Approx(0.0f));
    CHECK(probe.intensity == doctest::Approx(0.0f));
    CHECK(probe.boxExtents.x > 0.0f);
    CHECK(probe.boxExtents.y > 0.0f);
    CHECK(probe.boxExtents.z > 0.0f);
}

namespace {

Vec3 cubeStripDirection(std::size_t face, float u, float v) {
    switch (face) {
    case 0:
        return normalize(Vec3(1.0f, -v, -u));
    case 1:
        return normalize(Vec3(-1.0f, -v, u));
    case 2:
        return normalize(Vec3(u, 1.0f, v));
    case 3:
        return normalize(Vec3(u, -1.0f, -v));
    case 4:
        return normalize(Vec3(u, -v, 1.0f));
    default:
        return normalize(Vec3(-u, -v, -1.0f));
    }
}

} // namespace

TEST_CASE("reflection probe residency keeps the most important selectable probes") {
    std::vector<ReflectionProbe> probes(10);
    for (std::size_t index = 0; index < probes.size(); ++index) {
        probes[index].boxExtents = Vec3(100.0f, 100.0f, 100.0f);
        probes[index].image = 0;
        probes[index].importance = static_cast<int>(index);
    }

    const std::vector<int> loaded = selectResidentProbes(probes, nullptr, 4);
    REQUIRE(loaded.size() == 4);
    CHECK(loaded[0] == 9);
    CHECK(loaded[1] == 8);
    CHECK(loaded[2] == 7);
    CHECK(loaded[3] == 6);

    probes[9].position = Vec3(100.0f, 0.0f, 0.0f);
    probes[9].boxExtents = Vec3(1.0f, 1.0f, 1.0f);
    const Vec3 camera(0.0f, 0.0f, 0.0f);
    const std::vector<int> streamed = selectResidentProbes(probes, &camera, 4);
    REQUIRE(streamed.size() == 4);
    CHECK(streamed[0] == 8);
    CHECK(streamed[1] == 7);
    CHECK(streamed[2] == 6);
    CHECK(streamed[3] == 5);
}

TEST_CASE("probe capture face cameras match the cubemap strip convention") {
    const Vec3 position(3.0f, -2.0f, 5.0f);
    for (std::size_t face = 0; face < kProbeCaptureFaceCount; ++face) {
        const Mat4 world = probeCaptureFaceWorld(face, position);
        CHECK(Vec3(world.values[12], world.values[13], world.values[14]) == position);
        const Vec3 forward = transformDirection(world, Vec3(0.0f, 0.0f, -1.0f));
        CHECK(dot(forward, probeCaptureFaceForward(face)) == doctest::Approx(1.0f));

        const Mat4 view = inverse(world);
        const float coordinates[] = {-0.5f, 0.0f, 0.5f};
        for (float u : coordinates) {
            for (float v : coordinates) {
                if (u == 0.0f && v == 0.0f) {
                    continue;
                }
                const Vec3 local = transformDirection(view, cubeStripDirection(face, u, v));
                REQUIRE(local.z < 0.0f);
                CHECK(local.x / -local.z == doctest::Approx(u).epsilon(0.0001));
                CHECK(local.y / -local.z == doctest::Approx(v).epsilon(0.0001));
            }
        }
    }
}