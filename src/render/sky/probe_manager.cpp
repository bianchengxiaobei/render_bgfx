#include "render/sky/probe_manager.h"

#include "core/log.h"
#include "render/sky/environment_processor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace hbg::render {
namespace {

std::vector<float> resampleEnvironmentMip(const std::vector<float>& source, uint32_t sourceWidth,
                                          uint32_t sourceHeight, uint32_t targetWidth, uint32_t targetHeight) {
    std::vector<float> result(static_cast<std::size_t>(targetWidth) * targetHeight * 4u, 0.0f);
    if (sourceWidth == targetWidth && sourceHeight == targetHeight && source.size() == result.size()) {
        return source;
    }
    for (uint32_t y = 0; y < targetHeight; ++y) {
        const float sourceY = (static_cast<float>(y) + 0.5f) * static_cast<float>(sourceHeight) /
                                  static_cast<float>(targetHeight) -
                              0.5f;
        const uint32_t y0 = static_cast<uint32_t>(std::clamp(std::floor(sourceY), 0.0f,
                                                             static_cast<float>(sourceHeight - 1u)));
        const uint32_t y1 = std::min(y0 + 1u, sourceHeight - 1u);
        const float ty = std::clamp(sourceY - static_cast<float>(y0), 0.0f, 1.0f);
        for (uint32_t x = 0; x < targetWidth; ++x) {
            const float sourceX = (static_cast<float>(x) + 0.5f) * static_cast<float>(sourceWidth) /
                                      static_cast<float>(targetWidth) -
                                  0.5f;
            const uint32_t x0 = static_cast<uint32_t>(std::clamp(std::floor(sourceX), 0.0f,
                                                                 static_cast<float>(sourceWidth - 1u)));
            const uint32_t x1 = std::min(x0 + 1u, sourceWidth - 1u);
            const float tx = std::clamp(sourceX - static_cast<float>(x0), 0.0f, 1.0f);
            const auto sample = [&source, sourceWidth](uint32_t sx, uint32_t sy, uint32_t channel) {
                return source[(static_cast<std::size_t>(sy) * sourceWidth + sx) * 4u + channel];
            };
            const std::size_t targetOffset = (static_cast<std::size_t>(y) * targetWidth + x) * 4u;
            for (uint32_t channel = 0; channel < 4; ++channel) {
                const float low = sample(x0, y0, channel) * (1.0f - tx) + sample(x1, y0, channel) * tx;
                const float high = sample(x0, y1, channel) * (1.0f - tx) + sample(x1, y1, channel) * tx;
                result[targetOffset + channel] = low * (1.0f - ty) + high * ty;
            }
        }
    }
    return result;
}

bool uploadEnvironmentLayer(gfx::ResourceManager& resources, gfx::TextureHandle texture, uint32_t layer,
                            const EnvironmentImage& environment, uint32_t targetWidth, uint32_t targetHeight,
                            std::string* error) {
    for (uint32_t mip = 0; mip < environment.mipCount; ++mip) {
        const uint32_t sourceWidth = std::max(1u, environment.width >> mip);
        const uint32_t sourceHeight = std::max(1u, environment.height >> mip);
        const uint32_t mipWidth = std::max(1u, targetWidth >> mip);
        const uint32_t mipHeight = std::max(1u, targetHeight >> mip);
        const std::vector<float> resampled =
            resampleEnvironmentMip(environment.mips[mip], sourceWidth, sourceHeight, mipWidth, mipHeight);
        const uint32_t size = static_cast<uint32_t>(resampled.size() * sizeof(float));
        const uint16_t pitch = static_cast<uint16_t>(mipWidth * sizeof(float) * 4u);
        if (!resources.updateTexture(texture, resampled.data(), size, static_cast<uint16_t>(mipWidth),
                                     static_cast<uint16_t>(mipHeight), pitch, static_cast<uint16_t>(layer),
                                     static_cast<uint8_t>(mip))) {
            if (error != nullptr) {
                *error = "failed to upload probe layer " + std::to_string(layer) + " mip " +
                         std::to_string(mip);
            }
            return false;
        }
    }
    return true;
}

bool uploadProbeArray(gfx::ResourceManager& resources, const std::vector<EnvironmentImage>& environments,
                      gfx::TextureHandle& texture, std::string* error) {
    if (environments.empty()) {
        texture = {};
        return true;
    }
    uint32_t width = 1;
    uint32_t height = 1;
    uint32_t mipCount = 1;
    for (const EnvironmentImage& environment : environments) {
        width = std::max(width, environment.width);
        height = std::max(height, environment.height);
        mipCount = std::max(mipCount, environment.mipCount);
    }

    gfx::TextureDesc desc;
    desc.width = static_cast<uint16_t>(width);
    desc.height = static_cast<uint16_t>(height);
    desc.layers = static_cast<uint16_t>(environments.size());
    desc.mipCount = static_cast<uint8_t>(mipCount);
    desc.format = gfx::TextureFormat::RGBA32F;
    desc.flags = BGFX_SAMPLER_V_CLAMP;
    desc.computeWrite = true;
    desc.name = "probe.array";
    texture = resources.createTexture(desc);
    if (!texture.valid()) {
        if (error != nullptr) {
            *error = "failed to create probe texture array";
        }
        return false;
    }

    for (uint32_t layer = 0; layer < environments.size(); ++layer) {
        const EnvironmentImage& environment = environments[layer];
        for (uint32_t mip = 0; mip < environment.mipCount; ++mip) {
            const uint32_t sourceWidth = std::max(1u, environment.width >> mip);
            const uint32_t sourceHeight = std::max(1u, environment.height >> mip);
            const uint32_t targetWidth = std::max(1u, width >> mip);
            const uint32_t targetHeight = std::max(1u, height >> mip);
            const std::vector<float> resampled = resampleEnvironmentMip(
                environment.mips[mip], sourceWidth, sourceHeight, targetWidth, targetHeight);
            const uint32_t size = static_cast<uint32_t>(resampled.size() * sizeof(float));
            const uint16_t pitch = static_cast<uint16_t>(targetWidth * sizeof(float) * 4u);
            if (!resources.updateTexture(texture, resampled.data(), size, static_cast<uint16_t>(targetWidth),
                                         static_cast<uint16_t>(targetHeight), pitch, static_cast<uint16_t>(layer),
                                         static_cast<uint8_t>(mip))) {
                if (error != nullptr) {
                    *error = "failed to upload probe texture array mip " + std::to_string(mip);
                }
                return false;
            }
        }
    }
    return true;
}

} // namespace

