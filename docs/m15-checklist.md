# hdrp-bgfx M15 Volumetric Fog v2（M12 台账 A05）清单

> 工程根：`E:\Learn\hdrp-bgfx`。
> 状态：**M15.0–M15.6 完成（M15 核心 + density hook 完成）**（2026-12-03；transparent v1，逐层透明留 M16）；M16.1–M16.5 已完成（PBR sky v1、clouds v1、VFX fog v1、area light volumetrics v1、1080p 验收），A05 关闭。本清单对应 `docs/m12-checklist.md` A05；跨里程碑顺序见 `docs/roadmap-m15-m19.md`。
> 前置：M4.0–M4.3 的 screen-space 体积雾（height fog + local volumes + temporal/low-res）、M6/M7 GPU light-list、M10 area lights、M11 shadow context、M13 Volume、M14 reflection probes。
> 原则：先读 HDRP 源码再实现；本文只做索引，冲突时以源码为准；每一步都保留 M4 路径作为回退与回归基线。

---

## 1. 目标与范围

### 做

1. **3D VBuffer/froxel 基础设施**：3D texture + compute image 写入、3D sampler、深度分布、显存预算、debug slice。
2. **Voxelization**：height fog + local fog volumes 的 density/extinction 写入 3D VBuffer；保留 M4.2 的 box/sphere/OBB、density mask、fade 语义。
3. **Volumetric lighting**：方向光/点光/聚光（面光按能力）in-scattering，shadow、Cornette-Shanks 相位、多次散射近似、light list/cluster 裁剪。
4. **Filtering/temporal**：3D bilateral/blur、history 重投影、depth rejection、jitter、history reset。
5. **Atmospheric scattering 采样**：forward/deferred/透明路径按视线在 VBuffer 积分；远处 height fog fallback；保留 fog off 的回退。
6. **Debug/验收**：VBuffer slice、density/scattering/extinction/light-count debug，双后端矩阵、1080p 性能、单测与文档。

### 不做（M15 明确排除或冻结）

- 体积云（Volumetric Clouds）与 PBR atmosphere：放到 M16（见路线图），M15 只留 density hook。
- 局部 VFX fog volume 资产：M16；M15 只保留 voxelization 接口。
- APV / DXR / RT shadows / path tracing、async compute、HDR swapchain：C 类冻结，不写 TODO。
- Unity 编辑器/烘焙/Volume 组件 authoring：sidecar/JSON 仍是资产入口。
- 不改变 M4 的 screen-space fog 路径；VBuffer 不可用时完整回退 M4。

---

## 2. 关键参考

HDRP：

- `Runtime/Lighting/VolumetricLighting/HDRenderPipeline.VolumetricLighting.cs`
- `Runtime/Lighting/VolumetricLighting/VolumeVoxelization.compute`
- `Runtime/Lighting/VolumetricLighting/VolumetricLighting.compute`
- `Runtime/Lighting/VolumetricLighting/VolumetricLightingFiltering.compute`
- `Runtime/Lighting/VolumetricLighting/VBuffer.hlsl`
- `Runtime/Debug/DebugLightVolumes.compute`、`Runtime/Debug/ColorGradient.png`（light-count debug 颜色/上限语义）
- `Runtime/Lighting/AtmosphericScattering/Fog.cs`
- `Runtime/Lighting/AtmosphericScattering/AtmosphericScattering.hlsl`
- `Runtime/Lighting/AtmosphericScattering/OpaqueAtmosphericScattering.shader`
- `Runtime/Lighting/AtmosphericScattering/ScreenSpaceMultipleScattering.compute`
- Core：`Runtime/ShaderLibrary/VolumeRendering.hlsl`

本项目：

- `docs/m4-checklist.md`：M4 的 2D raymarch、local volumes、temporal/low-res 语义和验收基线。
- `src/render/atmosphere/volumetric_fog_settings.*`、`config/uniforms/fog.idl`、`shaders/passes/volumetric_fog*.sc`。
- `src/gfx/texture.*`、`src/gfx/resource_manager.*`、`src/gfx/encoder.*`：3D texture / image3D / 3D sampler 的入口。
- `src/render/passes/forward_renderer.*`：fog graph pass、fallback、debug/CLI。
- `config/pipeline.json`、`src/render/pipeline/frame_settings.*`：能力门控与 per-camera 设置。

---

## 3. 设计决策（M15.0 冻结）

