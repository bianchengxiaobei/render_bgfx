#pragma once

#include "asset/texture_loader.h"
#include "core/log.h"
#include "core/math.h"
#include "gfx/resource_manager.h"
#include "gfx/texture.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace hbg::render::graph {

class VirtualTextureCache {
  public:
    static constexpr uint32_t kPageSize = 128;
    static constexpr uint32_t kPageBorder = 1;
    static constexpr uint32_t kPageStorageSize = kPageSize + kPageBorder * 2u;
    static constexpr uint32_t kMaxPages = 4096;
    static constexpr uint32_t kMaxPagesPerAxis = 256;
    static constexpr uint32_t kMaxLayers = 16;
    static constexpr uint32_t kMaxMips = 16;
    static constexpr uint32_t kPhysicalPageCapacity = 64;
    static constexpr uint32_t kPageKeyShift = 16;
    static constexpr uint8_t kMissingPageSlot = 255;

    bool init(gfx::ResourceManager& resources,
              const std::vector<const asset::ImageAsset*>& sources,
              std::string* error = nullptr) {
        return init(resources, sources, std::vector<uint16_t>{}, error);
    }

    bool init(gfx::ResourceManager& resources,
              const std::vector<const asset::ImageAsset*>& sources,
              const std::vector<uint16_t>& stackMasks,
              std::string* error = nullptr) {
        return initInternal(&resources, sources, stackMasks, error);
    }

    bool initCpu(const std::vector<const asset::ImageAsset*>& sources,
                 const std::vector<uint16_t>& stackMasks,
                 std::string* error = nullptr) {
        return initInternal(nullptr, sources, stackMasks, error);
    }

