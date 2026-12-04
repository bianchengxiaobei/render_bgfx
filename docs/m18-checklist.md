# M18 A06：资产管线 v2 收尾

> 状态：**M18.0–M18.7 done**（2026-12-04）；**A06 已关闭**（Sponza 资产冻结）。

## 1. 范围

M18 收尾 A06 的剩余项：GPU morph/bounds、KTX2 HDR/BC6H、BC5 normal 语义、真实资产矩阵、可选依赖开关和压缩/动画双后端回归。M18.2 已把 GPU deformation bounds 改为 compute reduce + 异步 readback + 历史 fallback；M18.3 已把 morph+skin 组合接入同一条 GPU compute 路径；M18.4 已用真实 BC5 KTX2 normal map 验证并修正 bindless block 大小；M18.5 已跑可用 Khronos 资产双后端矩阵；M18.6 完成 Draco/BasisU OFF 资产库、完整 app/tests 构建和 focused 运行时验证；M18.7 完成可用资产的 OFF/ON 双后端矩阵并关闭 A06。不做 Unity 编辑器/烘焙/AssetBundle/ShaderGraph 资产 authoring。

## 2. M18.0 KTX2 UASTC HDR / BC6H

### 2.1 实现

- `gfx::TextureFormat` 新增 `BC6H`（signed）与 `BC6HU`（unsigned），映射到 bgfx `BC6H`/`BC6HU`；`textureFormatName()` 同步。
- `ImageAsset::isCompressed()` 识别 BC6H/BC6HU；`toCompressedFormat()` 识别 bimg 原生 KTX2/DDS BC6H/BC6HU。
- BasisU 转码不再拒绝 `cUASTC_HDR_4x4`：
  - UASTC HDR 4×4 → `cTFBC6H`（unsigned BC6H）；
  - ETC1S / UASTC LDR 保持 BC1/BC7；
  - 沿用现有 KTX2 zstd/UASTC HDR 块布局、mip/array/cube 校验和 side 拼接。
- BC6H 每个 4×4 block 为 **16 B**；bindless 材质纹理数组按格式区分 block 大小（BC1 8 B，BC3/BC5/BC6H/BC6HU/BC7 16 B）。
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
- M18.1 先对 **morph-only** mesh 启用 GPU morph；M18.3 已放开 morph+skin 组合；invalid target data 仍走 CPU。默认权重取 mesh 权重，逐帧由 render object 权重覆盖。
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

- M18.1 基准仅 **morph-only** 启用 GPU；M18.3 已接入 morph+skin 组合。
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

## 5. M18.3 GPU morph+skin 组合

### 5.1 实现

- `MaterialSystem::createMesh` 不再用 `morphTargets.empty()` / `skinVertices.empty()` 互斥筛选：skin+morph mesh 同时创建 `deformBaseBuffer`/`deformOutputBuffer`、skin info/influence 缓冲和 morph delta/weight 缓冲；`gpuSkinCapable` 与 `gpuMorphCapable` 同时为 true 才允许组合 GPU。
- `updateDeformedMeshes` 新增组合分支：先更新 joint palette，再更新 morph weights；两者都成功后把 mesh 同时记入 GPU skin dispatch 和 combined 列表；任一失败则回退完整 CPU morph+skin，并恢复 `cpuVertexBuffer`。
- `skinning.cs.sc` 原实现已支持 `jointCount > 0 && morphTargetCount > 0`；本次不重编译 shader，只放开资源创建和 dispatch 参数：
  - `u_skin_params=(vertexCount,jointCount,morphTargetCount,0)`；
  - slot 5/6 绑定 morph delta/weights；先 morph 再 LBS，`previousPosition` 用 previous morph weights 和 previous joint matrices。