| 决策 | 内容 |
|---|---|
| VBuffer 格式 | `RGBA16F`：RGB = in-scattering/scattering，A = extinction/density；显存与精度优先，必要时评估 `R11G11B10F` 分离通道 |
| VBuffer 尺寸 | 默认 `160×90×64`（1280×720 的 1/8 横向、1/8 纵向、64 深度 slice）；可配置，按 `maxTexture3D`/显存 clamp |
| 深度分布 | v1 均匀分布 + 可切换 log 分布；深度范围取相机 near/far 或 fog `depthExtent` |
| 写入方式 | 每个 voxel 一次 `imageStore`，不做 image3D 原子/混合；voxelization 与 lighting 分开 pass |
| 光照 | 复用 M6/M7 的 light list/cluster；方向光 + 点/聚光优先，面光作为能力项；shadow 通过现有 atlas/context 的 compute 可读路径 |
| 相位/散射 | Cornette-Shanks；多次散射先做 HDRP 近似，不做完整路径追踪 |
| 过滤 | 3D bilateral/blur + temporal reprojection；depth/normal 拒绝；history 双缓冲 |
| 采样 | fog pass 在 scene color 之后、postprocess 之前；透明物体按 depth/每层近似；远处 height fog fallback |
| 回退 | 3D texture/image3D/3D sampler 不可用、compute 不可用或显存不足 → 使用 M4 screen-space 路径，日志一次 |

---

## 4. 子里程碑

| 子项 | 内容 | 状态 | 验收 |
|---|---|---|---|
| **M15.0** | 3D VBuffer 基础设施与契约 | `done`（settings/CLI + 3D gfx + VBuffer allocation + IDL `u_fog_vbuffer` 已全部接入 M15.1–M15.6；显存日志/回退完成） | gfx 3D compute 双后端测试；fog off 0 diff；settings/IDL；显存日志 |
| **M15.1** | Height/local fog voxelization | `done`（height/box/sphere GPU/CPU + M4 box/sphere/mask 0 diff；mask CPU 采样已接，`m42_local` slice3 GPU/CPU `max_delta=0.000082`） | density CPU reference；local box/sphere 与 M4.2 语义；双后端 |
| **M15.2** | Volumetric lighting | `done`（compute + density/lighting VBuffer + directional/point/spot + directional shadow；点/聚光 CPU 对照与 1080p 性能通过；面光按 HDRP local volumetric 的 `LIGHTFEATUREFLAGS_PUNCTUAL` 范围排除，area/box volumetrics 留 M16） | 方向光/点光 in-scattering；shadow on/off；双后端；性能 |
| **M15.3** | Filtering/temporal | `done`（3D bilateral + 双缓冲 history/reprojection/density reject + voxel jitter + history radiance clamp + scene depth/normal history reject；固定相机/相机 orbit/0.5 scale 双后端通过） | 收敛无 ghost；resize/scale/开关 reset；off/on 对比 |
| **M15.4** | Atmospheric scattering 采样/composite | `done`（raymarch 采样 filtered/unfiltered lighting VBuffer + M4 远景 fallback；forward/deferred/透明 v1、0.5 scale/远 fallback 双后端矩阵通过；逐层透明按 v1 opaque-depth 语义记录，留 M16） | fog off 0 diff；forward/deferred/透明；VBuffer vs M4 参考 |
| **M15.5** | Debug + 验收 | `done`（readback slice + `--dump-fog` + lighting/density/extinction/light-count 四通道；forward/deferred/transparent/local box/sphere/mask/shadow/0.5/1080p 双后端矩阵通过；A05 核心回填） | VBuffer slice/dump；双后端矩阵；1080p；A05 核心回填 |
| **M15.6** | 局部 VFX/cloud density hook（stretch） | `done`（`shaders/common/fog_density_hook.sc` 单一扩展点；voxelization 在 base+local 后调用，返回 rgb scattering/a extinction；默认 no-op，布局/IDL 不变） | hook 不改变默认路径；留给 M16 完整 clouds/PBR atmosphere |

---

## 5. 任务明细

### M15.0 3D VBuffer 基础设施与契约

**实现**

- Phase 0 已用 test-only `IMAGE3D_WO`/`SAMPLER3D` shader 在 D3D11/Vulkan 验证 3D image/sampler（`--gfx-test`，`gfx3d=true`），并补 `Texture::update3D`/`ResourceManager::updateTexture3D`；M15.0 仍需把该路径接入 VBuffer 的创建/更新/采样/binding。`TextureDesc.is3D`/`depth`、`Texture::create` 的 `bgfx::createTexture3D`、`Encoder::setImage` 3D image 已具备。
- 新增 gfx 测试（`--gfx-test` 或单测）：RGBA16F/R11G11B10F 3D texture + `IMAGE3D_WO` compute 写入 + `SAMPLER3D` 采样；D3D11/Vulkan 均覆盖。
- 扩展 `VolumetricFogSettings`（或新 `FogVBufferSettings`）：`vBufferResolution`、`vBufferDepthDistribution`（uniform/log）、`vBufferDepthExtent`、`vBufferMaxLights`、`vBufferFiltering`、`vBufferTemporal`、`vBufferHistoryWeight`、`vBufferMultipleScattering`、`vBufferFallbackScreenSpace`。
- `config/uniforms/fog.idl`：VBuffer 尺寸/深度参数/历史参数/3D texture 采样器；`hbg_idl_check` 通过。
- CLI/JSON/DebugUI：`--fog-vbuffer/--no-fog-vbuffer`、`--fog-vbuffer-resolution=WxHxD`、`--fog-vbuffer-depth=uniform|log`、`--fog-vbuffer-max-lights`、`--fog-vbuffer-temporal` 等；`--debug-view=volumetric-fog` 先接 slice 选择。
- 能力/预算：`bgfx::getCaps()->limits.maxTexture3D`、image3D 支持、显存 clamp；首次不可用日志一次并回退 M4。
- 显存日志：分辨率、层数、格式、mip、MB；预算上限（例如 ≤64 MB）与超限回退。

