#pragma once

#include <cstdint>
#include <cstring>

namespace hbg::render {

inline uint32_t orderedFloatKey(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t mask = (bits & 0x80000000u) != 0u ? 0xffffffffu : 0x80000000u;
    return bits ^ mask;
}

inline float orderedFloatValue(uint32_t key) {
    const uint32_t mask = (key & 0x80000000u) != 0u ? 0x80000000u : 0xffffffffu;
    const uint32_t bits = key ^ mask;
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

} // namespace hbg::render