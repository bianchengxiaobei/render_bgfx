#pragma once

#include "render/volume/volume_parameter.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace hbg::render {

// Mirrors UnityEngine.Rendering.VolumeComponent: a named bag of parameters that participates
// in blending. `active == false` disables every parameter of the component for that Volume.
struct VolumeComponent {
    const char* typeName = "";
    bool active = true;
    std::vector<VolumeParameterBase*> parameters;

    VolumeComponent() = default;
    explicit VolumeComponent(const char* componentTypeName) : typeName(componentTypeName) {}
    virtual ~VolumeComponent() = default;

    VolumeParameterBase* find(std::string_view name);
    const VolumeParameterBase* find(std::string_view name) const;

    // Same contract as VolumeComponent.Override: only overridden source parameters are blended,
    // and the stack keeps tracking that it was overridden so it can be reset next frame.
    void overrideWith(VolumeComponent& state, float interpFactor) const;

    // Copies values without touching overrideState (used by default-state setup).
    void copyValuesFrom(const VolumeComponent& source);

    void resetOverrides();

    bool anyPropertyOverridden() const;
    uint64_t hash() const;

protected:
    void registerParameter(VolumeParameterBase& parameter) { parameters.push_back(&parameter); }

    template <typename... Rest>
    void registerParameters(VolumeParameterBase& first, Rest&... rest) {
        registerParameter(first);
        if constexpr (sizeof...(Rest) > 0) {
            registerParameters(rest...);
        }
    }
};

} // namespace hbg::render