    bool initInternal(gfx::ResourceManager* resources,
                      const std::vector<const asset::ImageAsset*>& sources,
                      const std::vector<uint16_t>& stackMasks,
                      std::string* error) {
        if (resources != nullptr) {
            destroy(*resources);
        } else {
            destroyCpu();
        }
        m_pageTableSize = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        if (sources.empty() || sources.size() > kMaxLayers) {
            setError(error, "virtual texture cache requires 1-16 texture layers");
            return false;
        }

        uint32_t maxPagesX = 1;
        uint32_t maxPagesY = 1;
        for (const asset::ImageAsset* source : sources) {
            if (!usableSource(source)) {
                continue;
            }
            maxPagesX = std::max(maxPagesX, pageCount(source->width));
            maxPagesY = std::max(maxPagesY, pageCount(source->height));
        }
        if (maxPagesX > kMaxPagesPerAxis || maxPagesY > kMaxPagesPerAxis) {
            setError(error, "virtual texture cache exceeds the page axis limit");
            return false;
        }
        if (static_cast<uint64_t>(maxPagesX) * maxPagesY > kMaxPages) {
            setError(error, "virtual texture cache exceeds the page limit");
            return false;
        }

        m_mipCount = mipCountForPages(maxPagesX, maxPagesY);
        if (m_mipCount > kMaxMips) {
            setError(error, "virtual texture cache exceeds the mip limit");
            return false;
        }
        m_mipPagesX.resize(m_mipCount);
        m_mipPagesY.resize(m_mipCount);
        for (uint32_t mip = 0; mip < m_mipCount; ++mip) {
            m_mipPagesX[mip] = mipPageCount(maxPagesX, mip);
            m_mipPagesY[mip] = mipPageCount(maxPagesY, mip);
        }

        uint32_t totalMipPages = 0;
        for (uint32_t mip = 0; mip < m_mipCount; ++mip) {
            totalMipPages += m_mipPagesX[mip] * m_mipPagesY[mip];
        }
        m_capacity = std::min(kPhysicalPageCapacity, totalMipPages + 1u);
        m_capacity = std::max(m_capacity, 2u);
        m_cachePagesX = std::max(1u, std::min(maxPagesX, 8u));
        m_cachePagesY = (m_capacity + m_cachePagesX - 1u) / m_cachePagesX;
        m_cacheWidth = m_cachePagesX * kPageStorageSize;
        m_cacheHeight = m_cachePagesY * kPageStorageSize;
        m_maxPagesX = maxPagesX;
        m_maxPagesY = maxPagesY;
        m_layerCount = static_cast<uint32_t>(sources.size());
        m_age = 0;
        m_requestCount = 0;
        m_evictionCount = 0;

        if (static_cast<uint64_t>(m_layerCount) * m_mipCount >
            std::numeric_limits<uint16_t>::max()) {
            setError(error, "virtual texture page table has too many layers");
            return false;
        }
        if (!setupStackLayout(stackMasks, error)) {
            return false;
        }

        const uint64_t physicalBytes =
            static_cast<uint64_t>(m_cacheWidth) * m_cacheHeight * 4u * m_layerCount;
        if (m_cacheWidth > std::numeric_limits<uint16_t>::max() ||
            m_cacheHeight > std::numeric_limits<uint16_t>::max() ||
            physicalBytes > 256ull * 1024ull * 1024ull ||
            physicalBytes > std::numeric_limits<uint32_t>::max()) {
            setError(error, "virtual texture physical cache is too large");
            return false;
        }

        m_layers.resize(m_layerCount);
        m_slotOwner.assign(static_cast<std::size_t>(m_layerCount) * m_capacity, -1);
        m_slotAge.assign(static_cast<std::size_t>(m_layerCount) * m_capacity, 0u);
        m_physicalDirty.assign(static_cast<std::size_t>(m_layerCount) * m_capacity, 0u);
        for (uint32_t layer = 0; layer < m_layerCount; ++layer) {
            Layer& state = m_layers[layer];
            state.source = sources[layer];
            state.mips.resize(m_mipCount);
            if (usableSource(state.source)) {
                state.mips[0].name = state.source->name;
                state.mips[0].width = state.source->width;
                state.mips[0].height = state.source->height;
                state.mips[0].format = state.source->format;
            }
            state.pagesX = usableSource(state.source) ? pageCount(state.source->width) : 1u;
            state.pagesY = usableSource(state.source) ? pageCount(state.source->height) : 1u;
            state.mipCount = mipCountForPages(state.pagesX, state.pagesY);
            state.resident.resize(state.mipCount);
            for (uint32_t mip = 0; mip < state.mipCount; ++mip) {
                state.resident[mip].assign(
                    static_cast<std::size_t>(mipPageCount(state.pagesX, mip)) *
                        mipPageCount(state.pagesY, mip),
                    -1);
            }
        }

        m_pageTable.assign(static_cast<std::size_t>(m_maxPagesX) * m_maxPagesY * m_layerCount *
                               m_mipCount,
                           kMissingPageSlot);
        m_physical.assign(static_cast<std::size_t>(physicalBytes), 255u);

        std::vector<bool> stackFull(m_stackCount, false);
        for (uint32_t layer = 0; layer < m_layerCount; ++layer) {
            Layer& state = m_layers[layer];
            const uint32_t stack = stackForLayer(layer);
            if (!usableSource(state.source) || stackFull[stack]) {
                continue;
            }
            for (uint32_t pageY = 0; pageY < state.pagesY && !stackFull[stack]; ++pageY) {
                for (uint32_t pageX = 0; pageX < state.pagesX; ++pageX) {
                    if (residentCountForStack(stack) >= m_stackCapacities[stack]) {
                        stackFull[stack] = true;
                        break;
                    }
                    const uint32_t slot = findFreeSlot(layer);
                    if (slot == 0u) {
                        break;
                    }
                    loadPage(layer, 0, pageY * state.pagesX + pageX, slot);
                }
            }
        }
        rebuildPageTable();

        if (resources != nullptr) {
            gfx::TextureDesc pageTableDesc;
            pageTableDesc.width = static_cast<uint16_t>(m_maxPagesX);
            pageTableDesc.height = static_cast<uint16_t>(m_maxPagesY);
            pageTableDesc.layers = static_cast<uint16_t>(m_layerCount * m_mipCount);
            pageTableDesc.format = gfx::TextureFormat::R8;
            pageTableDesc.data = m_pageTable.data();
            pageTableDesc.dataSize = static_cast<uint32_t>(m_pageTable.size());
            pageTableDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
            pageTableDesc.name = "graph.virtualTexture.pageTable";
            m_pageTableTexture = resources->createTexture(pageTableDesc);
            if (!m_pageTableTexture.valid()) {
                setError(error, "failed to create virtual texture page table");
                return false;
            }

            gfx::TextureDesc physicalDesc;
            physicalDesc.width = static_cast<uint16_t>(m_cacheWidth);
            physicalDesc.height = static_cast<uint16_t>(m_cacheHeight);
            physicalDesc.layers = static_cast<uint16_t>(m_layerCount);
            physicalDesc.format = gfx::TextureFormat::RGBA8;
            physicalDesc.data = m_physical.data();
            physicalDesc.dataSize = static_cast<uint32_t>(m_physical.size());
            physicalDesc.flags = BGFX_SAMPLER_UVW_CLAMP;
            physicalDesc.name = "graph.virtualTexture.physical";
            m_physicalTexture = resources->createTexture(physicalDesc);
            if (!m_physicalTexture.valid()) {
                destroy(*resources);
                setError(error, "failed to create virtual texture physical cache");
                return false;
            }
        }
        m_pageTableDirty = false;
        std::fill(m_physicalDirty.begin(), m_physicalDirty.end(), static_cast<uint8_t>(0u));

        m_pageTableSize =
            Vec4(static_cast<float>(m_maxPagesX), static_cast<float>(m_maxPagesY),
                 static_cast<float>(m_layerCount), static_cast<float>(m_mipCount - 1u));
        return true;
    }

