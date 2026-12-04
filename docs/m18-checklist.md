# M18 A06：资产管线 v2 收尾

> 状态：**M18.0、M18.1、M18.2 done**（2026-12-04）；A06 仍 open，其余候选按 §7 逐项处理。

## 1. 范围

M18 收尾 A06 的剩余项：GPU morph/bounds、KTX2 HDR/BC6H、BC5 normal 语义、真实资产矩阵、可选依赖开关和压缩/动画双后端回归。M18.2 已把 GPU deformation bounds 改为 compute reduce + 异步 readback + 历史 fallback。不做 Unity 编辑器/烘焙/AssetBundle/ShaderGraph 资产 authoring。

## 2. M18.0 KTX2 UASTC HDR / BC6H

### 2.1 实现

- `gfx::TextureFormat` 新增 `BC6H`（signed）与 `BC6HU`（unsigned），映射到 bgfx `BC6H`/`BC6HU`；`textureFormatName()` 同步。
- `ImageAsset::isCompressed()` 识别 BC6H/BC6HU；`toCompressedFormat()` 识别 bimg 原生 KTX2/DDS BC6H/BC6HU。
- BasisU 转码不再拒绝 `cUASTC_HDR_4x4`：
  - UASTC HDR 4×4 → `cTFBC6H`（unsigned BC6H）；
  - ETC1S / UASTC LDR 保持 BC1/BC7；
  - 沿用现有 KTX2 zstd/UASTC HDR 块布局、mip/array/cube 校验和 side 拼接。
- BC6H 每个 4×4 block 为 **16 B**（不是 BC1/BC5 的 8 B）；bindless 材质纹理数组的 block 偏移/总大小按 16 B 处理，支持 BC6H/BC6HU。
- BC6H 是线性 HDR 格式，不附加 `BGFX_TEXTURE_SRGB`；避免 HDR baseColor/贴图被错误 sRGB 采样。

### 2.2 验证

只跑相关测试，未跑全量 smoke/ctest。

- `hbg_tests -tc="*UASTC HDR*"`：**1/1，9 assertions**。
  - 8×8 UASTC HDR KTX2 转码为 **BC6HU**；mip=1；块数据 **64 B**（4 blocks × 16 B）。
- `hbg_tests -tc="*texture loader*"`：**17/17，190 assertions**（含既有 KTX2/LDR/BasisU 用例）。
- `hbg_tests -tc="*texture format mapping*"`：**1/1，15 assertions**，BC6H/BC6HU 到 bgfx 映射正确。
- `hbg_tests -tc="*bindless material texture*"`：**5/5，67 assertions**，BC6H/BC6HU block bytes=16。
- 临时 Duck.gltf 将 `DuckCM.png` 替换为 UASTC HDR KTX2，D3D11/Vulkan `--render-test --frames=1` 均 exit 0、无 leak；material system 报告 `1 meshes, 1 materials, 1 textures`，覆盖 BC6H 纹理上传路径。
- 不把该临时 Duck 场景的 triangles=0 当作视觉验收；本项验收点是 loader/上传/格式路径，不是资产相机取景。

### 2.3 边界

- 仅支持 **UASTC HDR 4×4** 转码到 BC6HU；UASTC HDR 无 alpha，不支持 ASTC HDR/BC6H signed 转码。
- 不新增 BC6H 编码器；KTX2 原生 signed BC6H 可解析，但不会把 signed 与 unsigned 互相转换。
- HDR 纹理仍使用单一 BC6H 链，不做 HDR/LDR 自动降级到 RGBA16F；不支持 BC6H 的设备会走已有纹理创建失败/fallback 路径，需后续显式能力检测。
- 未做 HDR 真实场景/材质视觉矩阵；Duck 上传测试只覆盖格式路径。

## 3. M18.1 GPU morph-only

### 3.1 实现

- `GpuMesh` 的 deform 基础/输出缓冲改为通用 `deformBaseBuffer`/`deformOutputBuffer`，供 GPU skin 与 GPU morph 共用；新增：
  - `morphDeltasBuffer`：按 `vertex-major` 存 `targetCount * vertexCount * 9` 个 float（position xyz、normal xyz、tangent xyz）；
  - `morphWeightsBuffer`：每 target 4 个 float（current weight、previous weight、hasNormals、hasTangents）；
  - `morphTargetCount`、`previousMorphWeights`、`gpuMorphCapable`。
