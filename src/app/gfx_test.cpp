#include "app/gfx_test.h"

#include "core/log.h"
#include "gfx/buffer.h"
#include "gfx/encoder.h"
#include "gfx/generated/uniforms.h"
#include "gfx/state.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>

#ifndef HBG_BGFX_EXAMPLE_SHADERS
#define HBG_BGFX_EXAMPLE_SHADERS ""
#endif
#ifndef HBG_SHADER_ROOT
#define HBG_SHADER_ROOT ""
#endif

namespace hbg {
namespace {

struct PosColorVertex {
    float position[3];
    uint32_t color;
};

constexpr PosColorVertex kCubeVertices[] = {
    {{-0.5f, -0.5f, -0.5f}, 0xffffffff}, {{0.5f, -0.5f, -0.5f}, 0xffffffff},
    {{0.5f, 0.5f, -0.5f}, 0xffffffff},   {{-0.5f, 0.5f, -0.5f}, 0xffffffff},
    {{-0.5f, -0.5f, 0.5f}, 0xffffffff},  {{0.5f, -0.5f, 0.5f}, 0xffffffff},
    {{0.5f, 0.5f, 0.5f}, 0xffffffff},    {{-0.5f, 0.5f, 0.5f}, 0xffffffff},
};

constexpr uint16_t kCubeIndices[] = {
    4, 5, 6, 4, 6, 7, 1, 0, 3, 1, 3, 2, 0, 4, 7, 0, 7, 3,
    5, 1, 2, 5, 2, 6, 3, 7, 6, 3, 6, 2, 0, 1, 5, 0, 5, 4,
};

const char* shaderSubdirectory(bgfx::RendererType::Enum type) {
    switch (type) {
    case bgfx::RendererType::Direct3D11:
    case bgfx::RendererType::Direct3D12:
        return "dxbc";
    case bgfx::RendererType::Vulkan:
        return "spirv";
    case bgfx::RendererType::OpenGL:
        return "glsl";
    case bgfx::RendererType::Metal:
        return "metal";
    default:
        return nullptr;
    }
}

bool runGfx3DTest(gfx::ResourceManager& resources, const char* shaderSubdir) {
    const bgfx::Caps* caps = bgfx::getCaps();
    const bgfx::RendererType::Enum renderer = bgfx::getRendererType();
    const bool required = renderer == bgfx::RendererType::Direct3D11 || renderer == bgfx::RendererType::Vulkan;
    const bool supported =
        caps != nullptr && (caps->supported & BGFX_CAPS_COMPUTE) != 0 &&
        (caps->supported & BGFX_CAPS_IMAGE_RW) != 0 && caps->limits.maxTextureSize >= 4 &&
        (caps->formats[bgfx::TextureFormat::RGBA16F] & BGFX_CAPS_FORMAT_TEXTURE_3D) != 0 &&
        (caps->formats[bgfx::TextureFormat::RGBA16F] & BGFX_CAPS_FORMAT_TEXTURE_IMAGE_WRITE) != 0 &&
        (caps->formats[bgfx::TextureFormat::RGBA8] & BGFX_CAPS_FORMAT_TEXTURE_IMAGE_WRITE) != 0;
    if (!supported) {
        if (required) {
            HBG_LOGE("gfx 3D test: backend lacks 3D texture/image write support");
            return false;
        }
        HBG_LOGW("gfx 3D test: unsupported backend; skipping");
        return true;
    }

    const std::string testShaderRoot =
        std::string(HBG_SHADER_ROOT[0] != '\0' ? HBG_SHADER_ROOT : ".") + "/../tests/shaders/build/" + shaderSubdir;
    const std::string writePath = testShaderRoot + "/gfx_3d_write.cs.bin";
    const std::string samplePath = testShaderRoot + "/gfx_3d_sample.cs.bin";
    if (!std::filesystem::exists(writePath) || !std::filesystem::exists(samplePath)) {
        HBG_LOGW("gfx 3D test: test shaders missing in '{}'; run tools/build_gfx3d_test_shaders.py",
                 testShaderRoot);
        return true;
    }

    gfx::TextureDesc voxelDesc;
    voxelDesc.width = 4;
    voxelDesc.height = 4;
    voxelDesc.depth = 4;
    voxelDesc.is3D = true;
    voxelDesc.format = gfx::TextureFormat::RGBA16F;
    voxelDesc.computeWrite = true;
    voxelDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    voxelDesc.name = "gfx3d.voxels";
    const gfx::TextureHandle voxels = resources.createTexture(voxelDesc);

    gfx::TextureDesc resultDesc;
    resultDesc.width = 4;
    resultDesc.height = 4;
    resultDesc.format = gfx::TextureFormat::RGBA8;
    resultDesc.computeWrite = true;
    resultDesc.name = "gfx3d.result";
    const gfx::TextureHandle result = resources.createTexture(resultDesc);

    gfx::TextureDesc readbackDesc;
    readbackDesc.width = 4;
    readbackDesc.height = 4;
    readbackDesc.format = gfx::TextureFormat::RGBA8;
    readbackDesc.flags = BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK;
    readbackDesc.name = "gfx3d.readback";
    const gfx::TextureHandle readback = resources.createTexture(readbackDesc);

    const gfx::UniformHandle voxelSampler =
        resources.createUniform({"s_voxels", gfx::UniformType::Sampler, 1});
    const gfx::ProgramHandle writeProgram =
        resources.createComputeProgramFromFiles(writePath, "gfx3d write");
    const gfx::ProgramHandle sampleProgram =
        resources.createComputeProgramFromFiles(samplePath, "gfx3d sample");
    if (!voxels.valid() || !result.valid() || !readback.valid() || !voxelSampler.valid() ||
        !writeProgram.valid() || !sampleProgram.valid()) {
        HBG_LOGE("gfx 3D test: resource or compute program creation failed");
        return false;
    }

    gfx::Encoder encoder(resources);
    encoder.setImage(0, voxels, 0, bgfx::Access::Write, gfx::TextureFormat::RGBA16F);
    encoder.dispatch(3, writeProgram, 1, 1, 1);
    encoder.setTexture(0, voxelSampler, voxels);
    encoder.setImage(1, result, 0, bgfx::Access::Write, gfx::TextureFormat::RGBA8);
    encoder.dispatch(4, sampleProgram, 1, 1, 1);
    bgfx::frame();
    resources.endFrame();

    bgfx::setViewRect(5, 0, 0, 4, 4);
    bgfx::blit(5,
               {.handle = resources.native(readback), .width = 4, .height = 4},
               {.handle = resources.native(result), .width = 4, .height = 4});
    bgfx::touch(5);

    std::array<uint8_t, 4 * 4 * 4> pixels{};
    const uint32_t expectedFrame = bgfx::read({.handle = resources.native(readback), .width = 4, .height = 4},
                                              pixels.data());
    if (expectedFrame == 0) {
        HBG_LOGE("gfx 3D test: readback request failed");
        return false;
    }
    uint32_t currentFrame = bgfx::frame();
    resources.endFrame();
    while (currentFrame < expectedFrame) {
        currentFrame = bgfx::frame();
        resources.endFrame();
    }

    bool ok = true;
    for (uint16_t y = 0; y < 4; ++y) {
        for (uint16_t x = 0; x < 4; ++x) {
            const float value = (static_cast<float>(x) + static_cast<float>(y) * 4.0f + 17.0f) / 65.0f;
            const int expected = static_cast<int>(std::lround(value * 255.0f));
            const int actual = pixels[(static_cast<std::size_t>(y) * 4 + x) * 4];
            if (std::abs(expected - actual) > 1) {
                HBG_LOGE("gfx 3D test: mismatch at ({}, {}): expected {} got {}", x, y, expected, actual);
                ok = false;
            }
        }
    }

    resources.destroyProgram(sampleProgram);
    resources.destroyProgram(writeProgram);
    resources.destroyUniform(voxelSampler);
    resources.destroyTexture(readback);
    resources.destroyTexture(result);
    resources.destroyTexture(voxels);
    return ok;
}

} // namespace

bool runGfxTest(gfx::ResourceManager& resources, uint16_t width, uint16_t height) {
    HBG_LOGI("running M0.2 gfx resource test");

    const std::array<uint8_t, 4 * 4 * 4> checker = {
        255, 255, 255, 255, 32, 32, 32, 255, 255, 255, 255, 255, 32, 32, 32, 255,
        32, 32, 32, 255,    255, 255, 255, 255, 32, 32, 32, 255,    255, 255, 255, 255,
        255, 255, 255, 255, 32, 32, 32, 255, 255, 255, 255, 255, 32, 32, 32, 255,
        32, 32, 32, 255,    255, 255, 255, 255, 32, 32, 32, 255,    255, 255, 255, 255,
    };

    gfx::TextureDesc sampledDesc;
    sampledDesc.width = 4;
    sampledDesc.height = 4;
    sampledDesc.format = gfx::TextureFormat::RGBA8;
    sampledDesc.flags = BGFX_TEXTURE_NONE | BGFX_SAMPLER_UVW_CLAMP;
    sampledDesc.data = checker.data();
    sampledDesc.dataSize = static_cast<uint32_t>(checker.size());
    sampledDesc.name = "checker";
    const gfx::TextureHandle sampled = resources.createTexture(sampledDesc);

    gfx::TextureDesc colorDesc;
    colorDesc.width = 256;
    colorDesc.height = 256;
    colorDesc.format = gfx::TextureFormat::RGBA8;
    colorDesc.renderTarget = true;
    colorDesc.name = "offscreenColor";
    const gfx::TextureHandle offscreenColor = resources.createTexture(colorDesc);

    gfx::TextureDesc depthDesc;
    depthDesc.width = 256;
    depthDesc.height = 256;
    depthDesc.format = gfx::TextureFormat::D24S8;
    depthDesc.depthStencil = true;
    depthDesc.name = "offscreenDepth";
    const gfx::TextureHandle offscreenDepth = resources.createTexture(depthDesc);

    const gfx::FrameBufferHandle offscreen =
        resources.createFrameBuffer({{offscreenColor, offscreenDepth}}, "offscreen");

    gfx::VertexLayout layout = gfx::VertexLayout::positionColor();
    gfx::BufferDesc vertexDesc;
    vertexDesc.type = gfx::BufferType::Vertex;
    vertexDesc.data = kCubeVertices;
    vertexDesc.size = sizeof(kCubeVertices);
    vertexDesc.layout = &layout;
    vertexDesc.name = "cubeVertices";
    const gfx::BufferHandle vertices = resources.createBuffer(vertexDesc);

    gfx::BufferDesc indexDesc;
    indexDesc.type = gfx::BufferType::Index;
    indexDesc.data = kCubeIndices;
    indexDesc.size = sizeof(kCubeIndices);
    indexDesc.name = "cubeIndices";
    const gfx::BufferHandle indices = resources.createBuffer(indexDesc);

    const gfx::UniformHandle colorSampler =
        resources.createUniform({"s_texColor", gfx::UniformType::Sampler, 1});

    gfx::TextureDesc exposureDesc;
    exposureDesc.width = 1;
    exposureDesc.height = 1;
    exposureDesc.format = gfx::TextureFormat::RGBA16F;
    exposureDesc.flags = BGFX_SAMPLER_UVW_CLAMP | BGFX_SAMPLER_POINT;
    exposureDesc.computeWrite = true;
    exposureDesc.name = "compute.exposure";
    const gfx::TextureHandle exposureTexture = resources.createTexture(exposureDesc);

    const bool resourcesCreated = sampled.valid() && offscreenColor.valid() && offscreenDepth.valid() &&
                                  offscreen.valid() && vertices.valid() && indices.valid() &&
                                  colorSampler.valid() && exposureTexture.valid();
    if (!resourcesCreated) {
        HBG_LOGE("gfx resource creation failed");
        return false;
    }

    gfx::generated::GlobalUniformBinder globalBinder;
    gfx::generated::PassUniformBinder passBinder;
    gfx::generated::MaterialUniformBinder materialBinder;
    gfx::generated::PostProcessUniformBinder postProcessBinder;
    if (!globalBinder.init(resources) || !passBinder.init(resources) || !materialBinder.init(resources) ||
        !postProcessBinder.init(resources)) {
        HBG_LOGE("generated uniform block initialization failed");
        return false;
    }

    gfx::generated::GlobalUniforms globalUniforms{};
    globalUniforms.view = hbg::Mat4::identity();
    globalUniforms.proj = hbg::Mat4::identity();
    globalUniforms.viewProj = hbg::Mat4::identity();
    globalUniforms.invViewProj = hbg::Mat4::identity();
    globalUniforms.prevViewProj = hbg::Mat4::identity();
    globalUniforms.screenSize = hbg::Vec4(static_cast<float>(width), static_cast<float>(height),
                                          1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height));
    globalUniforms.cameraPos = hbg::Vec4(0.0f, 0.0f, 0.0f, 1.0f);
    globalUniforms.time = hbg::Vec4(0.0f, 1.0f / 60.0f, 0.0f, 0.0f);
    for (hbg::Vec4& plane : globalUniforms.frustumPlanes) {
        plane = hbg::Vec4(0.0f, 0.0f, 1.0f, 0.0f);
    }

