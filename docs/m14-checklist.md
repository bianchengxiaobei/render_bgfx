# hdrp-bgfx M14 Reflection Probe v2（M12 台账 A04）清单

> 工程根：`E:\Learn\hdrp-bgfx`。
> 状态：**M14.0–M14.5 已完成并验证**（2026-12-02）。本清单对应 `docs/m12-checklist.md` A04。
> 前置：M2.8 静态 equirect probe（最多 4 个、CPU 选最近 2 个、box/sphere 投影、blendDistance）、M3/M4 后处理与雾、M8 GPU light list、M13 Volume。
> 原则：先读 HDRP/Core 源码再实现；每个切片必须有 off/旧基线 0 diff（或明确阈值）；不做 APV/Unity 资产导入。

---

## 1. 目标与关闭条件

`A04` 关闭条件（`docs/m12-checklist.md:206`）：realtime capture（cubemap RT + convolve）、cubemap atlas、probe hierarchy/importance/streaming、debug view；每项 off 0 diff。

本里程碑按切片交付，顺序保证每一步都能独立回退：

| 切片 | 内容 | 关闭项 |
|---|---|---|
| M14.0 | probe 资产契约 + importance/weight/fadeDistance + 选择 v2 + 统计 | hierarchy/importance 基础 |
| M14.1 | 4 个活动 probe 槽 + shader 加权混合 + 诊断 | importance/priority 生效范围 |
| M14.2 | realtime capture v1：6 面 HDR 捕获 + CPU 卷积 + `mode:"realtime"` 回退 | realtime capture |
| M14.3 | GPU GGX 卷积（compute）+ mip 链 + CPU reference | cubemap RT + convolve |
| M14.4 | probe atlas/常驻（>4 probe、importance 决定 residency、streaming） | cubemap atlas / streaming |
| M14.5 | `--debug-view=reflection-probe` + 双后端验收矩阵 | debug view |

---

## 2. 现状与差距

现状实现：

- `src/render/scene/reflection_probe.h/.cpp`：`ReflectionProbe`（position/rotation/boxExtents/proxyShape/blendDistance/intensity/enabled）、`probeInfluenceWeight`（box 面距离 / blendDistance）、`selectReflectionProbes`（按相机到 probe 的局部距离选最近 2 个）。
- `src/render/sky/probe_manager.cpp`：`EnvironmentProcessor::build`（CPU GGX 32 samples、equirect 1024×512×7 mip）→ `Texture2DArray RGBA32F`；`ProbeUniforms` 2 个槽（`u_probe_worldToProbe0/1`、`extents`、`params`）。
- `shaders/lighting/environment.sc:60-139`：box/sphere 投影 + 线性 blend + 双 probe 归一化平均；`s_probeMaps` 为 **equirect 2D array**（stage 14）。
- `src/asset/scene_loader.cpp:428-493`：sidecar `probes[]` 解析（`texture/position/rotation/boxExtents/proxyShape/blendDistance/intensity/enabled`）。

差距（HDRP 参考）：

- 排序：HDRP `HDProbe.importance`（`HDProbe.cs:730`）、`weight`/`fadeDistance`（`HDProbe.cs:736/739`），`HDUtils.ComputeWeightedLinearFadeDistance`（90%–100% 线性淡出）；当前只按距离、无 importance/weight/fade。
- 槽位：HDRP 每相机可选多 probe（importance 排序，`HDRenderPipeline.cs` 的 visibility>0 才渲染/参与）；当前固定 2。
- 捕获：HDRP `ReflectionProbeTextureCache.cs:126-135/243-329/594-636` 的 cubemap RT + convolve + atlas；当前仅离线 equirect。
- 投影：HDRP `VolumeProjection.hlsl:8-115` 的 box/infinite/sphere 投影；当前 box/sphere 已有，infinit 不单独区分。

---

## 3. 数据契约

### 3.1 sidecar `probes[]`（M14.0 新增字段）

| 字段 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `mode` | `"static"`/`"realtime"` | `static` | realtime 在 M14.2 起真正捕获；M14.0/M14.1 记录并回退到 `texture` |
| `importance` | int `0..32767` | `1` | 选择优先级，越大越优先（HDRP 默认非 planar 为 1） |
| `weight` | float `>= 0` | `1` | 参与混合的权重乘数 |
| `fadeDistance` | float `>= 0` | `0` | 相机距离淡出终点；`0` 表示不淡出 |

`texture` 仍必需（static 与 realtime 的 baked fallback 都用它）；M14.2 起 realtime 无 texture 时允许先使用 sky fallback。

### 3.2 选择与权重（M14.0）

- `probeFadeWeight(probe, camera)` = `weight * linearFade(|camera - probe.position|, fadeDistance)`；
  `linearFade`：`fadeDistance <= 0 → 1`；否则 `1 - clamp01((d - 0.9n) / 0.1n)`（对齐 `HDUtils.cs` 的 90% 起点）。