**已落地（2026-12-02）**

- `VolumetricFogSettings` 增加 `vBuffer`、`vBufferWidth/Height/Depth`、`vBufferDepthDistribution`（uniform/log）、`vBufferDepthExtent`、`vBufferMaxLights`、`vBufferFiltering`、`vBufferTemporal`、`vBufferHistoryWeight`、`vBufferMultipleScattering`、`vBufferFallbackScreenSpace`、`vBufferBudgetMB`；默认关闭，M4 路径不变。
- 新增 `parseVBufferResolution`/`parseVBufferDepthDistribution`/`vBufferDepthDistributionName`、`vBufferVoxelCount`/`vBufferBytes`；sanitize clamp 16..512 × 16..512 × 8..128、预算 8..256 MB。
- JSON 支持 `vBufferResolution`/`vBufferDepthDistribution` 及全部 VBuffer 字段；CLI 支持 `--fog-vbuffer`/`--no-fog-vbuffer`、`--fog-vbuffer-resolution`、`--fog-vbuffer-depth`、`--fog-vbuffer-depth-extent`、`--fog-vbuffer-max-lights`、filtering/temporal/history/multiple-scattering/fallback/budget；`application.cpp` 输出 `fog vbuffer:` 配置日志。
- 测试：`hbg_tests -tc="*volumetric fog*,*parseCommandLine parses volumetric fog*"` = 8 cases / 182 assertions；CLI 实跑 `96x54x32 log` 日志正确，`vBufferBytes=2,654,208`。
- `ForwardRenderer::ensureVolumetricFogVBuffer()`：按 `vBufferActive()` 创建 `RGBA16F` 3D texture（`computeWrite`），检查 compute/IMAGE_RW/3D 格式/caps 尺寸/预算；失败日志并回退，`release` 接 settings/scale/shutdown。日志示例：`VBuffer ready 160x90x64 RGBA16F (storage=7.03 MiB, required=14.06 MiB, budget=64.00 MiB, ...)`。
- 验证：D3D11/Vulkan `--fog-vbuffer` render test + `--resize-test` exit 0；`Triangle` 截图 `--volumetric-fog` vs `--fog-vbuffer` SHA256 完全一致（0 diff）。
- 后续 M15.1–M15.6 已把 `fog.idl` VBuffer uniform/sampler、voxelization/lighting/filtering/sampling 全部接入；VBuffer 已参与渲染。

**验收**

- D3D11/Vulkan 的 3D compute/gfx 测试通过；无 validation error。
- `--no-fog-vbuffer` 与 M4.3 基线 **0 diff**；默认保持 M4 路径（M15 开发期 opt-in，验收后评估默认）。
- 单测：settings sanitize、分辨率/深度 clamp、JSON/CLI；`hbg_tests -tc="*fog*,*settings*,*parseCommandLine*"`。

### M15.1 Height/local fog voxelization

**实现**

- 新增 `shaders/passes/fog_voxelization.cs.sc`（compute）：逐 voxel 重建世界位置（按深度分布），计算：
  - height fog：HDRP `Fog.cs:207-273` 的 `ScaleHeightFromLayerDepth`/`HeightFogExponents`、`ComputeHeightFogMultiplier`；
  - local volumes：复用 M4.2 sidecar 数据（box/sphere/OBB、face/distance fade、linear/exponential、density mask），保持与 M4.2 相同权重；
  - 写 `(scattering.rgb, extinction)` 到 VBuffer。
- 新增 CPU reference `evaluateFogDensity(worldPos)`（或复用现有 CPU fog 代码），单测覆盖 height/local/mask/边界；debug slice 与 CPU reference 对齐。
- 预留 VFX/cloud density hook：M15.6/M16 只改 voxelization 的输入，不改 VBuffer 布局。

**已落地（2026-12-02）**