- `ForwardRenderer` 的 GPU Skinning pass 对 skin 列表中的 mesh 检查 `morphTargetCount > 0`，自动绑定 morph slot 并设置 `z`；morph-only 列表保持原逻辑。组合 mesh 只 dispatch 一次，但同时计入 skin/morph 诊断。
- 新增 `Mesh::computeSkinMorphedBounds()`：首帧/readback 未就绪时用 CPU morph→skin 的 exact local AABB，避免组合路径错误使用仅 skin bounds。
- DebugUI/render-test 的 `gpu skinning` 与 `gpu morph` 同时显示组合 mesh；`gpu morph` 的 meshes/vertices/dispatches 包含 morph-only 与组合。

### 5.2 验证

只跑相关测试，未跑全量 smoke/ctest。

- `hbg_tests -tc="*combined morph and skin*"`：**1/1，6 assertions**，组合 bounds 与 CPU morph→skin 结果一致。
- `hbg_tests -tc="*morph*"`：**3/3，48 assertions**；`hbg_tests -tc="*skin*"`：**7/7，77 assertions**；`hbg_tests -tc="*deform bounds*"`：**1/1，18 assertions**。
- 合成 unlit skin+morph triangle（morph weight=0.5，joint 平移 y=+0.25，512×512，12 frames）：
  - D3D11 CPU vs GPU：关闭/开启 shadows 均 **0 diff / 0 px**；
  - Vulkan CPU vs GPU：关闭/开启 shadows 均 **0 diff / 0 px**；
  - 日志：`gpu skinning active=true meshes=1 vertices=3 dispatches=1`、`gpu morph active=true meshes=1 vertices=3 dispatches=1`；
  - 读回 bounds：`min=(-1.000,-0.750,0.000) max=(1.000,1.250,0.000)`，`valid_meshes=1 history_uses=1`。
- 回归：合成 morph-only triangle D3D11 CPU vs GPU **0 diff / 0 px**；CesiumMan skin-only（640×360，12 frames）D3D11 CPU vs GPU **0 diff / 0 px**，morph 计数为 0。
- 未改 `skinning.cs.sc`，无需重新编译 DXBC/SPIR-V；bounds shader 也未改。

### 5.3 边界

- 组合路径要求 `gpuSkinCapable && gpuMorphCapable`，并沿用 M18.2 的 GPU bounds buffer；任一侧资源不可用即 CPU fallback。
- 组合仍每 mesh 一次 dispatch；morph/骨骼更新各上传一次缓冲，无 async compute、bindless、indirect dispatch 或 per-submesh 拆分。
- 组合只覆盖 GPU skin+morph；morph+skin 的 normal/tangent 视觉矩阵与动画中权重/关节同时变化未单独做矩阵测试。
- 首帧/readback 前仍用 CPU exact 组合 bounds；之后用上一帧 GPU bounds，可能滞后一帧；CPU fallback 路径保持完整 morph→skin。
- 组合 mesh 的 debug 计数同时进入 skin 与 morph；不是两个独立 dispatch。

## 6. M18.4 BC5 normal 验证

### 6.1 实现与修正

- 用 bimg 生成 128×128 原生 **BC5_UNORM** KTX2（vkFormat=141、supercompression=0），作为真实 BC5 normal map 资产；未走 BasisU 转码，直接覆盖 bimg → `ImageAsset::BC5` → bgfx BC5 上传路径。
- 确认 normal map 采样语义：`normalTexture` 以 `srgb=false` 创建；shader 只读取 `.xy`，由 `hbgUnpackNormal` 重建 Z；BC5 的 R/G 两通道可直接承载切线空间 XY，源图 B 通道不参与。
- 修复 bindless 材质纹理数组的 BC5 block 大小：BC5 是 **两个 BC4 block**，每个 4×4 texel 为 **16 B**，不是 8 B。`bindlessMaterialTextureBlockBytes(BC5)` 从 8 改为 16，避免异构/多 mip 纹理数组的层偏移和 row copy 错位。
- 补 `tests/asset/test_gltf.cpp` 的 BC5 KTX2 fixture（bimg 编码）以及 `test_material_texture_array.cpp` 的 BC5 block/layer 大小断言。

