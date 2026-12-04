#pragma once

#include "asset/material.h"
#include "asset/texture_loader.h"
#include "gfx/encoder.h"
#include "gfx/resource_manager.h"
#include "gfx/texture.h"
#include "render/scene/render_scene.h"
#include "render/shadergraph/sgb_asset.h"
#include "render/shadergraph/virtual_texture_cache.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace hbg::render::graph {

class GraphUniformCache {
  public:
    bool init(gfx::ResourceManager& resources);
    void shutdown(gfx::ResourceManager& resources);
    gfx::UniformHandle uniform(std::string_view name, gfx::UniformType type,
                               uint16_t count = 1);

  private:
    struct Entry {
        gfx::UniformHandle handle;
        gfx::UniformType type = gfx::UniformType::Vec4;
        uint16_t count = 1;
    };

    gfx::ResourceManager* m_resources = nullptr;
    std::unordered_map<std::string, Entry> m_uniforms;
};

uint64_t graphVariantKey(const Asset& asset, const asset::Material& material);
Vec4 graphTextureTransform(const PropertyDesc& property, const asset::Material& material);

struct GraphBindingFallbacks {
    gfx::TextureHandle white;
    gfx::TextureHandle black;
    gfx::TextureHandle textureBlack;
    gfx::TextureHandle grey;
    gfx::TextureHandle normal;
    gfx::TextureHandle linearGrey;
    gfx::TextureHandle red;
    gfx::TextureHandle whiteArray;
    gfx::TextureHandle white3D;
    gfx::TextureHandle whiteCube;
};

class GraphBinding {
  public:
    bool init(gfx::ResourceManager& resources, GraphUniformCache& uniforms, const Asset& asset,
              const asset::Material& material, const RenderScene& scene, const GraphBindingFallbacks& fallbacks,
              std::string* error = nullptr, uint32_t virtualTextureFeedbackId = 0);
    void destroy(gfx::ResourceManager& resources);
    void bind(gfx::Encoder& encoder) const;
    void setGlobalMipBias(float bias) { m_globalMipBias = bias; }
    bool requestVirtualTexturePage(uint32_t stack, uint32_t pageX, uint32_t pageY, uint32_t mip);
    bool flushVirtualTexturePages();
    uint32_t virtualTextureFeedbackId() const { return m_virtualTextureFeedbackId; }
    bool hasVirtualTexture() const { return m_virtualTexture.valid(); }
    uint32_t virtualTextureResidentPages() const { return m_virtualTexture.residentPageCount(); }
    uint32_t virtualTextureCapacity() const { return m_virtualTexture.pageCapacity(); }
    uint32_t virtualTextureStackCapacity() const { return m_virtualTexture.stackCapacity(); }
    uint32_t virtualTextureLayerCount() const { return m_virtualTexture.layerCount(); }
    uint32_t virtualTextureMipCount() const { return m_virtualTexture.mipCount(); }
    uint32_t virtualTextureEvictions() const { return m_virtualTexture.evictionCount(); }

    bool valid() const { return m_valid; }
    uint64_t variantKey() const { return m_variantKey; }
    bool variantMissing() const { return m_variantMissing; }

  private:
    struct ValueBinding {
        PropertyKind kind = PropertyKind::Other;
        gfx::UniformHandle uniform;
        Vec4 vector{};
        Mat4 matrix = Mat4::identity();
    };

    struct TextureBinding {
        gfx::UniformHandle sampler;
        gfx::UniformHandle texelSize;
        gfx::UniformHandle scaleTranslate;
        gfx::UniformHandle hdrDecode;
        gfx::UniformHandle lutParams;
        gfx::TextureHandle texture;
        uint8_t stage = 0;
        uint32_t samplerFlags = 0;
        Vec4 texelSizeValue{1.0f, 1.0f, 1.0f, 1.0f};
        Vec4 scaleTranslateValue{1.0f, 1.0f, 0.0f, 0.0f};
        Vec4 hdrDecodeValue{1.0f, 1.0f, 0.0f, 0.0f};
        Vec4 lutParamsValue{0.0f, 0.0f, 0.0f, 0.0f};
    };

    gfx::ResourceManager* m_resources = nullptr;
    gfx::UniformHandle m_globalMipBiasUniform;
    gfx::UniformHandle m_vtPageTableSampler;
    gfx::UniformHandle m_vtPhysicalSampler;
    gfx::UniformHandle m_vtPageTableSizeUniform;
    gfx::UniformHandle m_vtCacheSizeUniform;
    gfx::UniformHandle m_vtLayerPageSizesUniform;
    gfx::UniformHandle m_vtLayerStacksUniform;
    gfx::UniformHandle m_vtFeedbackIdUniform;
    float m_globalMipBias = 0.0f;
    uint32_t m_virtualTextureFeedbackId = 0;
    std::vector<ValueBinding> m_values;
    std::vector<TextureBinding> m_textures;
    std::vector<const asset::ImageAsset*> m_textureSources;
    std::vector<uint16_t> m_virtualTextureStackMasks;
    std::vector<gfx::TextureHandle> m_ownedTextures;
    VirtualTextureCache m_virtualTexture;
    uint64_t m_variantKey = 0;
    bool m_variantMissing = false;
    bool m_valid = false;
};

} // namespace hbg::render::graph
