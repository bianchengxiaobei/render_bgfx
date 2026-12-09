#include "app/vt_test.h"

#include "asset/material.h"
#include "asset/mesh.h"
#include "core/log.h"
#include "core/math.h"
#include "render/passes/forward_renderer.h"
#include "render/postprocess/post_process_profile.h"
#include "render/scene/render_scene.h"

#include <bimg/decode.h>
#include <bimg/encode.h>
#include <bx/allocator.h>
#include <bx/error.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>

namespace hbg {
namespace {

constexpr uint32_t kVirtualSize = 4096;
constexpr uint32_t kPageSize = 128;
constexpr uint32_t kApron = 4;
constexpr uint32_t kPageStorage = kPageSize + kApron * 2u;
constexpr uint32_t kTableWidth = kVirtualSize / kPageSize;
constexpr uint32_t kTableMips = 6;
constexpr uint32_t kContentSize = 512;
constexpr uint32_t kPreloadMipFirst = 3;
constexpr uint32_t kPreloadMipLast = 3;

std::uint32_t mipPages(std::uint32_t pages, std::uint32_t mip) {
    while (mip-- > 0u) {
        pages = std::max(1u, (pages + 1u) / 2u);
    }
    return pages;
}

void sampleContent(std::uint32_t x, std::uint32_t y, std::uint8_t* rgba, std::uint8_t* normal) {
    x = std::min(x, kContentSize - 1u);
    y = std::min(y, kContentSize - 1u);
    const float u = static_cast<float>(x) / static_cast<float>(kContentSize - 1u);
    const float v = static_cast<float>(y) / static_cast<float>(kContentSize - 1u);
    const bool checker = ((x / 32u) + (y / 32u)) % 2u == 0u;
    float r;
    float g;
    float b;
    if (u < 0.5f && v < 0.5f) {
        r = checker ? 0.95f : 0.35f;
        g = checker ? 0.25f : 0.85f;
        b = checker ? 0.20f : 0.15f;
    } else if (u >= 0.5f && v < 0.5f) {
        r = checker ? 0.20f : 0.85f;
        g = checker ? 0.85f : 0.25f;
        b = checker ? 0.95f : 0.30f;
    } else if (u < 0.5f && v >= 0.5f) {
        r = checker ? 0.95f : 0.30f;
        g = checker ? 0.95f : 0.55f;
        b = checker ? 0.20f : 0.95f;
    } else {
        r = checker ? 0.20f : 0.90f;
        g = checker ? 0.35f : 0.20f;
        b = checker ? 0.90f : 0.60f;
    }
    rgba[0] = static_cast<std::uint8_t>(r * 255.0f);
    rgba[1] = static_cast<std::uint8_t>(g * 255.0f);
    rgba[2] = static_cast<std::uint8_t>(b * 255.0f);
    rgba[3] = 255u;
    const float slopeX = std::sin(u * 24.0f) * 0.35f;
    const float slopeY = std::cos(v * 24.0f) * 0.35f;
    normal[0] = static_cast<std::uint8_t>((slopeX * 0.5f + 0.5f) * 255.0f);
    normal[1] = static_cast<std::uint8_t>((slopeY * 0.5f + 0.5f) * 255.0f);
    normal[2] = 255u;
    normal[3] = 255u;
}

bool buildVirtualTexture(render::VirtualTexture& texture) {
    texture.width = kVirtualSize;
    texture.height = kVirtualSize;
    texture.pageSize = kPageSize;
    texture.apron = kApron;
    texture.tableWidth = kTableWidth;
    texture.tableHeight = kTableWidth;
    texture.tableMips = kTableMips;
    texture.physicalSlots = 255;
    texture.layers.resize(2);
    texture.layers[0].format = render::VirtualTextureLayerFormat::Bc7;
    texture.layers[0].srgb = true;
    texture.layers[1].format = render::VirtualTextureLayerFormat::Bc5;
    texture.layers[1].srgb = false;

    std::size_t tableBytes = 0;
    for (std::uint32_t mip = 0; mip < kTableMips; ++mip) {
        tableBytes += static_cast<std::size_t>(mipPages(kTableWidth, mip)) *
                      mipPages(kTableWidth, mip);
    }
    for (render::VirtualTextureLayer& layer : texture.layers) {
        layer.pageTable.assign(tableBytes, 255u);
    }

    bx::DefaultAllocator allocator;
    bx::Error encodeError;
    std::uint32_t slot = 1u;
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(kPageStorage) * kPageStorage * 4u);
    std::vector<std::uint8_t> encoded(static_cast<std::size_t>(kPageStorage) * kPageStorage);
    std::uint32_t tableOffset = 0;
    for (std::uint32_t mip = 0; mip < kTableMips; ++mip) {
        const std::uint32_t pages = mipPages(kTableWidth, mip);
        if (mip < kPreloadMipFirst || mip > kPreloadMipLast) {
            tableOffset += pages * pages;
            continue;
        }
        const std::uint32_t virtualMipSize = kVirtualSize >> mip;
        for (std::uint32_t pageY = 0; pageY < pages; ++pageY) {
            for (std::uint32_t pageX = 0; pageX < pages; ++pageX) {
                const std::uint8_t pageSlot = static_cast<std::uint8_t>(slot++);
                const std::size_t tableIndex = tableOffset + pageY * pages + pageX;
                for (render::VirtualTextureLayer& layer : texture.layers) {
                    layer.pageTable[tableIndex] = pageSlot;
                }
                for (std::uint32_t y = 0; y < kPageStorage; ++y) {
                    for (std::uint32_t x = 0; x < kPageStorage; ++x) {
                        const std::int64_t virtualX =
                            static_cast<std::int64_t>(pageX) * kPageSize +
                            static_cast<std::int64_t>(x) - static_cast<std::int64_t>(kApron);
                        const std::int64_t virtualY =
                            static_cast<std::int64_t>(pageY) * kPageSize +
                            static_cast<std::int64_t>(y) - static_cast<std::int64_t>(kApron);
                        const std::uint32_t contentX = static_cast<std::uint32_t>(
                            std::clamp<std::int64_t>(virtualX, 0, virtualMipSize - 1) *
                            kContentSize / virtualMipSize);
                        const std::uint32_t contentY = static_cast<std::uint32_t>(
                            std::clamp<std::int64_t>(virtualY, 0, virtualMipSize - 1) *
                            kContentSize / virtualMipSize);
                        std::uint8_t* pixel =
                            &rgba[(static_cast<std::size_t>(y) * kPageStorage + x) * 4u];
                        std::uint8_t normalPixel[4];
                        sampleContent(contentX, contentY, pixel, normalPixel);
                        const std::size_t offset =
                            static_cast<std::size_t>(y) * kPageStorage + x;
                        rgba[offset * 4u + 0] = pixel[0];
                        rgba[offset * 4u + 1] = pixel[1];
                        rgba[offset * 4u + 2] = pixel[2];
                        rgba[offset * 4u + 3] = pixel[3];
                    }
                }

                render::VirtualTexturePageUpload colorUpload;
                colorUpload.layer = 0;
                colorUpload.mip = mip;
                colorUpload.x = pageX;
                colorUpload.y = pageY;
                colorUpload.slot = pageSlot;
                colorUpload.data.resize(static_cast<std::size_t>(kPageStorage) * kPageStorage);
                std::vector<float> colorFloats(rgba.size());
                for (std::size_t index = 0; index < rgba.size(); ++index) {
                    colorFloats[index] = static_cast<float>(rgba[index]) / 255.0f;
                }
                encodeError.reset();
                bimg::imageEncodeFromRgba32f(
                        &allocator, colorUpload.data.data(), colorFloats.data(), kPageStorage,
                        kPageStorage, 1, bimg::TextureFormat::BC7, bimg::Quality::Fastest,
                        &encodeError);
                if (!encodeError.isOk()) {
                    HBG_LOGE("virtual texture test: BC7 encode failed: {}",
                             encodeError.getMessage().getCPtr());
                    return false;
                }
                texture.uploads.push_back(std::move(colorUpload));

                std::vector<std::uint8_t> normalRgba(rgba.size(), 255u);
                for (std::size_t index = 0; index + 3 < rgba.size(); index += 4) {
                    const std::uint32_t px = static_cast<std::uint32_t>(
                        (index / 4u) % kPageStorage);
                    const std::uint32_t py = static_cast<std::uint32_t>(
                        (index / 4u) / kPageStorage);
                    const std::int64_t virtualX =
                        static_cast<std::int64_t>(pageX) * kPageSize +
                        static_cast<std::int64_t>(px) - static_cast<std::int64_t>(kApron);
                    const std::int64_t virtualY =
                        static_cast<std::int64_t>(pageY) * kPageSize +
                        static_cast<std::int64_t>(py) - static_cast<std::int64_t>(kApron);
                    const std::uint32_t contentX = static_cast<std::uint32_t>(
                        std::clamp<std::int64_t>(virtualX, 0, virtualMipSize - 1) *
                        kContentSize / virtualMipSize);
                    const std::uint32_t contentY = static_cast<std::uint32_t>(
                        std::clamp<std::int64_t>(virtualY, 0, virtualMipSize - 1) *
                        kContentSize / virtualMipSize);
                    std::uint8_t colorPixel[4];
                    std::uint8_t normalPixel[4];
                    sampleContent(contentX, contentY, colorPixel, normalPixel);
                    normalRgba[index + 0] = normalPixel[0];
                    normalRgba[index + 1] = normalPixel[1];
                    normalRgba[index + 2] = normalPixel[2];
                    normalRgba[index + 3] = 255u;
                }
                render::VirtualTexturePageUpload normalUpload;
                normalUpload.layer = 1;
                normalUpload.mip = mip;
                normalUpload.x = pageX;
                normalUpload.y = pageY;
                normalUpload.slot = pageSlot;
                normalUpload.data.resize(static_cast<std::size_t>(kPageStorage) * kPageStorage);
                encodeError.reset();
                bimg::imageEncodeFromRgba8(
                        &allocator, normalUpload.data.data(), normalRgba.data(), kPageStorage,
                        kPageStorage, 1, bimg::TextureFormat::BC5, bimg::Quality::Default,
                        &encodeError);
                if (!encodeError.isOk()) {
                    HBG_LOGE("virtual texture test: BC5 encode failed: {}",
                             encodeError.getMessage().getCPtr());
                    return false;
                }
                texture.uploads.push_back(std::move(normalUpload));
            }
        }
        tableOffset += pages * pages;
    }
    HBG_LOGI("virtual texture test: 4K BC7+BC5 VT, {} resident pages, {} uploads",
             slot - 1u, static_cast<std::uint32_t>(texture.uploads.size()));
    return true;
}

constexpr std::uint32_t kResidentSize = 1024;
constexpr std::uint32_t kResidentPageSize = 128;
constexpr std::uint32_t kResidentApron = 4;
constexpr std::uint32_t kResidentStorage = kResidentPageSize + kResidentApron * 2u;

void fillResidentGray(std::vector<std::uint8_t>& rgba) {
    // The same mid-gray feeds the VT page and the ordinary sRGB texture; any
    // missing page would fall back to the flat-normal/white fallback page.
    for (std::size_t index = 0; index + 3 < rgba.size(); index += 4) {
        rgba[index + 0] = 160u;
        rgba[index + 1] = 160u;
        rgba[index + 2] = 160u;
        rgba[index + 3] = 255u;
    }
}

bool buildResidentVirtualTexture(render::VirtualTexture& texture) {
    texture.width = kResidentSize;
    texture.height = kResidentSize;
    texture.pageSize = kResidentPageSize;
    texture.apron = kResidentApron;
    texture.tableWidth = kResidentSize / kResidentPageSize;
    texture.tableHeight = kResidentSize / kResidentPageSize;
    texture.tableMips = 4;
    texture.physicalSlots = 255;
    texture.layers.resize(1);
    texture.layers[0].format = render::VirtualTextureLayerFormat::Rgba8;
    texture.layers[0].srgb = true;

    std::size_t tableBytes = 0;
    for (std::uint32_t mip = 0; mip < texture.tableMips; ++mip) {
        const std::uint32_t pages = mipPages(texture.tableWidth, mip);
        tableBytes += static_cast<std::size_t>(pages) * pages;
    }
    texture.layers[0].pageTable.assign(tableBytes, 255u);

    std::vector<std::uint8_t> page(static_cast<std::size_t>(kResidentStorage) * kResidentStorage *
                                   4u);
    fillResidentGray(page);

    std::uint32_t slot = 1;
    std::size_t tableOffset = 0;
    for (std::uint32_t mip = 0; mip < texture.tableMips; ++mip) {
        const std::uint32_t pages = mipPages(texture.tableWidth, mip);
        for (std::uint32_t pageY = 0; pageY < pages; ++pageY) {
            for (std::uint32_t pageX = 0; pageX < pages; ++pageX) {
                texture.layers[0].pageTable[tableOffset + pageY * pages + pageX] =
                    static_cast<std::uint8_t>(slot);
                render::VirtualTexturePageUpload upload;
                upload.layer = 0;
                upload.mip = mip;
                upload.x = pageX;
                upload.y = pageY;
                upload.slot = slot;
                upload.data = page;
                texture.uploads.push_back(std::move(upload));
                ++slot;
            }
        }
        tableOffset += static_cast<std::size_t>(pages) * pages;
    }
    return true;
}

void buildResidentOffImage(asset::ImageAsset& image) {
    image.name = "vt.resident.off.baseColor";
    image.width = kResidentSize;
    image.height = kResidentSize;
    image.format = gfx::TextureFormat::RGBA8;
    image.mipCount = 4;
    std::size_t totalBytes = 0;
    for (std::uint32_t mip = 0; mip < image.mipCount; ++mip) {
        const std::uint32_t size = std::max(1u, kResidentSize >> mip);
        totalBytes += static_cast<std::size_t>(size) * size * 4u;
    }
    image.pixels.resize(totalBytes);
    std::size_t offset = 0;
    for (std::uint32_t mip = 0; mip < image.mipCount; ++mip) {
        const std::uint32_t size = std::max(1u, kResidentSize >> mip);
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(size) * size * 4u);
        fillResidentGray(rgba);
        std::memcpy(image.pixels.data() + offset, rgba.data(), rgba.size());
        offset += rgba.size();
    }
}