- 仅对 **morph-only** mesh 创建 GPU morph 资源；morph+skin 和 invalid target data 仍走 CPU。默认权重取 mesh 权重，逐帧由 render object 权重覆盖。
- `Mesh::computeMorphedBounds()` 只累加 position delta，给 GPU path 提供 exact local AABB；GPU path 仍逐帧更新 `object.worldBounds`。
- `skinning.cs.sc` 扩展为 morph + skin 通用 compute：
  - `u_skin_params.x/y/z = vertexCount/jointCount/morphTargetCount`；
  - slot 5/6 读 morph delta/weights；morph 按当前权重累加 pos/normal/tangent，并按 target flag 归一化；
  - `previousPosition` 用 previous morph weights 计算，首帧 previous weights 等于 current；
  - `jointCount == 0` 时跳过 skin，输出 morph 结果；skin-only 仍走原 LBS 路径。
- `ForwardRenderer` 在原 GPU Skinning compute pass 中增加 morph dispatch：morph mesh 绑定 dummy skin slots，skin mesh 绑定 dummy morph slots；新增 `gpu morph` requested/active/meshes/vertices/dispatches 诊断、DebugUI 行和 render-test 日志。
- `--gpu-skinning/--no-gpu-skinning` 同时控制 skin 与 morph；无独立 morph 开关。

### 3.2 验证

只跑相关测试，未跑全量 smoke/ctest。

- `hbg_tests -tc="*morph*"`：**2/2，42 assertions**，覆盖 `computeMorphedBounds` 与 CPU morph 一致性。
- `hbg_tests -tc="*skin*"`：**6/6，71 assertions**，确认 shader 扩展没有破坏 skin 数据路径。
- 合成 unlit morph triangle（静态 weight=0.5，256×256）：
  - 日志：`gpu morph: requested=true active=true meshes=1 vertices=3 dispatches=1`；
  - D3D11 CPU vs GPU：**0 diff / 0 px**；
  - Vulkan CPU vs GPU：**0 diff / 0 px**；
  - `--no-gpu-skinning` 日志为 `requested=false active=false`，CPU 回退成功。
- CesiumMan skin 回归（3 frames、640×360）：
  - D3D11 CPU vs GPU：**1 px / max1 ULP**；
  - Vulkan CPU vs GPU：**1 px / max1 ULP**；
  - 该差异是 shader 扩展后的浮点精度残差，接受；未改变 skin 数学约定。
- `skinning.cs.sc` 已重新编译 DXBC + SPIR-V（O3，Werror）。

### 3.3 边界

- 仅 **morph-only** 启用 GPU；morph+skin 组合仍 CPU fallback，待后续项接入。
- M18.1 本身仍用 CPU exact AABB（O(vertices × targets)，并分配临时 active-target 列表）；M18.2 已补 GPU bounds readback/history。
- morph delta 为 dense 9 float/target/vertex，无 sparse/top-N/压缩；大 morph 资产内存随 target 数线性增长。
- 每 mesh 一次 dispatch；无 async compute、bindless、indirect dispatch。
- 合成测试覆盖 position 路径；normal/tangent morph 由 shader 实现并由代码审查/既有 CPU 语义约束，尚无专门视觉矩阵。

## 4. M18.2 GPU deformation bounds/readback

### 4.1 实现

- 新增 `shaders/passes/deform_bounds.cs.sc`：每 mesh 一个 64-thread workgroup，thread 内对 21-float StorageVertex 的 position 做 per-thread min/max，`SHARED` 数组归约后由 thread0 写 8 个 uint/entry（ordered min xyz、pad、ordered max xyz、pad）。
- 新增 `render/material/deform_bounds.h` 的 ordered-float key 编解码；GPU 与 CPU 共用同一排序/解码规则，避免负坐标排序错误。
- `GpuMesh.deformOutputBuffer` 增加 `BGFX_BUFFER_COMPUTE_READ`，供 bounds pass 读取；`MaterialSystem` 新增所有 mesh 共用的 `deform.bounds` Storage READ_WRITE buffer（每 mesh 8 uint）。
- `ForwardRenderer` 在 GPU Skinning pass 之后增加 `GPU Deform Bounds` compute pass：按 GPU skin/morph mesh 每 mesh dispatch 1 个 workgroup，绑定 deformed output + bounds buffer，`u_bounds_params=(vertexCount,boundsBase,0,0)`。
- `MaterialSystem` 在 sync/init 时创建/重建 bounds buffer；读回用 `bgfx::read`，延迟到 `frameIndex >= readbackFrame` 再解码；`gpuDeformBounds` 保存每 mesh local bounds 历史。
- `updateDeformedMeshes` 首帧/读回未就绪时保留 CPU exact bounds；读回有效后用上一帧 GPU local bounds 变换到 world bounds；bounds buffer/program 不可用时回退 CPU exact bounds。
- 新增 `gpu deform bounds` requested/active/valid/pending/history_uses 诊断、DebugUI 行和 render-test 日志；读回成功首帧记录 mesh、min/max。
- 未新增独立开关，bounds readback 随 GPU deformation 启用；`--no-gpu-skinning` 同时关闭 GPU skin/morph/bounds。