### 6.2 验证

只跑相关测试，未跑全量 smoke/ctest。

- `hbg_tests -tc="*BC5*"`：**1/1，9 assertions**；8×8 BC5 KTX2 加载为 BC5、mip=1、数据 **64 B**（4 blocks × 16 B），未被误判为 8 B/block。
- `hbg_tests -tc="*bindless material texture*"`：**5/5，69 assertions**；BC5 block=16 B，128×128×1 mip 的 layer=16 KiB。
- 临时 128×128 点光 normal quad（512×512，D3D11/Vulkan）：
  - BC5 vs 原始 RGBA8 参考：D3D11/Vulkan 均 **102,305 px / max9**，PSNR **52.57 dB**、mean abs **0.254**；属于 BC5 有损压缩误差，视觉等价。
  - D3D11 BC5 vs Vulkan BC5：**4 px / max1**；RGBA8 参考 D3D11 vs Vulkan：**3 px / max1**。
  - 常量 normal map：BC5 vs RGBA8 D3D11 **0 diff / 0 px**，确认 KTX2 容器、上传、线性采样和 normal 路径一致。
  - 运行日志：`material system: 1 meshes, 1 materials, ... 1 textures`，无纹理上传失败/fallback。
- 相关 loader 单测与矩阵单测均通过；未改 shader，无需重编译 DXBC/SPIR-V。

### 6.3 边界

- BC5 固定为 **16 B / 4×4 block**；R/G 各一个 BC4 block；BC4 的 8 B 不是 BC5。
- 只验证切线空间 normal map 的 `.xy` + 重建 Z；不做 BC5S、ASTC normal、HDRP normal encoding/BC5 normal reconstruction variant。
- BC5 有损，视觉对比不承诺 bit-exact；当前验收以 PSNR/最大 delta 和常量图 0 diff 组合判断。
- 真实商业资产矩阵、normal map mip 链和所有材质变体仍未覆盖；后续仍属 A06 收尾候选。

## 7. M18.5 Khronos 资产矩阵

### 7.1 范围

- 使用 `draco-src/testdata` 自带的 Khronos / glTF Sample Models 子集，不依赖商业资产或外部下载：Box、Duck、CesiumMan、AnimatedMorphCube、SimpleSparseAccessor、TextureSettingsTest、TextureTransformTest、UnlitTest、SheenCloth、ToyCar、SpecGlossVsMetalRough、DragonAttenuation。
- 统一参数：256×256、3 frames、`--camera-orbit`、`--lit-shader-mode=forward`、`--gpu-skinning`、关闭 shadows；D3D11/Vulkan 各渲染一次并比较截图。
- `Sponza` 不在当前仓库可用资产中；商业资产矩阵本轮未执行，不做视觉参考对齐承诺。

### 7.2 验证

只跑资产矩阵与相关动画路径，未跑全量 smoke/ctest。

- 12 个资产 D3D11/Vulkan 均 **exit 0**；无 glTF 加载、纹理上传或 fallback 错误。CesiumMan 仅保留既有的 210 顶点权重归一化 warning。
- D3D11 vs Vulkan 截图差异：
  - 9 个资产 **0 diff / 0 px**；
  - CesiumMan **1 px / max1**；
  - Duck **8 px / max1**；
  - TextureTransformTest **1 px / max1**。
- 资产覆盖：Duck（纹理）、CesiumMan（skin animation，14,018 triangles）、AnimatedMorphCube（morph weights animation）、SimpleSparseAccessor、TextureSettingsTest、UnlitTest、SheenCloth（345,602 triangles）、ToyCar（326,810）、DragonAttenuation（404,987）、SpecGlossVsMetalRough 等；均能进入 forward 渲染。
- `AnimatedMorphCube` 额外做 512×512、12 frames 的 CPU vs GPU：
  - D3D11 CPU vs GPU **0 diff / 0 px**；
  - Vulkan CPU vs GPU **0 diff / 0 px**；
  - 日志：`gpu morph active=true meshes=1 vertices=24 dispatches=1`；
  - 读回 bounds `min=(-0.010,-0.010,-0.010) max=(0.010,0.010,0.010)`，`history_uses=1`。