- 选中条件：`enabled && image >= 0 && probeContainsWorld(camera) && probeFadeWeight > 0`。
- 排序：importance 降序 → 相机到 probe 距离平方升序 → 声明顺序（稳定）。
- uniform 的 `params.y`（intensity）= `probe.intensity`（M14.1 起 weight/fade 走 `u_probe_weights`，不再乘进 intensity）。

### 3.3 槽位（M14.1）

- `kMaxActiveReflectionProbes` 2 → 4；`config/uniforms/probe.idl` 增加 `worldToProbe2/3`、`extents2/3`、`params2/3` 与单个 `weights`（x/y/z/w = 槽 0–3 的 `probe.weight * fade`）。
- `environment.sc` 用 `index` 选择槽位并按 `params.w` 存 proxy shape；`w_i = Smoothstep01(influence_i) * probeFadeWeight_i`。
- 混合按 HDRP `Material.hlsl:171-181 UpdateLightingHierarchyWeights`：按 importance 顺序累加，每个 probe 只取剩余 headroom（`applied = min(w_i, 1 - accumulated)`），颜色乘 `applied`；天空回退用 `1 - Σapplied`。不再除以总权重。
- `refraction.sc` 的 proxy raycast 取首个 `enabled` 槽（0→3），不再只用前 2 槽。

---

## 4. 任务分解

### M14.0 契约 + 选择 v2

| 项 | 内容 |
|---|---|
| 状态 | `done` |
| 实现 | `ReflectionProbe` 增加 `mode/importance/weight/fadeDistance` + `sanitizeReflectionProbe` + `probeFadeWeight`；sidecar 解析与校验；`selectReflectionProbes` 按 importance/距离排序并剔除 fade=0；`ProbeManager::select` 应用 fade/weight 到 intensity，选择变化时打印 `probes: selected=...` |
| 验收 | 现有 importance=1/weight=1/fade=0 场景选择不变；`--no-reflection-probes` 与 M13 基线 0 diff；importance/fade 单测；实现记录见 §8 |

### M14.1 4 槽 + shader 加权

| 项 | 内容 |
|---|---|
| 状态 | `done` |
| 实现 | `kMaxActiveReflectionProbes` 2→4；`probe.idl` 扩 `worldToProbe2/3`、`extents2/3`、`params2/3` + `u_probe_weights`；`environment.sc` 4 槽按 HDRP hierarchy 累加（`Smoothstep01(influence) * probeFadeWeight`，headroom 上限 1，颜色乘 applied weight）；`refraction.sc` 取首个 enabled 槽；选择日志打印 4 槽；uniform 布局/声明测试同步 |
| 验收 | 2-probe 场景按 HDRP 层级只取最高 importance（与 M14.0 平均混合相比 64.33 dB）；4-probe 权重 0.25→0.125 图像变化（44.00 dB）且变暗；`--no-reflection-probes` 与基线 SHA256 一致；D3D11/Vulkan 57.69 dB；960 shader 变体 0 失败；实现记录见 §8 |

### M14.2 Realtime capture v1

| 项 | 内容 |
|---|---|
| 状态 | `done`（2026-12-01） |
| 实现 | `mode:"realtime"`：每帧渲染 1 个 cube face（256×256、RGBA16F、pre-postprocess HDR 源），`bgfx::blit` 到 RGBA16F readback atlas；全部 face 完成后异步 `bgfx::read`，组合成 cubemap strip → `EnvironmentProcessor::build` → 原地 `updateTexture` 更新 probe array 层（尺寸不匹配时重建 array）；失败回退 baked `texture`；`--no-probe-capture` 开关（render test 路径也已接入） |
| 验收 | 单元测试（face camera↔cubemap strip 约定、CLI）16/330；捕获 6 面 + readback + 环境构建日志；静态 probe 纹理差异可渲染（27.35 dB）；捕获后 array 更新可见（重建 30.49 dB / 原地 32.20 dB）；`--no-probe-capture` 与 baked 静态图 0 diff；D3D11/Vulkan 57.69 dB；捕获时序与一次性开销记录见 §8 |

> 说明：M14.2 v1 为一次性捕获（场景启动后捕获一次），不是逐帧 realtime；逐帧/流式更新归 M14.4。`--frames` 需 ≥ 12 左右（6 face + readback 延迟）才能看到捕获结果。

### M14.3 GPU 卷积