### 4.2 验证

只跑相关测试，未跑全量 smoke/ctest。

- `hbg_tests -tc="*deform bounds*"`：**1/1，18 assertions**，验证 ordered key 单调性、round-trip 与无效 key。
- `hbg_tests -tc="*morph*"`：**2/2，42 assertions**；`hbg_tests -tc="*skin*"`：**6/6，71 assertions**。
- 合成 morph triangle（静态 weight=0.5，256×256，12 frames）：
  - 读回 bounds：`min=(-1.000,-1.000,0.000) max=(1.000,1.000,0.000)`；
  - D3D11 CPU vs GPU：**0 diff / 0 px**；
  - Vulkan CPU vs GPU：**0 diff / 0 px**；
  - `gpu deform bounds: valid_meshes=1 history_uses=1`。
- CesiumMan skin（12 frames、640×360）：
  - 读回 bounds：`min=(-0.451,-0.302,-0.008) max=(0.462,0.194,1.442)`；
  - D3D11 CPU vs GPU：**0 diff / 0 px**；
  - Vulkan CPU vs GPU：**0 diff / 0 px**；
  - `history_uses=1`，说明 bounds 历史实际参与 culling/shadow bounds。
- `skinning.cs.sc` 与 `deform_bounds.cs.sc` 已重新编译 DXBC + SPIR-V（O3，Werror）；未跑全量 shader 构建。

### 4.3 边界

- 首帧到 readback 完成前使用 CPU exact bounds；之后使用上一帧 GPU bounds，权重/动画剧烈变化时可能有一帧 bounds 滞后。
- bounds reduce 为每 mesh 一个 64-thread workgroup；每线程循环处理多个 vertex，适合 v1 验证，不是大规模 GPU 并行 reduce 的最终形态。
- bounds 读回依赖 `bgfx::read` 延迟；readback pending 时继续使用上一帧历史，不阻塞渲染。
- 仅 GPU skin/morph 路径使用 GPU bounds；纯 CPU deformation 仍走 CPU exact bounds。
- 未做 GPU-driven culling 直接消费 bounds、async compute、per-submesh bounds、multi-draw 或 top-N 压缩。

## 5. 已确认的现有项

- BC5 normal：现有 shader 只读取 normal map 的 `.xy` 并重建 Z（`hbgUnpackNormal`），BC5 的 R/G 数据可直接使用；`normalTexture` 以 `srgb=false` 创建，BC5 不附加 sRGB。M18 只需补资产/双后端验证，不改采样语义。
- GPU skinning v1 已存在；M18.1 完成 GPU morph-only，M18.2 完成 GPU deformation bounds/readback；GPU morph+skin 仍 open。
- Draco/BasisU 已有 `HBG_ENABLE_DRACO`/`HBG_ENABLE_BASISU` 和本地源码目录开关；M18 需补 OFF 构建矩阵。
- 压缩纹理/动画/skin/morph 双后端回归作为 M18 收尾验证，不在本次 M18.1 重跑全量。

## 6. M18.0/M18.1/M18.2 修改文件

- `src/gfx/texture.h/.cpp`
- `src/asset/texture_loader.h/.cpp`
- `src/asset/mesh.h/.cpp`
- `src/render/material/material_texture_array.cpp`
- `src/render/material/material_system.h/.cpp`
- `src/render/material/deform_bounds.h`
- `src/shader/shader_key.h`
- `src/shader/shader_library.h/.cpp`
- `src/render/passes/forward_renderer.h/.cpp`
- `src/app/debug_ui.h/.cpp`
- `src/app/application.cpp`
- `src/app/render_test.cpp`
- `src/app/backend.cpp`
- `shaders/passes/skinning.cs.sc`
- `shaders/passes/deform_bounds.cs.sc`
- `shaders/manifest.json`、`shaders/variants.json`
- `tests/asset/test_gltf.cpp`
- `tests/gfx/test_gfx_types.cpp`
- `tests/render/test_material_texture_array.cpp`
- `tests/render/test_deform_bounds.cpp`
- `tests/CMakeLists.txt`

## 7. 后续 M18 候选

1. GPU morph+skin 组合：当前 morph-only 已 done；组合仍 CPU fallback。
2. BC5 normal 验证：真实 BC5 KTX2 资产，normal map 与 RGBA8 参考双后端。
3. 真实 Khronos/商业资产矩阵：Duck、CesiumMan、Sponza 等按可用资产分级。
4. Draco/BasisU OFF 构建、压缩/动画/skin/morph 双后端回归。
5. A06 关闭条件全部满足后回填 `docs/m12-checklist.md` A06。