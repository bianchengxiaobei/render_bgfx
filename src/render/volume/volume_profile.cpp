#include "render/volume/volume_profile.h"

#include <algorithm>
#include <cstring>

namespace hbg::render {

VolumeComponent* VolumeProfile::find(std::string_view typeName) {
    const auto it = std::find_if(components.begin(), components.end(),
                                 [typeName](const std::unique_ptr<VolumeComponent>& component) {
                                     return component != nullptr && typeName == component->typeName;
                                 });
    return it == components.end() ? nullptr : it->get();
}

const VolumeComponent* VolumeProfile::find(std::string_view typeName) const {
    const auto it = std::find_if(components.begin(), components.end(),
                                 [typeName](const std::unique_ptr<VolumeComponent>& component) {
                                     return component != nullptr && typeName == component->typeName;
                                 });
    return it == components.end() ? nullptr : it->get();
}

VolumeComponent* VolumeProfile::add(std::unique_ptr<VolumeComponent> component) {
    if (component == nullptr) {
        return nullptr;
    }
    components.push_back(std::move(component));
    return components.back().get();
}

} // namespace hbg::render