| 项 | 内容 |
|---|---|
| 状态 | `done`（2026-12-01） |
| 实现 | 新增 compute `probe_convolve.cs.sc`：从捕获 cubemap strip（6 面横排）按 CPU 同一套 equirect 方向/32 样本 GGX 重要性采样写 7 级 mip（mip 0 为直接 cubemap 转换），`IMAGE2D_ARRAY_WO` 直接写 probe array 层；probe array 改为 `computeWrite`；捕获同时写“可采样 atlas”和“READ_BACK atlas”，GPU 路径采样前者、CPU 回退读后者；GPU 路径默认开启，`--no-probe-gpu-convolve` 回退到原 readback+CPU `EnvironmentProcessor`；`--probe-gpu-convolve` 显式开启；多 probe 按 atlas 偏移/层号循环写入 |
| 验收 | GPU vs CPU 终图：1 probe 粗糙面 **92.96 dB**、镜面（roughness 0.1，低 mip）**68.77 dB**、2 probes **92.64 dB**（均 ≥ 40 dB）；D3D11 GPU vs Vulkan GPU **57.69 dB**（后端基线），Vulkan GPU vs CPU **112.55 dB**；GPU 提交 0.11–0.18 ms（CPU 路径 6.5–7.9 s）；捕获/回读/多 probe 端到端通过；实现记录见 §8 |

### M14.4 Atlas / hierarchy / streaming

| 项 | 内容 |
|---|---|
| 状态 | `done`（2026-12-02） |
| 实现 | `kMaxReflectionProbes` 4→16；新增 `kMaxResidentReflectionProbes=8`；probe uniform 增加 `u_probe_layers`（每槽数组层）；常驻集合按 importance 排序（`selectResidentProbes`），非常驻 probe 不进入 array/选择（回退天空或其它 probe）；array 层数 = 常驻数，层号通过 uniform 传给 shader；`updateResidency` 按相机可选中集合做加载/失效（相机离开体积即逐出并重建 array，进入即流回）；无 >8 时保持声明顺序（4 probe 路径不变） |
| 验收 | 16 probe 场景：`16 declared, 8 resident`，选择 P16–P13，图像与 4-probe 参考 **0 diff**；8 probe 场景同上 0 diff；相机逐出测试：2→1 resident，图像与单 probe 参考 **0 diff**；array 显存日志（1024×512×7：1 层 ≈10.7 MB、4 层 ≈42.7 MB、8 层 ≈85.3 MB，budget 8）；4 probe 场景与 M14.3 基线 **91.79 dB**（shader 重编译的浮点微差，mse=4.3e-5，选择/权重日志不变）；D3D11/Vulkan 16 probe 对比均 0 diff |

### M14.5 Debug + 验收

| 项 | 内容 |
|---|---|
| 状态 | `done`（2026-12-02） |
| 实现 | `--debug-view=reflection-probe`（每像素显示 probe 选择/加权/投影方向）；`--dump-probes`（常驻/选择/逐 probe 统计）；D3D11/Vulkan 双后端验收 |
| 验收 | off 0 diff；debug 图双后端 **0 diff**；dump 日志字段完整；文档回填 |

---

## 5. 接入点改动清单

| 文件 | 改动 | 风险 |
|---|---|---|
| `src/render/scene/reflection_probe.h/.cpp` | 新字段 + sanitize + fade weight + selection 排序 | 低（默认值保持旧行为） |
| `src/asset/scene_loader.cpp` | `mode/importance/weight/fadeDistance` 解析 | 低 |
| `src/render/sky/probe_manager.cpp` | 选择统计、fade 应用、realtime 捕获挂点 | 中（加载期 CPU 卷积耗时） |
| `config/uniforms/probe.idl` | 4 槽（M14.1） | 中（生成 uniform/binding 变化） |
| `shaders/lighting/environment.sc` | 4 槽 + 加权（M14.1） | 中（全变体重编译） |
| `src/render/passes/forward_renderer.cpp` | capture 挂点（M14.2） | 高（帧内二次渲染） |
| `config/uniforms/probe.idl` / `render/scene/reflection_probe.h` | capture 参数（resolution/culling mask） | 低 |

---

## 6. 验证矩阵

| 切片 | 单测 | 渲染 |
|---|---|---|
| M14.0 | `probeFadeWeight` 边界、importance 排序、fade 剔除、旧选择回归 | 旧 probe 场景 0 diff；importance 双 probe 日志 |
| M14.1 | 槽位映射/权重和 | 2/4 probe 双后端；HDRP hierarchy（2 probe 64.33 dB 对照）+ 4 probe 加权 44.00 dB |
| M14.2 | 捕获状态机（dirty/fallback） | D3D11/Vulkan 捕获图 vs 静态；off 0 diff |
| M14.3 | CPU reference 比对 | GPU/CPU PSNR；1080p 性能 |
| M14.4 | residency 选择 | 8/16 probe；显存 |
| M14.5 | — | debug 图双后端一致 |

公共命令：`hbg_tests -tc="*reflection probe*"`；渲染 `hbg --render-test=<scene> --frames=5 --pipeline-settings=config/pipeline.json`；probe 场景需 sidecar `probes[]`。

---

## 7. 边界与风险

