#pragma once

#include <bgfx/bgfx.h>

#include <cstdint>
#include <memory>

namespace hbg::gfx {

class BgfxCallback;
class ResourceManager;

struct DeviceDesc {
    bgfx::RendererType::Enum backend = bgfx::RendererType::Count;
    void* nativeWindow = nullptr;
    uint16_t width = 1280;
    uint16_t height = 720;
    bool vsync = true;
    bool debug = false;
    bool profile = true;
};

class Device {
  public:
    Device();
    ~Device();

    bool init(const DeviceDesc& desc);
    void shutdown();

    void resize(uint16_t width, uint16_t height);
    // Recreates the swap chain with RGB10A2 + BGFX_SWAP_CHAIN_HDR10 when
    // enabled, or RGBA8 + SDR when disabled. Callers must verify
    // BGFX_CAPS_HDR10 first.
    bool setHdr10Enabled(bool enabled);
    bool hdr10() const { return m_hdr10; }

    const bgfx::Caps* caps() const;
    bool isValid() const { return m_initialized; }

    ResourceManager& resources();
    const ResourceManager& resources() const;

  private:
    void logCaps() const;

    std::unique_ptr<BgfxCallback> m_callback;
    std::unique_ptr<ResourceManager> m_resources;
    bool m_initialized = false;
    bool m_hdr10 = false;
    uint16_t m_width = 0;
    uint16_t m_height = 0;
    uint32_t m_resetFlags = BGFX_RESET_NONE;
};

} // namespace hbg::gfx
