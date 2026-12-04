# HDRP Water 剩余能力需求与实施计划

> 状态：规划中，后续按阶段实现并逐阶段验收。
>
> 范围：`hdrp-bgfx` 的 water surface / underwater / foam / simulation / reflection / Water GBuffer 等渲染能力对齐 HDRP。只覆盖 renderer 行为，不覆盖 Unity Editor/Gizmo/水脚本交互 UI。
>
> 参考实现：`E:\Learn\Graphics\Packages\com.unity.render-pipelines.high-definition\Runtime\Water` 及其 shaders。

## 1. 当前基线

已经完成并可回归的能力：

- flat-plane underwater absorption、water surface、underwater Snell window、screen-space refraction、caustics v1。
- water surface reflection probes v1（现有 4 个 active static probe + sky fallback）、smoothness fade、IBL roughness、water mask v1。
- foam v1、foam erosion texture、simulation foam mask、deep foam、underwater deep foam、wind attenuation。
- Pool surface、River bands、current、ripples toggle、orientation、large/ripples wind amplitude、large/ripples chaos。
- Ocean ripples toggle。
- large current map v1（仅 large band 的 RG 方向图 + region/influence）。

当前最大缺口集中在：

- current map 只完成 large band v1，ripples map 和完整 current 语义未接。
- Ocean 仍只有两个程序化分量，没有 HDRP 三 band 谱。
- water mask 仍是 R/G 两 band 近似。
- 仍是解析程序化波，没有 FFT/CPU-GPU simulation。
- 没有 simulation foam buffer/persistence、Water GBuffer/WaterLine、water mesh。
- 反射只有现有 probe/sky，没有 planar/SSR/完整 probe hierarchy。
- underwater/fog/waterline/caustics 仍是解析近似，没有完整集成。

## 2. 共同约束

### 2.1 原代码对齐

每个需求先确认 HDRP 原始实现，再决定本项目的近似边界。必须记录：

- HDRP 文件与 `file:line`。
- 本项目的输入 sidecar 字段、uniform、texture stage、pass。
- 与 HDRP 的明确差异；差异不能只写在代码注释里，要写进 `docs/m12-checklist.md` 和 `docs/m2-checklist.md`。

关键参考入口：

| 主题 | HDRP 参考 |
| --- | --- |
| band count / preset | `HDRenderPipeline.WaterSystem.Utilities.cs:39-51`、`WaterSurface.Simulation.cs:261-342`、`WaterSurface.Presets.cs` |
| current map | `WaterSurface.Current.cs`、`HDRenderPipeline.WaterSystem.cs:354-368`、`WaterCurrentUtilities.hlsl` |
| spectrum / FFT | `WaterSimulation.compute`、`HDRenderPipeline.WaterSystem.SimulationCPU.cs`、`WaterSurface.Simulation.cs` |
| surface sampling | `SampleWaterSurface.hlsl`、`WaterUtilities.hlsl`、`Water.hlsl` |
| foam | `WaterSurface.Foam.cs`、`FoamUtilities.hlsl`、`SampleWaterSurface.hlsl` |
| underwater / absorption | `UnderWaterUtilities.hlsl`、`AtmosphericScattering.hlsl`、`WaterSystemDef.cs.hlsl` |
| caustics | `WaterCaustics.shader`、`Water.hlsl` |
| water render graph | `HDRenderPipeline.RenderGraph.cs`、`HDRenderPipeline.WaterSystem.cs` |

### 2.2 默认回归

所有新功能默认必须满足以下之一：

1. sidecar 未提供新字段时，旧资产输出 **0 diff**；或
2. 明确标记为 opt-in，默认关闭，只有 CLI 或 sidecar 显式启用才改变输出；或
3. 属于有意改变默认语义时，先在需求文档中写明旧 baseline 被替换的原因，并保留一个 compatibility 开关。

对默认不受影响的改动，必须用改动前截图做 0 diff 回归；不能只和“同一次改动后的 off 路径”比较。