- 当前 shader 只采样 **equirect 2D array**，不是 HDRP 的 cubemap atlas；M14.2 捕获后需 cube→equirect（CPU 或 GPU），M14.3 再决定是否改成 cube sampling（stage 14 采样器预算需重算）。
- HDR 捕获必须在 tonemap/postprocess 之前；现有 `--screenshot` 是 LDR，不能复用。M14.2 需要单独的 pre-postprocess 抓取路径（blit/readback）。
- CPU 卷积（1024×512×7×32 samples）在加载期已有成本；realtime 捕获默认只做一次，逐帧捕获留到 GPU 卷积之后。
- `importance` 只影响选择顺序；`weight` 在 M14.0 以 intensity 近似，M14.1 才进入 shader 混合权重。
- 不做 APV/Unity 资产导入；planar probe 单独立项。
---

## 8. 实现记录

### M14.0（2026-12-01）

**代码**

- `src/render/scene/reflection_probe.h/.cpp`
  - 新增 `ReflectionProbeMode { Static, Realtime }`；`ReflectionProbe` 增加 `mode` / `importance`（默认 1）/ `weight` / `fadeDistance`。
  - `probeFadeWeight`：`fadeDistance <= 0` 返回 `weight`；否则按 HDRP `HDUtils.ComputeWeightedLinearFadeDistance` 的 90%–100% 线性淡出，再乘 `weight`。
  - `sanitizeReflectionProbe`：importance `[0,32767]`、weight/fade/blend/intensity `>= 0`、extents 最小 1e-4。
  - `selectReflectionProbes`：剔除 `enabled=false` / 无 image / 不在 influence / fade=0；按 importance 降序 → 相机局部距离平方升序 → 声明顺序。
- `src/asset/scene_loader.cpp`
  - `probes[]` 解析 `mode`（static/realtime）、`importance`（整数校验）、`weight`、`fadeDistance`；统一 `sanitizeReflectionProbe`。
  - `mode:"realtime"` 记录 warning 并回退 baked `texture`（M14.2 前）。
- `src/render/sky/probe_manager.cpp`
  - load 时对 descriptor 再 sanitize；`select` 把 `probeFadeWeight` 乘进 `params.y`（intensity）。
  - 选择变化时打印 `probes: selected=N slot0='...' importance=... fade=... slot1=...`，便于回归定位。
- `tests/render/test_reflection_probe.cpp`：fade 边界、importance 覆盖距离、fade/weight 剔除、sanitize。
- `tests/asset/test_gltf.cpp`：sidecar `mode/importance/weight/fadeDistance` 断言。

**验证**

- `hbg_tests -tc="*reflection probe*,*scene sidecar loads static reflection probe*"`：**12 cases / 70 assertions 全过**。
- 3-probe fixture（`FarHigh` importance=5、`NearLow` importance=1、`FadedHigh` importance=100/fadeDistance=0.001）：
  - 日志 `selected=2 slot0='FarHigh' importance=5 fade=1.000 slot1='NearLow' importance=1 fade=1.000`；
  - 高 importance 但超出 fadeDistance 的 `FadedHigh` 被剔除。
- `--no-reflection-probes` 与无 probe 基线 **SHA256 完全一致**（`F1224084…`）。
- probes on/off 差异 **33.36 dB**（选择与混合生效）。
- D3D11 vs Vulkan（probes on）**57.69 dB**（本切片仅改 CPU 选择/强度，未改 shader）。

**偏差/限制**

1. `weight` 在 M14.0 作为 intensity 乘数近似；M14.1 改为 shader 混合权重。
2. importance 只影响 2 个活动槽的选择；4 槽与 shader 加权在 M14.1。
3. `realtime` 仅解析并告警，实际捕获在 M14.2；`texture` 仍必需。
4. `fadeDistance` 使用相机到 probe 位置的距离（HDRP 语义），不作用于表面位置。

**下一步**

- M14.1：`kMaxActiveReflectionProbes` 2→4、`probe.idl` 扩槽、`environment.sc` 加权混合。

### M14.1（2026-12-01）

**代码**

- `config/uniforms/probe.idl`：`worldToProbe0..3`、`extents0..3`、`params0..3`，新增 `vec4 weights`（x/y/z/w = 槽 0–3 的 blend weight）。
- `src/render/scene/reflection_probe.h`：`kMaxActiveReflectionProbes` 2 → 4。
- `src/render/sky/probe_manager.cpp`：上传 4 槽；`params.y` 只放 intensity，`weights` 放 `probeFadeWeight`（含 `probe.weight` 与相机 fade）；选择日志打印 4 槽。
- `shaders/lighting/environment.sc`：
  - `hbgSampleProbe` 支持 0–3 槽，`w_i = Smoothstep01(influence) * u_probe_weights[i]`，颜色只乘 intensity；
  - 新增 `hbgAccumulateProbeReflection`，按 HDRP `Material.hlsl:171-181 UpdateLightingHierarchyWeights` 实现 headroom：`applied = min(w_i, 1 - accumulated)`，`reflection += color_i * applied`；
  - 槽位按 importance 顺序遍历（`hierarchyWeight < 1` 才继续），`probeWeight = hierarchyWeight` 用于天空回退；不再除以总权重。