- 新增 `src/render/atmosphere/fog_voxelization.h/.cpp`：`vBufferSliceDistance`（uniform/log 深度分布）、`reconstructWorldPosition`/`vBufferRayDirection`（perspective divide）、`evaluateFogVBufferDensity`（height fog + local box/sphere falloff/extinction/scattering，含 RGBA8 mask 的 CPU bilinear/clamp 采样、plane/tiling/scroll/intensity/invert 语义）。
- 单测覆盖 slice 单调/端点、单 slice、透视重建、height falloff、local 内/外/禁用、局部+全局叠加；`hbg_tests -tc="*vBuffer*,*volumetric fog*"` = 11 cases / 264 assertions。
- 新增 `shaders/passes/fog_voxelization.cs.sc` + `shaders/common/fog_local.sc`：按 `imageSize`/`u_global_invViewProj` 重建 world pos，height + local OBB/mask density，写 `RGBA16F` VBuffer；`u_fog_params5.w` 选择 uniform/log。
- `ForwardRenderer` 增加 `FogVoxelization` compute program/pass，dispatch `(W+7)/8,(H+7)/8,(D+3)/4`，上传 fog/global/pass uniforms 和 local mask samplers；shader 缺失/预算失败回退。
- Shader plan/manifest 更新为 966 tasks（dxbc/spirv 各 483）；`verify_shader_build --verify-cache` 通过（missing/zero/stale/cache mismatch=0）。
- D3D11/Vulkan `--fog-vbuffer` 均输出 `VBuffer voxelization dispatched 160x90x64 (20, 12, 16)`、exit 0；因 raymarch 尚未采样 VBuffer，截图仍与 M4 0 diff。
- 新增 `--fog-vbuffer-debug-readback`：中间 slice blit 到 RGBA16F readback，按相机 invViewProj 重建 center voxel，对比 `evaluateFogVBufferDensity`；输出 `slice_distance`/`max_delta`。
- 验证：D3D11 uniform `160x90x64` gpu/cpu 完全一致 `max_delta=0.000000`；log `96x54x32` `slice_distance=13.556`、`max_delta=0.000002`；Vulkan uniform `max_delta=0.000000`；均 exit 0。
- Debug CPU reference 现在带 enabled local volumes；新增临时 box/sphere sidecar 验证：box `max_delta=0.000043`、sphere `max_delta=0.000039`，D3D11/Vulkan 一致。
- 修复 sphere local fade：shader 上传的是 `1/positiveFade`，sphere 分支原来误把 `facePos.x` 当 fade 长度；改为 `1.0 / facePos.x`（`volumetric_fog.fs.sc` 与 `fog_local.sc`），GPU/CPU 对齐。
- M4.2 场景 VBuffer on/off 同帧截图 0 diff：`triangle_local_fog`（box+mask）SHA256 一致；sphere fixture 也一致。
- mask CPU 对照已接：`evaluateFogVBufferDensity` 接受可选 `ImageAsset` mask 列表，debug readback 传 `scene.images`；新增单测覆盖 mask 0/255、bilinear、intensity、invert、无 mask。`m42_local` 固定相机 slice3 D3D11/Vulkan GPU/CPU `max_delta=0.000082`，同 slice 无 mask `0.000075`、local off `0.000001`；masked density `0.1492` vs unmasked `0.1908`。`hbg_tests -tc="*vBuffer*"` **6/140**。
- 后续 M15.2 消费 VBuffer；mask 仅支持 RGBA8 非压缩纹理的 CPU 对照，压缩/浮点 mask 仍由 GPU 单独处理。

**验收**

- VBuffer density debug slice 与 CPU reference 在采样点一致（允许量化误差，记录 max delta）。
- M4.2 local box/sphere/mask 场景在 VBuffer 关闭/开启下的语义回归；关闭 0 diff。
- D3D11/Vulkan 各自通过；空场景/超大/超小分辨率 clamp。

### M15.2 Volumetric lighting

**实现**

- 新增 `shaders/passes/volumetric_lighting.cs.sc`（compute）：逐 froxel 采样 light list/cluster（方向光 + 点/聚光，面光按能力），计算：
  - 方向光 shadow（复用 shadow atlas/context 的 compute 采样路径；必要时新增 compute 可读的 shadow 采样入口）；
  - Cornette-Shanks 相位（`VolumeRendering.hlsl:271-304`）；
  - 多次散射近似（参考 `ScreenSpaceMultipleScattering.compute` / `VolumetricLighting.compute`）；
  - optical depth/transmittance/in-scattering 写入 VBuffer。