void addResidentScene(render::RenderScene& scene, uint16_t width, uint16_t height) {
    asset::Mesh mesh;
    mesh.name = "vt.resident.quad";
    constexpr float half = 1.5f;
    const Vec3 positions[4] = {Vec3(-half, -half, 0.0f), Vec3(half, -half, 0.0f),
                               Vec3(half, half, 0.0f), Vec3(-half, half, 0.0f)};
    const Vec2 uvs[4] = {Vec2(0.0f, 1.0f), Vec2(1.0f, 1.0f), Vec2(1.0f, 0.0f),
                         Vec2(0.0f, 0.0f)};
    for (std::uint32_t index = 0; index < 4u; ++index) {
        asset::MeshVertex vertex;
        vertex.position = positions[index];
        vertex.normal = Vec3(0.0f, 0.0f, 1.0f);
        vertex.tangent = Vec4(1.0f, 0.0f, 0.0f, 1.0f);
        vertex.texcoord0 = uvs[index];
        vertex.texcoord1 = uvs[index];
        mesh.vertices.push_back(vertex);
    }
    mesh.indices = {0u, 1u, 2u, 0u, 2u, 3u};
    mesh.submeshes.push_back(asset::SubMesh{0u, 6u, 0u, {}});
    mesh.hasNormals = true;
    mesh.hasTangents = true;
    mesh.hasUv0 = true;
    mesh.recomputeBounds();
    mesh.submeshes.front().bounds = mesh.bounds;
    scene.meshes.push_back(std::move(mesh));

    render::RenderObject object;
    object.name = "vt.resident.object";
    object.meshIndex = 0;
    object.world = Mat4::identity();
    object.worldBounds = scene.meshes.front().bounds;
    object.staticShadowCaster = false;
    scene.objects.push_back(std::move(object));

    render::Camera camera;
    camera.world = inverse(lookAtRH(Vec3(0.0f, 0.0f, 3.0f), Vec3(0.0f, 0.0f, 0.0f),
                                    Vec3(0.0f, 1.0f, 0.0f)));
    camera.yfov = 1.0471975512f;
    camera.aspect = static_cast<float>(width) / static_cast<float>(height);
    camera.nearClip = 0.1f;
    camera.farClip = 100.0f;
    camera.clearColor = Vec4(0.05f, 0.05f, 0.08f, 1.0f);
    scene.cameras.push_back(std::move(camera));

    render::Light light;
    light.name = "vt.resident.sun";
    light.type = render::LightType::Directional;
    light.color = Vec3(1.0f, 1.0f, 1.0f);
    light.intensity = 3.0f;
    light.castShadows = false;
    light.world = inverse(lookAtRH(Vec3(4.0f, 5.0f, 3.0f), Vec3(0.0f, 0.0f, 0.0f),
                                   Vec3(0.0f, 1.0f, 0.0f)));
    scene.lights.push_back(std::move(light));
}

