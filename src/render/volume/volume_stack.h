#pragma once

#include "render/postprocess/post_process_settings.h"
#include "render/volume/volume_component.h"
#include "render/volume/volume_components.h"
#include "render/volume/volume_profile.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace hbg::render {

// Mirrors UnityEngine.Rendering.VolumeStack: per-camera evaluation target. `resetToDefault`
// only rewrites parameters that were overridden by a Volume (or every parameter when the
// default state changed), which matches VolumeManager.ReplaceData.
class VolumeStack {
  public:
    VolumeStack();

    // Default state comes from the pipeline's post-process profile (the old global profile).
    void setDefaultSettings(const PostProcessSettings& settings);

    // Mirrors VolumeManager.ApplyDefaultProfile: blends the profile's active components into the
    // stack's default state (interp = 1), then forces the next reset to rewrite every parameter.
    void applyDefaultProfile(const VolumeProfile& profile);

    void resetToDefault();
    void overrideWith(const VolumeComponent& source, float interpFactor);
    void bake(PostProcessSettings& settings) const;

    VolumeComponent* find(std::string_view typeName);
    const VolumeComponent* find(std::string_view typeName) const;

    uint64_t hash() const;

    bool requiresReset = true;
    bool requiresResetForAllProperties = true;

  private:
    VolumeComponent* findDefault(std::string_view typeName);

    PostProcessVolumeComponents m_current;
    PostProcessVolumeComponents m_defaults;
    std::vector<VolumeComponent*> m_currentLookup;
    std::vector<VolumeComponent*> m_defaultLookup;
};

} // namespace hbg::render