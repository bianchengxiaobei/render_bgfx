#include "render/volume/volume_manager.h"

#include <algorithm>

namespace hbg::render {

void VolumeManager::setVolumes(const std::vector<RenderVolume>& volumes) {
    m_volumes = volumes;
    for (RenderVolume& volume : m_volumes) {
        sanitizeRenderVolume(volume);
    }

    m_collection.clear();
    for (const RenderVolume& volume : m_volumes) {
        m_collection.registerVolume(&volume);
    }
    m_stats = {};
}

void VolumeManager::setDefaultProfiles(VolumeDefaultProfiles profiles) {
    m_defaultProfiles = std::move(profiles);
}

void VolumeManager::applyDefaultProfiles(VolumeStack& stack) const {
    if (m_defaultProfiles.global != nullptr) {
        stack.applyDefaultProfile(*m_defaultProfiles.global);
    }
    if (m_defaultProfiles.quality != nullptr) {
        stack.applyDefaultProfile(*m_defaultProfiles.quality);
    }
    for (const std::shared_ptr<const VolumeProfile>& profile : m_defaultProfiles.custom) {
        if (profile != nullptr) {
            stack.applyDefaultProfile(*profile);
        }
    }
}

void VolumeManager::update(VolumeStack& stack, const Vec3& triggerPos, uint32_t layerMask, bool onlyGlobal) {
    m_stats = {};

    // VolumeManager.CheckUpdateRequired: with no volumes we only need one final reset after
    // the last Volume disappeared, then the stack can early-exit.
    if (m_collection.count() == 0) {
        if (!stack.requiresReset) {
            return;
        }
        stack.resetToDefault();
        stack.requiresReset = false;
        return;
    }

    stack.requiresReset = true;
    stack.resetToDefault();

    const std::vector<const RenderVolume*>& volumes = m_collection.grabVolumes(layerMask);
    m_stats.evaluatedVolumes = static_cast<uint32_t>(volumes.size());

    for (const RenderVolume* volume : volumes) {
        if (volume == nullptr || !volume->enabled || volume->profile == nullptr || volume->weight <= 0.0f) {
            continue;
        }

        if (volume->isGlobal) {
            applyVolume(stack, *volume, std::clamp(volume->weight, 0.0f, 1.0f));
            continue;
        }

        if (onlyGlobal) {
            continue;
        }

        const float closestDistanceSqr = volumeClosestDistanceSqr(*volume, triggerPos);
        const float blendDistanceSqr = volume->blendDistance * volume->blendDistance;

        // Note: must be '>' and not '>='; when blendDistance == 0 the volume has full influence.
        if (closestDistanceSqr > blendDistanceSqr) {
            continue;
        }

        float interpFactor = 1.0f;
        if (blendDistanceSqr > 0.0f) {
            interpFactor = 1.0f - closestDistanceSqr / blendDistanceSqr;
        }

        applyVolume(stack, *volume, interpFactor * std::clamp(volume->weight, 0.0f, 1.0f));
    }
}

void VolumeManager::applyVolume(VolumeStack& stack, const RenderVolume& volume, float interpFactor) {
    m_stats.appliedVolumes += 1;
    if (volume.priority >= m_stats.highestPriority) {
        m_stats.highestPriority = volume.priority;
        m_stats.highestPriorityName = volume.name;
    }

    for (const std::unique_ptr<VolumeComponent>& component : volume.profile->components) {
        if (component == nullptr) {
            continue;
        }
        stack.overrideWith(*component, interpFactor);
    }
}

} // namespace hbg::render