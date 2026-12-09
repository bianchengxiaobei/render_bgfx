#pragma once

#include "gfx/framebuffer_cache.h"
#include "gfx/resource_manager.h"
#include "gfx/texture.h"
#include "render/camera/view_state.h"
#include "render/lighting/light_builder.h"
#include "render/scene/render_scene.h"
#include "render/shadows/shadow_settings.h"

#include <array>
#include <cstdint>
#include <vector>

namespace hbg::gfx {
class Encoder;
}

namespace hbg::render {

constexpr uint32_t kDirectionalCascadeCount = kMaxDirectionalCascades;
// texel 9 stores PCSS parameters, IMS (kernelSize, lightX, lightY, maxDepthBias), or EVSM
// (exponent, leak, variance, blurPasses).
constexpr uint32_t kShadowContextTexels = 10;
constexpr uint32_t kPointShadowResolution = 256;
constexpr uint32_t kSpotShadowResolution = 512;

enum class ShadowRequestType : uint32_t {
    Directional = 0,
    Spot = 1,
    PointFace = 2,
    Rectangle = 3,
};

enum class ShadowAtlasType : uint8_t {
    Directional,
    Punctual,
    Area,
};

struct ShadowRequest {
    bool enabled = false;
    ShadowRequestType type = ShadowRequestType::Directional;
    ShadowAtlasType atlas = ShadowAtlasType::Directional;
    uint32_t requestIndex = 0;
    uint32_t lightIndex = 0;
    uint32_t faceIndex = 0;
    uint16_t atlasSize = static_cast<uint16_t>(kDefaultShadowAtlasSize);
    uint16_t viewportX = 0;
    uint16_t viewportY = 0;
    uint16_t viewportWidth = 0;
    uint16_t viewportHeight = 0;
    Mat4 view = Mat4::identity();
    Mat4 projection = Mat4::identity();
    Mat4 viewProj = Mat4::identity();
    Mat4 worldToShadow = Mat4::identity();
    Vec3 lightPosition{0.0f, 0.0f, 0.0f};
    Vec3 lightDirection{0.0f, 1.0f, 0.0f};
    float depthBias = 0.0015f;
    float normalBias = 0.01f;
    float softness = 0.0f;
    float nearPlane = 0.0f;
    float farPlane = 1.0f;
    float worldTexelSize = 0.0f;
    float slopeBias = 0.0f;
    float fadeScale = 0.0f;
    float fadeBias = 0.0f;
    float lightAngle = 0.0f;
    float maxDepthBias = 0.001f;
    uint32_t imsKernelSize = 5;
    uint32_t blockerSamples = 16;
    uint32_t filterSamples = 24;
    float evsmExponent = 15.0f * kEvsmLog2e;
    float evsmLightLeakBias = 0.0f;
    float evsmVarianceBias = 1.0e-5f;
    uint32_t evsmBlurPasses = 0;
    float minFilterSize = 0.01f;
    ShadowFilter filter = ShadowFilter::Pcf5x5;
    bool isCached = false;
    bool isStaticArea = false;
    bool hasDynamicCaster = false;
    uint32_t cascadeIndex = 0;
    std::array<Vec4, 6> frustumPlanes{};
};

struct GpuShadowContextData {
    std::array<Vec4, kMaxShadowRequests * kShadowContextTexels> texels{};
    uint32_t requestCount = 0;
};

class ShadowManager {
  public:
    ShadowManager() = default;
    ~ShadowManager() = default;

    ShadowManager(const ShadowManager&) = delete;
    ShadowManager& operator=(const ShadowManager&) = delete;

    bool init(gfx::ResourceManager& resources, const ShadowSettings& settings = {});
    bool setSettings(const ShadowSettings& settings);
    void shutdown(gfx::ResourceManager& resources);
    void invalidate();

    bool update(const RenderScene& scene, const ViewConstants& view, const Camera& camera, LightBuilder& lightBuilder);
    bool valid() const { return !m_requests.empty(); }
    bool atlasReady() const {
        return m_directionalTexture.valid() && m_punctualTexture.valid() && m_areaTexture.valid();
    }
    const std::vector<ShadowRequest>& requests() const { return m_requests; }
    const GpuShadowContextData& contextData() const { return m_contextData; }
    const ShadowSettings& settings() const { return m_settings; }
    ShadowAtlasFormat atlasFormat() const { return m_atlasFormat; }
    Vec4 cascadeSplits() const { return m_cascadeSplits; }
    uint32_t directionalRequestCount() const { return m_directionalRequestCount; }
    uint32_t punctualRequestCount() const { return m_punctualRequestCount; }
    uint32_t areaRequestCount() const { return m_areaRequestCount; }
    uint32_t shadowedLightCount() const { return m_shadowedLightCount; }
    bool directionalCacheActive() const { return m_directionalCacheEligible; }
    bool directionalCacheDirty() const { return m_directionalCacheDirty; }
    bool directionalCacheMixed() const { return m_directionalCacheMixed; }
    bool directionalMixedCached() const { return m_directionalMixedCached; }
    bool areaCacheActive() const { return m_areaCacheEligible; }
    bool areaCacheMixed() const { return m_areaCacheMixed; }
    bool areaCacheDirty() const { return m_areaCacheDirty; }
    bool areaCacheUsesDynamicAtlas() const { return m_areaUsesDynamicAtlas; }
    uint32_t cachedDirectionalRequestCount() const { return m_cachedDirectionalRequestCount; }
    uint32_t cachedAreaRequestCount() const { return m_cachedAreaRequestCount; }