bool ProbeManager::load(gfx::ResourceManager& resources, const std::vector<ReflectionProbe>& probes,
                        const std::vector<asset::ImageAsset>& images, std::string* error) {
    shutdown(resources);
    if (probes.size() > kMaxReflectionProbes) {
        HBG_LOGW("probes: {} declared, only the first {} are supported", probes.size(), kMaxReflectionProbes);
    }

    for (const ReflectionProbe& probe : probes) {
        if (m_probes.size() >= kMaxReflectionProbes) {
            break;
        }
        if (!probe.enabled) {
            continue;
        }
        if (probe.image < 0 || static_cast<std::size_t>(probe.image) >= images.size()) {
            HBG_LOGW("probes: '{}' has an invalid image index", probe.name);
            continue;
        }

        EnvironmentImage environment;
        std::string buildError;
        if (!EnvironmentProcessor::build(images[static_cast<std::size_t>(probe.image)], 0.0f, environment,
                                         &buildError)) {
            HBG_LOGW("probes: '{}' environment build failed: {}", probe.name, buildError);
            continue;
        }

        GpuProbe gpuProbe;
        gpuProbe.descriptor = probe;
        sanitizeReflectionProbe(gpuProbe.descriptor);
        gpuProbe.maxMip = static_cast<float>(std::max(environment.mipCount, 1u) - 1u);
        m_probes.push_back(std::move(gpuProbe));
        m_environments.push_back(std::move(environment));
    }

    if (m_probes.empty()) {
        HBG_LOGI("probes: no active static reflection probes");
        select(Vec3(0.0f, 0.0f, 0.0f), false, false);
        return true;
    }

    std::vector<ReflectionProbe> descriptors;
    descriptors.reserve(m_probes.size());
    for (const GpuProbe& probe : m_probes) {
        descriptors.push_back(probe.descriptor);
    }
    const std::vector<int> resident =
        selectResidentProbes(descriptors, nullptr, kMaxResidentReflectionProbes);
    if (!applyResidentSet(resident, resources, error)) {
        shutdown(resources);
        return false;
    }

    HBG_LOGI("probes: {} declared, {} resident ({} active slots, {} layer array)", m_probes.size(),
             m_residentIndices.size(), kMaxActiveReflectionProbes, m_residentIndices.size());
    select(Vec3(0.0f, 0.0f, 0.0f), false, false);
    return true;
}