bool runResidentCase(gfx::ResourceManager& resources, uint16_t width, uint16_t height,
                     uint32_t frames, const std::string& screenshotPath, bool useVirtualTexture) {
    render::RenderScene scene;
    addResidentScene(scene, width, height);

    asset::Material material;
    material.name = useVirtualTexture ? "vt.resident.on" : "vt.resident.off";
    material.type = asset::MaterialType::Lit;
    material.doubleSided = true;
    material.metallic = 0.05f;
    material.roughness = 0.55f;
    material.baseColorFactor = Vec4(1.0f, 1.0f, 1.0f, 1.0f);
    if (useVirtualTexture) {
        if (!buildResidentVirtualTexture(scene.virtualTextures.emplace_back())) {
            return false;
        }
        material.virtualTexture = 0;
    } else {
        asset::ImageAsset image;
        buildResidentOffImage(image);
        scene.images.push_back(std::move(image));
        material.baseColorTexture.imageIndex = 0;
    }
    scene.materials.push_back(std::move(material));

    render::ForwardRenderer renderer;
    if (!renderer.init(resources, scene, width, height)) {
        renderer.shutdown(resources);
        return false;
    }
    render::PipelineSettings pipeline = render::PipelineSettings::defaults();
    pipeline.supportedLitShaderMode = render::SupportedLitShaderMode::ForwardOnly;
    render::FrameSettings frameSettings =
        render::FrameSettings::defaults(render::FrameSettingsRenderType::Camera);
    frameSettings.setLitShaderMode(render::LitShaderMode::Forward);
    frameSettings.setEnabled(render::FrameSettingsField::ShadowMaps, false);
    renderer.setSettings(pipeline, frameSettings);
    renderer.setPostProcessProfile(render::baselinePostProcessProfile());

    bool rendered = false;
    const uint32_t count = std::max(frames, 1u);
    for (uint32_t frame = 0; frame < count; ++frame) {
        renderer.render(scene, width, height, static_cast<float>(frame) / 60.0f);
        rendered = renderer.valid();
        if (frame + 1u == count) {
            bgfx::requestScreenShot(BGFX_INVALID_HANDLE, screenshotPath.c_str());
        }
        bgfx::frame();
        resources.endFrame();
        if (frame == 0 && useVirtualTexture) {
            scene.virtualTextures.front().uploads.clear();
        }
    }
    const auto& stats = renderer.standardVirtualTextureStats();
    // bgfx delivers screenshot callbacks on later frames; flush two extra
    // frames before the caller compares the on/off images.
    for (int flush = 0; flush < 2; ++flush) {
        bgfx::frame();
        resources.endFrame();
    }
    HBG_LOGI("virtual texture resident {}: render={} uploads={} bytes={} screenshots='{}'",
             useVirtualTexture ? "on" : "off", rendered, stats.pageUploads,
             static_cast<std::uint64_t>(stats.pageUploadBytes), screenshotPath);
    renderer.shutdown(resources);
    return rendered;
}

