#include "render/volume/volume_component.h"

#include <algorithm>
#include <cstring>

namespace hbg::render {

VolumeParameterBase* VolumeComponent::find(std::string_view name) {
    const auto it = std::find_if(parameters.begin(), parameters.end(), [name](const VolumeParameterBase* parameter) {
        return parameter != nullptr && name == parameter->name;
    });
    return it == parameters.end() ? nullptr : *it;
}

const VolumeParameterBase* VolumeComponent::find(std::string_view name) const {
    const auto it = std::find_if(parameters.begin(), parameters.end(), [name](const VolumeParameterBase* parameter) {
        return parameter != nullptr && name == parameter->name;
    });
    return it == parameters.end() ? nullptr : *it;
}

void VolumeComponent::overrideWith(VolumeComponent& state, float interpFactor) const {
    if (!active) {
        return;
    }
    if (std::strcmp(state.typeName, typeName) != 0 || state.parameters.size() != parameters.size()) {
        return;
    }

    for (std::size_t i = 0; i < parameters.size(); ++i) {
        const VolumeParameterBase* source = parameters[i];
        VolumeParameterBase* destination = state.parameters[i];
        if (source == nullptr || destination == nullptr || !source->overrideState) {
            continue;
        }

        destination->overrideState = true;
        destination->interp(*destination, *source, interpFactor);
    }
}

void VolumeComponent::copyValuesFrom(const VolumeComponent& source) {
    if (source.parameters.size() != parameters.size()) {
        return;
    }
    for (std::size_t i = 0; i < parameters.size(); ++i) {
        if (parameters[i] != nullptr && source.parameters[i] != nullptr) {
            parameters[i]->copyValueFrom(*source.parameters[i]);
        }
    }
}

void VolumeComponent::resetOverrides() {
    for (VolumeParameterBase* parameter : parameters) {
        if (parameter != nullptr) {
            parameter->overrideState = false;
        }
    }
}

bool VolumeComponent::anyPropertyOverridden() const {
    for (const VolumeParameterBase* parameter : parameters) {
        if (parameter != nullptr && parameter->overrideState) {
            return true;
        }
    }
    return false;
}

uint64_t VolumeComponent::hash() const {
    uint64_t result = 1469598103934665603ull;
    result ^= static_cast<uint64_t>(active);
    result *= 1099511628211ull;
    for (const VolumeParameterBase* parameter : parameters) {
        if (parameter != nullptr) {
            result ^= parameter->hash();
            result *= 1099511628211ull;
        }
    }
    return result;
}

} // namespace hbg::render