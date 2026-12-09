#include "render/material/virtual_texture_cache.h"

#include "core/log.h"
#include "render/scene/render_scene.h"

#include <bimg/encode.h>
#include <bx/allocator.h>
#include <bx/error.h>

#include <algorithm>
#include <cstring>

namespace hbg::render {
namespace {

gfx::TextureFormat gfxFormat(VirtualTextureLayerFormat format) {
    switch (format) {
    case VirtualTextureLayerFormat::Rgba8:
        return gfx::TextureFormat::RGBA8;
    case VirtualTextureLayerFormat::Bc5:
        return gfx::TextureFormat::BC5;
    case VirtualTextureLayerFormat::Bc7:
        return gfx::TextureFormat::BC7;
    }
    return gfx::TextureFormat::RGBA8;
}

std::uint32_t pageBytes(VirtualTextureLayerFormat format, std::uint32_t width, std::uint32_t height) {
    switch (format) {
    case VirtualTextureLayerFormat::Rgba8:
        return width * height * 4u;
    case VirtualTextureLayerFormat::Bc5:
    case VirtualTextureLayerFormat::Bc7:
        return width * height;
    }
    return width * height * 4u;
}

std::uint16_t uploadPitch(VirtualTextureLayerFormat format, std::uint32_t width) {
    if (format == VirtualTextureLayerFormat::Rgba8) {
        return static_cast<std::uint16_t>(width * 4u);
    }
    // Compressed updates use bgfx's tightly packed UINT16_MAX sentinel; the
    // gfx layer supplies it when pitch is zero.
    return 0;
}

std::size_t tableMipOffset(const VirtualTexture& texture, const std::uint32_t mip) {
    std::size_t offset = 0;
    for (std::uint32_t index = 0; index < mip; ++index) {
        offset += static_cast<std::size_t>(std::max(1u, texture.tableWidth >> index)) *
                  std::max(1u, texture.tableHeight >> index);
    }
    return offset;
}

bool pageTableIndex(const VirtualTexture& texture, const VirtualTexturePageUpload& upload,
                    std::size_t& index) {
    if (upload.mip >= texture.tableMips || upload.layer >= texture.layers.size()) {
        return false;
    }
    const std::uint32_t width = std::max(1u, texture.tableWidth >> upload.mip);
    const std::uint32_t height = std::max(1u, texture.tableHeight >> upload.mip);
    if (upload.x >= width || upload.y >= height) {
        return false;
    }
    index = tableMipOffset(texture, upload.mip) +
            static_cast<std::size_t>(upload.y) * width + upload.x;
    return true;
}

std::uint8_t pageTableSlot(const VirtualTexture& texture, const VirtualTexturePageUpload& upload) {
    std::size_t index = 0;
    if (!pageTableIndex(texture, upload, index) ||
        index >= texture.layers[upload.layer].pageTable.size()) {
        return 255;
    }
    return texture.layers[upload.layer].pageTable[index];
}

void fillFallbackPixels(VirtualTextureLayerFormat format, bool srgb, std::vector<std::uint8_t>& rgba,
                        std::vector<std::uint8_t>& encoded, std::uint32_t width, std::uint32_t height) {
    rgba.assign(static_cast<std::size_t>(width) * height * 4u, 255);
    if (!srgb) {
        // Flat tangent-space normal (0, 0, 1) encoded as (128, 128, 255).
        for (std::size_t index = 0; index < rgba.size(); index += 4) {
            rgba[index + 0] = 128;
            rgba[index + 1] = 128;
            rgba[index + 2] = 255;
            rgba[index + 3] = 255;
        }
    }
    if (format == VirtualTextureLayerFormat::Rgba8) {
        encoded = rgba;
        return;
    }
    bx::DefaultAllocator allocator;
    bx::Error error;
    if (format == VirtualTextureLayerFormat::Bc5) {
        encoded.resize(pageBytes(format, width, height));
        bimg::imageEncodeFromRgba8(&allocator, encoded.data(), rgba.data(), width, height, 1,
                                   bimg::TextureFormat::BC5, bimg::Quality::Default, &error);
        return;
    }
    std::vector<float> floats(static_cast<std::size_t>(width) * height * 4u);
    for (std::size_t index = 0; index < floats.size(); ++index) {
        floats[index] = static_cast<float>(rgba[index]) / 255.0f;
    }
    encoded.resize(pageBytes(format, width, height));
    bimg::imageEncodeFromRgba32f(&allocator, encoded.data(), floats.data(), width, height, 1,
                                 bimg::TextureFormat::BC7, bimg::Quality::Highest, &error);
}

} // namespace

VirtualTextureCache::Key VirtualTextureCache::makeKey(const VirtualTexture& texture) {
    Key key;
    key.width = texture.width;
    key.height = texture.height;
    key.pageSize = texture.pageSize;
    key.apron = texture.apron;
    key.tableWidth = texture.tableWidth;
    key.tableHeight = texture.tableHeight;
    key.tableMips = texture.tableMips;
    key.physicalSlots = texture.physicalSlots;
    key.layerFormats.reserve(texture.layers.size());
    for (const VirtualTextureLayer& layer : texture.layers) {
        key.layerFormats.push_back(static_cast<std::uint8_t>(layer.format) |
                                   (layer.srgb ? 0x80u : 0u));
    }
    return key;
}

bool VirtualTextureCache::createTexture(gfx::ResourceManager& resources, const VirtualTexture& texture,
                                        GpuTexture& gpu, std::string* error) {
    const auto fail = [error](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (!texture.valid()) {
        return fail("invalid virtual texture description");
    }
    const std::uint32_t layerCount = static_cast<std::uint32_t>(texture.layers.size());
    if (texture.tableMips > 16) {
        return fail("invalid virtual texture page table");
    }
    const std::uint32_t physicalWidth = texture.pageSize + texture.apron * 2u;
    const std::uint32_t physicalHeight = physicalWidth;
    if (physicalWidth == 0 || texture.physicalSlots == 0 || texture.physicalSlots > 255) {
        return fail("invalid virtual texture physical cache size");
    }
    if (texture.pageSize % 4u != 0 || texture.apron % 4u != 0) {
        return fail("virtual texture pages must align to 4 pixel blocks");
    }

    gfx::TextureDesc pageTableDesc;
    pageTableDesc.width = static_cast<std::uint16_t>(texture.tableWidth);
    pageTableDesc.height = static_cast<std::uint16_t>(texture.tableHeight);
    pageTableDesc.layers = static_cast<std::uint16_t>(layerCount * texture.tableMips);
    pageTableDesc.format = gfx::TextureFormat::R8;
    pageTableDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    pageTableDesc.name = "virtualTexture.pageTable" + std::to_string(m_textures.size());
    gpu.pageTable = resources.createTexture(pageTableDesc);
    if (!gpu.pageTable.valid()) {
        return fail("failed to create virtual texture page table");
    }

    gpu.physical.clear();
    gpu.physical.reserve(layerCount);
    for (std::uint32_t layer = 0; layer < layerCount; ++layer) {
        const VirtualTextureLayer& source = texture.layers[layer];
        gfx::TextureDesc physicalDesc;
        physicalDesc.width = static_cast<std::uint16_t>(physicalWidth);
        physicalDesc.height = static_cast<std::uint16_t>(physicalHeight);
        physicalDesc.layers = static_cast<std::uint16_t>(texture.physicalSlots);
        physicalDesc.format = gfxFormat(source.format);
        physicalDesc.flags = BGFX_SAMPLER_UVW_CLAMP |
                             (source.srgb ? BGFX_TEXTURE_SRGB : 0);
        physicalDesc.name = "virtualTexture.physical" + std::to_string(m_textures.size()) + "_" +
                            std::to_string(layer);
        gfx::TextureHandle handle = resources.createTexture(physicalDesc);
        if (!handle.valid()) {
            return fail("failed to create virtual texture physical cache");
        }
        std::vector<std::uint8_t> rgba;
        std::vector<std::uint8_t> encoded;
        fillFallbackPixels(source.format, source.srgb, rgba, encoded, physicalWidth, physicalHeight);
        const std::uint32_t size = pageBytes(source.format, physicalWidth, physicalHeight);
        if (encoded.size() < size ||
            !resources.updateTexture(handle, encoded.data(), size, static_cast<std::uint16_t>(physicalWidth),
                                     static_cast<std::uint16_t>(physicalHeight),
                                     uploadPitch(source.format, physicalWidth), 0, 0, 0, 0)) {
            resources.destroyTexture(handle);
            return fail("failed to upload virtual texture fallback page");
        }
        gpu.physical.push_back(handle);
    }

    gpu.width = texture.width;
    gpu.height = texture.height;
    gpu.pageSize = texture.pageSize;
    gpu.apron = texture.apron;
    gpu.tableWidth = texture.tableWidth;
    gpu.tableHeight = texture.tableHeight;
    gpu.tableMips = texture.tableMips;
    gpu.physicalSlots = texture.physicalSlots;
    gpu.physicalWidth = physicalWidth;
    gpu.physicalHeight = physicalHeight;
    ++m_stats.createdTextures;
    return true;
}

void VirtualTextureCache::queueUploads(const VirtualTexture& texture, GpuTexture& gpu) {
    for (const VirtualTexturePageUpload& upload : texture.uploads) {
        if (upload.layer >= gpu.physical.size() || upload.slot == 0 ||
            upload.slot >= gpu.physicalSlots) {
            ++m_stats.droppedPageUploads;
            continue;
        }
        const VirtualTextureLayer& layer = texture.layers[upload.layer];
        const std::uint32_t size = pageBytes(layer.format, gpu.physicalWidth, gpu.physicalHeight);
        if (upload.data.size() < size || pageTableSlot(texture, upload) != upload.slot) {
            ++m_stats.droppedPageUploads;
            continue;
        }
        const auto alreadyQueued = std::any_of(
            gpu.pendingUploads.begin(), gpu.pendingUploads.end(),
            [&upload](const VirtualTexturePageUpload& pending) {
                return pending.layer == upload.layer && pending.mip == upload.mip &&
                       pending.x == upload.x && pending.y == upload.y &&
                       pending.slot == upload.slot;
            });
        if (alreadyQueued) {
            continue;
        }
        VirtualTexturePageUpload copy = upload;
        copy.data.resize(size);
        gpu.pendingUploads.push_back(std::move(copy));
    }
}

void VirtualTextureCache::applyPendingUploads(gfx::ResourceManager& resources,
                                              const VirtualTexture& texture, GpuTexture& gpu) {
    const std::uint64_t byteBudget = texture.uploadBudgetBytes;
    const std::uint32_t countBudget = texture.uploadsPerFrame;
    std::uint64_t stageBytes = 0;
    std::uint32_t stageCount = 0;
    std::size_t index = 0;
    while (index < gpu.pendingUploads.size()) {
        VirtualTexturePageUpload& upload = gpu.pendingUploads[index];
        if (pageTableSlot(texture, upload) != upload.slot) {
            // The service reassigned or evicted this slot before we applied it.
            gpu.pendingUploads.erase(gpu.pendingUploads.begin() +
                                     static_cast<std::ptrdiff_t>(index));
            ++m_stats.droppedPageUploads;
            continue;
        }
        const VirtualTextureLayer& layer = texture.layers[upload.layer];
        const std::uint32_t size = pageBytes(layer.format, gpu.physicalWidth, gpu.physicalHeight);
        if (upload.data.size() < size) {
            gpu.pendingUploads.erase(gpu.pendingUploads.begin() +
                                     static_cast<std::ptrdiff_t>(index));
            ++m_stats.droppedPageUploads;
            continue;
        }
        const bool byteLimited = byteBudget != 0 && stageBytes + size > byteBudget;
        const bool countLimited = countBudget != 0 && stageCount >= countBudget;
        if ((byteLimited || countLimited) && stageCount > 0) {
            ++m_stats.budgetLimitedUploads;
            break;
        }
        if (byteBudget != 0 && size > byteBudget && stageCount > 0) {
            ++m_stats.budgetLimitedUploads;
            break;
        }
        if (!resources.updateTexture(gpu.physical[upload.layer], upload.data.data(), size,
                                      static_cast<std::uint16_t>(gpu.physicalWidth),
                                      static_cast<std::uint16_t>(gpu.physicalHeight),
                                      uploadPitch(layer.format, gpu.physicalWidth),
                                      static_cast<std::uint16_t>(upload.slot), 0, 0, 0)) {
            // Keep the data queued; the page table entry is masked below until
            // the upload succeeds.
            break;
        }
        ++m_stats.pageUploads;
        m_stats.pageUploadBytes += size;
        stageBytes += size;
        ++stageCount;
        gpu.pendingUploads.erase(gpu.pendingUploads.begin() +
                                 static_cast<std::ptrdiff_t>(index));
    }
    m_stats.stageUploads += stageCount;
    m_stats.stageUploadBytes += stageBytes;
    m_stats.deferredPageUploads += static_cast<std::uint32_t>(gpu.pendingUploads.size());
}

void VirtualTextureCache::uploadPageTable(gfx::ResourceManager& resources,
                                          const VirtualTexture& texture, GpuTexture& gpu) {
    const std::uint32_t layerCount = static_cast<std::uint32_t>(texture.layers.size());
    std::vector<std::uint8_t> table;
    for (std::uint32_t layer = 0; layer < layerCount; ++layer) {
        const VirtualTextureLayer& source = texture.layers[layer];
        table = source.pageTable;
        // Pages that are queued but not yet uploaded must not be visible as
        // resident; otherwise the shader would sample stale physical data.
        for (const VirtualTexturePageUpload& pending : gpu.pendingUploads) {
            if (pending.layer != layer) {
                continue;
            }
            std::size_t index = 0;
            if (pageTableIndex(texture, pending, index) && index < table.size()) {
                table[index] = 255;
            }
        }
        std::size_t offset = 0;
        for (std::uint32_t mip = 0; mip < texture.tableMips; ++mip) {
            const std::uint32_t width = std::max(1u, texture.tableWidth >> mip);
            const std::uint32_t height = std::max(1u, texture.tableHeight >> mip);
            const std::size_t count = static_cast<std::size_t>(width) * height;
            if (offset + count > table.size()) {
                break;
            }
            const std::uint16_t arrayLayer =
                static_cast<std::uint16_t>(layer * texture.tableMips + mip);
            if (resources.updateTexture(gpu.pageTable, table.data() + offset,
                                        static_cast<std::uint32_t>(count), static_cast<std::uint16_t>(width),
                                        static_cast<std::uint16_t>(height), static_cast<std::uint16_t>(width),
                                        arrayLayer, 0, 0, 0)) {
                ++m_stats.pageTableUploads;
            }
            offset += count;
        }
    }
}

bool VirtualTextureCache::sync(gfx::ResourceManager& resources, const RenderScene& scene, std::string* error) {
    const std::size_t count = scene.virtualTextures.size();
    if (m_textures.size() < count) {
        m_textures.resize(count);
        m_keys.resize(count);
    } else if (m_textures.size() > count) {
        for (std::size_t index = count; index < m_textures.size(); ++index) {
            GpuTexture& gpu = m_textures[index];
            if (gpu.pageTable.valid()) {
                resources.destroyTexture(gpu.pageTable);
            }
            for (gfx::TextureHandle physical : gpu.physical) {
                if (physical.valid()) {
                    resources.destroyTexture(physical);
                }
            }
        }
        m_textures.resize(count);
        m_keys.resize(count);
    }
    m_stats.textures = static_cast<std::uint32_t>(count);
    m_stats.stageUploads = 0;
    m_stats.stageUploadBytes = 0;
    m_stats.deferredPageUploads = 0;

    for (std::size_t index = 0; index < count; ++index) {
        const VirtualTexture& texture = scene.virtualTextures[index];
        Key key = makeKey(texture);
        GpuTexture& gpu = m_textures[index];
        if (!gpu.valid() || !(m_keys[index] == key)) {
            if (gpu.pageTable.valid()) {
                resources.destroyTexture(gpu.pageTable);
            }
            for (gfx::TextureHandle physical : gpu.physical) {
                if (physical.valid()) {
                    resources.destroyTexture(physical);
                }
            }
            gpu = {};
            if (!createTexture(resources, texture, gpu, error)) {
                return false;
            }
            m_keys[index] = std::move(key);
        }
        queueUploads(texture, gpu);
        applyPendingUploads(resources, texture, gpu);
        uploadPageTable(resources, texture, gpu);
    }
    return true;
}

void VirtualTextureCache::shutdown(gfx::ResourceManager& resources) {
    for (GpuTexture& gpu : m_textures) {
        if (gpu.pageTable.valid()) {
            resources.destroyTexture(gpu.pageTable);
        }
        for (gfx::TextureHandle physical : gpu.physical) {
            if (physical.valid()) {
                resources.destroyTexture(physical);
            }
        }
    }
    m_textures.clear();
    m_keys.clear();
    m_stats = {};
}

const VirtualTextureCache::GpuTexture* VirtualTextureCache::get(int index) const {
    if (index < 0 || static_cast<std::size_t>(index) >= m_textures.size()) {
        return nullptr;
    }
    const GpuTexture& gpu = m_textures[static_cast<std::size_t>(index)];
    return gpu.valid() ? &gpu : nullptr;
}

} // namespace hbg::render