void ProbeManager::shutdown(gfx::ResourceManager& resources) {
    if (m_textureArray.valid()) {
        resources.destroyTexture(m_textureArray);
        m_textureArray = {};
    }
    m_probes.clear();
    m_environments.clear();
    m_residentIndices.clear();
    m_selected = {-1, -1, -1, -1};
    m_lastLoggedSelection = {-2, -2, -2, -2};
    m_uniforms = {};
}

int ProbeManager::residentLayer(std::size_t probeIndex) const {
    if (probeIndex >= m_probes.size()) {
        return -1;
    }
    return m_probes[probeIndex].layer;
}

bool ProbeManager::rebuildResidentArray(gfx::ResourceManager& resources, std::string* error) {
    std::vector<EnvironmentImage> residentEnvironments;
    residentEnvironments.reserve(m_residentIndices.size());
    for (std::size_t index : m_residentIndices) {
        if (index >= m_environments.size() || !m_environments[index].valid()) {
            if (error != nullptr) {
                *error = "resident probe has no environment data";
            }
            return false;
        }
        residentEnvironments.push_back(m_environments[index]);
    }

    if (residentEnvironments.empty()) {
        if (m_textureArray.valid()) {
            resources.destroyTexture(m_textureArray);
            m_textureArray = {};
        }
        return true;
    }

    gfx::TextureHandle rebuilt;
    if (!uploadProbeArray(resources, residentEnvironments, rebuilt, error)) {
        if (rebuilt.valid()) {
            resources.destroyTexture(rebuilt);
        }
        return false;
    }
    if (m_textureArray.valid()) {
        resources.destroyTexture(m_textureArray);
    }
    m_textureArray = rebuilt;

    const gfx::Texture* texture = resources.texture(m_textureArray);
    std::size_t bytes = 0;
    if (texture != nullptr) {
        const gfx::TextureDesc& desc = texture->desc();
        for (uint32_t mip = 0; mip < desc.mipCount; ++mip) {
            bytes += static_cast<std::size_t>(std::max<uint32_t>(1u, desc.width >> mip)) *
                     std::max<uint32_t>(1u, desc.height >> mip) * 16u;
        }
        bytes *= desc.layers;
    }
    HBG_LOGI("probes: array {}x{} mips={} layers={} ~{:.1f} MB (budget {} layers)",

             texture != nullptr ? texture->desc().width : 0u,
             texture != nullptr ? texture->desc().height : 0u,
             texture != nullptr ? texture->desc().mipCount : 0u, m_residentIndices.size(),
             static_cast<double>(bytes) / (1024.0 * 1024.0), kMaxResidentReflectionProbes);
    return true;
}