bool readScreenshot(const std::string& path, bx::AllocatorI* allocator,
                    bimg::ImageContainer*& image, std::string* error) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        if (error != nullptr) {
            *error = "cannot open screenshot " + path;
        }
        return false;
    }
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if (size <= 0) {
        if (error != nullptr) {
            *error = "screenshot is empty " + path;
        }
        return false;
    }
    input.seekg(0, std::ios::beg);
    std::vector<char> bytes(static_cast<std::size_t>(size));
    input.read(bytes.data(), static_cast<std::streamsize>(size));
    if (!input) {
        if (error != nullptr) {
            *error = "cannot read screenshot " + path;
        }
        return false;
    }
    bx::Error parseError;
    image = bimg::imageParse(allocator, bytes.data(), static_cast<uint32_t>(bytes.size()),
                             bimg::TextureFormat::RGBA8, &parseError);
    if (image == nullptr) {
        if (error != nullptr) {
            *error = "cannot decode screenshot " + path + ": " +
                     parseError.getMessage().getCPtr();
        }
        return false;
    }
    return true;
}

bool compareResidentScreenshots(const std::string& onPath, const std::string& offPath) {
    bx::DefaultAllocator allocator;
    bimg::ImageContainer* onImage = nullptr;
    bimg::ImageContainer* offImage = nullptr;
    std::string error;
    bool ok = readScreenshot(onPath, &allocator, onImage, &error);
    ok = ok && readScreenshot(offPath, &allocator, offImage, &error);
    if (!ok) {
        HBG_LOGE("virtual texture resident compare: {}", error);
        bimg::imageFree(onImage);
        bimg::imageFree(offImage);
        return false;
    }
    if (onImage->m_width != offImage->m_width || onImage->m_height != offImage->m_height ||
        onImage->m_format != bimg::TextureFormat::RGBA8 ||
        offImage->m_format != bimg::TextureFormat::RGBA8) {
        HBG_LOGE("virtual texture resident compare: image format mismatch");
        bimg::imageFree(onImage);
        bimg::imageFree(offImage);
        return false;
    }
    const std::uint32_t width = offImage->m_width;
    const std::uint32_t height = offImage->m_height;
    const std::size_t bytes = static_cast<std::size_t>(width) * height * 4u;
    const std::uint8_t* on = static_cast<const std::uint8_t*>(onImage->m_data);
    const std::uint8_t* off = static_cast<const std::uint8_t*>(offImage->m_data);
    std::uint64_t diffPixels = 0;
    std::uint32_t maxDelta = 0;
    for (std::size_t index = 0; index + 3 < bytes; index += 4) {
        std::uint32_t pixelDelta = 0;
        for (std::uint32_t channel = 0; channel < 4u; ++channel) {
            pixelDelta = std::max(
                pixelDelta, static_cast<std::uint32_t>(
                                std::abs(static_cast<int>(on[index + channel]) -
                                         static_cast<int>(off[index + channel]))));
        }
        if (pixelDelta != 0) {
            ++diffPixels;
            maxDelta = std::max(maxDelta, pixelDelta);
        }
    }
    HBG_LOGI("virtual texture resident compare: diff_pixels={}/{} max_delta={}", diffPixels,
             static_cast<std::uint64_t>(width) * height, maxDelta);
    bimg::imageFree(onImage);
    bimg::imageFree(offImage);
    return diffPixels == 0;
}