    bool imsActive() const { return m_imsActive; }
    bool directionalMomentBlurActive() const { return m_directionalMomentBlurActive; }
    bool directionalMsmBlurActive() const { return m_directionalMsmBlurActive; }
    bool areaEvsmBlurActive() const { return m_areaEvsmActive; }
    gfx::TextureHandle areaEvsmMomentTexture() const { return m_areaEvsmMomentTexture; }
    gfx::TextureHandle areaEvsmMomentCopyTexture() const { return m_areaEvsmMomentCopyTexture; }
    gfx::TextureHandle directionalMomentTexture() const { return m_directionalMomentTexture; }
    gfx::TextureHandle directionalMomentSatTexture() const { return m_directionalMomentSatTexture; }
    gfx::TextureHandle directionalMomentBlurTexture() const { return m_directionalMomentBlurTexture; }
    gfx::TextureHandle directionalMsmMomentTexture() const { return m_directionalMsmMomentTexture; }
    gfx::TextureHandle directionalTexture() const { return m_directionalTexture; }
    gfx::TextureHandle cachedDirectionalTexture() const { return m_cachedDirectionalTexture; }
    gfx::TextureHandle activeDirectionalTexture() const {
        if (m_directionalMixedCached) {
            return m_directionalTexture;
        }
        return m_directionalCacheEligible && m_cachedDirectionalTexture.valid()
                   ? m_cachedDirectionalTexture
                   : m_directionalTexture;
    }
    gfx::TextureHandle punctualTexture() const { return m_punctualTexture; }
    gfx::TextureHandle cachedPunctualTexture() const { return m_cachedPunctualTexture; }
    gfx::TextureHandle areaTexture() const { return m_areaTexture; }
    gfx::TextureHandle cachedAreaTexture() const { return m_cachedAreaTexture; }
    gfx::TextureHandle activePunctualTexture() const {
        return m_cacheEligible && m_cachedPunctualTexture.valid() ? m_cachedPunctualTexture : m_punctualTexture;
    }
    gfx::TextureHandle activeAreaTexture() const {
        if (m_areaUsesDynamicAtlas || !m_areaCacheEligible) {
            return m_areaTexture;
        }
        return m_cachedAreaTexture.valid() ? m_cachedAreaTexture : m_areaTexture;
    }
    gfx::TextureHandle activeAreaSamplingTexture() const {
        return m_areaEvsmActive && m_areaEvsmMomentTexture.valid() ? m_areaEvsmMomentTexture
                                                                   : activeAreaTexture();
    }
    uint16_t directionalAtlasSize() const { return m_directionalAtlasSize; }
    uint16_t punctualAtlasSize() const { return m_punctualAtlasSize; }
    uint16_t areaAtlasSize() const { return m_areaAtlasSize; }
    gfx::BufferHandle contextBuffer() const {
        if (m_areaRequestCount != 0 && m_contextAreaBuffer.valid() &&
            bgfx::getRendererType() == bgfx::RendererType::Direct3D11) {
            return m_contextAreaBuffer;
        }
        return m_contextBuffer;
    }
    bool cacheActive() const { return m_cacheEligible; }
    uint32_t cachedRequestCount() const { return m_cachedRequestCount; }
    void setCacheSuppressed(bool suppressed) {
        if (m_cacheSuppressed != suppressed) {
            m_cacheSuppressed = suppressed;
            m_cacheValid = false;
            m_cacheHash = 0;
            m_directionalCacheValid = false;
            m_directionalCacheMixed = false;
            m_directionalMixedCached = false;
            m_directionalRequestCacheValid.fill(false);
            m_directionalRequestHashes.fill(0);
            m_areaCacheValid = false;
            m_areaCacheHash = 0;
        }
    }

    void beginPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                   const ShadowRequest& request, bool clearDepth = true) const;
    void beginCachedPass(gfx::Encoder& encoder, bgfx::ViewId view, gfx::FrameBufferHandle frameBuffer,
                         uint16_t atlasSize) const;