    void destroy(gfx::ResourceManager& resources) {
        if (m_pageTableTexture.valid()) {
            resources.destroyTexture(m_pageTableTexture);
            m_pageTableTexture = {};
        }
        if (m_physicalTexture.valid()) {
            resources.destroyTexture(m_physicalTexture);
            m_physicalTexture = {};
        }
        destroyCpu();
    }

    void destroyCpu() {
        m_layers.clear();
        m_pageTable.clear();
        m_physical.clear();
        m_slotOwner.clear();
        m_slotAge.clear();
        m_physicalDirty.clear();
        m_pageTableDirty = false;
        m_pageTableSize = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        m_capacity = 0;
        m_cachePagesX = 0;
        m_cachePagesY = 0;
        m_cacheWidth = 0;
        m_cacheHeight = 0;
        m_maxPagesX = 0;
        m_maxPagesY = 0;
        m_mipPagesX.clear();
        m_mipPagesY.clear();
        m_mipCount = 0;
        m_layerCount = 0;
        m_layerStacks.clear();
        m_stackCapacities.clear();
        m_stackCount = 0;
        m_age = 0;
        m_requestCount = 0;
        m_evictionCount = 0;
    }

    bool requestPage(gfx::ResourceManager&, uint32_t layer, uint32_t pageX, uint32_t pageY,
                     uint32_t mip) {
        return requestPage(layer, pageX, pageY, mip);
    }

    bool requestPage(uint32_t layer, uint32_t pageX, uint32_t pageY, uint32_t mip) {
        if (m_layerCount == 0u || layer >= m_layerCount) {
            return false;
        }

        Layer& state = m_layers[layer];
        if (!usableSource(state.source) || mip >= state.mipCount) {
            return false;
        }
        if (mip > 0u) {
            ensureSourceMip(state, mip);
            if (state.mips[mip].pixels.empty()) {
                return false;
            }
        }
        const uint32_t pagesX = mipPageCount(state.pagesX, mip);
        const uint32_t pagesY = mipPageCount(state.pagesY, mip);
        const uint32_t sourcePageX = pageX % pagesX;
        const uint32_t sourcePageY = pageY % pagesY;
        const uint32_t pageIndex = sourcePageY * pagesX + sourcePageX;
        if (pageIndex >= state.resident[mip].size()) {
            return false;
        }
        ++m_requestCount;
        int slot = state.resident[mip][pageIndex];
        if (slot >= 0) {
            m_slotAge[static_cast<std::size_t>(layer) * m_capacity + static_cast<std::size_t>(slot)] =
                ++m_age;
            return true;
        }

        slot = findFreeSlot(layer);
        if (slot == 0u) {
            slot = evictSlot(layer);
        }
        if (slot == 0u) {
            return false;
        }
        const uint32_t stack = stackForLayer(layer);
        while (residentCountForStack(stack) >= m_stackCapacities[stack]) {
            if (!evictOldestInStack(stack)) {
                return false;
            }
        }
        loadPage(layer, mip, pageIndex, slot);
        m_pageTableDirty = true;
        return true;
    }

    bool requestPageWithNextMip(gfx::ResourceManager&, uint32_t layer, uint32_t pageX,
                                uint32_t pageY, uint32_t mip) {
        return requestPageWithNextMip(layer, pageX, pageY, mip);
    }

    bool requestPageWithNextMip(uint32_t layer, uint32_t pageX, uint32_t pageY,
                                uint32_t mip) {
        bool requested = requestPage(layer, pageX, pageY, mip);
        if (layer >= m_layerCount) {
            return requested;
        }
        const Layer& state = m_layers[layer];
        if (mip + 1u >= state.mipCount) {
            return requested;
        }

        const uint32_t pagesX = mipPageCount(state.pagesX, mip);
        const uint32_t pagesY = mipPageCount(state.pagesY, mip);
        const uint32_t nextPagesX = mipPageCount(state.pagesX, mip + 1u);
        const uint32_t nextPagesY = mipPageCount(state.pagesY, mip + 1u);
        const uint32_t sourcePageX = pageX % pagesX;
        const uint32_t sourcePageY = pageY % pagesY;
        uint32_t nextX0 = 0;
        uint32_t nextX1 = 0;
        uint32_t nextY0 = 0;
        uint32_t nextY1 = 0;
        nextMipPageRange(sourcePageX, pagesX, nextPagesX, nextX0, nextX1);
        nextMipPageRange(sourcePageY, pagesY, nextPagesY, nextY0, nextY1);
        for (uint32_t nextY = nextY0; nextY <= nextY1; ++nextY) {
            for (uint32_t nextX = nextX0; nextX <= nextX1; ++nextX) {
                requested = requestPage(layer, nextX, nextY, mip + 1u) || requested;
            }
        }
        return requested;
    }