- light 数量上限 `vBufferMaxLights`，按 tile/cluster 裁剪，超限日志；不支持的光类型回退方向光近似或跳过。
- CPU reference（解析/单光源）用于单测；方向光-only 场景先对齐，再补点/面光。
- 当前实现：`volumetric_lighting.cs.sc` 读 density VBuffer，写独立 `RGBA16F` lighting VBuffer（RGB=in-scattering rate，A=extinction）；使用方向光/环境 SH、点/聚光 direct fallback（暂未做 tile/cluster 裁剪与点光阴影）、Cornette-Shanks 相位、多次散射宽相位近似、方向光 shadow atlas/context compute 采样。
- `--fog-vbuffer-debug-readback` 现在同时读回 density 与 lighting 中心 slice；方向光场景 CPU 与 GPU `max_delta=0.000002`（D3D11/Vulkan，shadow on/off 一致）。点/聚光 CPU 对照已通过：`m41_point_scene` 在 `--no-fog-shadows --no-fog-punctual-shadows` 下 D3D11/Vulkan slice 1–3 lighting `max_delta<=0.000002`；聚光中心 fixture `max_delta<=0.000435`（slice 1，D3D/VK 一致），无 leak。
- 面光边界：HDRP `VolumetricLighting.compute:303` 只处理 `LIGHTFEATUREFLAGS_PUNCTUAL`，area light 使用独立 `LIGHTFEATUREFLAGS_AREA`（`LightLoop.cs.hlsl:25-26`），不进入 local volumetric light loop；本实现同样只注入方向/点/聚光，area/box volumetrics 留 M16。
- 1080p 300 帧性能（RelWithDebInfo，`m41_point_scene` / `m41_spot_scene`，VBuffer 160×90×64，filtering+temporal，无 local，3 次取中位/范围）：point VBuffer D3D **66.0 fps（62.2–69.8）** / VK **220.4（209.2–231.6）**，no-VBuffer D3D **75.8（73.0–78.6）** / VK **196.1（191.8–200.3）**；spot VBuffer D3D **76.0（74.5–77.4）** / VK **236.0（228.2–243.8）**，no-VBuffer D3D **71.6（68.0–75.1）** / VK **232.6（231.9–233.3）**。全部 exit 0、无 leak；单次波动明显，按中位/范围记录，不把 VBuffer 开销解释为稳定增益/回退。
- 注意：已新增独立 `u_fog_vbuffer` uniform；MS/filtered/history 不再复用 `params6.w`。

**验收**

- 单方向光/单点光/多光源/带 shadow 的调试图；方向光-only、点光、聚光与 CPU 参考在容差内一致；面光按 HDRP `LIGHTFEATUREFLAGS_PUNCTUAL` 范围排除，area/box volumetrics 留 M16。
- D3D11/Vulkan 通过；light 数 0/1/多灯；shadow on/off；point/spot 1080p 300 帧性能已记录（见上）。
- `fog off` 与 M4 基线 0 diff；`--no-fog-vbuffer` 完全回退 M4。

### M15.3 Filtering/temporal

**实现**

- 新增 `volumetric_lighting_filtering.cs.sc`：3D 3×3×3 bilateral blur，按 extinction 差异加权，读 lighting VBuffer、写独立 filtered `RGBA16F` VBuffer；由 `vBufferFiltering` 门控，失败回退 VBuffer。当前 plan 970 tasks，manifest 待统一构建生成。
- history 双缓冲：按 prevViewProj 重投影、density reject、局部 density 范围校验、radiance min/max clamp、history weight；当前在 depth/filtering/temporal 配置变化时 reset，camera cut 由 `ViewState::historyValid` 门控并失效 VBuffer filtered history。VBuffer voxel jitter 使用 `u_fog_vbuffer.w` 帧号在 voxel 内抖动 sample position。
- scene depth/normal reject 已接：新增 VBuffer 分辨率 `RGBA16F` surface 双缓冲（R=沿视线表面距离，GBA=世界法线），voxelization 在 `z==0` 从 depth/normal buffer 采样并写入；filtering 用 `prevViewProj` 的 `previousUv` 取上一帧 surface，与当前 surface 比较，距离容差 `max(0.05, 2%)`、法线 `dot>=0.9` 才允许 history；filtering 后交换 current/history（不再由 filter 写第二张 2D image，避免 Vulkan image-unit 冲突）。CPU 参考 `fogVBufferSurfaceHistoryMatches` 覆盖 depth/normal 接受/拒绝。
- 验证（640×360，forward，VBuffer 64×36×32，filtering+temporal）：local fog + Uffizi sky 下 D3D11/Vulkan `--debug-view=volumetric-fog` **0 diff**；`--fog-vbuffer-debug-readback --fog-vbuffer-debug-slice=16` density GPU/CPU `max_delta=0`。
- 2026-12-03 追加（m42_local，Uffizi sky，16 帧，camera orbit）：filter+temporal 最终图 D3D/VK **max7 / 34,644 px / 58.52 dB**；filter/no-temporal **max6 / 34,384 px / 58.54 dB**；no-filter **max6 / 34,290 px / 58.55 dB**；0.5 scale filter+temporal **max3 / 34,108 px / 58.64 dB**；固定相机 filter+temporal 32 帧 **max4 / 13,690 px / 62.35 dB**，同一 D3D 下 16→32 帧 **max13 / 55.50 dB**，全部 exit 0、无 leak。新增单测 `vBuffer surface history rejects depth and normal discontinuities`，`hbg_tests -tc="*vBuffer*"` **7/145**。
- 1080p 300 帧性能（RelWithDebInfo，`m42_local`，VBuffer 160×90×64，filter+temporal）：D3D11 **61.6–64.1 fps**；Vulkan **65.5–168.1 fps**（环境波动大，仅记录范围）。该 1080p 运行仍复现仓库当前已有的 4-resource leak，`--no-fog-vbuffer` 同样复现，与 surface history 无关；640×360 功能矩阵全部 exit 0/无 leak。
- history weight、temporal 开关、低分辨率上采样（如果 VBuffer 深度/像素比屏幕低）。
- history debug（可选：`--debug-view=volumetric-fog-history`）。

