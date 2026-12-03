#include "render/volume/volume_stack.h"

namespace hbg::render {

VolumeStack::VolumeStack() {
    m_current.registerAll(m_currentLookup);
    m_defaults.registerAll(m_defaultLookup);
}

void VolumeStack::setDefaultSettings(const PostProcessSettings& settings) {
    m_defaults.fromSettings(settings);
    requiresReset = true;
    requiresResetForAllProperties = true;
}

void VolumeStack::applyDefaultProfile(const VolumeProfile& profile) {
    bool gradingOverridden = false;
    bool explicitGateOverride = false;

    for (const std::unique_ptr<VolumeComponent>& component : profile.components) {
        if (component == nullptr || !component->active) {
            continue;
        }
        if (VolumeComponent* target = findDefault(component->typeName)) {
            component->overrideWith(*target, 1.0f);
        }

        const std::string_view typeName(component->typeName);
        if (typeName == "colorGrading") {
            const VolumeParameterBase* enabled = component->find("enabled");
            explicitGateOverride = explicitGateOverride || (enabled != nullptr && enabled->overrideState);
        } else if (typeName == "whiteBalance" || typeName == "channelMixer" || typeName == "liftGammaGain" ||
                   typeName == "shadowsMidtonesHighlights" || typeName == "splitToning" ||
                   typeName == "colorAdjustments") {
            gradingOverridden = gradingOverridden || component->anyPropertyOverridden();
        }
    }

    // HDRP has no color-grading switch: an active grading component always runs the LUT. Keep the
    // legacy gate off only when the profile explicitly overrides `colorGrading.enabled`.
    if (gradingOverridden && !explicitGateOverride) {
        m_defaults.colorGrading.enabled.value = true;
    }

    requiresReset = true;
    requiresResetForAllProperties = true;
}

VolumeComponent* VolumeStack::findDefault(std::string_view typeName) {
    for (VolumeComponent* component : m_defaultLookup) {
        if (component != nullptr && typeName == component->typeName) {
            return component;
        }
    }
    return nullptr;
}

void VolumeStack::resetToDefault() {
    const bool resetAll = requiresResetForAllProperties;
    for (std::size_t componentIndex = 0; componentIndex < m_currentLookup.size(); ++componentIndex) {
        VolumeComponent& current = *m_currentLookup[componentIndex];
        const VolumeComponent& defaults = *m_defaultLookup[componentIndex];
        for (std::size_t parameterIndex = 0; parameterIndex < current.parameters.size(); ++parameterIndex) {
            VolumeParameterBase* parameter = current.parameters[parameterIndex];
            if (parameter == nullptr) {
                continue;
            }
            if (resetAll || parameter->overrideState) {
                parameter->copyValueFrom(*defaults.parameters[parameterIndex]);
            }
            parameter->overrideState = false;
        }
    }
    requiresResetForAllProperties = false;
}

void VolumeStack::overrideWith(const VolumeComponent& source, float interpFactor) {
    for (VolumeComponent* destination : m_currentLookup) {
        if (destination != nullptr && source.typeName != nullptr &&
            std::string_view(destination->typeName) == source.typeName) {
            source.overrideWith(*destination, interpFactor);
            requiresReset = true;
            return;
        }
    }
}

void VolumeStack::bake(PostProcessSettings& settings) const {
    m_current.bake(settings);
}

VolumeComponent* VolumeStack::find(std::string_view typeName) {
    for (VolumeComponent* component : m_currentLookup) {
        if (component != nullptr && typeName == component->typeName) {
            return component;
        }
    }
    return nullptr;
}

const VolumeComponent* VolumeStack::find(std::string_view typeName) const {
    for (const VolumeComponent* component : m_currentLookup) {
        if (component != nullptr && typeName == component->typeName) {
            return component;
        }
    }
    return nullptr;
}

uint64_t VolumeStack::hash() const {
    uint64_t result = 1469598103934665603ull;
    for (const VolumeComponent* component : m_currentLookup) {
        if (component != nullptr) {
            result ^= component->hash();
            result *= 1099511628211ULL;
        }
    }
    return result;
}

} // namespace hbg::render