  private:
    bool buildDirectionalRequests(const RenderScene& scene, const ViewConstants& view, const Camera& camera,
                                  const Light& light, const LightShadowSettings& shadow, uint32_t lightIndex,
                                  LightBuilder& lightBuilder, bool homogeneousDepth, bool originBottomLeft);
    bool buildPunctualRequest(const Light& light, const LightShadowSettings& shadow, uint32_t lightIndex,
                              LightBuilder& lightBuilder, bool homogeneousDepth, bool originBottomLeft,
                              float distanceToCamera);
    bool buildAreaRequest(const Light& light, const LightShadowSettings& shadow, uint32_t lightIndex,
                          LightBuilder& lightBuilder, bool homogeneousDepth, bool originBottomLeft,
                          float distanceToCamera);
    bool packPunctual(uint16_t width, uint16_t height, ShadowRequest& request, bool allowResize = true);
    bool packArea(uint16_t width, uint16_t height, ShadowRequest& request, bool allowResize = true);
    bool packPunctualSorted();
    void repackAreaRequests();
    bool createTextures();
    void destroyTextures();
    void buildContextData();
    void uploadContext();
    void resetPacking();
    void resetFrameRequests();
    uint64_t buildCacheHash(const RenderScene& scene, const LightBuilder& lightBuilder,
                            ShadowAtlasType atlas, bool staticAreaOnly = false) const;
    uint64_t buildDirectionalRequestHash(const RenderScene& scene, const ShadowRequest& request,
                                         bool mixedCacheEnabled, bool& hasStaticCaster,
                                         bool& hasDynamicCaster) const;

    gfx::ResourceManager* m_resources = nullptr;
    gfx::TextureHandle m_directionalTexture;
    gfx::TextureHandle m_cachedDirectionalTexture;
    gfx::TextureHandle m_directionalMomentTexture;
    gfx::TextureHandle m_directionalMomentSatTexture;
    gfx::TextureHandle m_directionalMomentBlurTexture;
    gfx::TextureHandle m_directionalMsmMomentTexture;
    gfx::TextureHandle m_punctualTexture;
    gfx::TextureHandle m_cachedPunctualTexture;
    gfx::TextureHandle m_areaTexture;
    gfx::TextureHandle m_cachedAreaTexture;
    gfx::TextureHandle m_areaEvsmMomentTexture;
    gfx::TextureHandle m_areaEvsmMomentCopyTexture;
    gfx::BufferHandle m_contextBuffer;
    gfx::BufferHandle m_contextAreaBuffer;
    std::vector<ShadowRequest> m_requests;
    GpuShadowContextData m_contextData;
    ShadowSettings m_settings;
    ShadowAtlasFormat m_atlasFormat = ShadowAtlasFormat::Auto;
    Vec4 m_cascadeSplits{};
    std::array<uint64_t, kMaxShadowRequests> m_directionalRequestHashes{};
    std::array<bool, kMaxShadowRequests> m_directionalRequestCacheValid{};
    uint64_t m_cacheHash = 0;
    uint64_t m_areaCacheHash = 0;
    uint32_t m_cachedDirectionalRequestCount = 0;
    uint32_t m_cachedRequestCount = 0;
    uint32_t m_cachedAreaRequestCount = 0;
    bool m_directionalCacheEligible = false;
    bool m_directionalCacheValid = false;
    bool m_directionalCacheDirty = false;
    bool m_directionalCacheMixed = false;
    bool m_directionalMixedCached = false;
    bool m_cacheEligible = false;
    bool m_cacheValid = false;
    bool m_areaCacheEligible = false;
    bool m_areaCacheValid = false;
    bool m_areaCacheMixed = false;
    bool m_areaCacheMixedPrev = false;
    bool m_areaCacheDirty = false;
    bool m_areaUsesDynamicAtlas = false;
    bool m_cacheSuppressed = false;
    bool m_sortedPackingWarningLogged = false;
    bool m_imsActive = false;
    bool m_imsWarningLogged = false;
    bool m_directionalMomentBlurActive = false;
    bool m_directionalMsmBlurActive = false;
    bool m_areaEvsmActive = false;
    uint16_t m_directionalAtlasSize = static_cast<uint16_t>(kDefaultShadowAtlasSize);
    uint16_t m_punctualAtlasSize = static_cast<uint16_t>(kDefaultShadowAtlasSize);
    uint16_t m_areaAtlasSize = static_cast<uint16_t>(kDefaultAreaShadowAtlasSize);
    uint16_t m_punctualCursorX = 0;
    uint16_t m_punctualCursorY = 0;
    uint16_t m_punctualRowHeight = 0;
    uint16_t m_areaCursorX = 0;
    uint16_t m_areaCursorY = 0;
    uint16_t m_areaRowHeight = 0;
    uint32_t m_directionalRequestCount = 0;
    uint32_t m_punctualRequestCount = 0;
    uint32_t m_areaRequestCount = 0;
    uint32_t m_shadowedLightCount = 0;
};

} // namespace hbg::render