**验收**

- temporal on 收敛且静态稳定（固定相机 16→32 帧 55.50 dB）；关闭 temporal 与 M4 temporal off 语义可比。
- resize/scale/toggle reset 有日志与单测（`ViewState` history reset 用例已通过）；history 不跨错误帧。
- D3D11/Vulkan 通过；性能记录；debug slice 不改变正常路径。**M15.3 done**。

### M15.4 Atmospheric scattering 采样/composite

**实现**

- `volumetric_fog.fs.sc` 已增加 VBuffer 3D 采样分支：按 view ray 从 near→depth 取 lighting VBuffer，`inScattering += T * rgb * dt`、`T *= exp(-extinction * dt)`；filtered VBuffer 可用时优先采样 filtered，否则 unfiltered。
- 新增 `u_fog_vbuffer.x=depthExtent`、`y=flags(active/filtered/history)`、`z=multipleScattering`；`u_fog_params6.w` 恢复只承载 local volume 容量，避免继续用参数 hack。
- VBuffer 只覆盖 `vBufferDepthExtent`；视线超过该距离时在 `volumetric_fog.fs.sc` 用 M4 height/local fog 继续积分，VBuffer 段与 fallback 段共享 transmittance。默认两个 extent 相等时 fallback 不执行。
- 透明路径按清单采用 M4 的 opaque depth 语义（v1），天空/无几何按 far depth 处理；0.5 scale、远 fallback 与透明 v1 双后端矩阵已通过。逐层透明（在 transparent shader 内按 fragment depth 采样 VBuffer）不在 M15 核心范围，留 M16；当前 transparent 场景与不透明对象共享 opaque-depth 雾合成。
- transparent v1 回归（640×360，16 帧，m125_blend_boxes + Uffizi sky，VBuffer 64×36×32）：D3D11/Vulkan exit 0、无 leak，最终图 **max8 / 33,742 px / 58.71 dB**（平台精度差异）。
- 验证（640×360，forward，local fog + Uffizi sky，`renderScale=0.5`，VBuffer extent=16 / fog extent=64）：D3D11/Vulkan exit 0；跨后端 **max6 / 117,132 px**，同场景 no-VBuffer 基线 **max4 / 39,400 px**（低幅精度差异，无崩溃/验证错误）。
- forward/deferred/透明：
  - forward/deferred opaque 在 scene color 后合成；
  - 透明物体按透明 depth/每层近似（v1 可先沿用 M4 的 opaque depth 语义，文档标注）；
  - sky/无几何保持天空色与 fog 混合。
- 保持 postprocess 顺序；`fog off`/`--no-fog-vbuffer` 完全走 M4 路径。
- 更新 `forward_renderer` 的 graph pass 顺序/门控、diagnostics。

**验收**

- fog off 与 M14/M4.3 基线 **0 diff**。
- VBuffer on vs M4 screen-space on：简单 height/local 场景记录 PSNR/差异图（不是 0 diff，语义不同）；M4 回归不变。
- forward/deferred、透明、0.5 render scale、双后端；D3D/VK 差异记录。
- 采样 debug（VBuffer slice）与最终 fog 对照。**M15.4 done（透明 v1；逐层透明留 M16）**。

### M15.5 Debug + 验收

**实现**