bool ProbeManager::applyResidentSet(const std::vector<int>& resident, gfx::ResourceManager& resources,
                                    std::string* error) {
    for (GpuProbe& probe : m_probes) {
        probe.layer = -1;
    }
    m_residentIndices.clear();
    m_residentIndices.reserve(resident.size());
    for (std::size_t layer = 0; layer < resident.size(); ++layer) {
        const int index = resident[layer];
        if (index < 0 || static_cast<std::size_t>(index) >= m_probes.size()) {
            if (error != nullptr) {
                *error = "invalid resident probe index";
            }
            return false;
        }
        m_residentIndices.push_back(static_cast<std::size_t>(index));
        m_probes[static_cast<std::size_t>(index)].layer = static_cast<int>(layer);
    }
    return rebuildResidentArray(resources, error);
}

bool ProbeManager::updateResidency(const Vec3& cameraPosition, gfx::ResourceManager& resources,
                                   std::string* error) {
    if (m_probes.empty() || m_environments.size() != m_probes.size()) {
        return false;
    }
    std::vector<ReflectionProbe> descriptors;
    descriptors.reserve(m_probes.size());
    for (const GpuProbe& probe : m_probes) {
        descriptors.push_back(probe.descriptor);
    }
    const std::vector<int> desired =
        selectResidentProbes(descriptors, &cameraPosition, kMaxResidentReflectionProbes);
    bool same = desired.size() == m_residentIndices.size();
    if (same) {
        for (std::size_t index = 0; index < desired.size(); ++index) {
            if (desired[index] != static_cast<int>(m_residentIndices[index])) {
                same = false;
                break;
            }
        }
    }
    if (same) {
        return false;
    }
    if (!applyResidentSet(desired, resources, error)) {
        return false;
    }
HBG_LOGI("probes: residency updated, {} resident (importance order)", m_residentIndices.size());
    m_dumpResidentDirty = true;
    return true;
}

