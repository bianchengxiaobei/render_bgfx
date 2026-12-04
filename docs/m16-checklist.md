# hdrp-bgfx M16 A05 剩余（PBR atmosphere / clouds / local VFX / area-box volumetrics）

> 工程根：`E:\Learn\hdrp-bgfx`。
> 状态：**M16.0–M16.5 done（v1；M16.5 验收完成）**（2026-12-04）；**A05 关闭**；M16 的 PBR/clouds/VFX fog/area light 均为明确标注边界的 v1。
> 前置：M15.0–M15.6 已完成；A05 核心 VBuffer/voxelization/lighting/filtering/sampling 已关闭。

## 1. 范围

- PBR atmosphere：先做 sky-only 单次散射；复用现有 sky/IBL/环境光路径，不替换 M4/M15 的雾。
- 体积云：独立 opt-in，低分辨率 + 上采样优先；不阻塞 M16.1。
- 局部 VFX fog volume：effect bounds → local fog box，进入 M15.6 voxelization 的 density 输入阶段；资产/排序/剔除与 VFX 轨道协调。
- area/box volumetrics：HDRP local volumetric 只走 punctual；本项目单独验证/扩展。
- 每项默认关闭；off 必须保持 M15/M4 基线。

## 2. 子项

| 子项 | 内容 | 状态 |
|---|---|---|
| **M16.0** | PBR atmosphere contract：CPU 生成器、`--pbr-atmosphere`、主方向光取太阳方向、复用 `SkyManager::loadImage` | `done` |
| **M16.1** | PBR atmosphere sky-only v1：Rayleigh/Mie 单次散射、行星/大气/相机高度、太阳方向、RGB 太阳透射率、equirect sky + IBL/SH | `done v1` |
| **M16.2** | Volumetric clouds v1：procedural cloud layer + M15.6 density hook + VBuffer 低分辨率/temporal；无独立 cloud map/sky pass/self-shadow | `done v1` |
| **M16.3** | VFX fog volume v1：VFX effect bounds → local fog box（padding/edge fade/mean free path），共享 scene local fog 路径；无逐粒子 3D 密度纹理 | `done v1` |
| **M16.4** | area light volumetrics v1：rectangle/tube closest-point 近似 + CPU reference；无 area shadow/box volume，默认关闭 | `done v1` |
| **M16.5** | M16 验收：off 路径、双后端、1080p 性能/显存；A05 关闭（v1 边界见 §5） | `done` |


## 3.1 M16.2 procedural cloud layer v1

- 目的：先用最小可验证路径把 clouds 接进 M15 VBuffer，不复制 HDRP 完整 cloud 管线；默认关闭，off 必须保持 M15/M4 基线。
- 实现：
  - `VolumetricFogSettings` 新增 `clouds`、`cloudCoverage`、`cloudExtinction`、`cloudBaseHeight`、`cloudTopHeight`、`cloudScale`、`cloudSpeed`、`cloudColor`；JSON/profile 与 CLI 同步。
  - CLI：`--volumetric-clouds/--no-volumetric-clouds`、`--cloud-coverage`、`--cloud-extinction`、`--cloud-base-height`、`--cloud-top-height`、`--cloud-scale`、`--cloud-speed`；开启 clouds 时自动启用 fog/VBuffer。
  - `fog_density_hook.sc` 用 3D value-noise FBM 生成云密度：高度层 profile、coverage threshold、wind（按 `u_global_time.z` 帧号确定性动画）；返回 `rgb=cloudColor*extinction`、`a=extinction`。
  - 复用 `fog_voxelization.cs.sc` 与 `VolumetricLighting` 的方向光/环境光；低分辨率由 VBuffer 承担，temporal/filtering 复用 M15。
- HDRP 参考：`Runtime/Clouds/*` 的 density/coverage/low-resolution/accumulation 分层；本实现仅 v1 density hook，不实现 cloud map、weather texture、phase/self-shadow、cloud sky、full-res composite。
- 边界：无 self-shadow/cloud shadow、无地面投影、无 cloud sky、无 HDRP cloud map/weather/lighting LUT；`--fog-vbuffer-debug-readback` 的 CPU 参考未包含 clouds，clouds 开启时不用于 0-diff 验收。

### 验证（仅相关测试）