- `--fog-vbuffer-debug-slice=<n>`：选择 readback/debug view 的 depth slice（默认中间）；`DebugColor` 直接采样 3D VBuffer（stage 14）。
- 新增 debug 通道：`--debug-view=volumetric-fog`（lighting，×1000 debug exposure）、`volumetric-fog-density`（density scattering RGB）、`volumetric-fog-extinction`（density alpha 灰度）、`volumetric-fog-light-count`（每 voxel light count）。通道号走 `u_debug_depthParams.y`（0 lighting / 1 density / 2 extinction / 3 light count），light-count 上限走 `u_debug_clusterParams.z`。
- 参考 HDRP `Runtime/Debug/DebugLightVolumes.compute:32-39`：0 灯黑色、超过 `maxDebugLightCount` 红色、1..max 使用 `ColorGradient.png` 的蓝→紫→橙→黄→白渐变；本实现把 `maxDebugLightCount` 映射为 `vBufferMaxLights`（默认 8），并在 lighting compute 中把方向光及 attenuation>1e-6 的点/聚光写入独立 RGBA16F `light-count` VBuffer（上限 24）。
- VBuffer 最终采样改为**屏幕 UV + 线性距离**直接取 3D texture（参考 HDRP `VBuffer.hlsl` 的 pixel-coord 路径），不再用 world→clip 反投影；修复 transparent 场景 D3D/VK 因重投影精度造成的整屏差异。
- 修复 `ForwardRenderer` 未销毁 planar light 的 17 个 uniform（另加 4 个 style uniform 共 21 个）导致 render test 误报 leak。
- 验证（640×360，forward/deferred，local fog + Uffizi sky，filtering+temporal）：`volumetric-fog`、density、extinction、light-count 四通道 D3D11/Vulkan **0 diff**；albedo/debug off 回归正常；density readback `max_delta=0`。无天空/无灯场景 lighting 为 0、或 light-count 中心 slice 无灯时显示黑是预期；light-count 需用 `--fog-vbuffer-debug-slice=0` 或覆盖光源 range 的 slice 才不会全黑。
- `--dump-fog`：首次 fog pass 输出 VBuffer 分辨率/extent、filtering、temporal/history、light/local volume 数、steps、scale、fallback 和显存；`--fog-vbuffer-debug-slice` 选择 readback slice。
- 矩阵（640×360，RelWithDebInfo/Debug 功能一致，VBuffer 64×36×32）：forward final D3D/VK **max5 / 39,015 px**（no-VBuffer 基线 max5 / 38,940 px）；deferred final **max5 / 39,018 px**；transparent v1 final **0 diff / 0 px**（no-VBuffer 基线 max2 / 37 px）；0.5 scale + VBuffer extent16/fog extent64 **max6 / 117,132 px**（no-VBuffer 基线 max4 / 39,400 px，低幅精度差异）。debug 通道在 colored-albedo profile 下 density 均值 `[32.20,15.86,8.13]`、extinction 灰度 `40.35`，确认通道未串线。
- 1080p 300 帧（RelWithDebInfo、`m42_local.gltf`、VBuffer 160×90×64，3 次）：VBuffer plain D3D **66.4–77.0 fps** / VK **205.4–207.5 fps**；VBuffer full post D3D **72.1–76.3 fps** / VK **194.0–207.1 fps**；M4 plain D3D **69.2–74.7 fps** / VK **165.6–178.1 fps**；M4 full post D3D **59.9–78.4 fps** / VK **149.2–174.8 fps**。全部无 leak。
- local/mask/shadow 矩阵（640×360、16 帧、camera orbit、Uffizi sky、VBuffer 64×36×32、filtering+temporal）：box+mask forward D3D/VK **max6 / 34,592 px / 58.52 dB**；deferred **max6 / 34,662 px / 58.51 dB**；no-mask **max6 / 34,602 px / 58.52 dB**；local off **max6 / 34,644 px / 58.52 dB**；shadow off **max6 / 34,614 px / 58.53 dB**；sphere **max6 / 34,626 px / 58.52 dB**；sphere local off **max6 / 34,644 px / 58.52 dB**；no-VBuffer box mask **max7 / 35,017 px / 58.46 dB**。该平台差异与 VBuffer 无关（no-VBuffer 基线同量级），所有用例 exit 0、无 leak。
- D3D 最终 fog 效果：box local on/off **max122 / 6,076 px / 38.07 dB**；mask on/off **max16 / 4,178 px / 53.80 dB**；shadow on/off **max14 / 44,442 px / 51.03 dB**；sphere local on/off **max73 / 3,364 px / 44.82 dB**；VBuffer vs M4 **max126 / 172,333 px / 37.78 dB**（语义差异，不作 0 diff 验收）。最终帧 debug：local density D3D/VK **0 diff**；mask density **max38 / 1,000 px**；shadow lighting **max176 / 77,000 px**；日志 `fog_local=1`、`fog_local_masks=1`、shadow requests=10。`--camera-orbit` 逐帧移动相机，local/mask debug 需取最终帧（16）且 `--fog-vbuffer-debug-slice=8`，其他帧/slice 看不到 box 属预期。
- 验收矩阵脚本/命令：D3D11/Vulkan、forward/deferred、transparent、local box/sphere/mask、shadow、0.5 scale、1080p 300 帧性能。
- 文档回填 `docs/m15-checklist.md`、`docs/m12-checklist.md` A05；更新 `docs/implementation-plan.md` 进度。

**验收**

- fog off 0 diff；forward/deferred/transparent/local box/sphere/mask/shadow/0.5/1080p 矩阵通过；1080p 性能门槛（VBuffer-only 与 full post 分别记录；不低于 M4 同场景 baseline 可接受范围）。
- `hbg_tests` 相关过滤全过；IDL check；双后端 gfx。**M15.5 done**。
- A05 核心（VBuffer/voxelization/lighting/filtering/sampling）标记 done；M15.1 mask CPU、M15.2 点/聚光 CPU 与 1080p 性能已补齐；面光按 HDRP PUNCTUAL 范围排除，area/box volumetrics 与 clouds/PBR atmosphere 留给 M16。

