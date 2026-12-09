#pragma once

#include "gfx/texture.h"

#include <cstdint>
#include <vector>

namespace hbg::render {

enum class VirtualTextureLayerFormat : uint8_t {
    Rgba8,
    Bc5,
    Bc7,
};

struct VirtualTextureLayer {
    VirtualTextureLayerFormat format = VirtualTextureLayerFormat::Rgba8;
    bool srgb = false;
    // Packed page table mips for this layer exactly as the engine's
    // VirtualTextureService emits them: mip 0 row-major first, then each
    // lower table mip.
    std::vector<std::uint8_t> pageTable;
};

struct VirtualTexturePageUpload {
    std::uint32_t layer = 0;
    std::uint32_t mip = 0;
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t slot = 0;
    std::vector<std::uint8_t> data;
};

// Renderer-facing mirror of one registered virtual texture. Page tables and
// uploads are produced by the engine's VirtualTextureService; the renderer
// owns the GPU page table, physical cache slices and feedback targets.
struct VirtualTexture {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t pageSize = 128;
    std::uint32_t apron = 4;
    std::uint32_t tableWidth = 1;
    std::uint32_t tableHeight = 1;
    std::uint32_t tableMips = 1;
    std::uint32_t physicalSlots = 255;
    std::vector<VirtualTextureLayer> layers;
    std::vector<VirtualTexturePageUpload> uploads;
    // Renderer-side staging budget for this texture. Zero disables a cap.
    // Uploads that do not fit stay queued and their page table entries are
    // masked to 255 until the page data reaches the GPU.
    std::uint64_t uploadBudgetBytes = 0;
    std::uint32_t uploadsPerFrame = 0;
    std::uint64_t pageTableRevision = 0;

    bool valid() const {
        return width > 0 && height > 0 && pageSize > 0 && tableWidth > 0 && tableHeight > 0 &&
               tableMips > 0 && !layers.empty() && layers.size() <= 2;
    }
};

struct VirtualTextureFeedbackPage {
    std::uint32_t textureIndex = 0;
    std::uint32_t mip = 0;
    std::uint32_t x = 0;
    std::uint32_t y = 0;
};

} // namespace hbg::render