### 2.3 资源预算

- 新 sampler/texture stage 必须在 water pass 的现有 stage 表中登记；当前 large current map 已占 stage 4，不能假设 stage 5/6 永远空闲。
- 新增 MRT/RT 必须检查 `maxFBAttachments`、格式、显存、D3D11/Vulkan caps，并有不支持时的 fallback 和一次性日志。
- 新 shared uniform 才走 `config/uniforms/*.idl` 生成；water 的局部 uniform 沿用现有 manual uniform 方式，除非有跨 pass 共享需求。
- 不为单个功能无条件增加 full-res draw；需要按 HDRP 的 opt-in/quality gate 控制。

### 2.4 验证范围

后续仍只跑与改动相关的验证，不跑全量 smoke/ctest：

- `hbg_tests -tc="*water*"`；如改 probe/reflection，再加 `-tc="*reflection probe*"`。
- targeted shader：`baked_gi_forward_composite`；新增 shader pass 时只编译相关 pass。
- D3D11/Vulkan、forward/deferred、1.0/0.5 scale 的 on/off 截图。
- 默认路径 0 diff；on/off 截图必须记录 PSNR/change px/max diff，不能只写“看起来正确”。
- 需要新 fixture 时，优先复用现有 `m125_water_surface_*` fixture 的 glTF，只新增 sidecar/texture。
- 最后跑 `py -3 tools/idl_gen.py --check`、`py -3 tools/shader_build.py --plan-check shaders/variants.json`、`git diff --check`。

## 3. 总路线图

| ID | 需求 | 优先级 | 规模 | 风险 | 依赖 |
| --- | --- | --- | --- | --- | --- |
| W1.0 | ripples current map v1 | P0 | S | 低 | large current map |
| W1.1 | current map 语义 v2（orientation/sector/swizzle/相位） | P1 | M | 中 | W1.0 |
| W1.2 | current decal workflow / local flow | P2 | M | 中 | W1.1 |
| W2.0 | Ocean 三 band 谱 + per-band fade | P0 | M | 中 | 现有 bands/ripples |
| W2.1 | water mask 三通道 | P1 | S | 低 | W2.0 |
| W3.0 | FFT water simulation 核心 | P1 | L | 高 | W2.0 |
| W4.0 | simulation foam buffer/persistence | P1 | L | 高 | W3.0 |
| W4.1 | foam erosion/deep foam 精确 LOD/current | P2 | M | 中 | W4.0 |
| W5.0 | water mesh / instanced quads / geometry type | P2 | L | 高 | W3.0 |
| W5.1 | Water GBuffer / WaterLine / profile / exclusion | P1 | L | 高 | W5.0 |
| W5.2 | transparent water sampling / waterline 集成 | P2 | M | 中 | W5.1 |
| W6.0 | planar / SSR / 完整 probe hierarchy | P2 | L | 高 | W5.0 |
| W7.0 | underwater fog / profile / exclusion / waterline | P2 | L | 高 | W5.1 |
| W7.1 | simulation caustics / underwater back-face | P3 | L | 高 | W3.0、W7.0 |

建议每完成一个 gate 再进入下一个大阶段：`W1 → W2 → W3 → W4 → W5 → W6/W7`。

## 4. 详细需求

### W1.0 Ripples current map v1

**目标**

在已有 large current map 的基础上，补 HDRP 的 ripples current map，驱动 ripple band 的方向。

**参考**

- `WaterSurface.Current.cs:58-84`：`supportRipplesCurrent`、`ripplesCurrentMap`、`ripplesCurrentRegionExtent`、`ripplesCurrentRegionOffset`、`ripplesCurrentMapInfluence`。
- `HDRenderPipeline.WaterSystem.cs:359-368`：`_Group1CurrentRegionScaleOffset` 和 `_CurrentMapInfluence`。
- `WaterCurrentUtilities.hlsl:81/127`：group1 UV 与采样。

**建议 sidecar**