    gfx::generated::PassUniforms passUniforms{};
    passUniforms.shadowMatrix = hbg::Mat4::identity();
    passUniforms.shadowParams = hbg::Vec4(0.0f, 1.0f, 0.0f, 0.0f);

    gfx::generated::MaterialUniforms materialUniforms{};
    materialUniforms.baseColorFactor = hbg::Vec4(1.0f, 1.0f, 1.0f, 1.0f);
    materialUniforms.metallicRoughness = hbg::Vec4(0.0f, 0.5f, 1.0f, 0.5f);
    materialUniforms.emissiveFactor = hbg::Vec4(0.0f, 0.0f, 0.0f, 0.0f);

    HBG_LOGI("generated uniform blocks initialized: global={} pass={} material={}",
             globalBinder.kDescriptors.size(), passBinder.kDescriptors.size(),
             materialBinder.kDescriptors.size());

    const char* shaderSubdir = shaderSubdirectory(bgfx::getRendererType());
    const std::string shaderRoot = HBG_BGFX_EXAMPLE_SHADERS;
    gfx::ProgramHandle program;
    if (shaderSubdir != nullptr && !shaderRoot.empty()) {
        const std::string directory = shaderRoot + "/" + shaderSubdir;
        program = resources.createProgramFromFiles(directory + "/vs_cubes.bin", directory + "/fs_cubes.bin", "cubes");
    }