    bool flush(gfx::ResourceManager& resources) {
        if (!valid()) {
            return false;
        }
        if (m_pageTableDirty) {
            rebuildPageTable();
            resources.destroyTexture(m_pageTableTexture);
            gfx::TextureDesc pageTableDesc;
            pageTableDesc.width = static_cast<uint16_t>(m_maxPagesX);
            pageTableDesc.height = static_cast<uint16_t>(m_maxPagesY);
            pageTableDesc.layers = static_cast<uint16_t>(m_layerCount * m_mipCount);
            pageTableDesc.format = gfx::TextureFormat::R8;
            pageTableDesc.data = m_pageTable.data();
            pageTableDesc.dataSize = static_cast<uint32_t>(m_pageTable.size());
            pageTableDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
            pageTableDesc.name = "graph.virtualTexture.pageTable";
            m_pageTableTexture = resources.createTexture(pageTableDesc);
            if (!m_pageTableTexture.valid()) {
                HBG_LOGW("virtual texture cache: failed to recreate the page table");
                return false;
            }
            m_pageTableDirty = false;
        }

        const bool physicalDirty =
            std::any_of(m_physicalDirty.begin(), m_physicalDirty.end(),
                        [](uint8_t value) { return value != 0u; });
        if (physicalDirty) {
            resources.destroyTexture(m_physicalTexture);
            gfx::TextureDesc physicalDesc;
            physicalDesc.width = static_cast<uint16_t>(m_cacheWidth);
            physicalDesc.height = static_cast<uint16_t>(m_cacheHeight);
            physicalDesc.layers = static_cast<uint16_t>(m_layerCount);
            physicalDesc.format = gfx::TextureFormat::RGBA8;
            physicalDesc.data = m_physical.data();
            physicalDesc.dataSize = static_cast<uint32_t>(m_physical.size());
            physicalDesc.flags = BGFX_SAMPLER_UVW_CLAMP;
            physicalDesc.name = "graph.virtualTexture.physical";
            m_physicalTexture = resources.createTexture(physicalDesc);
            if (!m_physicalTexture.valid()) {
                HBG_LOGW("virtual texture cache: failed to recreate the physical cache");
                return false;
            }
            std::fill(m_physicalDirty.begin(), m_physicalDirty.end(),
                      static_cast<uint8_t>(0u));
        }
        return true;
    }

    bool valid() const { return m_pageTableTexture.valid() && m_physicalTexture.valid(); }
    gfx::TextureHandle pageTable() const { return m_pageTableTexture; }
    gfx::TextureHandle physical() const { return m_physicalTexture; }
    Vec4 pageTableSize() const { return m_pageTableSize; }
    Vec4 layerPageSize(uint32_t layer) const {
        if (layer >= m_layers.size()) {
            return Vec4(1.0f, 1.0f, static_cast<float>(m_layerCount), 0.0f);
        }
        const Layer& state = m_layers[layer];
        return Vec4(static_cast<float>(state.pagesX), static_cast<float>(state.pagesY),
                    static_cast<float>(m_layerCount),
                    static_cast<float>(state.mipCount > 0u ? state.mipCount - 1u : 0u));
    }
    Vec4 cacheParams() const {
        return Vec4(static_cast<float>(m_cachePagesX), static_cast<float>(m_cachePagesY),
                    static_cast<float>(m_cacheWidth), static_cast<float>(m_cacheHeight));
    }
    uint32_t residentPageCount() const {
        uint32_t count = 0;
        for (const Layer& layer : m_layers) {
            for (const std::vector<int>& resident : layer.resident) {
                for (int slot : resident) {
                    count += slot >= 0 ? 1u : 0u;
                }
            }
        }
        return count;
    }
    uint32_t stackResidentPageCount(uint32_t stack) const {
        return residentCountForStack(stack);
    }
    uint32_t pageCapacity() const { return m_capacity; }
    uint32_t stackCapacity() const { return m_stackCount * kPhysicalPageCapacity; }
    uint32_t layerCount() const { return m_layerCount; }
    uint32_t mipCount() const { return m_mipCount; }