- `water.surface.ripplesCurrentMap`：可选 texture，RG 方向编码，`0..1`。
- `water.surface.ripplesCurrentRegionExtent`：默认 `[100,100]`。
- `water.surface.ripplesCurrentRegionOffset`：默认 `[0,0]`。
- `water.surface.ripplesCurrentMapInfluence`：默认 `1`，clamp `0..1`。

**实现范围**

- water settings/parser/sanitize/test 增加 ripples map image、region、influence。
- 复用 large map 的 texture loader、revision、fallback、uniform 模式；不复制实现。
- shader 增加 per-band large current / ripples current 的采样入口，ripples branch 使用 ripples map；large branch 保持 large map。
- `ripples=false`、Pool、无 map 时保持现有行为；ripples map 缺省时的 fallback 规则必须明确并测试。

**验收**

- 新增 fixture：`m125_water_surface_ripple_current`。
- on/off D3D11/Vulkan full/half、forward/deferred；默认 no-map 0 diff。
- `hbg_tests -tc="*water*"` 新增 parser/sanitize/effective 断言。
- targeted shader 2/2。

**限制**

- 仍是解析波的方向近似；不包含 current 的 sector/swizzle/phase 语义，留给 W1.1。

### W1.1 Current map 语义 v2

**目标**

把 current map 从“绝对方向混合”提升到接近 HDRP 的 directional map 语义，并补齐 current speed/phase。

**参考**

- `WaterCurrentUtilities.hlsl:44-59/127`：`EvaluateAngle`、`DecompressDirection`、`SampleWaterGroup0CurrentMap`。
- `WaterSurface.Current.cs:18-42/58-84`：large/ripples Region/Influence。
- `WaterSurface.Simulation.cs:394-435`：`largeCurrentSpeedValue`/`ripplesCurrentSpeedValue` 和 `patchCurrentSpeed`。
- `HDRenderPipeline.WaterSystem.cs:354-368`。

**需求**

- map direction 相对 group orientation 解码，而不是直接覆盖绝对角度。
- 支持 map B 的符号/权重语义；明确 A 是否保留给 decal/foam mask。
- 支持 large/ripples 独立 current speed；`currentSpeed` 作为兼容 fallback。
- current map 对 phase advection 的作用与 HDRP 对齐；不再只是旋转法线。
- 对 Group0/Group1 的 region/influence 和 fallback 规则做明确测试。

**验收**

- 新增 fixture：`m125_water_surface_current_semantics`。
- map 方向 0/90/180/270、influence 0/0.5/1、large/ripples 独立 speed 的 on/off 截图。
- 旧 `currentSpeed`/`currentDirection` sidecar 保持 0 diff。
- Pool 明确忽略 large/ripples current map；如 HDRP Pool 有差异，单独记录。

### W1.2 Current decal workflow / local flow

**目标**

支持 HDRP 的 current decal workflow，不再要求整张 world-XZ 静态 map 覆盖全局。

**参考**

- `WaterSurface.Current.cs` 的 `supportLargeCurrent`/`supportRipplesCurrent`。
- `WaterCurrentUtilities.hlsl` 的 `WATER_DECAL_COMPLETE` 分支、`EvaluateDecalUV`。
- `HDRenderPipeline.WaterSystem.cs:354-368`。

**需求**

- current map 可来自 decal/局部 region，而不是固定 extent/offset。
- decal 的 position/rotation/scale 与现有 decal 系统的坐标约定一致。
- 无 decal 时回退 W1.0/W1.1 的静态 map。
- 不影响现有 decal/water mask 的 stencil/RT 预算。

**验收**

- fixture：`m125_water_surface_current_decal`。
- decal on/off、旋转、缩放、越界 region 的 D3D/VK + forward/deferred 截图。
- 无 decal 时与 W1.1 结果 0 diff。

### W2.0 Ocean 三 band 谱 + per-band fade

**目标**