- `shaders/lighting/refraction.sc`：proxy raycast 取首个 `params.x >= 0.5` 的槽（0→3）。
- `tests/gfx/test_uniform_layout.cpp`：`ProbeUniforms` 偏移/size（416）、14 个 descriptor、shader 声明断言。
- `tests/render/test_reflection_probe.cpp`：4 槽选择顺序与“仅前 4 个声明 probe 参与”断言。

**验证**

- `hbg_tests -tc="*reflection probe*,*scene sidecar loads static reflection probe*,*uniform descriptors*,*shader declarations*"`：**15 cases / 168 assertions 全过**。
- 2-probe 场景（`Triangle_probe`，FarHigh importance=5、NearLow importance=1，两者都完全覆盖相机）vs M14.0 图：**64.33 dB**（mse=0.024）。HDRP 层级下 FarHigh 的 weight=1 已占满 headroom，NearLow 不再参与平均；M14.0 的“归一化平均”会重复计入第二个 probe，属旧实现偏差。
- 4-probe 场景（同位置、importance 4/3/2/1、intensity 0.25/0.5/1/2、weight 全 0.25）：
  - 日志 `selected=4 slot0='P4' … slot3='P1'`，weight 均为 0.250；
  - 把 P1 的 weight 改为 0.125：日志 `slot3='P1' … weight=0.125`，图像 **44.00 dB** 差异，均值下降 0.50（变暗），符合 `color×weight` + headroom 语义。
- `--no-reflection-probes`（4-probe 场景）与无 probe 基线 **SHA256 完全一致**（`F1224084…`）。
- D3D11 vs Vulkan（4-probe）：**57.69 dB**。
- `hbg_shaders`：**960 variants，0 failed**，`manifest.json` 已更新。首轮 420 个失败是 `linear` 为 HLSL 保留字；修正后受并行 VFX 源文件编辑影响出现过短暂重试失败，最终全绿。
- 影响面：`environment.sc` 的 smoothstep 只在 influence < 1（体积边界）时改变结果；完全覆盖的 probe 仍为 1。

**限制/后续**

- 活动槽 4 个，但“声明/加载”上限仍为 `kMaxReflectionProbes = 4`；候选扫描只看前 4 个声明 probe（与 M2 设计一致）。
- `--dump-probes` 未单独实现；选择变化日志已覆盖 4 槽，debug 开关留给 M14.5。
- `refraction.sc` 的 proxy raycast 只取首个 enabled 槽，不做 4 槽加权（HDRP 同样只用单个 proxy）。
- `weight=0` 的 probe 在选择阶段被剔除；headroom 语义下，完全覆盖的 probe 会遮蔽后续 probe（HDRP hierarchy 行为）。

**下一步**

- M14.2：`mode:"realtime"` 6 面捕获 → CPU 卷积 → 替换 probe 层；失败回退 baked texture。

### M14.2（2026-12-01，已完成）

**代码**

- `src/render/scene/reflection_probe.h/.cpp`：`probeCaptureFaceForward/Up/World`（cam-to-world，90° face 相机；约定与 `EnvironmentProcessor` 的 horizontal cubemap strip 一致）。
- `src/render/sky/probe_manager.h/.cpp`：
  - `realtimeProbes()` 返回 `(layerIndex, descriptor)`；
  - `replaceEnvironments()`：尺寸/mip/layer 匹配时对现有 array 逐层 `updateTexture`（原地更新），否则重建 array；
  - 保留 baked environment 作为 fallback。
- `src/render/passes/forward_renderer.h/.cpp`：
  - 捕获状态机：**每 app frame 只渲染 1 个 face**（bgfx 同一 frame 内不能重复录制同一 view）；6 个 face 完成后异步 readback，主视图在捕获期间暂停；
  - 捕获使用独立相机（face world + 90° yfov + scene bounds near/far），`m_captureActive` 时 `updateCamera` 使用该相机；
  - 捕获帧强制 `colorBufferFormat=RGBA16F`、`renderScale=1`、关闭 jitter；结束后恢复并 `resetHistory`；
  - 在 postProcessSource 之后加一个 keepalive pass 读取 HDR 颜色并保存 raw texture；graph execute 后 `bgfx::blit` 到 RGBA16F readback atlas（view 4091，每帧 1 次）；
  - 全部 face 后 `bgfx::read`；poll 时 half→float 组装 cubemap strip（6 面横排），`EnvironmentProcessor::build`（自动识别 strip，输出 1024×512×7），再调用 `replaceEnvironments`；
  - 失败（target 创建/读取/构建/上传）保留 baked 纹理并 warning。