### M15.6 局部 VFX/cloud density hook（stretch）

**实现**

- 新增 `shaders/common/fog_density_hook.sc`，提供 `hbgFogDensityHook(worldPosition, cameraDistance)`，返回 `rgb=额外 scattering`、`a=额外 extinction`；默认返回零，不做任何事。
- `fog_voxelization.cs.sc` 在 height + local volume 之后调用该 hook，再写入 density VBuffer；VBuffer 布局、`fog.idl` 和现有 uniforms 均不变，M16 的 VFX/cloud density 只需替换该函数/输入。
- 不新增 sampler、uniform 或资源；默认路径保持 M15.5 基线。

**验收**

- 默认 no-op；O3 DXBC/SPIR-V 编译通过。
- `hbg_tests -tc="*vBuffer*"` **7/145**。
- 同一 transparent fog 场景 16 帧 D3D11/Vulkan exit 0、无 leak；新 shader 与旧 shader 最终图 D3D11 **103.52 dB / max1 / 2 px**、Vulkan **0 diff**（静态 temporal 极小波动）。**M15.6 done（interface）**。

---

## 6. 验证矩阵

| 切片 | 单测 | 渲染 |
|---|---|---|
| M15.0 | 3D gfx、settings/IDL/CLI | fog off 0 diff；3D compute |
| M15.1 | density reference、local volume 边界 | density slice vs CPU；M4.2 local 语义 |
| M15.2 | 单光源解析、light cap | 方向/点/面、shadow、双后端 |
| M15.3 | history reset、surface depth/normal reject | 收敛/ghost、resize/scale |
| M15.4 | 采样/积分边界 | fog off 0 diff；forward/deferred/透明 |
| M15.5 | dump/debug 解析 | 双后端矩阵、1080p 性能 |
| M15.6 | shader hook 编译 | 默认 no-op；transparent fog D3D/VK 回归 |

公共命令：

```text
hbg_tests -tc="*fog*,*volumetric*,*settings*,*parseCommandLine*"
hbg --render-test=<scene> --frames=6 --pipeline-settings=config/pipeline.json \
    --fog-vbuffer --debug-view=volumetric-fog --screenshot=fog.png
hbg --render-test=<scene> --frames=6 --pipeline-settings=config/pipeline.json \
    --fog-vbuffer --debug-view=volumetric-fog-density --screenshot=fog_density.png
hbg --render-test=<scene> --frames=6 --pipeline-settings=config/pipeline.json \
    --fog-vbuffer --debug-view=volumetric-fog-extinction --screenshot=fog_extinction.png
hbg --render-test=<scene> --frames=6 --pipeline-settings=config/pipeline.json \
    --fog-vbuffer --debug-view=volumetric-fog-light-count --fog-vbuffer-debug-slice=0 --screenshot=fog_lights.png
hbg --render-test=<scene> --frames=6 --pipeline-settings=config/pipeline.json \
    --no-fog-vbuffer --screenshot=fog_m4.png
```

---

## 7. 风险与决策点

| 风险 | 影响 | 处理 |
|---|---|---|
| bgfx 3D image/compute 写入在 D3D11/Vulkan 的格式/绑定差异 | 阻塞 M15.1 | M15.0 先做最小 compute 写入 + 采样测试；失败则回退 M4，记录能力限制 |
| compute 中采样 shadow atlas/context | 阻塞 M15.2 | 先验证 compute 可读 shadow texture/context；必要时拆出 compute 可读的 shadow 采样 buffer/atlas 副本 |
| 3D 显存与带宽 | 性能/预算 | 默认 160×90×64 RGBA16F；按 maxTexture3D/显存 clamp；记录 VBuffer-only 与 full post |
| 透明 fog 分层 | 语义差异 | v1 先沿用 M4 的 opaque depth 近似并文档标注；v2 再评估逐层 |
| clouds/PBR atmosphere 体量 | 拖慢 A05 收口 | M15 只做核心 VBuffer；M16 独立 |
| 并发工作区/外部 shader 构建 | 难以验证 | M15.0 前先完成 A10 的干净 O3/fixtures 基线（见路线图） |

---

## 8. 交付物

- 本清单、`docs/roadmap-m15-m19.md`、`docs/m12-checklist.md` A05/A08/A10/B07 更新。
- 新增 shader：`fog_voxelization.cs.sc`、`volumetric_lighting.cs.sc`、`volumetric_lighting_filtering.cs.sc`（名称可在 M15.0 定稿）。
- 新/改：`config/uniforms/fog.idl`、`volumetric_fog_settings.*`、`forward_renderer.*`、`texture.*`/`encoder.*`、`backend.*`、`shader_build.py`/manifest、tests。