把 Ocean 从当前 `large + ripples` 两分量扩展到 HDRP 的 band0/band1/band2；保留 ripples off 时的两 band 语义。

**参考**

- `HDRenderPipeline.WaterSystem.Utilities.cs:39-51`：Ocean `3/2` band。
- `WaterSurface.Simulation.cs:261-300`：`patchSizes.x/y/z`、`patchOrientation`、`patchWindSpeed`、`patchWindDirDampener`。
- `WaterSurface.Presets.cs`：Ocean preset、band0/band1 fade。

**需求**

- 新增 band1 的独立大波分量；band2 使用 10m ripple。
- 支持 `largeBand0FadeStart/Distance`、`largeBand1FadeStart/Distance`、`ripplesFadeStart/Distance` 的等价配置。
- water mask 与 band weight 正确对应；不得把 band1 继续当成 ripples。
- 默认/旧 sidecar 的兼容策略必须明确：建议先用 opt-in（例如 `oceanThreeBand` 或 `bandCount`）验证，再决定是否切换默认。

**验收**

- fixture：`m125_water_surface_ocean_three_band`。
- 三 band vs 两 band on/off；跨后端、0.5 scale、deferred。
- 显式 `ripples=false` 时确认 2 band 行为。
- 默认旧 sidecar 0 diff（若采用 opt-in）。

### W2.1 Water mask 三通道

**目标**

把 water mask 从 R/G 两 band 近似扩展到 HDRP 的 RGB 三 band mask。

**参考**

- `SampleWaterSurface.hlsl:64-73`：`float4 waterMask = ...; _WaterMaskRemap.xxx + waterMask.xyz * _WaterMaskRemap.yyy`。
- `WaterSurface.WaterMask.cs:23-47`。
- `HDRenderPipeline.WaterSystem.cs:354-356`：`_WaterMaskRemap`。

**需求**

- R/G/B 分别控制 Ocean band0/band1/band2；River 仍按 R/G 映射。
- alpha 的用途要与现有 foam mask 路径分开，不能悄悄改变 foam 行为。
- 无三 band 模式时保持 R/G 旧行为；all-white mask 必须与 no-mask 0 diff。

**验收**

- fixture：`m125_water_surface_water_mask3`。
- 三通道 on/off、单通道隔离、all-white/no-mask、跨后端/0.5/deferred。
- 旧 water mask 截图 0 diff。

### W3.0 FFT water simulation 核心

**目标**

引入 HDRP 的 CPU/GPU spectrum + FFT water simulation，替代当前纯解析波，为 foam、caustics、water mesh 提供基础。

**参考**

- `WaterSimulation.compute`：Phillips spectrum、FFT、displacement/normal。
- `HDRenderPipeline.WaterSystem.SimulationCPU.cs`：CPU simulation、sector/current。
- `WaterSurface.Simulation.cs`：band count、patch size、simulation time、fade。

**需求**

- 至少实现 Ocean/River/Pool 的 band count、patch sizes、spectrum parameters、simulation time 和 displacement/normal 输出。
- 优先 CPU 参考 + GPU compute 双路径，必须允许切换；不能因为 GPU 路径不可用就静默变成错误画面。
- 输出可被现有 water shader 消费；旧解析路径保留 opt-in fallback。
- 明确 CPU readback/async 成本；不允许每帧同步 GPU readback。
- 支持确定性 seed 和固定帧截图。

**验收**

- fixture：`m125_water_surface_fft`。
- GPU vs CPU reference、D3D11/Vulkan、forward/deferred、0.5 scale。
- 固定相机 3 帧截图；重复运行确定性。
- 1080p/300 帧性能记录；如果成本超门禁，必须保留 analytic fallback。

### W4.0 Simulation foam buffer / persistence

**目标**

把 foam 从程序化 Jacobian 近似迁移到 HDRP 的 simulation foam buffer，并支持跨帧 persistence。

**参考**