    const bgfx::Caps* caps = bgfx::getCaps();
    const bool computeSupported =
        caps != nullptr && (caps->supported & BGFX_CAPS_COMPUTE) != 0 && (caps->supported & BGFX_CAPS_IMAGE_RW) != 0;
    gfx::ProgramHandle exposureProgram;
    if (computeSupported && shaderSubdir != nullptr && HBG_SHADER_ROOT[0] != '\0') {
        const std::string directory = std::string(HBG_SHADER_ROOT) + "/build/" + shaderSubdir;
        exposureProgram =
            resources.createComputeProgramFromFiles(directory + "/postprocess_exposure.cs.bin", "postprocess exposure");
        if (!exposureProgram.valid()) {
            HBG_LOGE("gfx test: compute exposure program creation failed");
            return false;
        }
    } else {
        HBG_LOGW("gfx test: compute/imageRW unavailable or shader root missing; skipping UAV dispatch");
    }

    gfx::generated::PostProcessUniforms computeUniforms{};
    computeUniforms.exposureParams = hbg::Vec4(0.0f, 2.0f, 0.0f, 1.2f);
    computeUniforms.autoExposureParams = hbg::Vec4(-1.0f, 14.0f, 0.0f, 0.0f);
    computeUniforms.screenParams = hbg::Vec4(1.0f, 1.0f, 1.0f, 1.0f);

