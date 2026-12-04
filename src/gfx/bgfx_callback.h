#pragma once

#include "gfx/pso_cache.h"

#include <bgfx/bgfx.h>

#include <cstdarg>
#include <memory>

namespace hbg::gfx {

class BgfxCallback final : public bgfx::CallbackI {
  public:
    explicit BgfxCallback(PsoCacheConfig config = {});
    ~BgfxCallback() override;

    void fatal(const char* filePath, uint16_t line, bgfx::Fatal::Enum code, const char* str) override;
    void traceVargs(const char* filePath, uint16_t line, const char* format, va_list argList) override;

    void profilerBegin(const char*, uint32_t, const char*, uint16_t) override {}
    void profilerBeginLiteral(const char*, uint32_t, const char*, uint16_t) override {}
    void profilerEnd() override {}

    uint32_t cacheReadSize(uint64_t id) override;
    bool cacheRead(uint64_t id, void* data, uint32_t size) override;
    void cacheWrite(uint64_t id, const void* data, uint32_t size) override;

    PsoCacheStats cacheStats() const;
    bool clearCache(std::string* error = nullptr);
    void setCacheSupported(bool supported) noexcept;
    void setCacheEnabled(bool enabled) noexcept;

    void screenShot(const char* filePath, uint32_t width, uint32_t height, uint32_t pitch,
                    bgfx::TextureFormat::Enum format, const void* data, uint32_t size, bool yflip) override;
    void captureBegin(uint32_t, uint32_t, uint32_t, bgfx::TextureFormat::Enum, bool) override {}
    void captureEnd() override {}
    void captureFrame(const void*, uint32_t) override {}

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace hbg::gfx