- `WaterSurface.Foam.cs`：`HasSimulationFoam`、foam fields。
- `SampleWaterSurface.hlsl:352-371`：foam mask/erosion。
- `FoamUtilities.hlsl:6-100`：FoamMask、FoamErosion。
- `WaterSimulation.compute` / `HDRenderPipeline.WaterSystem.SimulationCPU.cs`：foam 输入。

**需求**

- 新增 simulation foam buffer（GPU 或 CPU reference），与 FFT simulation 对齐。
- 支持 persistence / lifetime、foam source Jacobian、wind attenuation。
- 现有 `simulationFoamMask`/`foamTexture` 输入接入新路径；旧 sidecar 不提供时保留 foam v1。
- 明确 Pool 的 simulation foam 关闭语义。

**验收**

- fixture：`m125_water_surface_sim_foam`。
- static/orbit/camera 运动、0.5 scale、D3D/VK、forward/deferred。
- foam on/off、persistence on/off、mask on/off。
- 旧 foam/erosion/mask 截图 0 diff（未启用新路径时）。

### W4.1 Foam erosion / deep foam 精确 LOD/current

**目标**

补齐 HDRP 的 foam erosion LOD、deep foam、current-driven foam。

**参考**

- `SampleWaterSurface.hlsl:537-560`：deep foam 与 `FoamErosion(..., false, 4)`。
- `WaterUtilities.hlsl:234-246`：`SCATTERING_FOAM_BRIGHTNESS`、deep foam scattering。
- `FoamUtilities.hlsl:75-97`。

**需求**

- deep foam 使用正确 LOD/texture sample，而不是同一程序化值。
- surface/deep foam 的 lifetime、brightness、jacobian over-estimation 与 HDRP 对齐。
- current map/current speed 能影响 foam 方向，不只影响波 normal。
- 保留 Pool 特例。

**验收**

- fixture：`m125_water_surface_sim_foam_deep`。
- deep on/off、LOD on/off、current on/off；跨后端/0.5/deferred。
- 旧 deep foam/underwater 截图 0 diff（新路径关闭时）。

### W5.0 Water mesh / instanced quads / geometry type

**目标**

从解析 flat plane 扩展到 HDRP water geometry：infinite、instanced quads、custom mesh，并保留 flat plane fallback。

**参考**

- `WaterSurface.cs`：`geometryType`、custom mesh、tessellation。
- `HDRenderPipeline.RenderGraph.cs` 的 water pass。
- `WaterSurface.Simulation.cs` 的 water-to-world / world-to-water 变换。

**需求**

- sidecar 支持 `geometryType: infinite|instancedQuads|customMesh`。
- 支持自定义 mesh 的 position/normal/UV/tangent；infinite 继续解析平面。
- 水面 vertex displacement 可来自 W3.0 simulation；无 simulation 时保持解析路径。
- 裁剪、draw list、shadow/MV 行为明确。

**验收**

- fixture：`m125_water_surface_mesh`（instanced quads + custom mesh）。
- D3D/VK、forward/deferred、camera 俯视/侧视/水下。
- 无 geometry 字段时 flat plane 0 diff。

### W5.1 Water GBuffer / WaterLine / profile / exclusion

**目标**

引入 HDRP Water GBuffer/WaterLine 数据，让 water 与透明、underwater、fog、反射共享一致的水面信息。

**参考**

- `HDRenderPipeline.RenderGraph.cs` water 相关 pass。
- `WaterSystemDef.cs.hlsl`：`WaterSurfaceProfile`、profile index。
- HDRP water/underwater profile、waterline、exclusion。

**需求**

- 输出 water surface depth/normal/roughness/foam/caustics 等所需通道；格式和附件数按预算。
- 提供 WaterLine buffer 或等价屏幕空间 mask，供 underwater/transparent/fog 使用。
- 支持 profile index/exclusion；无支持时 fallback 当前解析路径。
- 新 RT 数量、格式、D3D11/Vulkan cap、`maxFBAttachments` 检查。

**验收**