- `src/app/application.cpp` / `src/app/render_test.h/.cpp`：`runRenderTest` 增加 `probeCaptureEnabled` 参数并调用 `renderer.setProbeCaptureEnabled`（此前 render test 路径未接收 `--no-probe-capture`）。
- `src/asset/scene_loader.cpp`：realtime 不再视为错误；日志说明 baked texture 作为 fallback。
- `tests/app/test_backend.cpp`：`--probe-capture/--no-probe-capture` 解析。
- `tests/render/test_reflection_probe.cpp`：face 相机与 cubemap strip 约定（u/v 投影）测试。

**验证**

- `hbg_tests -tc="*reflection probe*,*probe capture*,*scene sidecar loads static reflection probe*,*uniform descriptors*,*shader declarations*"`：**16 cases / 330 assertions 全过**。
- 捕获流程（uffizi 天空 + realtime probe）：
  - 日志 `capturing 1 realtime probe(s), 6 faces at 256x256 (one face per frame)`；
  - 6 次 `capture blit`（每帧一次）；`capture readback queued frame=11 now=6`；
  - `capture 'RT' env 1024x512 mips=7 avg=(1.346,1.324,1.533)`；
  - 重建路径：`rebuild array 25.1 -> 25.2`；原地路径（1024×512 baked）：`updated 1 realtime environment layer(s) in place`；
  - 6 面捕获 render 37–167 ms；CPU 环境构建 6.5–7.9 s（32 samples）。
- **渲染可见性**：
  - `--no-probe-capture` 与对应 baked 静态 probe 图 **0 diff**（`rtu_off` vs `pr_red`，mse=0）；
  - 捕获 on/off：重建 array **30.49 dB**、原地更新 **32.20 dB**（捕获 uffizi 天空替换 baked red）；
  - 静态 probe 换纹理（red vs uffizi）**27.35 dB / 288k 像素**（同一几何体）。
- D3D11/Vulkan：Vulkan on/off **30.49 dB**；D3D11 on vs Vulkan on **57.69 dB**。
- 捕获为一次性：主视图在 6 个 face 帧暂停；readback 约 5 帧延迟；`--frames` 需 ≥ 12 才能完成应用。1080p 分辨率不影响 face 尺寸（固定 256²），主要成本是一次性 CPU 环境构建（百毫秒级读取 + 6–8 s 构建）。

**0 diff 根因（已解决）**

- 早期“array 更新不可见”的根因是 **`runRenderTest` 未接收 `options.probeCapture`**：`--no-probe-capture` 只作用于交互路径，render test 始终按默认 capture 运行，导致 on/off 都是“捕获后”的图像（0 diff）。
- 修复：`runRenderTest(..., bool probeCaptureEnabled)` + `renderer.setProbeCaptureEnabled(...)`；随后 off 与 baked 图 0 diff、on/off 30–32 dB。

**下一步**

- M14.2 收尾已完成；进入 M14.3 GPU 卷积（capture atlas + convert/convolve compute，替换 CPU GGX），再做 M14.4 逐帧/流式与 M14.5 压测。
### M14.3（2026-12-01，已完成）

**代码**

- `shaders/passes/probe_convolve.cs.sc`（compute）：
  - 输入 `s_probeCaptureAtlas`（RGBA16F，6 面横排 cubemap strip）；输出 `IMAGE2D_ARRAY_WO(s_probeOutput, rgba32f, 1)`；
  - mip 0：直接 cubemap strip 采样（与 CPU `sampleCubemapStrip` 相同的 face/UV/clamp 约定）；
  - mip 1–6：`direction = equirectToDirection(uv)`，32 样本 HDRP GGX 重要性采样（与 CPU 相同的 RNG/`radicalInverse`/`importanceSampleGGX`），写 `imageStore(..., ivec3(x,y,layer))`；
  - uniform：`u_probeConvolveParams`(mipW,mipH,linearRoughness,atlasXOffset)、`u_probeConvolveInfo`(faceSize,layer,mip,0)。
- `tools/shader_build.py`：注册 `probeConvolveCompute`（dxbc/spirv）；`shaders/variants.json` 从 960 → 962 tasks；`shaders/manifest.json` 已更新。
- `src/shader/shader_key.h` / `shader_library.*`：新增 `PassId::ProbeConvolveCompute` 与文件加载/程序映射。
- `src/render/sky/probe_manager.*`：
  - `probe.array` 加 `computeWrite`；
  - 新增 `prepareGpuEnvironments()`：目标尺寸/层数不匹配时重建 array（realtime 层先填零，其他层保留并重采样）。
