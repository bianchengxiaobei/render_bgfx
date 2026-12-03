#pragma once

#include "render/postprocess/post_process_settings.h"
#include "render/volume/volume.h"
#include "render/volume/volume_collection.h"
#include "render/volume/volume_profile.h"
#include "render/volume/volume_stack.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hbg::render {

// Mirrors VolumeManager.globalDefaultProfile / qualityDefaultProfile / customDefaultProfiles:
// default profiles are blended into the stack default state (interp = 1) in this order, before
// any scene Volume is evaluated.
struct VolumeDefaultProfiles {
    std::shared_ptr<const VolumeProfile> global;
    std::shared_ptr<const VolumeProfile> quality;
    std::vector<std::shared_ptr<const VolumeProfile>> custom;

    bool empty() const { return global == nullptr && quality == nullptr && custom.empty(); }
};

// Diagnostics for --dump-volume-stack / debug UI.
struct VolumeUpdateStats {
    uint32_t evaluatedVolumes = 0;
    uint32_t appliedVolumes = 0;
    float highestPriority = 0.0f;
    std::string highestPriorityName;
};

// Mirrors VolumeManager.Update + OverrideData for one camera trigger.
class VolumeManager {
  public:
    // Copies (and sanitizes) the scene volumes. Profiles are shared, so the caller keeps
    // ownership of the shared_ptr targets but may drop the RenderVolume values afterwards.
    void setVolumes(const std::vector<RenderVolume>& volumes);

    void setDefaultProfiles(VolumeDefaultProfiles profiles);
    const VolumeDefaultProfiles& defaultProfiles() const { return m_defaultProfiles; }
    void applyDefaultProfiles(VolumeStack& stack) const;

    void update(VolumeStack& stack, const Vec3& triggerPos, uint32_t layerMask, bool onlyGlobal);

    std::size_t volumeCount() const { return m_volumes.size(); }
    const std::vector<RenderVolume>& volumes() const { return m_volumes; }
    const VolumeUpdateStats& stats() const { return m_stats; }

  private:
    void applyVolume(VolumeStack& stack, const RenderVolume& volume, float interpFactor);

    std::vector<RenderVolume> m_volumes;
    VolumeCollection m_collection;
    VolumeDefaultProfiles m_defaultProfiles;
    VolumeUpdateStats m_stats;
};

} // namespace hbg::render