void ProbeManager::select(const Vec3& cameraPosition, bool enabled, bool skyFallback, float skyProxyRadius) {
    m_selected = {-1, -1, -1, -1};
    m_uniforms = {};
    m_uniforms.worldToProbe0 = Mat4::identity();
    m_uniforms.worldToProbe1 = Mat4::identity();
    m_uniforms.worldToProbe2 = Mat4::identity();
    m_uniforms.worldToProbe3 = Mat4::identity();

    if (enabled && !m_residentIndices.empty()) {
        std::vector<ReflectionProbe> descriptors;
        descriptors.reserve(m_residentIndices.size());
        for (std::size_t index : m_residentIndices) {
            descriptors.push_back(m_probes[index].descriptor);
        }
        const std::array<int, kMaxActiveReflectionProbes> local =
            selectReflectionProbes(descriptors, cameraPosition);
        for (std::size_t slot = 0; slot < local.size(); ++slot) {
            if (local[slot] >= 0) {
                m_selected[slot] = static_cast<int>(m_residentIndices[static_cast<std::size_t>(local[slot])]);
            }
        }
    }

    const auto fillProbe = [this, &cameraPosition](int index, Mat4& worldToProbe, Vec4& extents, Vec4& params,
                                                   float& slotWeight) -> bool {
        if (index < 0 || static_cast<std::size_t>(index) >= m_probes.size()) {
            return false;
        }
        const GpuProbe& probe = m_probes[static_cast<std::size_t>(index)];
        worldToProbe = probeWorldToProbe(probe.descriptor);
        extents = Vec4(std::abs(probe.descriptor.boxExtents.x), std::abs(probe.descriptor.boxExtents.y),
                       std::abs(probe.descriptor.boxExtents.z), std::max(probe.descriptor.blendDistance, 0.0f));
        const float proxyShape =
            probe.descriptor.proxyShape == ReflectionProbeProxyShape::Sphere ? 1.0f : 0.0f;
        const float intensity = std::max(probe.descriptor.intensity, 0.0f);
        slotWeight = probeFadeWeight(probe.descriptor, cameraPosition);
        params = Vec4(1.0f, intensity, probe.maxMip, proxyShape);
        return true;
    };

    float weight0 = 0.0f;
    float weight1 = 0.0f;
    float weight2 = 0.0f;
    float weight3 = 0.0f;
    fillProbe(m_selected[0], m_uniforms.worldToProbe0, m_uniforms.extents0, m_uniforms.params0, weight0);
    fillProbe(m_selected[1], m_uniforms.worldToProbe1, m_uniforms.extents1, m_uniforms.params1, weight1);
    fillProbe(m_selected[2], m_uniforms.worldToProbe2, m_uniforms.extents2, m_uniforms.params2, weight2);
    fillProbe(m_selected[3], m_uniforms.worldToProbe3, m_uniforms.extents3, m_uniforms.params3, weight3);
    m_uniforms.weights = Vec4(weight0, weight1, weight2, weight3);
    const auto layer = [this](int index) -> float {
        return index >= 0 && static_cast<std::size_t>(index) < m_probes.size()
                   ? static_cast<float>(m_probes[static_cast<std::size_t>(index)].layer)
                   : 0.0f;
    };
    m_uniforms.layers = Vec4(layer(m_selected[0]), layer(m_selected[1]), layer(m_selected[2]),
                             layer(m_selected[3]));
    const float radius = skyFallback ? std::max(skyProxyRadius, 0.0f) : 0.0f;
    m_uniforms.global = Vec4(static_cast<float>(selectedCount()), static_cast<float>(m_probes.size()),
                             skyFallback ? 1.0f : 0.0f, radius);

const bool selectionChanged = enabled && m_selected != m_lastLoggedSelection;
    if (selectionChanged) {
        m_lastLoggedSelection = m_selected;
        const auto slotName = [this](int index) -> const char* {
            if (index < 0 || static_cast<std::size_t>(index) >= m_probes.size()) {
                return "-";
            }
            return m_probes[static_cast<std::size_t>(index)].descriptor.name.c_str();
        };
        const auto slotImportance = [this](int index) -> int {
            if (index < 0 || static_cast<std::size_t>(index) >= m_probes.size()) {
                return -1;
            }
            return m_probes[static_cast<std::size_t>(index)].descriptor.importance;
        };
        const auto slotWeight = [this, &cameraPosition](int index) -> float {
            if (index < 0 || static_cast<std::size_t>(index) >= m_probes.size()) {
                return 0.0f;
            }
            return probeFadeWeight(m_probes[static_cast<std::size_t>(index)].descriptor, cameraPosition);
        };
        const auto slotLayer = [this](int index) -> int {
            if (index < 0 || static_cast<std::size_t>(index) >= m_probes.size()) {
                return -1;
            }
            return m_probes[static_cast<std::size_t>(index)].layer;
        };
        HBG_LOGI("probes: selected={} slot0='{}' importance={} weight={:.3f} layer={} slot1='{}' importance={} "
                 "weight={:.3f} layer={} slot2='{}' importance={} weight={:.3f} layer={} slot3='{}' importance={} "
                 "weight={:.3f} layer={}",
                 selectedCount(), slotName(m_selected[0]), slotImportance(m_selected[0]), slotWeight(m_selected[0]),
                 slotLayer(m_selected[0]), slotName(m_selected[1]), slotImportance(m_selected[1]),
                 slotWeight(m_selected[1]), slotLayer(m_selected[1]), slotName(m_selected[2]),
                 slotImportance(m_selected[2]), slotWeight(m_selected[2]), slotLayer(m_selected[2]),
                 slotName(m_selected[3]), slotImportance(m_selected[3]), slotWeight(m_selected[3]),
                 slotLayer(m_selected[3]));
    }
    if (m_dumpStats && enabled && (selectionChanged || m_dumpResidentDirty)) {
        dumpStats(cameraPosition);
        m_dumpResidentDirty = false;
    }
}

const char* ProbeManager::modeName(ReflectionProbeMode mode) {
    return mode == ReflectionProbeMode::Realtime ? "realtime" : "static";
}