- CesiumMan skin 已由 M18.1/M18.3 覆盖 12 帧 CPU/GPU 0 diff；本矩阵补齐其作为 Khronos 资产的 3 帧双后端稳定性。

### 7.3 边界

- 矩阵只验证加载/forward 渲染/双后端一致性，不验证 Khronos 参考图的逐像素视觉正确性；当前相机、光照和 tonemap 由本项目 render-test 决定。
- 部分资产使用未完整实现的扩展，例如 `KHR_materials_sheen`、`KHR_materials_clearcoat`、`KHR_materials_transmission`、`KHR_materials_volume`、`KHR_materials_variants`、`KHR_materials_pbrSpecularGlossiness`、`KHR_texture_transform`；这些资产能稳定加载/渲染，但不代表扩展材质语义已实现。
- 没有 Sponza/商业资产、法线贴图 mip 链、所有材质变体和 alpha/透明组合矩阵；Draco/BasisU OFF 构建已由 M18.6 覆盖。

## 8. M18.6 Draco/BasisU OFF 资产管线验证

### 8.1 状态

- 独立 `build/vs2022_off` 配置 `HBG_ENABLE_DRACO=OFF`、`HBG_ENABLE_BASISU=OFF`，完整构建 `hbg_asset`、`hbg_tests`、`hbg` 均成功。
- 外部 VFX 编译错误当前已不再复现：强制 Rebuild `build/vs2022_off/vfx/hbg_vfx_compiler.vcxproj` 通过。本任务未修改 `vfx/` 源文件；此前 `vfx/src/compiler/binary.cpp(42)` 的非法字符错误应按外部 WIP 已更新处理，而不是 OFF 选项问题。

### 8.2 验证

只跑 OFF 相关 focused 测试和 1 帧运行时检查，未跑全量 smoke/ctest。

- OFF `hbg_tests` focused 结果：
  - `glTF loader*`：10/10，242 assertions。
  - `texture loader*`：12/12，133 assertions。
  - `mesh computes*`：2/2，15 assertions。
  - `deform bounds*`：1/1，18 assertions。
  - `bindless material texture*`：5/5，69 assertions。
- standalone OFF loader check 直接链接 `build/vs2022_off/Debug/hbg_asset.lib`（无 Draco/BasisU）：
  - `Box.gltf`、`CesiumMan.gltf`：加载成功。
  - `BoxMetaDraco.gltf`（required `KHR_draco_mesh_compression`）：加载失败，错误 `Draco support is disabled`。
  - 带 optional `KHR_draco_mesh_compression` 的 Box 变体：加载成功，warning `Draco support is disabled; using uncompressed accessors`。
  - `array_etc1s.ktx2` 直接加载：失败，错误 `BasisU KTX2 supercompression support is disabled`。
  - 同时引用 BasisU KTX2 和标准 PNG 源的 glTF：加载成功，warning `decode image ... failed` 后回退 PNG。
  - 原生 BC5 KTX2：加载成功，`format=BC5`，说明 BC5/bimg 路径不依赖 BasisU 转码。
- OFF `hbg.exe` 64×64、1 帧、无 shadows、无 vsync 的 runtime 检查：
  - Box：D3D11 与 Vulkan 均 `render test passed`，截图 0 diff。
  - optional Draco glTF：D3D11 与 Vulkan 均通过，截图 0 diff（警告回退未压缩 accessor）。
  - BasisU KTX2 + PNG fallback glTF：D3D11 与 Vulkan 均通过，截图 0 diff。
  - required Draco glTF `--asset-test`：exit 1，错误 `Draco support is disabled`。