- fixture：`m125_water_surface_waterline`。
- waterline/underwater/transparent/fog 的 D3D/VK、forward/deferred、0.5 scale。
- 无 Water GBuffer 时旧截图 0 diff；开启后验证边界稳定性。

### W5.2 Transparent water sampling / waterline 集成

**目标**

让透明物体正确采样 water surface/WaterLine，不再只按 opaque depth 粗略分类。

**参考**

- HDRP water/underwater transparent 路径。
- `Water.hlsl`、`UnderWaterUtilities.hlsl` 的 forward/underwater 采样。
- 现有 transparent prepass/refraction 队列。

**需求**

- 透明像素判断水面覆盖/水下状态；支持 waterline 的软边界。
- 与现有 per-pixel refractive sorting、pre-refraction/refraction 队列兼容。
- 不破坏 split on/off 0 diff；不支持时 fallback opaque-depth 分类。

**验收**

- fixture：`m125_water_surface_transparent`。
- transparent above/below waterline、forward/deferred、D3D/VK。
- 旧透明/refraction water sampling 截图 0 diff（新路径关闭时）。

### W6.0 Planar / SSR / 完整 probe hierarchy

**目标**

水面反射从 sky + 现有 4-slot probe 扩展到 planar/SSR/完整 probe hierarchy。

**参考**

- HDRP reflection probe hierarchy / water reflection 路径。
- 现有 `ReflectionProbe`、`ProbeManager`、`hbgSampleProbeReflection`。
- HDRP `ScreenSpaceReflections.compute` 等。

**需求**

- planar reflection 可选；先做单平面/单 reflection RT，再扩展。
- SSR 复用现有 M2.5 路径，按水面法线/roughness 生成权重。
- probe hierarchy 支持完整 slot/fallback/blend，不只是前 4 个 active probe。
- 无 opt-in 时旧 sky/probe 行为 0 diff。

**验收**

- fixture：`m125_water_surface_planar_ssr`。
- planar on/off、SSR on/off、probe hierarchy 数量变化、跨后端/0.5/deferred。
- 现有 `m125_water_surface_probe`/`sky` 0 diff（默认关闭时）。

### W7.0 Underwater fog / profile / exclusion / waterline

**目标**

把 flat-plane absorption 扩展为 HDRP 原生的 underwater/fog/profile/exclusion 集成。

**参考**

- `UnderWaterUtilities.hlsl:153-197`。
- `AtmosphericScattering.hlsl`。
- `WaterSystemDef.cs.hlsl` 的 `WaterSurfaceProfile`。
- HDRP waterline/underwater view 文档与 pass。

**需求**

- profile index/exclusion 支持多个 water volume；flat plane 仍为兼容 fallback。
- water surface 接入场景 fog（不再水面无雾）。
- waterline 边界进入 underwater/fog/transparent 判定。
- 不要求同时接全部 HDRP profile 参数；先做 index/exclusion/fog 的 v1。

**验收**

- fixture：`m125_water_surface_underwater_v2`。
- above/below/waterline 附近、fog on/off、profile/exclusion on/off、跨后端/0.5。
- 旧 absorption/surface 截图 0 diff（默认关闭时）。

### W7.1 Simulation caustics / underwater back-face

**目标**

用 simulation 输出驱动 caustics 与水下 back-face 光照，替代程序化 Jacobian。

**参考**

- `WaterCaustics.shader:35-111`。
- `Water.hlsl:759-782/779`。
- `WaterUtilities.hlsl:137-218`。

**需求**

- caustics 使用 simulation caustics texture/mip 或等价数据，而不是只有解析 Jacobian。
- 支持 virtual plane mesh、directional shadow、水下 back-face/volumetric caustics（可分 v1/v2）。
- TIR/underwater reflection 与现有 Snell 路径兼容。
- 无 simulation 时回退现有 caustics v1。

**验收**

- fixture：`m125_water_surface_caustics_sim`。
- above/underwater、directional shadow on/off、跨后端/0.5/deferred。
- 旧 caustics/underwater Snell 截图 0 diff（simulation 关闭时）。