- `src/render/passes/forward_renderer.*`：
  - 捕获同时写两个 atlas：`m_probeCaptureAtlas`（可采样，GPU 卷积输入）和 `m_probeCaptureReadback`（`READ_BACK`，CPU 回退）；
  - GPU 路径在 6 面完成后、下一 app frame 提交 compute（view 4092）：每 probe × 7 mip 设置 uniforms + `setImage(mip)` + dispatch；完成后直接更新 probe array，主视图下一帧使用；
  - `--probe-gpu-convolve` / `--no-probe-gpu-convolve`（默认 GPU）；`--no-probe-gpu-convolve` 保留原 readback + CPU `EnvironmentProcessor` 路径；
  - `runRenderTest` 增加该开关参数。
- `tests/app/test_backend.cpp`：新增 `--probe-gpu-convolve/--no-probe-gpu-convolve` 解析断言。

**验证**

- `hbg_tests -tc="*reflection probe*,*probe capture*,*probe gpu*,*scene sidecar loads static reflection probe*,*uniform descriptors*,*shader declarations*,*parseCommandLine*"`：**67 cases / 1028 assertions 全过**。
- 1 probe（1024×512 baked，uffizi 天空捕获）：
  - `gpu convolve 1 probe(s) into 1024x512 mips=7 in 0.11 ms`；
  - GPU vs CPU 终图 **92.96 dB**；捕获 vs baked **32.20 dB**；
  - Vulkan GPU vs CPU **112.55 dB**；D3D11 vs Vulkan GPU **57.69 dB**。
- 镜面材质（metallic 1 / roughness 0.1，采样低 mip）：GPU vs CPU **68.77 dB**（mip 0/低 mip 近似一致）。
- 2 个 realtime probe（12 面，layer 0/1 + atlas 偏移）：GPU vs CPU **92.64 dB**，选择日志 2 槽正确。
- array 尺寸不匹配（baked 小图 → 重建 1024×512）：GPU vs CPU **107.78 dB**；捕获 vs baked **30.49 dB**。
- 静态 probe（red vs uffizi）仍 **27.35 dB**；静态图与 computeWrite 改动前 **0 diff**。
- 捕获时序：6/12 面每帧 1 面；GPU 路径无 readback 延迟，compute 完成即用；CPU 回退仍需 readback（约 5 帧）。
- 开销：GPU 路径 CPU 提交 0.11–0.18 ms（异步 GPU 执行）；CPU 回退环境构建 6.5–7.9 s（32 samples）。

**说明**

- M14.3 只替换“捕获 → 环境卷积”为 GPU；静态 sidecar 仍走 CPU `EnvironmentProcessor`，作为 fallback/reference。
- 下一阶段 M14.4：>4 probe 的 atlas/常驻/streaming；M14.5：debug view + 双后端矩阵。

### M14.4（2026-12-02，已完成）

**代码**

- `src/render/scene/reflection_probe.h/.cpp`：
  - `kMaxReflectionProbes` 4 → 16；新增 `kMaxResidentReflectionProbes = 8`；
  - 新增 `selectResidentProbes(probes, cameraOrNull, limit)`：可选中（enabled/image/体积/weight）并按 importance 降序 → 距离升序 → 声明序取前 N；`camera=nullptr` 时只按 importance（加载时的常驻集合）。
- `config/uniforms/probe.idl`：新增 `vec4 layers`（每槽 probe array 层号）；`shaders/lighting/environment.sc` 用 `u_probe_layers` 采样 `s_probeMaps`，修复“槽号 ≠ 数组层号”的潜在错配。
- `src/render/sky/probe_manager.*`：
  - `GpuProbe.layer`；`m_residentIndices`（按层顺序）；
  - `load`：全部 probe 建 CPU env；≤8 全部常驻，>8 取 importance 前 8；array 只上传常驻层；
  - `select`：只在常驻 probe 中选择，填充每槽 layer；
  - `updateResidency`：按相机可选中集合重算常驻集合，变化时重建 array（加载/失效 streaming）；
  - `replaceEnvironments` / `prepareGpuEnvironments`：按 `GpuProbe.layer` 更新/写入 array 层（不再假设层号=probe 索引）；
  - array 显存/预算日志。
- `src/render/passes/forward_renderer.cpp`：
  - 主帧 select 前调用 `updateResidency`（捕获中跳过）；
  - GPU 卷积写入 `residentLayer(probe)`；
  - `realtimeProbes()` 只捕获常驻 realtime probe；
  - 选择日志增加 `layer=`。
- `tests/render/test_reflection_probe.cpp`：新增 residency 测试（importance 前 N + 相机体积外剔除）；选择上限测试改为 17 probe；`tests/gfx/test_uniform_layout.cpp` 同步 `layers`（offset 400、size 432、15 descriptors）。

**验证**（仅相关测试）

- `hbg_tests -tc="*reflection probe*,*probe capture*,*probe gpu*,*uniform descriptors*,*shader declarations*,*parseCommandLine*"`：**68 cases / 1038 assertions 全过**。
- 16 probe（同位置、importance 1–16、前四纹理红/绿/蓝/黄、weight 0.5）：
  - `16 declared, 8 resident (4 active slots, 8 layer array)`；array ~85.3 MB；
  - 选择 `P16 layer=0 … P13 layer=3`；非驻留 P12–P1 跳过（回退）；
  - 与 4-probe 参考（P16–P13）**0 diff**（D3D11 与 Vulkan 均 0 diff）。