    gfx::Encoder encoder(resources);
    const float identity[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};

    encoder.setViewRect(1, 0, 0, 256, 256);
    encoder.setViewFrameBuffer(1, offscreen);
    encoder.setViewClear(1, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x202020ff, 1.0f, 0);
    encoder.touch(1);

    const bool drewCube = program.valid();
    const auto drawCube = [&]() {
        if (!drewCube) {
            return;
        }
        encoder.setViewRect(0, 0, 0, width, height);
        encoder.setViewTransform(0, identity, identity);
        encoder.setViewClear(0, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x1a1a1aff, 1.0f, 0);
        encoder.setState(gfx::state::kOpaqueNoCull);
        encoder.setTransform(identity);
        globalBinder.upload(globalUniforms);
        passBinder.upload(passUniforms);
        materialBinder.upload(materialUniforms);
        encoder.setVertexBuffer(0, vertices);
        encoder.setIndexBuffer(indices);
        encoder.submit(0, program);

        encoder.setViewRect(1, 0, 0, 256, 256);
        encoder.setViewFrameBuffer(1, offscreen);
        encoder.setViewTransform(1, identity, identity);
        encoder.setViewClear(1, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x202020ff, 1.0f, 0);
        encoder.setState(gfx::state::kOpaqueNoCull);
        encoder.setTransform(identity);
        globalBinder.upload(globalUniforms);
        passBinder.upload(passUniforms);
        materialBinder.upload(materialUniforms);
        encoder.setVertexBuffer(0, vertices);
        encoder.setIndexBuffer(indices);
        encoder.submit(1, program);
    };