## 5. 横切验收模板

每个需求至少产出：

1. **代码**：settings/parser/sanitize（如需要）、renderer binding、shader、fallback。
2. **测试**：sidecar 解析/默认/sanitize/effective 断言；必要时新增 helper 的 pure CPU 测试。
3. **截图**：on/off 至少 D3D11 full；相关范围再加 Vulkan、0.5 scale、deferred；记录 PSNR/change px/max。
4. **默认回归**：未提供新字段或 opt-in 关闭时，与改动前 baseline 0 diff。
5. **文档**：`README.md`、`docs/m12-checklist.md`、`docs/m2-checklist.md`，必要时新增 `docs/water-*.md`。
6. **检查**：`hbg_tests -tc="*water*"`、targeted shader、`idl_gen --check`、`shader_build --plan-check`、`git diff --check`。

## 6. 建议 fixtures

| 需求 | fixture |
| --- | --- |
| W1.0 | `m125_water_surface_ripple_current` |
| W1.1 | `m125_water_surface_current_semantics` |
| W1.2 | `m125_water_surface_current_decal` |
| W2.0 | `m125_water_surface_ocean_three_band` |
| W2.1 | `m125_water_surface_water_mask3` |
| W3.0 | `m125_water_surface_fft` |
| W4.0 | `m125_water_surface_sim_foam` |
| W4.1 | `m125_water_surface_sim_foam_deep` |
| W5.0 | `m125_water_surface_mesh` |
| W5.1 | `m125_water_surface_waterline` |
| W5.2 | `m125_water_surface_transparent` |
| W6.0 | `m125_water_surface_planar_ssr` |
| W7.0 | `m125_water_surface_underwater_v2` |
| W7.1 | `m125_water_surface_caustics_sim` |

现有 `m125_water_surface_river`、`m125_water_surface_pool_ripples`、`m125_water_surface_water_mask`、`m125_water_surface_foam*`、`m125_water_surface_probe` 作为默认回归基线复用。

## 7. 风险与决策点

1. **默认输出变化**：Ocean 三 band、FFT、water mesh 都可能改变默认 Ocean 输出；优先 opt-in，确认后再切换默认。
2. **Water GBuffer 预算**：新增 RT/attachment 可能与 deferred/transparent 预算冲突；W5.1 开始前先做 caps/格式/fallback 设计。
3. **FFT 成本**：CPU/GPU simulation 的更新频率、readback、异步队列必须定策略；不能每帧同步 readback。
4. **current map 语义**：当前 large map v1 是绝对方向近似；W1.1 要明确是否兼容旧数据，以及 B/A 通道约定。
5. **waterline/transparent**：transparent 分类、refraction sorting、waterline mask 的优先级与兼容性需要单独验收，不能只看水面像素。
6. **反射层级**：planar/SSR/probe hierarchy 的组合会放大 GPU/带宽成本；按 feature gate 分离。

## 8. 建议执行顺序

1. **W1.0**：ripples current map v1，最小增量，沿用 large map 结构。
2. **W1.1**：current 语义 v2，补 orientation/sector/swizzle/phase。
3. **W2.0/W2.1**：Ocean 三 band + water mask 三通道。
4. **W3.0**：FFT simulation 核心，保留 analytic fallback。
5. **W4.0/W4.1**：simulation foam + 精确 erosion/deep foam。
6. **W5.0/W5.1/W5.2**：water mesh → Water GBuffer/WaterLine → transparent sampling。
7. **W6.0**：planar/SSR/probe hierarchy。
8. **W7.0/W7.1**：underwater fog/profile/exclusion/waterline，再 simulation caustics/back-face。

每阶段结束必须给出：

- 本阶段实现了什么、未实现什么。
- 默认回归和 on/off 指标。
- 相关测试/ shader / plan / IDL 结果。
- 下一阶段是否可以安全开始。