    static uint32_t mipPageCount(uint32_t pages, uint32_t mip) {
        pages = std::max(1u, pages);
        while (mip-- > 0u) {
            pages = halvePageCount(pages);
        }
        return pages;
    }

    static uint32_t mipCountForPages(uint32_t pagesX, uint32_t pagesY) {
        uint32_t pages = std::max(1u, std::max(pagesX, pagesY));
        uint32_t count = 1;
        while (pages > 1u) {
            pages = halvePageCount(pages);
            ++count;
        }
        return count;
    }

    static void nextMipPageRange(uint32_t page, uint32_t pages, uint32_t nextPages,
                                 uint32_t& first, uint32_t& last) {
        pages = std::max(1u, pages);
        nextPages = std::max(1u, nextPages);
        page = std::min(page, pages - 1u);
        first = static_cast<uint32_t>(static_cast<uint64_t>(page) * nextPages / pages);
        last = static_cast<uint32_t>(
            (static_cast<uint64_t>(page + 1u) * nextPages - 1u) / pages);
        last = std::min(last, nextPages - 1u);
    }

    static bool pageTableSupported(uint32_t pagesX, uint32_t pagesY) {
        return pagesX > 0u && pagesY > 0u && pagesX <= kMaxPagesPerAxis &&
               pagesY <= kMaxPagesPerAxis &&
               static_cast<uint64_t>(pagesX) * pagesY <= kMaxPages;
    }

    static std::vector<asset::ImageAsset> buildSourceMipChain(const asset::ImageAsset& source,
                                                              uint32_t mipCount) {
        std::vector<asset::ImageAsset> mips(mipCount);
        if (mipCount == 0u || source.width == 0u || source.height == 0u ||
            source.pixels.empty()) {
            return mips;
        }
        mips[0].name = source.name;
        mips[0].width = source.width;
        mips[0].height = source.height;
        mips[0].format = source.format;

        const uint8_t* previousPixels = source.pixels.data();
        uint32_t width = source.width;
        uint32_t height = source.height;
        for (uint32_t mip = 1; mip < mipCount; ++mip) {
            const uint32_t nextWidth = std::max(1u, width / 2u);
            const uint32_t nextHeight = std::max(1u, height / 2u);
            asset::ImageAsset& destination = mips[mip];
            destination.name = source.name;
            destination.width = nextWidth;
            destination.height = nextHeight;
            destination.format = source.format;
            destination.pixels.assign(static_cast<std::size_t>(nextWidth) * nextHeight * 4u, 0u);
            for (uint32_t y = 0; y < nextHeight; ++y) {
                for (uint32_t x = 0; x < nextWidth; ++x) {
                    const uint32_t sourceX0 = std::min(width - 1u, x * 2u);
                    const uint32_t sourceX1 = std::min(width - 1u, x * 2u + 1u);
                    const uint32_t sourceY0 = std::min(height - 1u, y * 2u);
                    const uint32_t sourceY1 = std::min(height - 1u, y * 2u + 1u);
                    const std::size_t sourceOffsets[4] = {
                        (static_cast<std::size_t>(sourceY0) * width + sourceX0) * 4u,
                        (static_cast<std::size_t>(sourceY0) * width + sourceX1) * 4u,
                        (static_cast<std::size_t>(sourceY1) * width + sourceX0) * 4u,
                        (static_cast<std::size_t>(sourceY1) * width + sourceX1) * 4u,
                    };
                    uint8_t* pixel =
                        &destination.pixels[(static_cast<std::size_t>(y) * nextWidth + x) * 4u];
                    for (uint32_t channel = 0; channel < 4u; ++channel) {
                        uint32_t sum = 0u;
                        for (std::size_t sample = 0; sample < 4u; ++sample) {
                            sum += previousPixels[sourceOffsets[sample] + channel];
                        }
                        pixel[channel] = static_cast<uint8_t>((sum + 2u) / 4u);
                    }
                }
            }
            previousPixels = destination.pixels.data();
            width = nextWidth;
            height = nextHeight;
        }
        return mips;
    }

    uint32_t requestCount() const { return m_requestCount; }
    uint32_t evictionCount() const { return m_evictionCount; }

  private:
    struct Layer {
        const asset::ImageAsset* source = nullptr;
        std::vector<asset::ImageAsset> mips;
        std::vector<std::vector<int>> resident;
        uint32_t pagesX = 1;
        uint32_t pagesY = 1;
        uint32_t mipCount = 1;
    };

    static bool usableSource(const asset::ImageAsset* image) {
        return image != nullptr && image->format == gfx::TextureFormat::RGBA8 &&
               image->width > 0u && image->height > 0u &&
               image->pixels.size() >= static_cast<std::size_t>(image->width) * image->height * 4u;
    }