### 8.3 边界

- 未跑全量 ctest/smoke；OFF 下只覆盖 loader、纹理/材质、morph/skin bounds 的 focused 用例和 1 帧 Box/回退资产运行时。
- OFF 下未重跑完整 Khronos 资产矩阵、动画/skin/morph 全量视觉矩阵；这些仍以 M18.1–M18.5 的 ON 构建结果为主要证据。
- 外部 VFX `vfx/` 工作区改动仍属于并行 WIP，本任务未修改；若其再次产生编译错误，应单独处理。

## 9. M18.7 A06 收尾

### 9.1 可用资产双后端矩阵

- OFF `build/vs2022_off`：12 个资产（Box、CesiumMan、Duck、AnimatedMorphCube、SimpleSparseAccessor、TextureSettingsTest、TextureTransformTest、UnlitTest、SheenCloth、ToyCar、SpecGlossVsMetalRough、DragonAttenuation）在 128×128、2 帧、`--gpu-skinning`、`--no-shadows`、`--no-vsync` 下，D3D11/Vulkan 共 24 次 `--render-test` 全部 exit 0 且 `render test passed`；逐资产 D3D11 vs Vulkan 截图均为 **0 diff**。
- ON `build/vs2022` 的 M18.5 矩阵仍是主要高层验证：12 个资产 256×256、3 帧、forward、CPU/GPU skinning 均 exit 0；9 个 0 diff，CesiumMan/Duck/TextureTransformTest 为 max1。
- OFF focused tests 覆盖 loader/纹理/material/bounds：`glTF loader*` 10/10、`texture loader*` 12/12、`mesh computes*` 2/2、`deform bounds*` 1/1、`bindless material texture*` 5/5。
- 压缩/回退路径由 M18.4（原生 BC5 KTX2）、M18.6（Draco required/optional、BasisU→PNG、原生 BC5 OFF）记录；动画/skin/morph 由 CesiumMan、AnimatedMorphCube、M18.1–M18.3 focused tests 覆盖。

### 9.2 Sponza/商业资产

- Sponza 资产当前不在仓库或可用依赖中，且本任务不下载外部商业资产；标记 **frozen**，不作为 A06 阻塞。
- Khronos 可用资产 + 真实 BC5 KTX2 + Draco/BasisU 回退 + focused tests 作为当前真实场景覆盖。

### 9.3 A06 关闭结论

- A06 关闭条件中的 loader、单测、真实场景、压缩纹理双后端加载、sampler wrap/filter 检查已由 M18.0–M18.7 覆盖。
- A06 **closed**；Sponza/商业资产矩阵保留为 frozen；完整 glTF 扩展宇宙/Unity authoring 仍为非目标。


## 10. 已确认的现有项

- BC5 normal：M18.4 已用真实 BC5 KTX2 验证；shader 只读取 `.xy` 并重建 Z，`normalTexture` 以 `srgb=false` 创建，BC5 不附加 sRGB。BC5 block 为 16 B，bindless 偏移已修正。
- GPU skinning v1 已存在；M18.1 完成 GPU morph-only，M18.2 完成 GPU deformation bounds/readback，M18.3 完成 GPU morph+skin 组合。
- Draco/BasisU 已有 `HBG_ENABLE_DRACO`/`HBG_ENABLE_BASISU` 和本地源码目录开关；M18.6 已补 OFF 完整构建和 focused 运行时验证。
- 压缩纹理/动画/skin/morph 双后端回归作为 M18 收尾验证，不在本次 M18.1 重跑全量。

## 11. M18.0–M18.7 修改文件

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

## 12. 后续项

1. Sponza/商业资产矩阵：**frozen**（资产不可用，不阻塞 A06）。
2. OFF 下更广的压缩/动画/skin/morph 矩阵：已有 focused OFF 验证；后续可选。
3. A06 已关闭；进入 M19 A07/B07 收尾。