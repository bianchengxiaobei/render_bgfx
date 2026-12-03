#pragma once

#include "core/math.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace hbg::render {

// Volume parameter blending follows UnityEngine.Rendering.VolumeParameter.Interp:
// `from` is the current stack value, `to` is the value stored in the Volume.
inline float volumeLerp(float from, float to, float t) {
    return from + (to - from) * t;
}

inline Vec2 volumeLerp(const Vec2& from, const Vec2& to, float t) {
    return Vec2(volumeLerp(from.x, to.x, t), volumeLerp(from.y, to.y, t));
}

inline Vec3 volumeLerp(const Vec3& from, const Vec3& to, float t) {
    return Vec3(volumeLerp(from.x, to.x, t), volumeLerp(from.y, to.y, t), volumeLerp(from.z, to.z, t));
}

inline Vec4 volumeLerp(const Vec4& from, const Vec4& to, float t) {
    return Vec4(volumeLerp(from.x, to.x, t), volumeLerp(from.y, to.y, t), volumeLerp(from.z, to.z, t),
                volumeLerp(from.w, to.w, t));
}

// FNV-1a over the raw value bytes plus the override flag. Values are plain floats/enums
// (no padding), so the byte comparison stays deterministic.
template <typename T>
inline uint64_t volumeParameterHash(const T& value, bool overrideState) {
    static_assert(std::is_trivially_copyable_v<T>, "volume parameters must be trivially copyable");
    uint64_t hash = 1469598103934665603ull;
    const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    hash ^= overrideState ? 0x9e3779b97f4a7c15ull : 0ull;
    return hash;
}

// Mirrors UnityEngine.Rendering.VolumeParameter. `name` is the JSON key and therefore
// part of the asset contract (C++ has no field reflection).
struct VolumeParameterBase {
    const char* name = "";
    bool overrideState = false;

    VolumeParameterBase() = default;
    explicit VolumeParameterBase(const char* parameterName) : name(parameterName) {}
    virtual ~VolumeParameterBase() = default;

    virtual void interp(const VolumeParameterBase& from, const VolumeParameterBase& to, float t) = 0;
    virtual void copyValueFrom(const VolumeParameterBase& other) = 0;
    virtual uint64_t hash() const = 0;
};

// Interpolated parameter (float, Vec2, Vec3, Vec4).
template <typename T>
struct VolumeParameter : VolumeParameterBase {
    T value{};

    VolumeParameter() = default;
    VolumeParameter(const char* parameterName, const T& initialValue = T{})
        : VolumeParameterBase(parameterName), value(initialValue) {}

    void interp(const VolumeParameterBase& from, const VolumeParameterBase& to, float t) override {
        value = volumeLerp(static_cast<const VolumeParameter<T>&>(from).value,
                           static_cast<const VolumeParameter<T>&>(to).value, t);
    }

    void copyValueFrom(const VolumeParameterBase& other) override {
        value = static_cast<const VolumeParameter<T>&>(other).value;
    }

    uint64_t hash() const override { return volumeParameterHash(value, overrideState); }
};

// Non-interpolated parameter (bool, integer, enum): the Volume value wins outright so we
// never produce illegal intermediate enum/integer states.
template <typename T>
struct NoInterpParameter : VolumeParameterBase {
    T value{};

    NoInterpParameter() = default;
    NoInterpParameter(const char* parameterName, const T& initialValue = T{})
        : VolumeParameterBase(parameterName), value(initialValue) {}

    void interp(const VolumeParameterBase&, const VolumeParameterBase& to, float) override {
        value = static_cast<const NoInterpParameter<T>&>(to).value;
    }

    void copyValueFrom(const VolumeParameterBase& other) override {
        value = static_cast<const NoInterpParameter<T>&>(other).value;
    }

    uint64_t hash() const override { return volumeParameterHash(value, overrideState); }
};

using FloatParameter = VolumeParameter<float>;
using ColorParameter = VolumeParameter<Vec3>;
using Vector2Parameter = VolumeParameter<Vec2>;
using Vector3Parameter = VolumeParameter<Vec3>;
using Vector4Parameter = VolumeParameter<Vec4>;
using BoolParameter = NoInterpParameter<bool>;
using IntParameter = NoInterpParameter<uint32_t>;

template <typename E>
struct EnumParameter : NoInterpParameter<E> {
    EnumParameter() = default;
    EnumParameter(const char* parameterName, E initialValue = E{})
        : NoInterpParameter<E>(parameterName, initialValue) {}
};

} // namespace hbg::render