    static uint32_t pageCount(uint32_t size) {
        return std::max(1u, (size + kPageSize - 1u) / kPageSize);
    }

    static uint32_t halvePageCount(uint32_t pages) {
        return std::max(1u, (pages + 1u) / 2u);
    }

    uint32_t findFreeSlot(uint32_t layer) const {
        for (uint32_t slot = 1; slot < m_capacity; ++slot) {
            if (m_slotOwner[static_cast<std::size_t>(layer) * m_capacity + slot] < 0) {
                return slot;
            }
        }
        return 0;
    }


    void releaseSlot(uint32_t layer, uint32_t slot) {
        Layer& state = m_layers[layer];
        const int owner = m_slotOwner[static_cast<std::size_t>(layer) * m_capacity + slot];
        if (owner >= 0) {
            const uint32_t mip = static_cast<uint32_t>(owner) >> kPageKeyShift;
            const uint32_t pageIndex = static_cast<uint32_t>(owner) & 0xffffu;
            if (mip < state.resident.size() && pageIndex < state.resident[mip].size()) {
                state.resident[mip][pageIndex] = -1;
            }
        }
        m_slotOwner[static_cast<std::size_t>(layer) * m_capacity + slot] = -1;
        ++m_evictionCount;
        m_pageTableDirty = true;
    }

    uint32_t evictSlot(uint32_t layer) {
        uint32_t best = 0;
        uint32_t bestAge = std::numeric_limits<uint32_t>::max();
        for (uint32_t slot = 1; slot < m_capacity; ++slot) {
            const std::size_t index = static_cast<std::size_t>(layer) * m_capacity + slot;
            if (m_slotOwner[index] < 0) {
                continue;
            }
            if (m_slotAge[index] < bestAge) {
                bestAge = m_slotAge[index];
                best = slot;
            }
        }
        if (best == 0u) {
            return 0;
        }
        releaseSlot(layer, best);
        return best;
    }

    bool evictOldestInStack(uint32_t stack) {
        uint32_t bestLayer = 0;
        uint32_t bestSlot = 0;
        uint32_t bestAge = std::numeric_limits<uint32_t>::max();
        for (uint32_t layer = 0; layer < m_layerCount; ++layer) {
            if (stackForLayer(layer) != stack) {
                continue;
            }
            for (uint32_t slot = 1; slot < m_capacity; ++slot) {
                const std::size_t index =
                    static_cast<std::size_t>(layer) * m_capacity + slot;
                if (m_slotOwner[index] < 0) {
                    continue;
                }
                if (m_slotAge[index] < bestAge) {
                    bestAge = m_slotAge[index];
                    bestLayer = layer;
                    bestSlot = slot;
                }
            }
        }
        if (bestSlot == 0u) {
            return false;
        }
        releaseSlot(bestLayer, bestSlot);
        return true;
    }

    uint32_t residentCountForStack(uint32_t stack) const {
        uint32_t count = 0;
        for (uint32_t layer = 0; layer < m_layerCount; ++layer) {
            if (stackForLayer(layer) != stack) {
                continue;
            }
            for (const std::vector<int>& resident : m_layers[layer].resident) {
                for (int slot : resident) {
                    count += slot >= 0 ? 1u : 0u;
                }
            }
        }
        return count;
    }

    uint32_t stackForLayer(uint32_t layer) const {
        return layer < m_layerStacks.size() ? m_layerStacks[layer] : 0u;
    }

    bool setupStackLayout(const std::vector<uint16_t>& masks, std::string* error) {
        std::vector<uint16_t> active;
        for (uint16_t mask : masks) {
            if (mask != 0u) {
                active.push_back(mask);
            }
        }
        if (active.empty()) {
            active.push_back(static_cast<uint16_t>(
                m_layerCount >= 16u ? 0xffffu : ((1u << m_layerCount) - 1u)));
        }
        m_layerStacks.assign(m_layerCount, 0u);
        m_stackCapacities.assign(active.size(), kPhysicalPageCapacity);
        m_stackCount = static_cast<uint32_t>(active.size());
        std::vector<bool> assigned(m_layerCount, false);
        for (uint32_t stack = 0; stack < m_stackCount; ++stack) {
            const uint16_t mask = active[stack];
            for (uint32_t layer = 0; layer < m_layerCount; ++layer) {
                if ((mask & (1u << layer)) == 0u || assigned[layer]) {
                    continue;
                }
                m_layerStacks[layer] = stack;
                assigned[layer] = true;
            }
        }
        for (uint32_t layer = 0; layer < m_layerCount; ++layer) {
            if (!assigned[layer]) {
                m_layerStacks[layer] = 0u;
            }
        }
        if (m_stackCount == 0u) {
            setError(error, "virtual texture stack layout is empty");
            return false;
        }
        return true;
    }