    const auto dispatchExposure = [&]() {
        if (!exposureProgram.valid()) {
            return;
        }
        encoder.setImage(0, exposureTexture, 0, bgfx::Access::ReadWrite, gfx::TextureFormat::RGBA16F);
        postProcessBinder.upload(computeUniforms);
        encoder.dispatch(2, exposureProgram, 1, 1, 1);
    };

    if (!drewCube) {
        HBG_LOGW("cubes shaders unavailable; skipping draw (shader root '{}')", shaderRoot);
    }

    for (int frame = 0; frame < 3; ++frame) {
        drawCube();
        dispatchExposure();
        bgfx::frame();
        resources.endFrame();
    }

    const bgfx::Stats* stats = bgfx::getStats();
    if (stats != nullptr) {
        HBG_LOGI("gfx test stats: draw={} compute={} textures={} triangles={} gpuFrame={}", stats->numDraw,
                 stats->numCompute, stats->numTextures, stats->numPrims[bgfx::Topology::TriList],
                 stats->gpuFrameNum);
    }

    bgfx::setViewRect(0, 0, 0, width, height);
    bgfx::setViewClear(0, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x1a1a1aff, 1.0f, 0);
    bgfx::touch(0);
    bgfx::frame();
    resources.endFrame();

    const bool computeRan = exposureProgram.valid();
    const bool gfx3DOk = shaderSubdir != nullptr ? runGfx3DTest(resources, shaderSubdir) : true;
    resources.destroyFrameBuffer(offscreen);
    resources.destroyBuffer(indices);
    resources.destroyBuffer(vertices);
    if (program.valid()) {
        resources.destroyProgram(program);
    }
    if (exposureProgram.valid()) {
        resources.destroyProgram(exposureProgram);
    }
    globalBinder.shutdown(resources);
    passBinder.shutdown(resources);
    materialBinder.shutdown(resources);
    postProcessBinder.shutdown(resources);
    resources.destroyUniform(colorSampler);
    resources.destroyTexture(exposureTexture);
    resources.destroyTexture(offscreenDepth);
    resources.destroyTexture(offscreenColor);
    resources.destroyTexture(sampled);
    resources.flushPending(true);

    const std::size_t live = resources.liveResourceCount();
    if (live != 0) {
        HBG_LOGE("gfx resource test leaked {} resources", live);
        return false;
    }

    HBG_LOGI("M0.2 gfx resource test passed (draw={}, compute={}, gfx3d={})", drewCube,
             computeRan ? "true" : "false", gfx3DOk ? "true" : "false");
    return gfx3DOk;
}

} // namespace hbg