const char* ProbeManager::proxyShapeName(ReflectionProbeProxyShape shape) {
    return shape == ReflectionProbeProxyShape::Sphere ? "sphere" : "box";
}

void ProbeManager::dumpStats(const Vec3& cameraPosition) const {
    HBG_LOGI("probes dump: camera=({:.2f},{:.2f},{:.2f}) declared={} resident={} selected={}", cameraPosition.x,
             cameraPosition.y, cameraPosition.z, m_probes.size(), m_residentIndices.size(), selectedCount());
    for (std::size_t index = 0; index < m_probes.size(); ++index) {
        const GpuProbe& probe = m_probes[index];
        const ReflectionProbe& descriptor = probe.descriptor;
        int slot = -1;
        for (std::size_t slotIndex = 0; slotIndex < m_selected.size(); ++slotIndex) {
            if (m_selected[slotIndex] == static_cast<int>(index)) {
                slot = static_cast<int>(slotIndex);
                break;
            }
        }
        HBG_LOGI("probes dump: [{}] '{}' mode={} importance={} weight={:.3f} fade={:.3f} enabled={} "
                 "pos=({:.2f},{:.2f},{:.2f}) box=({:.2f},{:.2f},{:.2f}) blend={:.3f} proxy={} intensity={:.3f} "
                 "layer={} selectedSlot={}",
                 index, descriptor.name, modeName(descriptor.mode), descriptor.importance, descriptor.weight,
                 descriptor.fadeDistance, descriptor.enabled ? "true" : "false", descriptor.position.x,
                 descriptor.position.y, descriptor.position.z, descriptor.boxExtents.x, descriptor.boxExtents.y,
                 descriptor.boxExtents.z, descriptor.blendDistance, proxyShapeName(descriptor.proxyShape),
                 descriptor.intensity, probe.layer, slot);
    }
    HBG_LOGI("probes dump: slots{}", selectedCount() == 0 ? " (none)" : "");
    for (std::size_t slotIndex = 0; slotIndex < m_selected.size(); ++slotIndex) {
        const int index = m_selected[slotIndex];
        if (index < 0 || static_cast<std::size_t>(index) >= m_probes.size()) {
            continue;
        }
        const GpuProbe& probe = m_probes[static_cast<std::size_t>(index)];
        HBG_LOGI("probes dump: slot{} '{}' layer={} weight={:.3f} importance={}", slotIndex,
                 probe.descriptor.name, probe.layer, probeFadeWeight(probe.descriptor, cameraPosition),
                 probe.descriptor.importance);
    }
}

std::size_t ProbeManager::selectedCount() const {
    std::size_t count = 0;
    for (int index : m_selected) {
        if (index >= 0) {
            ++count;
        }
    }
    return count;
}

std::vector<std::pair<std::size_t, ReflectionProbe>> ProbeManager::realtimeProbes() const {
    std::vector<std::pair<std::size_t, ReflectionProbe>> result;
    for (std::size_t index = 0; index < m_probes.size(); ++index) {
        if (m_probes[index].layer >= 0 && m_probes[index].descriptor.mode == ReflectionProbeMode::Realtime) {
            result.emplace_back(index, m_probes[index].descriptor);
        }
    }
    return result;
}