- Shader：`fog_voxelization` DXBC/SPIR-V O3 **2/2**。
- 单测：`hbg_tests -tc="*volumetric clouds*"` **1/33**；`-tc="*volumetric fog settings*"` **3/136**。
- 渲染（640×360，16 帧，`m16_clouds` fixture，96×54×32 VBuffer，filtering+temporal）：
  - clouds on D3D11/Vulkan：**88.60 dB / max2 / 42 px**，exit 0、无 leak。
  - clouds off vs `--no-volumetric-clouds`：**0 diff**。
  - clouds on/off：**18.58 dB / max122 / 145,118 px**（语义差异，不是回归）。
  - 关闭 filtering/temporal 的 debug density 4 帧：D3D11/Vulkan **0 diff**（整数 hash 后）。

## 3. M16.0/M16.1 实现

- 新增 `src/render/atmosphere/pbr_atmosphere.{h,cpp}`：
  - `PbrAtmosphereSettings`：分辨率、view/light samples、planet/atmosphere/camera height、Rayleigh/Mie scale height、Rayleigh RGB 系数、Mie 系数/各向异性、sun intensity；`sanitizePbrAtmosphereSettings()`。
  - `primarySunDirection(RenderScene&)`：取强度最高的方向光，返回指向太阳的方向（`-light.forward`）；无方向光时回退 `(0.3, 0.6, 0.2)`。
  - `renderPbrAtmosphereSky()`：CPU 沿视线积分 Rayleigh/Mie 单次散射，逐通道计算 view/sun transmittance；输出 `RGBA32F` equirect `ImageAsset`。
- 默认 512×256、24 view samples、6 light samples；大气/行星参数按 km；默认太阳能量 20，配合现有 fixed exposure 可用。
- `SkyManager::loadImage()` 复用现有 `EnvironmentProcessor::build/buildSky`，生成 IBL mip 链与 SH9；`ForwardRenderer::setPbrAtmosphereSky()` 只替换 sky/IBL，不改 fog/postpass。
- CLI `--pbr-atmosphere`：优先于 `--sky`；太阳方向来自当前场景主方向光（无则默认）；`--sky-intensity/--sky-rotation` 继续生效。
- 默认关闭；不启用时不生成纹理、不改变 M15/M4 输出。

### HDRP 参考

- `Runtime/Sky/PhysicallyBasedSky/*`（planet/atmosphere、Rayleigh/Mie、optical depth、sun transmittance）。
- 本实现是 **sky-only 单次散射 v1**，不是 HDRP 的完整 LUT/多次散射/臭氧/地面反照率/太阳盘实现。


## 3.2 M16.4 area light volumetrics v1

- 目的：HDRP `VolumetricLighting.compute` 只处理 `LIGHTFEATUREFLAGS_PUNCTUAL`；本项目在 VBuffer lighting 中单独扩展 rectangle/tube area lights，默认关闭。
- 实现：
  - `VolumetricFogSettings.areaLights`（默认 false）、JSON `areaLights`、CLI `--fog-area-lights/--no-fog-area-lights`。
  - `LightBuilder` 已上传 area center/right/up/half-extents；`volumetric_lighting.cs.sc` 对 type 3（rectangle）/4（tube）取 sample point 到 light rectangle/line 的 closest point。
  - 近似衰减：`distanceAttenuation * area/(area+d²)`，phase 用 fog anisotropy/多散射；复用现有 VBuffer 与 directional/ambient。
  - CPU reference：`sampleFogAreaLight()`（closest point/attenuation）；`--fog-vbuffer-debug-readback` 的 lighting CPU 路径同步 area 分支。
- 边界：closest-point v1，不是 HDRP 不存在的 area volumetric 解析积分；无 area shadow、box-shaped light volume、disc；area light intensity 不是物理 lumen 校准。


## 3.3 M16.3 VFX fog volumes v1

