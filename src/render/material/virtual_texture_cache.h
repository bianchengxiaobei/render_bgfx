#pragma once

#include "gfx/resource_manager.h"
#include "render/scene/virtual_texture.h"

#include <cstdint>
#include <string>
#include <vector>

namespace hbg::render {

struct RenderScene;

// Owns the GPU page table and physical cache slices for every standard-material
// virtual texture mirrored in RenderScene. Page table mips are stored as array
// layers so a single R8 texture can serve every mip with point sampling.
class VirtualTextureCache {
  public:
    struct GpuTexture {
        gfx::TextureHandle pageTable;
        std::vector<gfx::TextureHandle> physical;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t pageSize = 0;
        std::uint32_t apron = 0;
        std::uint32_t tableWidth = 0;
        std::uint32_t tableHeight = 0;
        std::uint32_t tableMips = 0;
        std::uint32_t physicalSlots = 0;
        std::uint32_t physicalWidth = 0;
        std::uint32_t physicalHeight = 0;
        // Pages accepted from the scene but not yet uploaded because the
        // renderer staging budget was exhausted. Data is owned here.
        std::vector<VirtualTexturePageUpload> pendingUploads;

        bool valid() const { return pageTable.valid() && !physical.empty(); }
    };

    struct Stats {
        std::uint32_t textures = 0;
        std::uint32_t createdTextures = 0;
        std::uint32_t pageTableUploads = 0;
        std::uint32_t pageUploads = 0;
        std::uint64_t pageUploadBytes = 0;
        std::uint32_t deferredPageUploads = 0;
        std::uint32_t droppedPageUploads = 0;
        std::uint32_t stageUploads = 0;
        std::uint64_t stageUploadBytes = 0;
        std::uint32_t budgetLimitedUploads = 0;
    };

    bool sync(gfx::ResourceManager& resources, const RenderScene& scene, std::string* error = nullptr);
    void shutdown(gfx::ResourceManager& resources);

    const GpuTexture* get(int index) const;
    const Stats& stats() const { return m_stats; }

  private:
    struct Key {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t pageSize = 0;
        std::uint32_t apron = 0;
        std::uint32_t tableWidth = 0;
        std::uint32_t tableHeight = 0;
        std::uint32_t tableMips = 0;
        std::uint32_t physicalSlots = 0;
        std::vector<std::uint8_t> layerFormats;

        bool operator==(const Key&) const = default;
    };

    static Key makeKey(const VirtualTexture& texture);
    bool createTexture(gfx::ResourceManager& resources, const VirtualTexture& texture, GpuTexture& gpu,
                       std::string* error);
    void queueUploads(const VirtualTexture& texture, GpuTexture& gpu);
    void applyPendingUploads(gfx::ResourceManager& resources, const VirtualTexture& texture,
                             GpuTexture& gpu);
    void uploadPageTable(gfx::ResourceManager& resources, const VirtualTexture& texture,
                         GpuTexture& gpu);

    std::vector<GpuTexture> m_textures;
    std::vector<Key> m_keys;
    Stats m_stats;
};

} // namespace hbg::render
