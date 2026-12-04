#include "render/material/deform_bounds.h"

#include <doctest/doctest.h>

#include <cmath>
#include <iterator>
#include <limits>

using namespace hbg;

TEST_CASE("deform bounds ordered float keys sort and round-trip") {
    const float values[] = {-std::numeric_limits<float>::infinity(), -10.0f, -1.0f, -0.0f,
                            0.0f, 1.0f, 10.0f, std::numeric_limits<float>::infinity()};
    for (std::size_t index = 0; index + 1 < std::size(values); ++index) {
        CHECK(render::orderedFloatKey(values[index]) < render::orderedFloatKey(values[index + 1]));
    }
    for (float value : values) {
        if (std::isinf(value)) {
            CHECK(std::isinf(render::orderedFloatValue(render::orderedFloatKey(value))));
        } else {
            CHECK(render::orderedFloatValue(render::orderedFloatKey(value)) == value);
        }
    }

    CHECK(render::orderedFloatValue(render::orderedFloatKey(-3.0f)) == doctest::Approx(-3.0f));
    CHECK(render::orderedFloatValue(render::orderedFloatKey(3.0f)) == doctest::Approx(3.0f));
    CHECK(std::isnan(render::orderedFloatValue(0xffffffffu)));
}