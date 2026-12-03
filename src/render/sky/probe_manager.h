#pragma once

#include "asset/texture_loader.h"
#include "gfx/generated/uniforms.h"
#include "gfx/resource_manager.h"
#include "gfx/texture.h"
#include "render/scene/reflection_probe.h"
#include "render/sky/environment_processor.h"

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace hbg::render {

class ProbeManager {
  public:
    ProbeManager() = default;
    ~ProbeManager() = default;

    ProbeManager(const ProbeManager&) = delete;
    ProbeManager& operator=(const ProbeManager&) = delete;

    bool load(gfx::ResourceManager& resources, const std::vector<ReflectionProbe>& probes,
              const std::vector<asset::ImageAsset>& images, std::string* error = nullptr);
    void shutdown(gfx::ResourceManager& resources);

    void select(const Vec3& cameraPosition, bool enabled, bool skyFallback, float skyProxyRadius = 0.0f);
    bool updateResidency(const Vec3& cameraPosition, gfx::ResourceManager& resources,
                         std::string* error = nullptr);
    void setDumpStats(bool enabled) {
        m_dumpStats = enabled;
        if (enabled) {
            m_dumpResidentDirty = true;
        }
    }
    void dumpStats(const Vec3& cameraPosition) const;

    bool valid() const { return !m_probes.empty(); }
    std::size_t loadedCount() const { return m_probes.size(); }
    std::size_t residentCount() const { return m_residentIndices.size(); }
    std::size_t selectedCount() const;
    int residentLayer(std::size_t probeIndex) const;
    gfx::TextureHandle textureArray() const { return m_textureArray; }
    const gfx::generated::ProbeUniforms& uniforms() const { return m_uniforms; }
    std::vector<std::pair<std::size_t, ReflectionProbe>> realtimeProbes() const;
    bool replaceEnvironments(const std::vector<std::pair<std::size_t, EnvironmentImage>>& updates,
                             gfx::ResourceManager& resources, std::string* error = nullptr);
    bool prepareGpuEnvironments(const std::vector<std::size_t>& indices, uint32_t width, uint32_t height,
                                uint32_t mipCount, gfx::ResourceManager& resources, std::string* error = nullptr);

  private:
    struct GpuProbe {
        ReflectionProbe descriptor;
        float maxMip = 0.0f;
        int layer = -1;
    };

    bool rebuildResidentArray(gfx::ResourceManager& resources, std::string* error);
    bool applyResidentSet(const std::vector<int>& resident, gfx::ResourceManager& resources,
                          std::string* error);
    static const char* modeName(ReflectionProbeMode mode);
    static const char* proxyShapeName(ReflectionProbeProxyShape shape);

    std::vector<GpuProbe> m_probes;
    std::vector<EnvironmentImage> m_environments;
    std::vector<std::size_t> m_residentIndices;
    std::array<int, kMaxActiveReflectionProbes> m_selected{-1, -1, -1, -1};
    std::array<int, kMaxActiveReflectionProbes> m_lastLoggedSelection{-2, -2, -2, -2};
    gfx::TextureHandle m_textureArray;
    gfx::generated::ProbeUniforms m_uniforms{};
    bool m_dumpStats = false;
    bool m_dumpResidentDirty = false;
};

} // namespace hbg::render