- 目的：把 VFX effect 的体积接入 M15 local fog/VBuffer density 路径，先验证资产、culling 和 off/on 行为；默认关闭。
- 实现：
  - scene sidecar `vfx[].fog`：`enabled`、`albedo`、`meanFreePath`、`edgeFade`、`boundsPadding`、`falloff`、`distanceFadeStart/End`；解析/校验在 `scene_loader.cpp`，类型为 `VfxFogSettings`。
  - `makeVfxFogVolume(settings, bounds)` 将 VFX **instance bounds**（含 automatic bounds）扩展 padding 后映射为 `LocalFogVolume` box；edge fade 同时写入 positive/negative fade。
  - `ForwardRenderer::updateLocalFogUniforms()` 在 scene local volumes 后追加可见 VFX 实例的体积；使用 `Effect::isInstanceCulled()`，不可见/无效 bounds 跳过；scene + VFX 共享 `kMaxLocalFogVolumes=8`。
  - VBuffer voxelization 与 screen-space fog 复用同一 local fog 路径；`vfxFog` 仅门控追加，默认 false。`--fog-vfx-volumes/--no-fog-vfx-volumes`，JSON fog profile `vfxFog`；需配合 `--vfx`。
  - CPU debug `m_lastLocalFogVolumes` 同步包含 VFX 体积；VFX 分组条件加入 fog 设置相等，避免不同 fog 的实例错误共享。
- HDRP 参考：`Runtime/Lighting/VolumetricLighting/HDRenderPipeline.VolumetricLighting.cs:1141` 的 `FogVolumeAndVFXVoxelizationPass`（VFX/本地体积共同 voxelize 到 3D density）。本实现是 **effect-bounds v1**，不是 HDRP 逐粒子 raster 3D density。
- 边界：体积由 effect AABB 决定，不是逐粒子密度；automatic bounds 有 readback 延迟；仅 box，无 priority/blend/sort（local fog 加法，无需排序）；最多 8 个 scene+VFX 体积；不写独立 3D density texture。

## 4. M16.5 验收（2026-12-04）

- 原则：只跑与 M16 改动相关的矩阵；未跑全量 smoke/ctest。
- 关闭路径（640×360、8 帧、D3D11、`--no-fog-temporal --no-fog-vbuffer-temporal`，VBuffer 96×54×32）：
  - `m42_local` 默认 vs 显式 `--no-volumetric-clouds --no-fog-area-lights --no-fog-vfx-volumes`：**0 diff**。
  - `m16_clouds` 默认 vs `--no-volumetric-clouds`：**0 diff**。
  - `m16_area_fog` 默认 vs `--no-fog-area-lights`：**0 diff**。
  - VFX 场景无 `--vfx` 时 `--fog-vfx-volumes` vs `--no-fog-vfx-volumes`：**0 diff**。
  - VFX 场景开启 `--vfx` 时默认 vs `--no-fog-vfx-volumes`：**96.53 dB / max1 / 8 px**（VFX 自动 bounds/仿真的极小非确定性；fog 追加路径未启用）。
  - PBR 默认关闭；PBR off 对 M15 旧图 **103.52 dB / max1 / 2 px**（见 §4.1 的 M16.1 条目）。
- 双后端：PBR **70.42 dB**、clouds **88.60 dB**、VFX fog **89.28 dB**、area light **90.84 dB**（640×360 语义/跨后端矩阵，均 exit 0、无 leak）。
- 1080p（RelWithDebInfo、1920×1080、300 帧、VBuffer 160×90×64、D3D11/Vulkan；`tex_mem`/`rt_mem` 来自 bgfx stats）：

| Case | D3D11 fps | Vulkan fps | tex_mem MiB | rt_mem MiB | VBuffer dump |
|---|---:|---:|---:|---:|---:|
| PBR off | 54.3 | 45.3 | 104.41 | 215.48 | 37,094,400 B |
| PBR on | 44.3 | 46.1 | 66.41 | 215.48 | 37,094,400 B |
| clouds off | 53.5 | 46.8 | 104.18 | 215.48 | 37,094,400 B |
| clouds on | 55.5 | 47.0 | 104.18 | 215.48 | 37,094,400 B |
| area off | 51.9 | 47.7 | 104.18 | 215.48 | 37,094,400 B |
| area on | 53.2 | 46.8 | 104.18 | 215.48 | 37,094,400 B |
| VFX fog off | 52.0 | 46.6 | 104.18 | 194.38 | 37,094,400 B |
| VFX fog on | 45.2 | 43.9 | 104.18 | 194.38 | 37,094,400 B |