    void ensureSourceMip(Layer& state, uint32_t mip) {
        if (mip == 0u || mip >= state.mips.size() || !usableSource(state.source) ||
            !state.mips[mip].pixels.empty()) {
            return;
        }
        if (mip > 1u) {
            ensureSourceMip(state, mip - 1u);
        }
        const asset::ImageAsset* previous = mip == 1u ? state.source : &state.mips[mip - 1u];
        if (previous->pixels.empty() || previous->width == 0u || previous->height == 0u) {
            return;
        }
        const uint32_t width = previous->width;
        const uint32_t height = previous->height;
        const uint32_t nextWidth = std::max(1u, width / 2u);
        const uint32_t nextHeight = std::max(1u, height / 2u);
        asset::ImageAsset& destination = state.mips[mip];
        destination.name = state.source->name;
        destination.width = nextWidth;
        destination.height = nextHeight;
        destination.format = state.source->format;
        destination.pixels.assign(static_cast<std::size_t>(nextWidth) * nextHeight * 4u, 0u);
        for (uint32_t y = 0; y < nextHeight; ++y) {
            for (uint32_t x = 0; x < nextWidth; ++x) {
                const uint32_t sourceX0 = std::min(width - 1u, x * 2u);
                const uint32_t sourceX1 = std::min(width - 1u, x * 2u + 1u);
                const uint32_t sourceY0 = std::min(height - 1u, y * 2u);
                const uint32_t sourceY1 = std::min(height - 1u, y * 2u + 1u);
                const std::size_t sourceOffsets[4] = {
                    (static_cast<std::size_t>(sourceY0) * width + sourceX0) * 4u,
                    (static_cast<std::size_t>(sourceY0) * width + sourceX1) * 4u,
                    (static_cast<std::size_t>(sourceY1) * width + sourceX0) * 4u,
                    (static_cast<std::size_t>(sourceY1) * width + sourceX1) * 4u,
                };
                uint8_t* pixel =
                    &destination.pixels[(static_cast<std::size_t>(y) * nextWidth + x) * 4u];
                for (uint32_t channel = 0; channel < 4u; ++channel) {
                    uint32_t sum = 0u;
                    for (std::size_t sample = 0; sample < 4u; ++sample) {
                        sum += previous->pixels[sourceOffsets[sample] + channel];
                    }
                    pixel[channel] = static_cast<uint8_t>((sum + 2u) / 4u);
                }
            }
        }
    }

    void loadPage(uint32_t layer, uint32_t mip, uint32_t pageIndex, uint32_t slot) {
        Layer& state = m_layers[layer];
        state.resident[mip][pageIndex] = static_cast<int>(slot);
        m_slotOwner[static_cast<std::size_t>(layer) * m_capacity + slot] =
            static_cast<int>((mip << kPageKeyShift) | pageIndex);
        m_slotAge[static_cast<std::size_t>(layer) * m_capacity + slot] = ++m_age;
        copySourcePage(layer, mip, pageIndex, slot);
        m_physicalDirty[static_cast<std::size_t>(layer) * m_capacity + slot] = 1u;
    }