- 8 probe（全部常驻）：与 4-probe 参考 **0 diff**；array ~85.3 MB。
- 相机 streaming/失效：2 probe 加载 → 相机离开 B 的体积 → `residency updated, 1 resident`，array 重建 2→1 层（21.3→10.7 MB），与单 probe 参考 **0 diff**。
- 4 probe 旧场景：选择/权重日志不变（P4/P3/P2/P1，weight 0.25）；与 M14.3 基线 **91.79 dB**（mse=4.3e-5，环境 shader 重编译的浮点微差，非选择/分层回归）。
- realtime GPU 捕获回归（1 probe）：`gpu convolve ... layer=0`，GPU vs CPU **93.01 dB**。
- 显存：1024×512×7 RGBA32F 每层 ≈10.7 MB；4 层 42.7 MB、8 层 85.3 MB（budget 8 层）。

**说明**

- 常驻集合按 importance；相机驱动的加载/失效已接入 `updateResidency`。realtime probe 的捕获数据在 GPU 路径不回读 CPU，若捕获后发生逐出/重流，会回退到 baked CPU env（文档记录）。
- 工作区并发改动导致完整 shader 重建中断；本次验证使用已生成的 dxbc/spirv（env/probe 相关），manifest 未变。4 probe 的 91.79 dB 差异来自环境 shader 重编译。
- M14.5：`--debug-view=reflection-probe`、`--dump-probes`、双后端矩阵。

### M14.5（2026-12-02，已完成）

**代码**

- `src/render/debug/debug_display.*`：新增 `DebugDisplayMode::ReflectionProbe`（"Reflection Probe (Selection / Weights / Projection)"），debug 面板组合框自动列出。
- `src/app/backend.cpp`：`--debug-view=reflection-probe|reflection-probes|probe` 及 help。
- `shaders/passes/debug_reflection_probe.fs.sc`（新）：
  - 读深度 + 法线（deferred 用 `gbuffer[2]`，forward 用 normal buffer），重建世界坐标/法线/反射方向；
  - 逐像素按 `environment.sc` 的 box 投影/影响/HDRP headroom 计算 4 槽 applied weight（不改共享 shader，避免全量重编译）；
  - 输出：槽色（红/绿/蓝/黄）加权 = 选择/权重；主导 probe 的 cubemap sample direction（box hit 方向）RGB = 投影方向；亮度 = 总权重；无 probe 时暗方向图；顶部 4 色图例。
- `src/render/passes/forward_renderer.*`：
  - `needsNormalSource` 纳入 probe debug（deferred 用 gbuffer normal，修复 "invalid texture read"）；
  - presentation pass 读 depth+normal，program/bind/early validation 接线；
  - `setDumpProbes`；`updateResidency` 增加有限相机守卫（避免 init 期未初始化相机把常驻集合清空）。
- `src/render/sky/probe_manager.*`：`setDumpStats`（启用时请求一次 dump）、`dumpStats`：declared/resident/selected + 逐 probe 名称/mode/importance/weight/fade/pos/box/blend/proxy/intensity/layer/slot + 槽位权重。
- `tools/shader_build.py` / `shaders/variants.json` / `shaders/manifest.json`：注册 `debugReflectionProbe`（dxbc/spirv，964 tasks），两后端 manifest entry。
- `src/shader/shader_key.h` / `shader_library.*`：`PassId::DebugReflectionProbe`。
- `tests/app/test_backend.cpp`：debug aliases、`--dump-probes` 解析。

**验证**

- off：16 probe 与 M14.4 基线 **0 diff**（mse 0）；4 probe 与 `probe4_a.png` **0 diff**。
- debug 图双后端：16 probe D3D11 vs Vulkan **0 diff（inf）**；4 probe D3D11 vs Vulkan **0 diff（inf）**。
- `--dump-probes`（16）：`declared=16 resident=8 selected=4`；P16 layer 0/slot0 … P13 layer 3；P1 layer -1（非常驻）；4 probe：全部常驻、P4..P1 layer 0..3。
- 单测：`hbg_tests -tc="*reflection probe*,*probe capture*,*probe gpu*,*uniform descriptors*,*shader declarations*,*parseCommandLine*"`：**69 cases / 1043 assertions 全过**。

**说明**

- `--dump-probes` 在 `setDumpStats` 后第一次 select 输出一次，之后选择/常驻变化时输出。
- 验证期间工作区有并发外部构建；曾出现混合对象导致的 PostProcessProfile 崩溃/NaN 相机假故障，统一重建后消失；有限相机守卫保留为防御。
- M14 完成，A04 收口。