- 1080p 场景：PBR= `m42_local`（PBR on/off）、clouds= `m16_clouds`、area= `m16_area_fog`、VFX fog= `vfx_fog_scene`；均加 Uffizi sky（PBR on 用生成天空替换）。`rt_mem` 的 VFX 行为独立场景，不能与其它行直接横向比较。
- `VBuffer dump 37,094,400 B = 35.38 MiB`（160×90×64，含 surface/history 预算链）；默认预算 64 MiB，未触发回退；所有 1080p case exit 0、无 leak。
- `gpu_mem_mb` 驱动估算在不同进程间波动大（约 700–1300 MiB），不作为稳定指标；稳定报告 `tex_mem`/`rt_mem` 与 VBuffer dump。
- 性能为单机 300 帧平均值，含启动/warmup；只用于 M16 相对验收，不是生产基准。

## 4.1 M16.0–M16.4 相关验证


- 单测：`hbg_tests -tc="*PBR atmosphere*"` **3/26**；`-tc="*environment*"` **5/10,974**。
- 渲染（640×360，8/16 帧，D3D11/Vulkan，`config/pipeline.json`）：
  - `m42_local` + PBR：D3D/VK exit 0、无 leak；跨后端 **max2 / 3,008 px / 70.42 dB**。
  - `m10_area`（开放天空）+ PBR：D3D/VK exit 0、无 leak；跨后端 **max2 / 5,669 px / 67.36 dB**。
  - PBR on vs off（`m10_area`）：**max148 / 230,400 px / 14.32 dB**（预期语义差异，不是回归）。
  - PBR off + 旧 transparent fog 场景：对 M15 旧图 **103.52 dB / max1 / 2 px**（静态 temporal 极小波动）。
- M16.4：`volumetric_lighting` DXBC/SPIR-V O3 **2/2**；`hbg_tests -tc="*fog area light*"` **1/11**、`-tc="*volumetric fog settings*"` **3/136**。
- M16.4 渲染（640×360、8 帧、`m16_area_fog`、96×54×32 VBuffer，rectangle area light）：area on D3D11/Vulkan **90.84 dB / max2 / 33 px**；area on/off **18.37 dB / max185 / 227,656 px**（语义差异）；exit 0、无 leak；关闭 shadows 的 VBuffer lighting CPU/GPU `max_delta=0.000008`。
- M16.3：单测 `hbg_tests -tc="*VFX fog*"` **3/26**、`-tc="*vBuffer CPU density*"` **2/8**、`-tc="*VFX instances*"` **1/30**、`-tc="*volumetric fog settings*"` **3/136**。
- M16.3 渲染（`vfx/tests/assets/vfx_fog_scene.gltf` + `auto_bounds.vfxb`，640×360、16 帧、96×54×32 VBuffer）：VFX fog on D3D11/Vulkan **89.28 dB / max1 / 53 px**；on/off **20.55 dB / max81 / 99,794 px**（语义差异）；exit 0、无 leak；`--dump-fog` 可见时 `local_volumes=1`，实例移出视锥后 `local_volumes=0`。
- M16.3 screen-space fallback（320×180、8 帧、无 VBuffer）：D3D11/Vulkan **100.51 dB / max1 / 1 px**；on/off **27.39 dB / max20 / 57,600 px**；关闭 shadows 的 VBuffer debug CPU/GPU `max_delta=0.000121`（slice_distance=3.0，VFX 体积参与 CPU 参考）。
- M16.3 默认 off vs `--no-fog-vfx-volumes`：**95.74 dB / max1 / 6 px**（VFX 时间/readback 的极小波动；追加路径未启用）。
- 未跑全量 smoke/ctest。

## 5. 已知边界

- 无云、无太阳盘（方向光仍由现有 lighting 提供）、无多次散射/臭氧/地面反照率/空气透视动态时间；夜间太阳低于地平线时 sky 接近黑。
- 固定参数，尚未接 JSON/Volume/sidecar；CPU 生成在启动时完成，未做运行时重生成/LUT 缓存。
- 未与 M4/M15 雾做大气透视耦合；M16.1–M16.4 为 v1，边界见各节；M16.5 验收已完成，A05 关闭。
- M16.3 仍是 effect-bounds fog，不是逐粒子 3D density；M16.5 的 off 验证是“不改写路径/不启用工作”的 v1 验收。