bool ProbeManager::prepareGpuEnvironments(const std::vector<std::size_t>& indices, uint32_t width, uint32_t height,
                                          uint32_t mipCount, gfx::ResourceManager& resources, std::string* error) {
    if (m_probes.empty() || m_environments.size() != m_probes.size() || indices.empty() ||
        m_residentIndices.empty()) {
        if (error != nullptr) {
            *error = "probe manager has no environment data";
        }
        return false;
    }
    for (std::size_t index : indices) {
        if (index >= m_probes.size() || m_probes[index].layer < 0) {
            if (error != nullptr) {
                *error = "realtime probe is not resident";
            }
            return false;
        }
    }
    const gfx::Texture* current = resources.texture(m_textureArray);
    if (current != nullptr && current->desc().width == width && current->desc().height == height &&
        current->desc().mipCount == mipCount && current->desc().layers == m_residentIndices.size()) {
        return true;
    }

    std::vector<EnvironmentImage> staging;
    staging.reserve(m_residentIndices.size());
    for (std::size_t residentIndex : m_residentIndices) {
        const bool updating =
            std::find(indices.begin(), indices.end(), residentIndex) != indices.end();
        if (!updating) {
            staging.push_back(m_environments[residentIndex]);
            continue;
        }
        EnvironmentImage zero;
        zero.width = width;
        zero.height = height;
        zero.mipCount = mipCount;
        zero.mips.resize(mipCount);
        for (uint32_t mip = 0; mip < mipCount; ++mip) {
            const uint32_t mipWidth = std::max(1u, width >> mip);
            const uint32_t mipHeight = std::max(1u, height >> mip);
            zero.mips[mip].assign(static_cast<std::size_t>(mipWidth) * mipHeight * 4u, 0.0f);
        }
        staging.push_back(std::move(zero));
    }

    gfx::TextureHandle rebuilt;
    if (!uploadProbeArray(resources, staging, rebuilt, error)) {
        if (rebuilt.valid()) {
            resources.destroyTexture(rebuilt);
        }
        return false;
    }
    if (m_textureArray.valid()) {
        resources.destroyTexture(m_textureArray);
    }
    m_textureArray = rebuilt;
    for (std::size_t index : indices) {
        m_probes[index].maxMip = static_cast<float>(mipCount - 1);
    }
    HBG_LOGI("probes: gpu convolve array {}x{} mips={} layers={}", width, height, mipCount, staging.size());
    return true;
}

bool ProbeManager::replaceEnvironments(const std::vector<std::pair<std::size_t, EnvironmentImage>>& updates,
                                       gfx::ResourceManager& resources, std::string* error) {
    if (updates.empty()) {
        return true;
    }
    if (m_probes.empty() || m_environments.size() != m_probes.size() || m_residentIndices.empty()) {
        if (error != nullptr) {
            *error = "probe manager has no environment data";
        }
        return false;
    }

    for (const auto& update : updates) {
        const std::size_t index = update.first;
        if (index >= m_probes.size() || m_probes[index].layer < 0 || !update.second.valid()) {
            if (error != nullptr) {
                *error = "invalid realtime probe environment update";
            }
            return false;
        }
        m_environments[index] = update.second;
        m_probes[index].maxMip = static_cast<float>(std::max(update.second.mipCount, 1u) - 1u);
    }

    uint32_t targetWidth = 1;
    uint32_t targetHeight = 1;
    uint32_t targetMips = 1;
    for (std::size_t index : m_residentIndices) {
        const EnvironmentImage& environment = m_environments[index];
        targetWidth = std::max(targetWidth, environment.width);
        targetHeight = std::max(targetHeight, environment.height);
        targetMips = std::max(targetMips, environment.mipCount);
    }
    const gfx::Texture* currentArray = resources.texture(m_textureArray);
    if (currentArray != nullptr && currentArray->desc().width == targetWidth &&
        currentArray->desc().height == targetHeight && currentArray->desc().mipCount == targetMips &&
        currentArray->desc().layers == m_residentIndices.size()) {
        bool uploaded = true;
        for (const auto& update : updates) {
            const std::size_t index = update.first;
            if (!uploadEnvironmentLayer(resources, m_textureArray,
                                        static_cast<uint32_t>(m_probes[index].layer), m_environments[index],
                                        targetWidth, targetHeight, error)) {
                uploaded = false;
                break;
            }
        }
        if (uploaded) {
            HBG_LOGI("probes: updated {} realtime environment layer(s) in place", updates.size());
            return true;
        }
    }
    if (!rebuildResidentArray(resources, error)) {
        return false;
    }
    HBG_LOGI("probes: replaced {} realtime environment layer(s) ({} layer array)", updates.size(),
             m_residentIndices.size());
    return true;
}

} // namespace hbg::render