    void copySourcePage(uint32_t layer, uint32_t mip, uint32_t pageIndex, uint32_t slot) {
        const Layer& state = m_layers[layer];
        const asset::ImageAsset* source = state.source;
        if (!usableSource(source)) {
            return;
        }
        if (mip >= state.mipCount) {
            return;
        }
        const asset::ImageAsset* sourceMip = &state.mips[mip];
        const uint8_t* sourcePixels =
            mip == 0u ? source->pixels.data() : sourceMip->pixels.data();
        const uint32_t sourceWidth = mip == 0u ? source->width : sourceMip->width;
        const uint32_t sourceHeight = mip == 0u ? source->height : sourceMip->height;
        if (sourcePixels == nullptr || sourceWidth == 0u || sourceHeight == 0u) {
            return;
        }
        const uint32_t pagesX = mipPageCount(state.pagesX, mip);
        const uint32_t pagesY = mipPageCount(state.pagesY, mip);
        const uint32_t sourcePageX = pageIndex % pagesX;
        const uint32_t sourcePageY = pageIndex / pagesX;
        const uint32_t slotX = slot % m_cachePagesX;
        const uint32_t slotY = slot / m_cachePagesX;
        const int64_t virtualWidth = static_cast<int64_t>(pagesX) * kPageSize;
        const int64_t virtualHeight = static_cast<int64_t>(pagesY) * kPageSize;
        for (uint32_t y = 0; y < kPageStorageSize; ++y) {
            const int64_t virtualY =
                static_cast<int64_t>(sourcePageY) * kPageSize + static_cast<int64_t>(y) -
                static_cast<int64_t>(kPageBorder);
            const int64_t clampedY = std::clamp<int64_t>(virtualY, 0, virtualHeight - 1);
            const uint32_t sourceY = std::min(
                sourceHeight - 1u,
                static_cast<uint32_t>(clampedY * sourceHeight / virtualHeight));
            for (uint32_t x = 0; x < kPageStorageSize; ++x) {
                const int64_t virtualX =
                    static_cast<int64_t>(sourcePageX) * kPageSize + static_cast<int64_t>(x) -
                    static_cast<int64_t>(kPageBorder);
                const int64_t clampedX = std::clamp<int64_t>(virtualX, 0, virtualWidth - 1);
                const uint32_t sourceX = std::min(
                    sourceWidth - 1u,
                    static_cast<uint32_t>(clampedX * sourceWidth / virtualWidth));
                const uint8_t* pixel =
                    &sourcePixels[(static_cast<std::size_t>(sourceY) * sourceWidth + sourceX) * 4u];
                const uint32_t cacheX = slotX * kPageStorageSize + x;
                const uint32_t cacheY = slotY * kPageStorageSize + y;
                uint8_t* destination =
                    &m_physical[((static_cast<std::size_t>(layer) * m_cacheHeight + cacheY) *
                                     m_cacheWidth +
                                 cacheX) *
                                 4u];
                destination[0] = pixel[0];
                destination[1] = pixel[1];
                destination[2] = pixel[2];
                destination[3] = pixel[3];
            }
        }
    }

    void rebuildPageTable() {
        for (uint32_t mip = 0; mip < m_mipCount; ++mip) {
            for (uint32_t layer = 0; layer < m_layerCount; ++layer) {
                const Layer& state = m_layers[layer];
                const bool mipValid =
                    mip < state.mipCount && mip < state.resident.size() &&
                    usableSource(state.source);
                const uint32_t pagesX =
                    mipValid ? mipPageCount(state.pagesX, mip) : 0u;
                const uint32_t pagesY =
                    mipValid ? mipPageCount(state.pagesY, mip) : 0u;
                const std::size_t tableLayer =
                    static_cast<std::size_t>(mip) * m_layerCount + layer;
                for (uint32_t pageY = 0; pageY < m_maxPagesY; ++pageY) {
                    for (uint32_t pageX = 0; pageX < m_maxPagesX; ++pageX) {
                        const std::size_t entryIndex =
                            (tableLayer * m_maxPagesY + pageY) * m_maxPagesX + pageX;
                        uint8_t* entry = &m_pageTable[entryIndex];
                        int slot = -1;
                        if (mipValid && pageX < pagesX && pageY < pagesY) {
                            const uint32_t sourcePageX = pageX % pagesX;
                            const uint32_t sourcePageY = pageY % pagesY;
                            slot = state.resident[mip][static_cast<std::size_t>(sourcePageY) *
                                                           pagesX +
                                                       sourcePageX];
                        }
                        *entry = slot >= 0 ? static_cast<uint8_t>(slot) : kMissingPageSlot;
                    }
                }
            }
        }
    }

    static void setError(std::string* error, std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
    }

    gfx::TextureHandle m_pageTableTexture;
    gfx::TextureHandle m_physicalTexture;
    Vec4 m_pageTableSize;
    std::vector<Layer> m_layers;
    std::vector<uint8_t> m_pageTable;
    std::vector<uint8_t> m_physical;
    std::vector<int> m_slotOwner;
    std::vector<uint32_t> m_slotAge;
    std::vector<uint8_t> m_physicalDirty;
    bool m_pageTableDirty = false;
    uint32_t m_capacity = 0;
    uint32_t m_cachePagesX = 0;
    uint32_t m_cachePagesY = 0;
    uint32_t m_cacheWidth = 0;
    uint32_t m_cacheHeight = 0;
    uint32_t m_maxPagesX = 0;
    uint32_t m_maxPagesY = 0;
    std::vector<uint32_t> m_mipPagesX;
    std::vector<uint32_t> m_mipPagesY;
    uint32_t m_mipCount = 0;
    uint32_t m_layerCount = 0;
    std::vector<uint32_t> m_layerStacks;
    std::vector<uint32_t> m_stackCapacities;
    uint32_t m_stackCount = 0;
    uint32_t m_age = 0;
    uint32_t m_requestCount = 0;
    uint32_t m_evictionCount = 0;
};

} // namespace hbg::render::graph
