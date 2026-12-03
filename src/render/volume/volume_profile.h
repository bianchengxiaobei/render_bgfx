#pragma once

#include "render/volume/volume_component.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace hbg::render {

// Mirrors UnityEngine.Rendering.VolumeProfile: a named list of components. Only the components
// present in the profile participate in blending; absent groups leave the stack untouched.
struct VolumeProfile {
    std::string name;
    std::vector<std::unique_ptr<VolumeComponent>> components;

    bool empty() const { return components.empty(); }

    VolumeComponent* find(std::string_view typeName);
    const VolumeComponent* find(std::string_view typeName) const;

    VolumeComponent* add(std::unique_ptr<VolumeComponent> component);
};

} // namespace hbg::render