#pragma once

#include "render/volume/volume.h"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace hbg::render {

// Mirrors VolumeCollection: volumes cached per camera layer mask, sorted by priority.
// Registered pointers must stay valid until unregister/clear (VolumeManager owns the storage).
class VolumeCollection {
  public:
    void clear();

    void registerVolume(const RenderVolume* volume);
    void unregisterVolume(const RenderVolume* volume);
    void changeLayer(const RenderVolume* volume, uint32_t previousMask, uint32_t currentMask);

    void setLayerDirty(uint32_t layerBit);
    void markAllDirty();

    const std::vector<const RenderVolume*>& grabVolumes(uint32_t layerMask);

    std::size_t count() const { return m_volumes.size(); }
    const std::vector<const RenderVolume*>& volumes() const { return m_volumes; }

  private:
    // Stable insertion sort, same as VolumeCollection.SortByPriority: equal priorities keep
    // registration order so render tests stay deterministic.
    static void sortByPriority(std::vector<const RenderVolume*>& volumes);

    std::unordered_map<uint32_t, std::vector<const RenderVolume*>> m_sortedVolumes;
    std::unordered_map<uint32_t, bool> m_sortNeeded;
    std::vector<const RenderVolume*> m_volumes;
};

} // namespace hbg::render