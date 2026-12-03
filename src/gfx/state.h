#pragma once

#include <bgfx/bgfx.h>

#include <cstdint>

namespace hbg::gfx::state {

inline constexpr uint64_t kOpaque = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z |
                                    BGFX_STATE_DEPTH_TEST_LEQUAL | BGFX_STATE_CULL_CW | BGFX_STATE_MSAA;

inline constexpr uint64_t kOpaqueNoCull =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_LEQUAL | BGFX_STATE_MSAA;

inline constexpr uint64_t kDepthOnly = BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_LEQUAL | BGFX_STATE_CULL_CW;

inline constexpr uint64_t kShadowCaster = BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_LEQUAL | BGFX_STATE_CULL_CW;

inline constexpr uint64_t kAlphaTest = kOpaque | BGFX_STATE_ALPHA_REF(128);

inline constexpr uint64_t kForwardOpaque =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | BGFX_STATE_CULL_CW | BGFX_STATE_MSAA;

inline constexpr uint64_t kForwardOpaqueNoCull =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | BGFX_STATE_MSAA;

inline constexpr uint64_t kGBuffer =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | BGFX_STATE_CULL_CW | BGFX_STATE_MSAA;

inline constexpr uint64_t kGBufferNoCull =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | BGFX_STATE_MSAA;

inline constexpr uint32_t kGBufferStencil = BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_REF(1) |
                                            BGFX_STENCIL_FUNC_RMASK(0x01) | BGFX_STENCIL_OP_FAIL_S_KEEP |
                                            BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_REPLACE;

inline constexpr uint32_t kDeferredLightingStencil = BGFX_STENCIL_TEST_EQUAL | BGFX_STENCIL_FUNC_REF(1) |
                                                     BGFX_STENCIL_FUNC_RMASK(0x01) | BGFX_STENCIL_OP_FAIL_S_KEEP |
                                                     BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_KEEP;

// The sprite pass clears stencil once, then mask sources increment where their
// alpha passes. The accumulated value (0..4) is the number of covering masks.
inline constexpr uint32_t kSpriteMaskWrite = BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_REF(0) |
                                              BGFX_STENCIL_FUNC_RMASK(0xff) | BGFX_STENCIL_OP_FAIL_S_KEEP |
                                              BGFX_STENCIL_OP_FAIL_Z_KEEP |
                                              BGFX_STENCIL_OP_PASS_Z_INCRSAT;

inline constexpr uint32_t spriteMaskTestState(const std::uint8_t depth, const bool inside) {
    return (inside ? BGFX_STENCIL_TEST_LEQUAL : BGFX_STENCIL_TEST_GREATER) |
           BGFX_STENCIL_FUNC_REF(depth) | BGFX_STENCIL_FUNC_RMASK(0xff) |
           BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP |
           BGFX_STENCIL_OP_PASS_Z_KEEP;
}

inline constexpr uint64_t kPrepass = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z |
                                     BGFX_STATE_DEPTH_TEST_LEQUAL | BGFX_STATE_CULL_CW | BGFX_STATE_MSAA;

inline constexpr uint64_t kPrepassNoCull =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_LEQUAL | BGFX_STATE_MSAA;

inline constexpr uint64_t kMotionVectors =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | BGFX_STATE_CULL_CW;

inline constexpr uint64_t kMotionVectorsNoCull =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL;

inline constexpr uint64_t kTransparentMotionVectors =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_LEQUAL | BGFX_STATE_CULL_CW;

inline constexpr uint64_t kCameraMotionVectors =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL;

inline constexpr uint64_t kCameraMotionVectorsFull =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_ALWAYS;

inline constexpr uint64_t kTransparent = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_LEQUAL |
                                         BGFX_STATE_CULL_CW | BGFX_STATE_BLEND_ALPHA | BGFX_STATE_MSAA;

inline constexpr uint64_t kAdditive = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_LEQUAL |
                                      BGFX_STATE_CULL_CW | BGFX_STATE_BLEND_ADD | BGFX_STATE_MSAA;

inline constexpr uint64_t kFullscreen = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_ALWAYS;

inline constexpr uint64_t kNoDepth = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A;

inline constexpr uint64_t kAdditiveNoDepth = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_BLEND_ADD;

inline constexpr uint64_t kWireframe = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_LEQUAL |
                                       BGFX_STATE_PT_LINES | BGFX_STATE_BLEND_ALPHA | BGFX_STATE_MSAA;

inline constexpr uint64_t kDebugMaterial =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_LEQUAL | BGFX_STATE_CULL_CW | BGFX_STATE_MSAA;

inline constexpr uint64_t kDebugMaterialNoCull =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_LEQUAL | BGFX_STATE_MSAA;

inline constexpr uint64_t kDecal =
    BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_GREATER | BGFX_STATE_CULL_CCW |
    BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA,
                                   BGFX_STATE_BLEND_ZERO, BGFX_STATE_BLEND_INV_SRC_ALPHA);

} // namespace hbg::gfx::state