std::string residentScreenshotPath(const std::string& path, const char* suffix) {
    const std::size_t slash = path.find_last_of("/\\");
    const std::size_t dot = path.find_last_of('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        return path.substr(0, dot) + suffix + path.substr(dot);
    }
    return path + suffix;
}

} // namespace

bool runVirtualTextureResidentTest(gfx::ResourceManager& resources, uint16_t width,
                                   uint16_t height, uint32_t frames,
                                   const std::string& screenshotPath) {
    const std::string base = screenshotPath.empty() ? "vt_resident.png" : screenshotPath;
    const std::string onPath = residentScreenshotPath(base, ".on");
    const std::string offPath = residentScreenshotPath(base, ".off");
    const bool onOk = runResidentCase(resources, width, height, frames, onPath, true);
    const bool offOk = runResidentCase(resources, width, height, frames, offPath, false);
    if (!onOk || !offOk) {
        HBG_LOGE("virtual texture resident test: a render pass failed");
        return false;
    }
    return compareResidentScreenshots(onPath, offPath);
}

bool runVirtualTextureTest(gfx::ResourceManager& resources, uint16_t width, uint16_t height,
                           uint32_t frames, const std::string& screenshotPath) {
    render::RenderScene scene;

    asset::Mesh mesh;
    mesh.name = "vt.quad";
    constexpr float half = 1.5f;
    const Vec3 positions[4] = {
        Vec3(-half, -half, 0.0f), Vec3(half, -half, 0.0f),
        Vec3(half, half, 0.0f), Vec3(-half, half, 0.0f)};
    const Vec2 uvs[4] = {Vec2(0.0f, 1.0f), Vec2(1.0f, 1.0f), Vec2(1.0f, 0.0f),
                         Vec2(0.0f, 0.0f)};
    for (std::uint32_t index = 0; index < 4u; ++index) {
        asset::MeshVertex vertex;
        vertex.position = positions[index];
        vertex.normal = Vec3(0.0f, 0.0f, 1.0f);
        vertex.tangent = Vec4(1.0f, 0.0f, 0.0f, 1.0f);
        vertex.texcoord0 = uvs[index];
        vertex.texcoord1 = uvs[index];
        mesh.vertices.push_back(vertex);
    }
    mesh.indices = {0u, 1u, 2u, 0u, 2u, 3u};
    mesh.submeshes.push_back(asset::SubMesh{0u, 6u, 0u, {}});
    mesh.hasNormals = true;
    mesh.hasTangents = true;
    mesh.hasUv0 = true;
    mesh.recomputeBounds();
    mesh.submeshes.front().bounds = mesh.bounds;
    scene.meshes.push_back(std::move(mesh));

    asset::ImageAsset normalImage;
    normalImage.name = "vt.normalFallback";
    normalImage.width = 1;
    normalImage.height = 1;
    normalImage.format = gfx::TextureFormat::RGBA8;
    normalImage.pixels = {128u, 128u, 255u, 255u};
    scene.images.push_back(std::move(normalImage));

    if (!buildVirtualTexture(scene.virtualTextures.emplace_back())) {
        scene.virtualTextures.clear();
        return false;
    }

    asset::Material material;
    material.name = "vt.standardMaterial";
    material.type = asset::MaterialType::Lit;
    material.doubleSided = true;
    material.metallic = 0.05f;
    material.roughness = 0.55f;
    material.baseColorFactor = Vec4(1.0f, 1.0f, 1.0f, 1.0f);
    material.normalTexture.imageIndex = 0;
    material.normalTexture.uvSet = 0;
    material.virtualTexture = 0;
    scene.materials.push_back(std::move(material));

    render::RenderObject object;
    object.name = "vt.object";
    object.meshIndex = 0;
    object.world = Mat4::identity();
    object.worldBounds = scene.meshes.front().bounds;
    object.staticShadowCaster = false;
    scene.objects.push_back(std::move(object));

    render::Camera camera;
    camera.world = inverse(lookAtRH(Vec3(0.0f, 0.0f, 3.0f), Vec3(0.0f, 0.0f, 0.0f),
                                    Vec3(0.0f, 1.0f, 0.0f)));
    camera.yfov = 1.0471975512f;
    camera.aspect = static_cast<float>(width) / static_cast<float>(height);
    camera.nearClip = 0.1f;
    camera.farClip = 100.0f;
    camera.clearColor = Vec4(0.05f, 0.05f, 0.08f, 1.0f);
    scene.cameras.push_back(std::move(camera));

    render::Light light;
    light.name = "vt.sun";
    light.type = render::LightType::Directional;
    light.color = Vec3(1.0f, 1.0f, 1.0f);
    light.intensity = 3.0f;
    light.castShadows = false;
    light.world = inverse(lookAtRH(Vec3(4.0f, 5.0f, 3.0f), Vec3(0.0f, 0.0f, 0.0f),
                                   Vec3(0.0f, 1.0f, 0.0f)));
    scene.lights.push_back(std::move(light));

    render::ForwardRenderer renderer;
    if (!renderer.init(resources, scene, width, height)) {
        renderer.shutdown(resources);
        return false;
    }
    render::PipelineSettings pipeline = render::PipelineSettings::defaults();
    pipeline.supportedLitShaderMode = render::SupportedLitShaderMode::ForwardOnly;
    render::FrameSettings frameSettings =
        render::FrameSettings::defaults(render::FrameSettingsRenderType::Camera);
    frameSettings.setLitShaderMode(render::LitShaderMode::Forward);
    frameSettings.setEnabled(render::FrameSettingsField::ShadowMaps, false);
    renderer.setSettings(pipeline, frameSettings);
    renderer.setPostProcessProfile(render::baselinePostProcessProfile());

    const uint32_t count = std::max(frames, 1u);
    bool rendered = false;
    for (uint32_t frame = 0; frame < count; ++frame) {
        const float time = static_cast<float>(frame) / 60.0f;
        renderer.render(scene, width, height, time);
        rendered = renderer.valid();
        const auto& feedback = renderer.virtualTextureFeedback();
        const auto& stats = renderer.standardVirtualTextureStats();
        if (!feedback.empty() || frame + 1u == count) {
            HBG_LOGI("virtual texture test: frame={} feedback={} (first mip={} page={},{} texture={}) "
                     "stage_pages={} deferred={} created={}",
                     frame, static_cast<uint32_t>(feedback.size()),
                     feedback.empty() ? 0u : feedback.front().mip,
                     feedback.empty() ? 0u : feedback.front().x,
                     feedback.empty() ? 0u : feedback.front().y,
                     feedback.empty() ? 0u : feedback.front().textureIndex,
                     stats.stageUploads, stats.deferredPageUploads, stats.createdTextures);
        }
        if (frame + 1u == count && !screenshotPath.empty()) {
            bgfx::requestScreenShot(BGFX_INVALID_HANDLE, screenshotPath.c_str());
        }
        bgfx::frame();
        resources.endFrame();
        if (frame == 0) {
            // The renderer consumed the initial residency batch; keeping the
            // same uploads in the scene would re-stage them every frame.
            scene.virtualTextures.front().uploads.clear();
        }
    }
    const auto& stats = renderer.standardVirtualTextureStats();
    HBG_LOGI("virtual texture test: render={} textures={} page_uploads={} upload_bytes={} feedback={}",
             rendered, stats.textures, stats.pageUploads,
             static_cast<std::uint64_t>(stats.pageUploadBytes),
             static_cast<uint32_t>(renderer.virtualTextureFeedback().size()));
    renderer.shutdown(resources);
    return rendered;
}

} // namespace hbg
