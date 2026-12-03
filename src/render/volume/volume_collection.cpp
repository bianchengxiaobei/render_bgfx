#include "render/volume/volume_collection.h"

#include <algorithm>

namespace hbg::render {

void VolumeCollection::clear() {
    m_sortedVolumes.clear();
    m_sortNeeded.clear();
    m_volumes.clear();
}

void VolumeCollection::registerVolume(const RenderVolume* volume) {
    if (volume == nullptr || std::find(m_volumes.begin(), m_volumes.end(), volume) != m_volumes.end()) {
        return;
    }

    m_volumes.push_back(volume);

    for (auto& [mask, list] : m_sortedVolumes) {
        if ((mask & volume->layerMask) != 0) {
            list.push_back(volume);
        }
    }
    setLayerDirty(volume->layerMask);
}

void VolumeCollection::unregisterVolume(const RenderVolume* volume) {
    if (volume == nullptr) {
        return;
    }

    m_volumes.erase(std::remove(m_volumes.begin(), m_volumes.end(), volume), m_volumes.end());

    for (auto& [mask, list] : m_sortedVolumes) {
        list.erase(std::remove(list.begin(), list.end(), volume), list.end());
    }
    setLayerDirty(volume->layerMask);
}

void VolumeCollection::changeLayer(const RenderVolume* volume, uint32_t previousMask, uint32_t currentMask) {
    if (volume == nullptr) {
        return;
    }

    for (auto& [mask, list] : m_sortedVolumes) {
        if ((mask & previousMask) != 0) {
            list.erase(std::remove(list.begin(), list.end(), volume), list.end());
        }
        if ((mask & currentMask) != 0) {
            list.push_back(volume);
        }
    }

    setLayerDirty(previousMask);
    setLayerDirty(currentMask);
}

void VolumeCollection::setLayerDirty(uint32_t layerBit) {
    for (auto& [mask, dirty] : m_sortNeeded) {
        if ((mask & layerBit) != 0) {
            dirty = true;
        }
    }
}

void VolumeCollection::markAllDirty() {
    for (auto& [mask, dirty] : m_sortNeeded) {
        dirty = true;
    }
}

const std::vector<const RenderVolume*>& VolumeCollection::grabVolumes(uint32_t layerMask) {
    auto cached = m_sortedVolumes.find(layerMask);
    if (cached == m_sortedVolumes.end()) {
        std::vector<const RenderVolume*> list;
        for (const RenderVolume* volume : m_volumes) {
            if (volume == nullptr || (layerMask & volume->layerMask) == 0) {
                continue;
            }
            list.push_back(volume);
        }
        m_sortNeeded[layerMask] = true;
        cached = m_sortedVolumes.emplace(layerMask, std::move(list)).first;
    }

    auto sorted = m_sortNeeded.find(layerMask);
    if (sorted != m_sortNeeded.end() && sorted->second) {
        sorted->second = false;
        sortByPriority(cached->second);
    }

    return cached->second;
}

void VolumeCollection::sortByPriority(std::vector<const RenderVolume*>& volumes) {
    for (std::size_t i = 1; i < volumes.size(); ++i) {
        const RenderVolume* temp = volumes[i];
        std::size_t j = i;
        while (j > 0 && volumes[j - 1]->priority > temp->priority) {
            volumes[j] = volumes[j - 1];
            --j;
        }
        volumes[j] = temp;
    }
}

} // namespace hbg::render