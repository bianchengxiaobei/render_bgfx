# V3 VFX 渲染能力清单

> 状态：V3.0–V3.61 已完成（2026-12-02）。V3.0 粒子 motion vectors、V3.1 粒子阴影、V3.2 per-output motion-vector gate、V3.3 effect transform motion history、V3.4 automatic bounds v1、V3.5 automatic bounds padding v1、V3.6 culling flags v1、V3.7 output sort priority v1、V3.8 camera-depth/youngest sort criteria、V3.9 per-output sort direction、V3.10 per-output sort criteria、V3.11 output draw instancing、V3.12 per-output sorted indirection lists、V3.13 tight billboard automatic bounds v1、V3.14 per-output sort state、V3.15 effect simulation instancing v1、V3.16 VFX transparent effect-level ordering v1、V3.17 effect GPU instancing v2（instanced draw v1）、V3.18 effect GPU instancing v3（active instance indirection）、V3.19 effect GPU instancing v4（active-count indirect args）、V3.20 tight billboard automatic bounds v2（camera-aware AABB）、V3.21 cull-aware visible instance bounds、V3.22 fixed-size active instance split、V3.23 fixed-size shadow instance split、V3.24 VFX transparent per-batch insertion、V3.25 Mesh/Ribbon + particle depth-band、V3.26 Mesh/Ribbon shadow/MV、V3.27 Mesh/Ribbon automatic bounds、V3.28 External mesh v1（OBJ）、V3.29 Ribbon history v1（2 段 trail）、V3.30 Ribbon UV modes v1（Stretch/PerSegment/swap）、V3.31 Ribbon segments v2（2–7 段）、V3.32 Ribbon UV custom v1、V3.33 UV scale/bias v1、V3.34 UV flipbook v1、V3.35 texIndex + Flipbook Player v1、V3.36 Flipbook frame blending v1、V3.37 Flipbook range/blend clamp v1、V3.38 Flipbook FrameRate custom range v1、V3.39 Flipbook random rate modes v1、V3.40 Flipbook curve FrameRate modes v1、V3.41 Flipbook random seed input、V3.42 Flipbook Cycles custom curve remap v1、V3.43 Flipbook Inspector fields v1、V3.44 Flipbook Inspector field visibility/value coercion、V3.45 Flipbook mode validation/blend-aware clamp 与 V3.46 Flipbook shadow/MV UV、V3.47 Flipbook GPU 像素验证与 V3.48 Flipbook customCurve Unity RemapCurve、V3.49 逐粒子 UV 表达式、V3.50 Inspector curve preview/output flipbook blend 开关与 V3.51 Output Inspector UV mode/scale/bias/flipbook size 编辑与 V3.52 Curve pre/post wrap 元数据与 V3.53 Inspector wrap 编辑、V3.54 shadow/MV scaleAndBias UV、V3.55 shadow/MV ribbon custom texCoord、V3.56 Inspector ribbon UV 编辑、V3.57 输出 UV property 绑定、V3.58 flipbook motion blend v1 与 V3.59 motion blend Inspector 编辑、V3.60 motion blend shadow/MV alpha clip、V3.61 output alpha threshold 均已落地。
> 原则：先读 Unity VFX Graph/HDRP 源码，再实现；与 Unity 的偏差写进本清单和 `source-alignment.md`。

---

## 1. V3.0 粒子 motion vectors

### 目标

- VFX transparent output 写 scene motion-vector buffer，使 TAA/motion blur 能重投影粒子。
- 保持 `.vfx.json`、`.vfxb` v6 与既有 `encodeOutput` 语义不变，只增加 additive runtime/renderer path。

### 参考

- `Shaders/VFXParticleCommon.template:199-220`：顶点阶段当前/上一帧 clip position。
- `Shaders/VFXCommonOutput.hlsl:311-323`；HDRP `Runtime/VFXGraph/Shaders/VFXCommon.hlsl:113-122`。

### 实现

- `vfx/shaders/vfx_motion_vectors.{vs,fs,def}.sc`：billboard MV program；读 `s_vfxAttributes` stage 12、`s_vfxIndirection` stage 13；`u_vfxMotionParams.w` 传 per-system attribute stride。
- `vfx/src/runtime/runtime.cpp`：`Runtime::encodeMotionVectors()` / `EffectImpl::encodeMotionVectors()`；复用 system indirect args，绑定 attributes/indirection。
- `vfx/src/compiler/codegen.cpp`：init/update 维护 `oldPosition`；VS 用 `u_global_nonJitteredViewProj` 与 `u_global_prevViewProj` 计算 current/previous clip。
- `FrameSettings::MotionVectors` 仍门控 pass；透明 output 用纹理 alpha cutoff 0.001，opaque 不裁。

### 验证与限制

- D3D11/Vulkan `--debug-view=motion-vectors` on/off 差异；静态粒子 on/off 0-diff；双后端 shader 编译。
- 上一帧 billboard offset 复用当前 size/angle，尺寸/旋转突变时 MV 是近似值；无 flipbook、逐顶点 strip/mesh 或 soft-particle 边缘裁剪。V3.2 增加 gate，V3.3 增加 effect transform 历史。

## 2. V3.1 粒子阴影

### 目标

- per-output `castShadows` 把粒子写入 directional/punctual/area shadow atlas；透明 output 按 alpha clip。

### 参考

- `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:132,149,600`。
- `Shaders/ParticlePlanarPrimitives/PassShadowCaster.template`、`PassDepthOrMV.template:91-106`。

### 实现

- JSON `castShadows` 缺省 false；`.vfxb` v6 OUTPUTS reserved byte 21；旧资产为 0。
- 固定 `vfx.shadow` program；VFX simulation 在 shadow pass 前执行；存在 VFX shadow 时禁用 static shadow cache。
- 透明 output 用 `s_vfxMain` alpha < 0.001 discard；opaque 不裁；depth write/LessEqual/无 back-face cull。

### 验证与限制

- 双后端 forward/deferred shadow atlas 差异验收；shadow on 时 `vfx_shadow_draws=4`，off 时 0；30 个资产。
- 未实现 normal bias、alpha-to-coverage、flipbook/逐顶点 shadow、per-output caster shader；punctual/area 光源共用 shader/matrix。

## 3. V3.2 per-output motion-vector gate

### 目标

- 允许单个 output 关闭 MV，而不改变 V3.0 默认行为。

### 实现

- `OutputDesc::generateMotionVector` 缺省 true；JSON false 时 `Runtime::encodeMotionVectors` 跳过该 output。
- `.vfxb` v6 OUTPUTS reserved byte 22：0/旧资产 = 启用，1 = 禁用；record 大小/version 不变。
- `Document::setOutputGenerateMotionVector()`；Inspector `Generate motion vectors`；graphHash 包含该字段。

### 验证与限制

- `shadow_visual`（shadow on + motion off）双后端 motion debug on/off 0-diff；既有 MV on golden 继续通过。
- 缺省 true 是 V3.0 兼容选择（Unity 缺省 false）；未实现 flipbook/逐顶点 MV 或 soft-particle 边缘裁剪。

## 4. V3.3 effect transform motion history

### 目标

- local-space system 的 effect transform 逐帧平移/旋转进入 motion vectors。

### 实现

- `EffectImpl` 保存 `m_transform` / `m_previousTransform`；每帧首次 `setTransform` 提交历史，首帧 previous=当前。
- MV pass 懒查找 `u_vfx_prevWorld`；local system 上传上一帧 transform，world system 上传 identity。
- `reset()` 将 previous 重置为当前，避免首帧/重置虚假运动；`update()` 清除本帧提交标记。

### 验证与限制

- `hbg_vfx_runtime_tests` 捕获 `u_vfx_world`/`u_vfx_prevWorld`，验证 1/1 → 2/1 → 3/2 和 reset 4/4；双后端 MV/gate 继续通过。
- 上一帧 billboard offset 仍用当前 size/angle；单帧多次 `setTransform` 只保留第一次历史。

## 5. V3.4 automatic bounds v1

### 目标

- system `bounds.mode:"automatic"` 用 GPU alive 粒子 AABB readback 更新 `Effect::bounds()`。

### 实现

- JSON `bounds.mode:"automatic"`；`SYSTEMS` reserved byte 60 保存 mode；旧资产 byte 0 = manual。
- compiler 增加 `bounds_init`/`bounds` kernel；alive + position/size/scale 保守半径，FloatFlip atomic min/max。
- runtime async readback + local transform；首帧前使用 fallback bounds；`EffectDesc::hasBoundsOverride` 仍优先。
- editor 支持 Manual/Automatic；automatic 隐藏 center/extents。

### 验证与限制

- `auto_bounds.vfx.json`/`.vfxb` 为第 30 个 checked-in 资产；mock readback、compiler kernel、D3D11/Vulkan reference 均通过。
- V3.4 使用保守 3D 球半径；V3.13 改为 flat billboard 的 2D 平面球半径；V3.20 进一步按 camera right/up、angle、scale 计算 tight billboard AABB，仍不构造 Unity axis/angle/pivot tight OBB；每 automatic system 多两个 dispatch；Unity automatic 强制 `CullNone`，本地自动仍 always-simulate。

## 6. V3.5 automatic bounds padding v1

### 目标

- 对齐 Unity `boundsPadding`，在 GPU readback/fallback AABB 上加 CPU padding。

### 实现

- JSON `bounds.padding`，仅 automatic 生效；`EffectImpl::refreshBounds()` 在 local transform 前扩展 AABB。
- 非零 padding 写可选 `.vfxb` v6 `BOUNDS` section（id 11，`u32 count + count * 3*f32`）；零 padding 不写，旧资产字节不变。
- editor automatic system 暴露 `Bounds padding`；`setSystemBounds()` 切回 manual 时保留 padding。

### 验证与限制

- runtime mock、compiler/parser、D3D11/Vulkan reference readback 验证；V3.5 时 padded bounds 约从 `z=±0.173` 扩到 `±0.923`，V3.13 收窄半径后为 `z=±0.1414` 扩到 `±0.8914`。
- V3.20 是 camera-aware tight AABB，不是 OBB；V3.13 的 2D 球半径仍作为 fallback，V3.20 收窄到 billboard 的 oriented extents。

## 7. V3.6 culling flags v1

### 目标

- asset-level culling flags + renderer camera-frustum culling，避免不可见 effect 的仿真/绘制。

### 实现

- JSON `culling` = `none` / `simulation` / `visible`，默认 none；非零写可选 `CULLING` section（id 12，`u32 flags`）。
- `CullSimulation` 暂停 `update()` 时间/spawn 与 `encodeSimulation()` dispatches；culled effect 跳过 output/MV draw。
- `ForwardRenderer::updateVfx()` 用 `Effect::bounds()` 与 frustum planes 设置 `Effect::setCulled()`。
- automatic bounds 拒绝非零 culling；editor 切 automatic 时清除 culling。

### 验证与限制

- runtime mock 覆盖 simulation/output suppression；parser/compiler/editor 覆盖 flags、automatic 拒绝与 BINARY round-trip；reference/motion 测试双后端通过。
- shadow request 独立于相机 culling；culling 是 asset 级，不是 per-output。

## 8. V3.7 output sort priority v1

### 目标

- 同一 asset 的多个 output 可按显式 priority 决定提交顺序。

### 实现

- JSON output `sortPriority`（int32，越小越先）；`.vfxb` v6 OUTPUTS offset 28；缺省 0，旧资产字节不变。
- `EffectImpl::m_outputOrder` 按 priority 升序稳定排序；color/MV/shadow encode 共用该列表。
- editor Output Inspector `Sort priority`；非零值节点摘要显示 `order N`；`Document::setOutputSortPriority()` 0 时删除字段。

### 验证与限制

- runtime patched `vfx_event.vfxb` 反转 Emitter/Receiver draw 顺序；parser/compiler/editor round-trip；双后端 order/force/off golden 通过。
- 只影响同一 effect 的 output 提交顺序，不改变多 effect 或 VFX/场景 transparent DrawList 的全局排序；particle-internal sort 独立。

## 9. V3.8 camera-depth / youngest sort criteria

### 目标

- 补齐 Unity `VFXSortingUtility.SortCriteria` 四种 criteria 中的 `cameraDepth` 与 `youngest`。

### 参考

- `Editor/Models/Contexts/VFXSortingUtility.cs:9-56`。
- `Editor/NewCompiler/Builder/OutputUpdateTaskBuilder.cs:95-125`；`Shaders/VFXParticleCommon.template:337-365`。

### 实现

- `SortMode` 新增 `CameraDepth` / `YoungestInFront`；JSON `sort.mode` 接受 `"cameraDepth"` / `"youngest"`；system/output 必须匹配。
- `.vfxb` v6 SYSTEMS/OUTPUTS `sortMode` 枚举值 3/4；旧 0/1/2 和旧资产字节不变。
- `output_update`：`cameraDepth` key = `dot(worldPosition - cameraPosition, cameraForward)`；`youngest` key = `age`；复用 ascending/descending KVP comparator。
- runtime `cameraDepth` 上传 inverse view/camera position/world；editor Sort combo 增加两项；CPU reference 支持两种 key。

### 验证与限制

- parser/compiler/BINARY round-trip；D3D11/Vulkan 1024 粒子 `--vfx-reference` 两种 mode 均 pass；distance/custom golden 不变。
- V3.8 时所有 output 共享 system sort/indirection；V3.10 起 output criterion 可由额外 pipeline 覆盖，但仍串行复用同一份 KVP/indirection。新增 mode 的资产需重烘焙，旧 runtime 拒绝新枚举值。

## 10. V3.9 per-output sort direction

### 目标

- 对齐 Unity output-level `revertSorting`：同一 system 的 criterion/indirection 共享，但每个 output 可独立选择 ascending/descending 绘制方向。
- 保持 `.vfx.json` output `sort` 字符串兼容；新增可选 `sortOrder`；`.vfxb` v6 继续使用 OUTPUTS offset 11，record 大小/version 不变。

### 参考

- `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:117-122`（`sortMode`、`revertSorting`）。
- `Editor/Models/Contexts/VFXOutputUpdate.cs:207-218`（per-output `SORTING_SIGN`）；`Shaders/VFXParticleCommon.template:337-365`。

### 实现

- `OutputDesc::sortOrder` 可选覆盖；parser 接受 `"ascending"` / `"descending"`；缺省继承 system order；system 未排序时拒绝。
- compiler 将 effective order 写入 `OutputProgram::sortOrder`/OUTPUTS offset 11；反向 output VS 读 stage 14 `RenderCount` 并反转 `drawParticle`。
- runtime `RenderCount` 提升为 `StorageVertex`；MV/shadow 通过 `u_vfxMotionParams.z` / `u_vfxShadowParams.w` 反向。
- editor `Document::setOutputSortOrder()`；Output Inspector `Sort order`（Inherit/Ascending/Descending）；`setSystemSort()` 保留显式 override。

### 验证

- `hbg_vfx_tests` **96/96, 38,262 assertions**：`sortOrder` 解析/错误定位/默认继承、editor round-trip。
- `hbg_vfx_compiler_tests` **28/28, 575 assertions**：反序 VS 包含 `s_vfxRenderCount`/反向 index 与 stage 14 binding；OUTPUTS offset 11 round-trip。
- `hbg_vfx_runtime_tests` **25/25, 576 assertions**：`sort_visual` output order 与 system desc 相反时 MV `u_vfxMotionParams.z=1`。
- 临时 `reference_sorted_1024` 加 `sortOrder:"descending"` 后重烘焙，D3D11/Vulkan `--vfx-reference` 1024 粒子均 pass；`hbg_vfx_asset_check` **432.15s** 30 个既有资产字节不变；order/force/motion/shadow golden、editor compile/smoke 通过；CTest **137**。

### Known limits

- V3.9 只支持 per-output 方向；V3.10 通过串行重排补齐 per-output criterion，但所有 output 仍复用一份 KVP/indirection，不是并发独立列表。
- 反向绘制会反转相等 key 的 particle-index tie 顺序。
- 新 `sortOrder` 与 system order 不同的资产需要重新编译；旧 runtime 不反向绘制，旧资产缺少新字段时自动继承。
- VFX 与场景 transparent DrawList 的全局合并仍未完成（V1 D8）。

## 11. V3.10 per-output sort criteria

### 目标

- 对齐 Unity 的 per-output sorting criterion：同一 system 的不同 output 可选择 distance/custom/cameraDepth/youngest，而不是只能继承 system criterion。
- 保持 `.vfxb` v6、既有 buffer 数量和旧资产字节不变；不为每个 output 分配独立 sorted buffer。

### 参考

- `Editor/Data/VFXDataParticle.cs:614-666`：`NeedsGlobalSort` 与 `OutputNeedsOwnSort`，criterion/revert 不同时 output 需要 own sort。
- `Editor/Models/Contexts/VFXOutputUpdate.cs:41,215`：`sortCriterion = output.GetSortCriterion()` 与 `SORTING_SIGN`。
- `Editor/Models/Contexts/VFXSortingUtility.cs:73-82`：`OutputNeedsOwnSort` 比较完整 criterion。

### 实现

- compiler 对每个非 system criterion 生成额外 `SortReset` + `OutputUpdate` + sort pipeline；共享 KVP/Indirection/RenderCount，不新增 buffer/section。基础 pipeline 在存在 extra criterion 时也改用 `u_vfxSortWorld`/`u_vfxSortCameraPos`/`u_vfxSortInvView`，避免与 color/MV 的 `u_vfx_world`/`u_global_*` 同 encoder 重复设置。
- runtime 在 color/MV/shadow draw 前按 output criterion 串行重排：`SortReset` 清零 RenderCount，再 dispatch output update/sort/fillIndirect；相同 criterion 的连续 output 复用当前列表。`sortMode` 通过 KERNELS reserved byte 3 tag（旧资产为 0）；`SortReset` 使用 task 16。
- output binary/`AssetProgram.sortMode` 写 effective output criterion；`sortOrder` 仍单独控制方向；system criterion 是缺省和 base pipeline。
- editor Output Inspector 增加 `Sort criterion`；`Document::setOutputSortMode()` 写 `output.sort`，`setSystemSort()` 只更新仍跟随旧 system criterion 的 output，显式 override 保留。

### 验证

- `hbg_vfx_tests` **98/98, 38,286 assertions**：per-output criterion 解析、editor criterion/order round-trip、system sort change 保留 override。
- `hbg_vfx_compiler_tests` **29/29, 599 assertions**：extra pipeline 的 reset/task/tag、youngest key、sort uniform 隔离、`SortReset` task 16 BINARY round-trip。
- `hbg_vfx_runtime_tests` **26/26, 589 assertions**：`sort_outputs` 的 distance→youngest draw 前插入 Output Sort pass，额外 1 次 sortPass，2 次 output draw。
- `sort_outputs.vfxb` 为第 31 个 checked-in 资产；`vfxbake --check` 全量 31 个资产通过，既有 30 个资产的生成字节保持不变；D3D11/Vulkan `hbg_vfx_sort_outputs_{d3d11,vulkan}` render smoke 通过（无 duplicate uniform/fatal），CTest **139**。

### Known limits

- v1 用串行 re-sort 复用一个 KVP/indirection；V3.12 为额外 criterion 增加独立 sorted indirection，KVP/RenderCount 仍共享；并发 GPU 分区排序仍留待后续。
- 只有 system sort 开启时支持 output criterion；不允许单个 output 关闭排序。
- shadow 重排使用最近一次 simulation 的相机 frame；shadow 本身仍用独立 request/matrix。
- 含额外 pipeline 的资产带 task 16，旧 runtime 会拒绝加载；现有资产不含该 task，字节保持 v6 兼容。

## 12. V3.11 output draw instancing

### 目标

- 对齐 Unity quad output 的 2048 粒子/draw instance 分块：一次 indirect draw 用 `instanceID` 选择粒子切片，而不是把全部 alive 粒子放在一个超长顶点流中。
- 保持现有 6 顶点/粒子的 V1/V3 quad 几何、`.vfxb` v6 section/record 布局和 runtime API；本阶段只做 output draw 分块，不做多 effect 共享仿真。

### 参考

- `Editor/NewCompiler/Passes/VfxTemplateCodeGenerationPass.cs:12-15,546-576`：`k_QuadParticlesPerDrawInstance = 2048`，output `linearThreadIndex = (id >> 2) + input.instanceID * 2048`；注释要求与 native `VFXParticleSystem::RenderQuadCommand` 的 `kNbParticlePerInstance` 一致。
- Unity 的 output 每 instance 绘制一个 capacity 切片；本项目保留 6 顶点 quad，因此用 `vertexID / 6 + instanceID * 2048` 映射。

### 实现

- `fill_indirect` 写 `numVertices = 6 * min(count, 2048)`、`numInstances = ceil(count / 2048)`，`startVertex/startInstance=0`；count 小于一个 chunk 时仍只有一个 instance，不额外 overdraw。
- output VS 与共享 MV/shadow VS 始终绑定 stage 14 `RenderCount`，用 `gl_InstanceID` 计算 `linearParticle`；`linearParticle >= renderCount` 时输出退化顶点，避免最后 partial instance 越界读取。反向排序在 guard 之后对 `linearParticle` 取反。
- runtime `drawIndirect` 不增加 API；D3D11/Vulkan 由 indirect args 的 instanceCount 驱动。所有 output 的 `AssetProgram.vertexBindings` 固定包含 stage 14。
- 本阶段没有新增 buffer/section，也不改变 v6；但 all outputs 的生成 shader 和 `fill_indirect` 变化，所有 checked-in `.vfxb` 必须重烘焙。

### 验证

- `hbg_vfx_tests` **98/98, 38,286 assertions**。
- `hbg_vfx_compiler_tests` **30/30, 614 assertions**：output VS 的 `gl_InstanceID`/2048 映射、stage 14 binding、`fill_indirect` 的 chunk 参数。
- `hbg_vfx_runtime_tests` **26/26, 592 assertions**：output 命令序列新增 stage 14 RenderCount binding，draw 仍为 1 次 indirect。
- `reference_sorted_8192` D3D11/Vulkan `--vfx-reference` 通过，indirect args `[12288, 4]`；`reference_sorted_262144` 双后端通过（128 instances）；临时 `reference_2560` partial chunk D3D11/Vulkan 通过，indirect `[12288, 2]`。
- `sort_outputs`、MV、forward/deferred shadow 双后端 smoke 通过；同一 8192 粒子场景用 HEAD 旧 `.vfxb`（1 instance 旧映射）与当前 `.vfxb`（4 instances）在 D3D11/Vulkan 截图逐字节相同；`hbg_vfx_asset_check` **292.82s** 通过，31 个资产；`hbg_vfx_editor_roundtrip` **553.02s** 通过，31 个资产；CTest **139**。

### Known limits

- 仅做 output draw 分块，不等同于 effect GPU instancing：多个 scene VFX instance 仍各自创建 simulation/buffer，未共享仿真；instance split/property split 未实现。
- Unity 的 indexed fill indirect 只在 count > 16384 时按 2048 分 instance；本项目 v1 固定按 2048 分块，输出像素一致但 draw instance 数和少量空 tail 顶点不同，这是有意的简化。
- 保留 6 顶点非索引 quad，不是 Unity 的 4 顶点 + 6 index；最后 partial instance 会提交一个 chunk 的顶点并由 VS guard 丢弃无效粒子。
- 所有资产因 shader/fillIndirect 变化需要重烘焙；旧 runtime 不会理解新的 instanceCount 语义，需使用当前 runtime。
- VFX 与场景 transparent DrawList 的全局合并仍未完成（V1 D8）。

## 13. V3.12 per-output sorted indirection lists

### 目标

- 让不同 per-output criterion 保留各自的 sorted indirection，避免 color/MV/shadow 在 criterion 切换时反复重排同一份列表。
- 保持 `.vfxb` v6、compiler、公开 API 与既有 buffer/section 不变；本阶段只在 runtime 增加额外 sorted indirection。

### 参考

- `Editor/Data/VFXDataParticle.cs:1470-1500`：每个 output sort task 使用自己的 `srcBuffer`，并以 `dstBuffer = sortedIndirect + j` 接收结果。
- `Editor/Data/VFXDataParticle.cs:614-666`：`NeedsGlobalSort` 与 `OutputNeedsOwnSort`；不同 criterion 的 output 需要 own sort。
- `Editor/Models/Contexts/VFXSortingUtility.cs:73-82`：比较完整 criterion；`Shaders/Sort.compute` 只负责重排 KVP/indirection。

### 实现

- `SystemRuntime` 为每个额外 criterion 创建一个 `SortIndirectionRuntime`（`StorageVertex`、`capacity * 4`）；名称为 `vfx.<system>.sorted.<mode>`，仅在资产含 extra sort pipeline 时分配。
- KVP、`RenderCount`、indirect args 仍共享；额外 pipeline 的 `SortReset`/`OutputUpdate`/sort 写入该 criterion 的 indirection，`fill_indirect` 仍写共享 indirect args。
- `m_sortGeneration` 随实际 simulation 递增；基础 indirection 由 simulation 的 base pipeline 产生，额外列表在首次 color/MV/shadow 使用时排序一次并记录 generation。`outputIndirection()` 为每个 output 选择 stage 13 buffer，color/MV/shadow 都绑定对应列表。
- `sort_outputs` 增加第三个 distance output（distance → youngest → distance），验证额外列表排序后基础列表仍可直接复用；runtime 单测检查 color/MV 的 stage 13 绑定顺序为 base → youngest → base，且 MV 不再触发额外 sort。
- 没有修改 codegen 或二进制格式；`sort_outputs.vfxb` 因 fixture 新增 output 而重烘焙。

### 验证

- `hbg_vfx_runtime_tests` **26/26, 605 assertions**：额外 sorted indirection 生命周期、3 个 output 的 base/extra/base 绑定、MV 复用列表且 `Output Sort` pass 为 0。
- `hbg_vfx_tests` **98/98, 38,286 assertions**；`hbg_vfx_compiler_tests` **30/30, 614 assertions**；`hbg_vfx_adapter_tests` **8/8, 328 assertions**。
- `hbg_vfx_sort_outputs_d3d11` / `_vulkan` smoke 通过；`hbg_vfx_shadows*`、`hbg_vfx_motion_vectors*` 双后端 smoke 通过；32 个 feature golden serial 全通过。
- `hbg_vfx_asset_check` **472.10s** 通过 31 个资产；`hbg_vfx_editor_roundtrip` **636.04s** 通过 31 个资产；CTest **139**。

### Known limits

- 列表按 unique criterion 共享，不是每个 output 一份；同 criterion 的多个 output 复用同一 indirection。
- 基础列表仍由 simulation 的相机 frame 产生；暂停且相机移动时 distance/cameraDepth 列表不会重新排序（与既有基础排序一致）。
- V3.12 时不同 criterion 仍按首次使用串行排序一次；V3.14 为每个 extra criterion 增加独立 KVP/RenderCount/indirect args，仍没有并发 GPU sort 或分区 sort。
- V3.12 的额外 indirection 和 V3.14 的额外 sort state 都是 runtime-only buffer，不改变 `.vfxb`；含 extra pipeline 的资产仍要求 V3.10+ runtime（task 16）。
- VFX 与场景 transparent DrawList 的全局合并仍未完成（V1 D8）。

## 14. V3.13 tight billboard automatic bounds v1

### 目标

- 将 automatic bounds 的 per-particle 半径从 3D scale 球收窄为 flat billboard 的 2D 平面球；不改变 `.vfxb` section/version、bounds mode 或 runtime API。
- 明确本阶段仍不是 OBB：带 axis/angle/pivot 的 tight OBB/extents 继续留待后续。

### 参考

- `VFXBoundsUtils.hlsl:52-59`：`ComputeBoundingRadius2DFromMatrix()` 对平面元素使用 `0.5 * sqrt(xAxisSqrLength + yAxisSqrLength)`，不包含 z 轴长度。
- `VFXBoundsUtils.hlsl:61-65`：3D 元素使用 `GetBoundingRadius3D_Local()`；本地 quad output 是 flat camera billboard，输出偏移只乘 `scale.x`/`scale.y`，因此 `scale.z` 不应扩大半径。

### 实现

- `makeBoundsSource()` 的 per-particle 半径改为 `0.5 * abs(size) * length(scale.xy)`；`scale.z` 仍保留在 attribute layout，但不参与 bounds。
- `auto_bounds` fixture 的 init 增加 `set_scale [1,1,4]`，用真实 GPU readback 验证 `scale.z` 不进入半径；只有 automatic bounds 的生成 shader/`auto_bounds.vfxb` 改变，其他 checked-in 资产保持字节一致，没有新增 section 或 binary version。
- `hbg_vfx_compiler_tests` 检查 bounds shader 含 `length(scale.xy)` 且不含 `length(scale)`。

### 验证

- `hbg_vfx_compiler_tests` **30/30, 616 assertions**；`hbg_vfx_runtime_tests` **26/26, 605 assertions**；`hbg_vfx_tests` **98/98, 38,286 assertions**。
- `hbg_vfx_reference_auto_bounds_d3d11` / `_vulkan` 通过；D3D11 日志 readback 为 `min=(-1.3821943,-0.6414214,-0.8914214)`、`max=(1.3291512,0.6414214,0.8914214)`；fixture 的 `scale.z=4` 未扩大 z 范围，确认只使用 XY 平面半径 `0.1414` 加 padding `[0.25,0.5,0.75]`。
- `vfxbake --check vfx/tests/assets` 通过全部 31 个资产（357.52s）；`hbg_vfx_editor_roundtrip` 通过 31 个资产（312.85s）；CTest **139**。

### Known limits

- 仅对 flat billboard 收窄；mesh/3D 元素、带 axis/angle/pivot 的 tight OBB 仍未实现。
- bounds 仍是保守 AABB readback；没有逐粒子 tight AABB，也不使用 camera-dependent bounds。
- V3.5 padding 仍是 AABB 轴对齐扩展，不是 OBB padding。

## 15. V3.14 per-output sort state

### 目标

- 为每个额外 sort criterion 保存独立的 KVP、RenderCount 和 indirect args，避免 extra sort 覆写 base 的 render state；base 与 extra output 可以在同一帧直接复用各自的列表和 args。
- 保持 `.vfxb` v6、compiler、公开 API 和既有 asset 不变；只在 runtime 分配额外 buffer。

### 参考

- `Shaders/VFXOutputUpdate.template:31-45`：`Kvp`/`IndirectOutputType` 与 `outputBuffer0..N`；每个 output 的 output-update/indirect 状态独立。
- `Editor/Data/VFXDataParticle.cs:1478-1493`：per-output sort task 使用自己的 `srcBuffer`，写入自己的 `dstBuffer`。
- `Shaders/VFXFillIndirectArgs.compute:60-68`：fill indirect 根据对应 output 的 RenderCount 写 args。

### 实现

- `SortOutputRuntime` 除 indirection 外新增 `kvp`、`renderCount`、`indirect`；名称分别为 `vfx.<system>.sorted.<mode>`、`.kvp`、`.count`、`.indirect`。
- `SortBufferSet` 让 compute/output binding 按 output criterion 选择 buffer；`ensureOutputSort` 的 reset/output-update/sort/fillIndirect 全部写入该 criterion 的 set。`fillIndirect` 现在写 extra args/count/KVP，而不是共享状态。
- color/MV/shadow 分别绑定对应 stage 13 indirection、stage 14 RenderCount，并从对应 set 的 indirect args draw；base output 继续使用 system 的 base buffers。
- 没有 compiler/binary/shader 改动，也没有资产重烘焙。

### 验证

- `hbg_vfx_runtime_tests` **26/26, 628 assertions**：`sort_outputs` 的 color/MV draw 对 stage 13、stage 14、indirect args 都是 base → youngest → base；额外 sort 后 base 状态不变，MV 不再触发额外 sort；新增 buffer 全部回收。
- `hbg_vfx_tests` **98/98, 38,286 assertions**；compiler **30/30, 616**；adapter **8/8, 328**。
- `hbg_vfx_sort_outputs_d3d11`/`_vulkan`、`reference_sorted_8192`、forward/deferred shadows、motion vectors/gate 共 12 个双后端 smoke 通过；32 个 feature golden serial 全通过；CTest **139**。

### Known limits

- sort state 仍按 unique criterion 共享，不是每个 output 一份；同 criterion 的多个 output 复用同一 set。
- 额外 criterion 仍在首次使用时串行排序；scratch buffer 共享，没有并发 GPU sort 或分区 sort。
- `.vfxb` 仍不保存 per-output sort state；重启 runtime 后额外 buffer 需要重新创建。

## 16. V3.15 effect simulation instancing v1

### 目标

- 让同一 asset、相同 seed/property/playback 设置的多个 scene VFX instance 共享一次 GPU simulation；每个 instance 保留自己的 transform、bounds、frustum culling、color/MV/shadow draw。
- 作为 opt-in：`--vfx-instancing` / `PipelineSettings::supportVFXInstancing` 默认关闭；关闭时保持 V3.14 的一 effect 一 simulation 行为。

### 参考

- `Shaders/VFXInstancing.hlsl:1-115`：`instancingCurrentCount`/`ActiveCount`/`BatchSize`、current → active → batch indirection，以及 `VFXInitInstancing()` 的 instance/active/batch index。
- `Shaders/VFXInit.template:74-112`、`Shaders/VFXUpdate.template:58`、`Shaders/VFXParticleCommon.template:313-325`：init/update/output update 通过 `VFXInitInstancing` 按 instance 取 spawn/count。
- `Editor/Data/VFXDataParticle.cs:918-920,1505-1509`：`instancingIndirectAndActiveIndirect` 与 `VFXInstancesPrefixSumBuffer` 的 per-system 布局；`AddInstanceSplitDesc` 去重 instance split。
- `Editor/NewCompiler/Passes/OutputPass.cs:300-312`：`SystemUsesInstancedRendering` 和 `instanceSplitDescs`。

### 实现

- Runtime `Effect` 增加 additive API：`setInstanceTransforms`、`setInstanceCulled`、`instanceBounds`、`instanceCount`、`supportsEffectInstancing`。`EffectImpl` 保存每个 instance 的 current/previous world、local bounds 和 cull 状态；simulation 只执行一次。
- `encodeOutput`/`encodeMotionVectors`/`encodeShadow` 在 instance 外层循环，逐 instance 写入 `u_vfx_world`/`u_vfx_prevWorld` 并 draw；MV 的 previous transform 逐 instance 维护，shadow 不受 camera cull 影响。
- `supportsEffectInstancing` 只接受 **全部 local-space system** 且所有 output sort 为 `none`/`youngest` 的 asset；`distance`/`cameraDepth`/`custom` 仍逐 effect 独立 simulation。
- ForwardRenderer 在 scene 初始化时按连续 instance 的 asset path、seed、playRate、playOnAwake 和 property 列表分组；组内复用同一个 `Effect`。新增 `supportVFXInstancing` pipeline 字段和 `--vfx-instancing`；日志输出 `active effects/instances/instancing`。
- 不修改 `.vfxb`、compiler、shader 或 checked-in 资产；不改变 V3.14 的 per-output sort state。

### 验证

- `hbg_vfx_runtime_tests` **29/29, 671 assertions**：新增 2-instance transform/bounds/draw、per-instance previous transform MV、world-space 拒绝测试。
- `hbg_vfx_instancing_d3d11`/`_vulkan`：关闭时 `active effects=2 instances=2`，开启时 `active effects=1 instances=2`；两张截图逐字节相同。
- `hbg_vfx_golden_*` **32/32**、sort/reference/shadow/motion smoke **12/12**、auto-bounds reference 双后端通过；`hbg_vfx_tests` **98/98, 38,286**；adapter **8/8, 328**；`hbg_tests` **309/33,433**；compiler 30/30（616，未改 compiler）；CTest **141**。

### Known limits

- v1 只共享 simulation 和 GPU buffer，不共享 draw：每个 instance/output 仍单独 `drawIndirect`；没有 Unity 的 instance split、prefix-sum batch、active/batch indirection 或 instanced output draw。
- 只支持 local-space 且 output sort 为 `none`/`youngest`；不同 property/seed/playRate/playback state 不分组；simulation clock 必须一致。
- 分组在 scene 初始化时决定；hot reload 不重新评估 grouping。per-instance cull 是 CPU frustum 结果，未做 GPU compaction。
- VFX 与场景 transparent DrawList 的完整逐对象排序仍未实现；V3.16 只做 effect-level（V1 D8 部分收口）。

## 17. V3.16 VFX transparent effect-level ordering v1

### 目标

- 在保持 VFX 内部粒子排序不变的前提下，把每个 effect 作为一个透明批次插入场景 transparent DrawList 的 effect-level 深度位置；同一 effect 不再固定位于所有透明物体之前或之后。
- 作为 opt-in：`--vfx-transparent-sort` / `PipelineSettings::supportVFXTransparentSort` 默认关闭；关闭时保持 V1 D8 的“VFX output 先于 transparent”行为。

### 参考

- `Runtime/RenderPipeline/HDRenderPipeline.cs:3460-3499`：`CreateTransparentRendererListDesc()` 对透明 forward 使用 `SortingCriteria.CommonTransparent | SortingCriteria.RendererPriority`，由 RendererList 按透明物体键排序。
- `Runtime/RenderPipeline/HDRenderPipeline.RenderGraph.cs:955-965`、`:1899-1911`：forward transparent RendererList 的创建与绘制入口；HDRP 的透明物体共享 renderer list 排序。
- `Editor/Models/Contexts/VFXSortingUtility.cs:9-56`、`Shaders/VFXParticleCommon.template:337-365`：VFX 内部粒子仍按 distance/camera depth/youngest/custom 的 KVP 排序；本阶段不改变这部分。
- hdrp-bgfx `DrawList` 已使用 `kTransparentSortingCriteria`（sorting layer、render queue、renderer priority、sorting order、back-to-front、state）；V3.16 复用同一键比较 effect-level submission。

### 实现

- Runtime 新增 additive `Runtime::beginOutputFrame()` / `Runtime::encodeOutputEffect(sink, frame, effect)`；前者每帧清零 VFX draw timing/diagnostics，后者只编码指定 effect。`encodeOutput()` 内部改为 begin + 逐 effect 编码，保持旧单 pass 行为。
- `Effect` 分组保持不变；renderer 遍历 `m_vfxInstanceRuntimes`，以 `Effect::bounds()` 中心到相机距离生成透明 effect key（透明 render queue 3000），并按 `kTransparentSortingCriteria` 找到插入位置。多个 effect 按同一键稳定排序；effect 内部仍按 output priority/粒子排序绘制。
- `DrawList::buildRange()` 从已排序的 `m_transparentDrawList` 复制一段 items 并重建 batch；`m_vfxTransparentSegments` 持有这些子列表的生命周期。Forward/Deferred 的透明段通过现有 `addForwardPass(..., listOverride, ...)` 绘制，VFX effect pass 用 `addVfxOutputPass(..., effect, ...)` 插入段之间。
- Forward 与 Deferred 的透明尾部统一走 `addTransparentFramePasses()`；关闭设置、存在 pre-refraction、transparent backface、或没有透明物品时回退旧路径。排序路径只跑主 transparent pass，不合并 refraction/backface；GPU-driven transparent 路径会退化为 CPU 透明段绘制，保证 effect-level 顺序。
- 新增 `supportVFXTransparentSort` pipeline 字段、JSON 序列化、`--vfx-transparent-sort` CLI 和 `tests/render/test_frame_settings.cpp` round-trip；不修改 `.vfxb`、compiler shader、asset 或 V3.15 的 simulation 分组。

### 验证

- 新 fixture `vfx_transparent_order.gltf` / `.hdrp.json`：透明面板位于 `z=1.4`，两个 `curve_unlit` effect 分别位于 `z=0.5`（远）和 `z=2`（近）；关闭设置时单个 VFX Output pass 在面板前，开启时 pass order 为“远 VFX → 面板 → 近 VFX”。
- `hbg_vfx_transparent_sort_d3d11` / `_vulkan`：检查 `effects=2`/日志，off/on 截图必须不同（D3D11 实测 4,680 diff pixels、max delta 81），on 截图与 checked-in golden 在 4 pixels/1 channel 容差内；双后端 on golden 互相 0 diff。
- 既有 `hbg_vfx_golden_*` 32/32、16 个 reference、11 个 shadow/motion/sort smoke、runtime 29/29（671）、`hbg_vfx_tests` 98/98（38,286）、adapter 8/8（328）、compiler 30/30（616）、`hbg_tests` 309/33,443 通过；CTest **143**。
- `git diff --check` 通过。

### Known limits

- 只做 **effect-level** 排序：一个 effect 的所有粒子仍在同一个 VFX pass 内按内部 KVP 排序，不能与透明 mesh 或粒子逐对象交错；完整 D8 仍需 indirect batch/逐粒子深度键。
- effect key 使用 bounds 中心距离，不是逐粒子或逐 output 的精确深度；透明队列按 `kRenderQueueTransparent` 处理，不复制 Unity RendererList 的完整逐 renderer 队列语义。
- pre-refraction、transparent backface、GPU-driven transparent 路径不参与 effect-level 合并，分别回退旧 pass；透明段会按 VFX effect 数量拆分，可能增加 pass 数。
- VFX motion vectors、阴影和仿真顺序保持不变；排序只影响 color transparent pass。
- 分组/effect key 在每帧 recording 时计算，但 VFX effect 的 simulation grouping 仍固定于 scene 初始化（V3.15 限制）。

## 18. V3.17 effect GPU instancing v2：instanced draw v1

### 目标

- 在 V3.15 共享 simulation 的基础上，把同一 asset 的多个兼容 scene instance 的 color/MV/shadow draw 合并为每个 output 一次 indirect draw；每个 instance 仍使用自己的 current/previous transform 和 cull 状态。
- 继续作为 opt-in：使用现有 `--vfx-instancing` / `PipelineSettings::supportVFXInstancing`，默认关闭；关闭或任一 instance 被 cull 时保持 V3.15 的逐 instance draw。

### 参考

- Unity `Shaders/VFXInstancing.hlsl:1-115`：fixed/variable-size instance index、`instancingCurrentCount/ActiveCount/BatchSize` 与 current → active → batch indirection；`VFXInitInstancing()` 在 compute/VS 中按 instance 取索引。
- Unity `Shaders/VFXOutputUpdate.template:147-152`：为每个 instance 构造 `elementToVFX`；`Shaders/ParticlePlanarPrimitives/PassVS.template:113-142` 用该矩阵生成 planar 输出；`Editor/NewCompiler/Passes/OutputPass.cs:300-312` 的 `SystemUsesInstancedRendering`/`instanceSplitDescs` 控制拆分。
- hdrp-bgfx V3.11 已有 `fill_indirect` 的 particle-chunk instancing；V3.17 复用同一 indirect 机制，把 `numInstances` 扩展为 `particleChunks * effectInstances`，并用 per-effect transform buffer 取代 Unity 的 per-instance 属性/索引 buffer。

### 实现

- `EffectImpl` 在 instance 数大于 1 时创建 `vfx.instance.transforms`（`StorageVertex`，每个 instance 32 floats：current mat4 + previous mat4），在 transform/cull/reset 时上传；N=1 不分配该 buffer。
- `fill_indirect` 增加 `u_vfxInstanceParams.x`（effect instance 数），写入 `indirect[1] = particleChunks * effectInstances`；`u_vfxInstanceParams` 由 runtime 在 simulation/output/MV/shadow 中统一设置。
- 生成 output VS 与 `vfx_motion_vectors.vs.sc`/`vfx_shadow.vs.sc` 将 `gl_InstanceID` 分解为 effect instance 与 particle chunk；effect instance 从 stage 15 raw buffer 读取 current/previous 矩阵列，按 CPU `Mat4` 的列布局计算 world position；N=1 或 fallback 时仍走 `u_vfx_world`/`u_vfx_prevWorld`。
- Runtime 仅在 supportsEffectInstancing、instanceCount>1、全部 instance 可见且 buffer 有效时 batch；每个 output 一次 `drawIndirect`。任一 instance culled 时回退逐 instance draw，shadow 继续绘制全部 instance。N=1 时在 stage 15 绑定 attributes buffer 作为 descriptor fallback，避免 Vulkan 未绑定 storage buffer。
- 不新增 pipeline setting/CLI；不修改 `.vfx.json` 语义。由于 output VS 源变化，checked-in `.vfxb` 全部重烘焙；external MV/shadow shader pack 同步重建。

### 验证

- runtime `hbg_vfx_runtime_tests` **30/30, 699 assertions**：新增两 instance shadow batch（1 draw、instance params=2、cull 后 2 draws）；原有多 instance color/MV 测试改为验证 1 次 batched draw、stage 15 binding 和 transform buffer 的 current/previous 值。
- compiler `hbg_vfx_compiler_tests` **30/30, 622 assertions**：检查 `fill_indirect` 的 `particleChunks * effectInstances`、output VS 的 instance chunk 映射和 `u_vfxInstanceParams`。
- `vfx_instancing` fixture 的右侧实例增加 rotation `[0,0,1.57]` 与 scale `[1.5,0.5,1.0]`；D3D11/Vulkan off/on color 截图 **0 diff**，`vfx_draws` 从 **4 → 2**；motion-vector 截图 **0 diff**。
- 既有 62 个 VFX CTest（goldens/references/shadows/MV/transparent/instancing）双后端通过；`hbg_vfx_tests` 98/98（38,286）、adapter 8/8（328）、`hbg_tests` 315/33,505；`hbg_vfx_asset_check` 全量 31 个资产通过；CTest **144**。
- `git diff --check` 通过。

### Known limits

- V3.17 只有全部 instance 可见时才 batch；任一 cull 会整 effect 回退逐 instance draw（shadow 也回退）。V3.18 已补 active instance indirection；仍没有 GPU cull compaction 或 batch indirection。
- 没有 Unity 的 instance split、property/texture split、prefix-sum variable-size batch；一个 effect 只维护一个 instance transform buffer。
- 仅支持 V3.15 已有的 local-space、output sort `none`/`youngest` 资产；`distance`/`cameraDepth`/`custom` 仍不分组。
- `u_vfxInstanceParams`/indirect args 在 simulation 时确定；renderer 在 simulation 前设置 cull，运行时暂停期间改变 instance cull 不会重新生成 args。

## 19. V3.18 effect GPU instancing v3：active instance indirection

### 目标

- 在 V3.17 的固定 size batch 上增加 active instance 列表：同一 effect 的多个 scene instance 只有部分被相机 frustum cull 时，color/MV 仍合并为每个 output 一次 indirect draw，只让可见 instance 产生顶点。
- shadow 不读取相机 cull 状态，继续把该 effect 的全部 instance 合并为一次 draw；N=1 或只有 1 个可见 instance 时保留旧的逐 instance draw。
- 不新增 CLI/pipeline setting，继续由 `--vfx-instancing` / `PipelineSettings::supportVFXInstancing` 控制；默认关闭。

### 参考

- Unity `Shaders/VFXInstancing.hlsl:37-54` 的 fixed-size `VFXGetFixedSizeInstanceIndex()`：由 draw/dispatch 内 index 反推 effect instance；`:69-80` 的 `VFXGetInstanceActiveIndex()` 通过 `instancingIndirectAndActiveIndirect[instancingActiveIndirectOffset + instanceCurrentIndex]` 把当前索引映射到 active 实例。
- Unity `Editor/Compiler/VFXCodeGenerator.cs:962-988` 为 compute/output 分别定义 `VFX_INSTANCING_FIXED_SIZE`/`VFX_INSTANCING_VARIABLE_SIZE` 与 active/batch indirection；`Editor/Data/VFXDataParticle.cs:1505` 分配 `VFXInstancesIndirectionBuffer`。
- Unity output VS 通过 `VFXConfig.template.hlsl` 的 `_InstanceActiveIndex`/`_InstanceIndex` per-instance 属性取得 active/batch 索引；hdrp-bgfx effect-level 版本把等价映射放在 stage 15 buffer 的 active 区域，并用 `u_vfxInstanceParams.yzw` 传 active count/base/flag。

### 实现

- `vfx.instance.transforms` 扩展为 `N + ceil(N/32)` 个 32-float slot：前 N 个保存 instance current/previous `Mat4`，尾部 slot 保存 active instance 索引列表；active base = `N * 32` words。
- `EffectImpl` 复用 V3.17 的 `u_vfxInstanceParams`：`x = totalInstances`（用于 `fill_indirect` 和 transform 分支）、`y = activeInstances`、`z = activeBase`、`w = activeIndirection`。partial cull 时 `fill_indirect` 仍写 `particleChunks * totalInstances`，shader 对 `instanceIndex >= activeCount` 的 slot 输出退化顶点，避免额外 args buffer。
- 生成 output VS 与 `vfx_motion_vectors.vs.sc` 在读取 attributes 前先做 active 映射：`instanceActive = instanceIndex < activeCount`，active 时 `effectInstance = rawLoadUint(s_vfxInstances, activeBase + instanceIndex)`；`linearParticle < renderCount && instanceActive` 才生成输出，transform 使用 `effectInstance * 32`。
- `EffectImpl::refreshDrawInstancing()` 每帧按 `InstanceRuntime::culled` 重建 active 列表；可见数 >1 时 `m_outputBatch = true`，可见数 < 总数时启用 active indirection。可见数 =1 仍走逐 instance fallback；可见数 =0 时 color/MV 不提交。
- `encodeShadow()` 使用 `x = totalInstances`、`w = 0`，始终对全部 instance 做一次 batched draw；`bindInstanceTransforms` 仍绑定同一个 stage 15 buffer。
- N=1 仍绑定 attributes buffer 到 stage 15 作为 descriptor fallback；buffer 只在 instance 数变化/销毁时重建，active 列表在 cull 变化后按 offset 增量上传。

### 验证

- runtime `hbg_vfx_runtime_tests` **31/31, 725 assertions**：新增 3 instance、cull 中间 instance 的 partial batch（1 draw，params total=3/active=2/base=96/flag=1，buffer active=[0,2]）；shadow cull 后仍为 1 draw。
- compiler `hbg_vfx_compiler_tests` **30/30, 626 assertions**：检查 output VS 的 active guard、stage 15 active load、`effectInstance * 32u`。
- 新增 `vfx_instancing_cull.gltf/.hdrp.json`：3 个 scene instance，第三个在视锥外；D3D11/Vulkan off/on color 截图 **0 diff**，off `vfx_draws=4`（两个可见 effect × color+MV）、on `vfx_draws=2`（一个 partial batch）；motion-vector 截图 **0 diff**。
- 全部 VFX 相关 CTest（goldens/references/shadows/MV/transparent/instancing，不含 perf/editor）**90/90** 通过；`hbg_vfx_tests` 98/98（38,286）、adapter 8/8（328）、`hbg_tests` 315/33,515；`hbg_vfx_asset_check` 31 个资产通过；CTest **146**。
- `git diff --check` 通过。

### Known limits

- active 列表由 CPU 每帧重建；V3.18 partial batch 仍按 total instance 数提交 draw，inactive slot 只做退化顶点；V3.19 已补 active-count indirect args，仍没有 GPU cull compaction。
- 没有 Unity 的 batch indirection（batch 小于 active 时的 active→batch 映射）、instance split、property/texture split、prefix-sum variable-size batch；shadow 直接读取全量 transform，不读 active 列表。
- 仅支持 V3.15 已有的 local-space、output sort `none`/`youngest` 资产；`distance`/`cameraDepth`/`custom` 仍不分组。
- transform buffer 额外增加 1 个 slot；cull 变化只增量上传 active 列表，暂停期间改变 cull 仍需下一次 encode 前刷新。

## 20. V3.19 effect GPU instancing v4：active-count indirect args

### 目标

- 在 V3.18 active instance list 的基础上，把 color/MV indirect args 的 `numInstances` 改为 active instance 数：partial cull 时不再提交 total slot，inactive slot 不再产生 vertex shader 调用。
- full batch（active=total）继续使用原 args，不额外 dispatch；只剩一个可见 instance 时也使用 active-count=1 的 args，修复 V3.17/V3.18 fallback 仍按 total chunks 提交导致的重复 instance 调用。
- shadow 继续使用 total args 和全量 transform；opt-in 仍为 `--vfx-instancing` / `PipelineSettings::supportVFXInstancing`，默认关闭；不新增 CLI/setting。

### 参考

- Unity `Shaders/VFXInstancing.hlsl:10-12` 的 `instancingCurrentCount`/`instancingActiveCount`/`instancingBatchSize`，以及 `:29-31` 的 active→batch / current→active indirection buffer 布局；`:81-92` 的 `VFXGetInstanceBatchIndex()` 在 batch 小于 active 时读取 active→batch。
- Unity `Editor/Compiler/VFXCodeGenerator.cs:984-988` 为非 output 任务定义 `VFX_INSTANCING_ACTIVE_INDIRECTION`/`VFX_INSTANCING_BATCH_INDIRECTION`；`Editor/Data/VFXDataParticle.cs:1505` 分配 `VFXInstancesIndirectionBuffer`。
- Unity 没有 instance split 时 batch 顺序就是 active 顺序；hdrp-bgfx 沿用该语义：V3.18 active list 同时是 batch→current 映射，因此只需要把 draw args 从 total 收紧到 active，不需要额外 active→batch buffer。

### 实现

- `EffectImpl::prepareActiveIndirect()` 按 system 和 sort list 懒创建 `BufferUsage::Indirect` 的 `.active.indirect` buffer；仅当 `instancing && 0 < active < total` 时使用，首次使用分配、销毁时释放。
- 复用现成 `fill_indirect` kernel：在 `ensureOutputSort()` 之后，以 `u_vfxInstanceParams.x = activeInstances` dispatch 一次到 active args buffer；base 和每个额外 sort list 各自缓存 `activeArgsSerial`，每帧/每次 cull 变化最多一次。
- `m_activeArgsRequired` 为 true 时，color/MV 的 `drawIndirect` 使用 active args；full batch 使用原 total args；shadow 始终使用原 total args。输出/MV shader 不变：partial cull 仍以 active list 做 batch→current 映射，visible=1 继续走 `u_vfx_world` fallback。
- V3.19 不修改 codegen、shader 或 `.vfxb`；base 的 total args 仍由 simulation 生成，extra sort list 的 total args 由 `ensureOutputSort()` 生成，供 shadow 使用。

### 验证

- runtime `hbg_vfx_runtime_tests` **31/31, 743 assertions**：partial cull 断言 active args buffer 被创建、fill dispatch 使用 active=2、draw 使用 active args 而非 total args；visible=1 fallback 断言 fill=1 且 draw 使用 active args；full batch 和 shadow 断言仍使用原 total args 且不 dispatch active fill。
- 新增 `vfx_instancing_cull_gap.gltf/.hdrp.json`：中间 instance 在视锥外，active list 为不相邻的 `[0,2]`；D3D11/Vulkan off/on color 与 motion-vector 截图 **0 diff**，off `vfx_draws=4`、on `vfx_draws=2`，验证 batch index 经 active list 映射到正确 current instance。
- 既有 `vfx_instancing_cull`（第三个 instance 在视锥外）继续通过；runtime 31/31（743）、compiler 30/30（626）、`hbg_vfx_tests` 98/98（38,286）、adapter 8/8（328）、`hbg_tests` 315/33,525；VFX 相关 CTest **90/90**、31 个资产、CTest **146**。
- `git diff --check` 通过。

### Known limits

- 仍没有 instance split；batch 不能小于 active，所以没有 Unity 的 active→batch indirection、property/texture split 或 prefix-sum variable-size batch。
- active list 仍由 CPU 每帧重建；active args 在 `ensureOutputSort()` 后按 list dispatch，首次 partial/visible=1 使用时懒分配；没有 GPU cull compaction。
- shadow 不读 active list，继续按 total instance 绘制；暂停期间 cull 变化仍依赖下一次 encode 前 refresh。

## 21. V3.20 tight billboard automatic bounds v2：camera-aware AABB

### 目标

- 改进 V3.13 的 2D 球半径：对 flat billboard 使用当前相机 right/up、粒子 angle/scale 和 size 计算 oriented extents，减少 automatic bounds 的 x/y/z 保守量。
- 保持 automatic bounds 的 GPU AABB readback/padding 和 host culling 接口不变；无新 CLI/pipeline setting。
- V3.20 仍是 camera-aware AABB，不提供 Unity axis/angle/pivot 的 OBB。

### 参考

- Unity `Shaders/VFXBoundsUtils.hlsl:73-85` 的 `GetTightBoundingExtents_VFX()`：用 element matrix 的列计算 `extents.x = max(abs(m00), abs(m01))` 等；`:52-56` 保留 2D bounding radius。
- hdrp-bgfx 的 billboard 没有 Unity axis/angle/pivot 属性，而是使用 `u_global_invView[0/1]` 的 camera right/up 加 `angle` 旋转；V3.20 把同一矩阵思路用于该 billboard，并把结果作为 AABB extents。

### 实现

- `makeBoundsSource()` 增加 `u_vfxBoundsParams`/`u_vfxBoundsRight`/`u_vfxBoundsUp`，并读取 `angle`（缺失时为 0）；`u_vfxBoundsParams.x > 0.5` 时：
  `billboardRight = cameraRight*cos(angle) + cameraUp*sin(angle)`，`billboardUp = -cameraRight*sin(angle) + cameraUp*cos(angle)`，`extents = 0.5*|size|*(|billboardRight|*|scale.x| + |billboardUp|*|scale.y|)`。
- 未启用 tight 或旧资产仍使用 V3.13 的 `radius = 0.5*|size|*length(scale.xy)` fallback。
- Runtime 在 automatic-bounds system 的 simulation uniforms 中上传 `{1,0,0,0}` 和 `FrameContext::cameraRight/cameraUp`；非 automatic system 不额外设置。bounds buffer、readback、padding、host frustum culling 不变。
- 只重烘焙含 automatic bounds 的 `auto_bounds.vfxb`；bounds shader 内嵌在资产中，不需要改 external shader pack 或其他 `.vfxb`。

### 验证

- runtime `hbg_vfx_runtime_tests` **31/31, 751 assertions**：automatic bounds simulation 断言 bounds params=1、camera right=(1,0,0)、up=(0,1,0)，并保留 readback/padding 断言。
- compiler `hbg_vfx_compiler_tests` **30/30, 631 assertions**：检查 bounds shader 包含 `u_vfxBoundsParams/Right/Up`、`abs(billboardRight) * abs(scale.x)` 和 angle load，同时保留 2D radius fallback 断言。
- 新增 `run_vfx_auto_bounds.cmake`：D3D11/Vulkan `--vfx-reference` 断言 automatic bounds 有效，并检查 tight y/z 为 `min(...,-0.6,-0.75)` / `max(...,0.6,0.75)`；两种后端 **0 差异**。
- 既有 90 个 VFX CTest、`hbg_vfx_tests` 98/98（38,286）、adapter 8/8（328）、`hbg_tests` 318/33,587；31 个资产 asset check；CTest **146**。`git diff --check` 通过。

### Known limits

- bounds 仍是 AABB；没有 Unity axis/angle/pivot 的 tight OBB，也没有 mesh/3D 元素 extents。
- tight extents 依赖当前 camera right/up，暂停期间相机变化不会重新 dispatch bounds；automatic bounds 仍通过异步 readback 回传。
- padding 仍是轴对齐 AABB 扩展，不是 OBB padding；多 instance 共享 local bounds，但 extents 与输出 shader 的 local billboard 轴一致。

## 22. V3.21 cull-aware visible instance bounds

### 目标

- V3.16 的 VFX 透明 effect-level 排序键在 instance 分组后使用 `Effect::bounds()`；该 bounds 是所有 instance 的并集，即使部分 instance 已被视锥剔除，仍会把不可见 instance 计入排序中心。
- V3.21 增加 cull-aware 的 `Effect::visibleBounds()`，透明排序只使用未剔除 instance 的 bounds；`bounds()` 的全量语义保持不变，避免影响外部 culling/诊断。
- 不改 simulation、输出 shader、资产、buffer、CLI 或 pipeline setting。

### 参考

- Unity `Shaders/VFXBoundsUtils.hlsl:150-168` 的 bounds dispatch 以 `instanceIndex * 6` 写每个 instance 的 min/max；`Editor/Data/VFXDataParticle.cs:928-938` 把 automatic bounds 作为系统级 GPU 路径。Unity 的 renderer 对每个 VFXRenderer 使用自己的 bounds 做可见性/排序，而不是把已剔除实例混入可见集合。
- hdrp-bgfx 在 V3.15/V3.18 把多个 scene instance 合并为一个 effect，`instanceBounds(i)` 已是 per-instance 世界 AABB；V3.21 只在 effect-level 排序时取未 cull 子集的并集。

### 实现

- `vfx/include/vfx/runtime.h` 增加 `Effect::visibleBounds() const`；`EffectImpl` 增加缓存的 `m_visibleBounds` 和 `refreshVisibleBounds()`。
- `refreshBounds()` 每次实例变换/automatic bounds 更新后重算 visible bounds；`setCulled()`/`setInstanceCulled()` 也立即重算。只合并 `!culled` 且 `instanceBounds(i).valid` 的实例；全部被剔除或没有有效 bounds 时返回 invalid。
- `bounds()` 继续返回全量并集；`instanceBounds(i)`、headless culling、automatic bounds readback 和 shadow 全量路径不变。
- `ForwardRenderer::addTransparentFramePasses()` 的 effect-level 透明排序中心从 `bounds()` 改为 `visibleBounds()`；若 visible bounds 无效则回退到 primary instance position（与旧逻辑一致）。默认 VFX pass 顺序不受影响。

### 验证

- runtime `hbg_vfx_runtime_tests` **31/31, 761 assertions**：两个 instance 初始 visible bounds 等于全量；cull 左 instance 后 visible bounds 只含右侧 `[2,4]`；两个都 cull 后无效；`setCulled(false)` 后恢复全量。
- 既有 90 个 VFX CTest、`hbg_vfx_tests` 98/98（38,286）、adapter 8/8（328）、`hbg_tests` 318/33,587；31 个资产 asset check；CTest **147**。`git diff --check` 通过。

### Known limits

- 仍是 effect-level 排序键，不是逐 instance/逐粒子与场景 transparent DrawList 的完整交错；V3.16 的近似中心仍保留。
- cull 状态在 `ensureVfx`/`updateVfx` 更新；暂停期间相机 cull 变化仍依赖下一次 `updateVfx`。
- visible bounds 只排除 CPU cull 标记的 instance；没有 GPU cull compaction，也不改变 shadow 的全量提交语义。

## 23. V3.22 fixed-size active instance split

### 目标

- V3.19 的 active args 仍把全部 active instance 放进一个 batch；当 `active` 超过单个 indirect draw 希望提交的数量时，没有 batch 切分。
- V3.22 增加 opt-in fixed-size active instance split：把 active list 按 `instanceBatchLimit` 切成连续 batch，每个 batch 使用自己的 `.active.indirect[.N]` args；color/MV 每个 batch 一次 `drawIndirect`。
- 仍是同一个 effect simulation、同一个 active list、同一个 transform buffer；不引入 instance/property/texture split，也不改变默认路径。

### 参考

- Unity `Shaders/VFXInstancing.hlsl:10-12` 暴露 `instancingCurrentCount`/`instancingActiveCount`/`instancingBatchSize`；`:29-31` 描述 active→batch 与 current→active indirection；`:81-92` 在 batch 小于 active 时用 active index 映射 batch。
- Unity `Editor/Compiler/VFXCodeGenerator.cs:984-988` 生成 active/batch indirection 开关，`Editor/Data/VFXDataParticle.cs:1505` 分配 indirection buffer。
- hdrp-bgfx 没有 instance split，batch 顺序就是 active 顺序；因此 fixed-size batch 可以用 `activeBase + batchOffset` 直接映射，不需要额外 active→batch buffer。

### 实现

- `vfx/include/vfx/runtime.h` 的 `EffectDesc` 增加 `instanceBatchLimit`（0 = 不切分）；renderer 从 `PipelineSettings::vfxInstanceBatchSize` 传入。新增 JSON key `vfxInstanceBatchSize` 与 CLI `--vfx-instance-batch=<n>`（0–65535，0 = 不切分）。
- `EffectImpl::refreshDrawInstancing()` 计算 `outputBatchSize = min(limit, active)` 与 `outputBatchCount = ceil(active / outputBatchSize)`；只有 `active > 1` 且 batch 数大于 1 时才 split。
- `BatchIndirectRuntime` 按 system/sort list 保存 `std::vector<BufferRuntime>`；`prepareActiveIndirect()` 为每个 batch 懒创建 `.active.indirect`/`.active.indirect.1...`，用现有 `fill_indirect` 以该 batch 的 local instance count 写 args。batch 数缩小时保留多余 buffer 以便复用，销毁 effect 时统一释放。
- color/MV 每个 batch 设置 `u_vfxInstanceParams = {total, localInstances, activeBase + batchOffset, 1}` 并提交该 batch 的 args；shader 源码不变，仍通过 active list 把 batch 内 index 映射到 current instance。
- V3.22 本身只切分 color/MV；shadow 继续使用 total instance count 和 simulation args，不读取 active list。V3.23 再把同一 limit 应用到 shadow 的 total-sized 连续 batch。

### 验证

- runtime `hbg_vfx_runtime_tests` **32/32, 792 assertions**：3 个 active instance、limit=2 时产生 2 个 draw，args 分别为 `{3,2,96,1}` 与 `{3,1,98,1}`；cull 中间 instance 后 active=`[0,2]`，仍使用同一 active list 的 batch offset 映射，draw 数降为 1。
- `vfx_instancing.gltf` 的 split smoke：`--vfx-instancing --vfx-instance-batch=1` 仍为 1 个 simulation、2 个 scene instance，color/MV 均 4 个 draw（2 output × 2 batch），与未分组截图 **0 diff**；D3D11/Vulkan 均通过。
- 既有 `hbg_vfx_instancing_cull`/`_cull_gap` D3D11/Vulkan 通过；两者再加 `--vfx-instance-batch=1` 后仍为 0 diff，`vfx_draws=4`，验证 partial active list（包括 `[0,2]`）经 batch offset 正确映射。`hbg_vfx_tests` 98/98（38,286）、adapter 8/8（328）、compiler 30/30（507）、`hbg_tests` 323/33,687；CTest **148**。未改资产/shader，未重跑 asset check 与完整 90 项 VFX suite。

### Known limits

- 只做 fixed-size batch；没有 Unity 的 instance split、property/texture split、prefix-sum variable-size batch 或独立 active→batch indirection buffer。
- batch 是 active order 的连续切片；不支持 batch 内不同 property/texture 分组，也不支持 GPU cull compaction。
- V3.22 的 shadow 仍是一个 total-sized batch；V3.23 已让 shadow 也按 total instance 连续切分，但仍不读取 active list。
- 多余 batch args buffer 在 batch 数缩小时保留，销毁 effect 时释放；没有运行期 shrink 回收。
- `instanceBatchLimit` 在 effect 创建时读取，没有运行期 setter；修改后需重建 effect。
- 默认 `vfxInstanceBatchSize=0`，行为与 V3.21 完全一致。

## 24. V3.23 fixed-size shadow instance split

### 目标

- V3.22 只把 color/MV 的 active instance 按 `instanceBatchLimit` 切分，shadow 仍是单个 total-sized indirect draw；当 instance 数超过单 draw 上限时，shadow 仍会超限。
- V3.23 把同一 limit 应用到 shadow：按 total instance 的连续 batch 切分 shadow draw，每个 batch 使用自己的 `.shadow.indirect[.N]` args。
- shadow 继续绘制全部 instance，不读取 camera active list，也不把 camera cull 带到 shadow；默认 `0` 保持 V3.22 的单 batch 行为。

### 参考

- Unity `Shaders/VFXInstancing.hlsl:5,10-17` 同时暴露 current/active/batch count 与 `instancingCurrentOffset`；`:37-54` 的 fixed-size current index 在 draw/dispatch 内叠加该 offset；`:94-103` 的 `VFXInitInstancing()` 让输出/阴影使用同一组 offset 语义。
- Unity `Editor/Compiler/VFXCodeGenerator.cs:185-186` 在任务入口生成 `instanceIndex/instanceActiveIndex/instanceCurrentIndex`；shadow 作为另一种 instancing draw，只需要 current instance offset，不需要 active indirection。
- hdrp-bgfx 的 shadow 不读取 active list，所以这里的 batch 是 total instance 的连续切片；`u_vfxInstanceParams.z` 直接携带 shadow batch 的 total instance base。

### 实现

- `EffectImpl::refreshDrawInstancing()` 增加 `shadowBatchSize/Count`、`shadowArgsRequired` 与 `shadowArgsSerial`：从 `m_instances.size()` 和 `instanceBatchLimit` 计算，只有 instancing 且 total > limit 时切分；结果与 color/MV 的 active batch 独立（例如 total=3、active=2、limit=2 时 color/MV 1 draw、shadow 2 draw）。
- `SystemRuntime` 增加 `shadowIndirect`。`prepareShadowIndirect()` 按 system 懒创建 `vfx.<system>.shadow.indirect`/`.shadow.indirect.1...`，用现有 `fill_indirect` 为每个 total batch 写入 `particleChunks * localInstances`；数组复用并随 effect 销毁释放。
- `encodeShadow()` 按 `shadowBatchCount` 循环，设置 `u_vfxInstanceParams = {totalInstances, localInstances, batchOffset, 0}`，每个 batch 使用自己的 args。非切分路径的 `batchOffset` 固定为 0。
- `vfx/shaders/vfx_shadow.vs.sc` 在拆分 `gl_InstanceID` 后加上 `u_vfxInstanceParams.z`，把 batch-local instance 映射回全局 transform slot；color/MV shader 不变。
- 既有单实例 shadow smoke 的 `u_vfxInstanceParams.z` 由原先未使用的 `activeBase` 改为 0；这只影响内部 uniform，不改变绘制。

### 验证

- runtime `hbg_vfx_runtime_tests` **33/33, 814 assertions**：3 个 instance、limit=2 时 shadow 产生 2 个 draw，`u_vfxInstanceParams` 分别为 `{3,2,0,0}` 与 `{3,1,2,0}`，args buffer 为 `vfx.CurveVisual.shadow.indirect[.1]`；cull 第 0 个 instance 后 shadow 仍为 2 个 total batch；销毁后 `liveBufferCount()==0`。既有 shadow test 的 `z` 断言更新为 0。
- `vfx_shadow.vs.sc` 已用 shaderc 重新编译 DXBC/SPIR-V 变体。手工 D3D11/Vulkan split smoke：3 个 `curve_shadow` local instance、limit=1、directional shadow atlas，未切分 `vfx_shadow_draws=4`、切分 `vfx_shadow_draws=12`（4 个 shadow pass × 3 batch），两后端截图 **0 diff**。共享 `shaders/manifest.json` 当时被并行的 color-pyramid 工作修改且缺少 `colorPyramid*` 条目；smoke 时临时补齐并恢复，未把 fixture/CTest 加入仓库。manifest 已恢复，V3.24 已补跑 106 项 VFX suite。
- 当时通过：`hbg_vfx_tests` 98/98（38,286）、`hbg_vfx_compiler_tests` 30/30（507）、adapter 8/8（328）、runtime 33/33（814）；CTest 列表 148。V3.24 时 manifest/config 均已恢复。

### Known limits

- shadow batch 只按 total instance 连续切分；不读取 active list，也不把 camera cull 应用到 shadow。
- 没有 GPU cull compaction、shadow active list、property/texture split、prefix-sum variable-size batch 或独立 active→batch indirection。
- `instanceBatchLimit` 仍是 creation-time 配置；多余 shadow args buffer 在 batch 数缩小时保留，销毁 effect 时释放。
- shadow split 仍只有手工 smoke，尚未单独加入 D3D11/Vulkan CTest；V3.24 的 per-batch transparent CTest 已覆盖 manifest 正常路径。

## 25. V3.24 VFX transparent per-batch insertion

### 目标

- V3.16 只把整个 VFX effect 作为一个透明 key 插入场景 `DrawList`；一个 grouped effect 内所有 instance 必须同进同出，无法让场景透明物体穿过这些 instance。
- V3.24 在启用 `--vfx-transparent-sort` 且 `--vfx-instance-batch=<n>` 时，按 V3.22 的 active instance batch 再切一层透明提交：每个 batch 用自己的 active args、union bounds 中心和独立的 VFX output pass 插入透明段。
- `n=1` 时退化为逐 instance 插入；`n>1` 时为逐 batch 插入；`0`（默认）仍保持 V3.16 的 effect-level 单 key，不改变既有像素。

### 参考

- HDRP `Runtime/RenderPipeline/HDRenderPipeline.cs:3460-3475` 用 `SortingCriteria.CommonTransparent | RendererPriority` 创建 transparent RendererList；`HDRenderPipeline.RenderGraph.cs:1872,1902` 把多类 transparent forward 放入同一排序列表。V3.24 沿用同一 transparent key 语义，只把提交粒度从 effect 改为 active batch。
- Unity `Shaders/VFXInstancing.hlsl:5,10-17,37-54` 的 `instancingCurrentOffset` 与 fixed-size current index；V3.22/V3.23 已把该 batch offset 用于 color/MV/shadow。本步复用相同 active batch，不新增 instance 映射。
- hdrp-bgfx 的 batch 是 active list 连续切片，因此每个 batch 的 bounds 是这批未 cull instance bounds 的并集；batch 内部粒子排序仍由 V1.2/V3.10 的 KVP/indirection 决定。

### 实现

- `vfx/include/vfx/runtime.h` 的 `Effect` 增加只读 `isInstanceCulled(index)`、`outputBatchCount()`、`outputBatchSize()`；`Runtime` 增加 `encodeOutputEffectBatch(sink, frame, effect, batchIndex)`。
- `EffectImpl::encodeOutput()` 抽出共享的 `encodeOutputDraws()`；完整输出和单 batch 输出都走同一套 output/soft/lit/buffer 绑定逻辑。`encodeOutputBatch()` 使用当前 `m_outputBatchCount`、`m_outputBatchSize` 和 `prepareActiveIndirect()` 已生成的 `.active.indirect[.N]`，设置 `u_vfxInstanceParams = {total, localInstances, activeBase + batchOffset, activeIndirection}` 后只提交指定 batch。
- `ForwardRenderer::addTransparentFramePasses()`：当 effect 的 `outputBatchCount() > 1` 时，按 active 顺序按 `outputBatchSize()` 分组，求每个 batch 的 instance bounds 并集中心作为 `DrawSortKey`；每个 batch 生成一个 `VFX Output N Batch B` pass。逐 instance cull 的 instance 不进入 active 分组。`effectCount` 与 `submissions` 分开统计，日志为 `effects=<unique> batches=<提交数> segments=<段数>`。
- 只在 `--vfx-transparent-sort` + 非零 `--vfx-instance-batch` 组合下生效；不新增 CLI/JSON/asset 字段，不修改 shader、simulation、motion-vector 或 shadow 提交。MV 仍在所有透明段之后一次性绘制，shadow 仍绘制全部 instance。

### 验证

- runtime **34/34, 843 assertions**：3 个 instance、limit=1 时 `outputBatchCount()==3`、`outputBatchSize()==1`；单独编码 batch 1 得到 1 个 draw、args `vfx.CurveVisual.active.indirect.1`、params `{3,1,97,1}`；cull 中间 instance 后 batchCount=2，batch 1 仍映射 active list `[0,2]` 的第二个 entry（activeBase=97），销毁后 `liveBufferCount()==0`。
- 新增 `hbg_vfx_transparent_batch_sort_d3d11/vulkan`：3 个 grouped `curve_unlit` instance（z=0.5/1.0/2.0）与 z=1.4 透明 panel；effect-level `effects=1 batches=1`、`vfx_draws=2`，per-batch `effects=1 batches=3`、`vfx_draws=6`；两种顺序 D3D11/Vulkan 均相差 **4,680 px / max delta 81**，per-batch golden 双后端通过，跨后端最大 1 px/delta1。
- 回归：既有 `hbg_vfx_transparent_sort` 双后端、`hbg_vfx_instancing`/`_cull` 双后端、`hbg_vfx_shadows` 双后端通过；VFX CTest 106/106（首次运行的两个非代码失败已重跑通过）；`hbg_vfx_tests` 98/98（38,286）、compiler 30/30（507）、adapter 8/8（328）、`hbg_tests` 325/33,719；CTest **150**。

### Known limits

- 只在 batch 粒度插入，batch 内 instance 仍不可被场景透明物体分开；`n=1` 才能逐 instance interleave。V3.24 本身没有逐粒子插入；V3.25 的 `--vfx-particle-sort` 增加 depth-band 粒子近似，但不是逐表面像素交错。
- 每个 batch 仍绘制该 batch 的所有 outputs；batch 内粒子顺序不变。透明 key 使用 batch union bounds 中心，不是逐粒子深度。
- pre-refraction、transparent backface、GPU-driven transparent 路径仍走 V3.16 的 effect-level/旧顺序；没有 per-batch 的 refraction/backface 合并。
- 拆 batch 会增加 pass/draw 数和 CPU 提交；默认 `--vfx-instance-batch=0` 不启用。shadow 和 motion vectors 不随透明 batch 拆分。

## 26. V3.25 Mesh/Ribbon outputs + per-particle transparent bands

### 目标

- 增加前两种非 quad 输出：`mesh`（内置 cube/triangle）和 `ribbon`（单段 camera-facing strip）；继续使用 output 级 blend/soft/lit/texture 属性。
- 增加 opt-in `--vfx-particle-sort`：把透明 VFX 粒子按 camera distance 分到场景透明物体之间的 depth bands，让场景透明面板可以穿过同一个 VFX effect，而不是只在 effect/active-batch 粒度插入。
- 这是 v1：mesh 不是外部 mesh asset；ribbon 是单段 strip，不是 Unity 多段 particle strip；透明合并是逐粒子 depth-band 近似，不是逐 surface 像素交错。

### 参考

- Unity `Editor/Models/Contexts/Implementations/VFXMeshOutput.cs:10` 的 mesh output，以及 `VFXPlanarPrimitiveOutput.cs:26-55` 的 quad/planar 输出边界；本步只实现内置 cube/triangle，避免新增外部 mesh asset 格式。
- Unity `Editor/Models/Contexts/Implementations/VFXComposedParticleStripOutput.cs:17` 与 `VFXQuadStripOutput.cs:8` 的 ribbon/strip 语义；本步用当前/`oldPosition` 构造单段 ribbon，不引入 Unity 的多段 strip history。
- HDRP `HDRenderPipeline.cs:3475,3498` 的 transparent RendererList sorting；本步把 VFX 粒子的 camera-distance 与场景透明 item 的 distance 对比，按 gap 生成 depth-band pass。
- hdrp-bgfx 的 `DrawList` 仍按 item 距离排序；每个 band 用 `u_vfxParticleBand` 在 VS 中退化 band 外粒子，避免 CPU 逐粒子读回。

### 实现

- JSON/output：新增 `type:"mesh"`（可选 `mesh:"cube"|"triangle"`）和 `type:"ribbon"`；`mesh` 输出的 `generateMotionVector` 默认 false；V3.25 当时对 mesh/ribbon 显式开启 shadow/MV 报错（V3.26 已放开）。
- `.vfxb` OUTPUTS 记录未扩长；offset 23 的 reserved byte 写 per-particle vertex count（0 兼容旧 quad=6，cube=36，triangle=3，ribbon=6）。旧 quad 资产保持字节兼容，但 shader 增加了 depth-band uniform，需要按正常 shader 变更重烘焙。
- Compiler 生成 `localVertex = vertexID % N` 的几何路径：cube 36 顶点/6 面，triangle 3 顶点，ribbon 6 顶点/单段；ribbon 用 `oldPosition`→`position`、camera-facing side 和 `size/scale` 宽度，`v_uv.x` 沿 segment，`v_normal` 用于 lit。
- Runtime 为每个 output 增加 output-specific active indirect args cache（只有 vertexCount != 6 时启用），fill shader 通过 `u_vfxIndirectVertices` 写 `numVertices=count*N`；因此 mesh/ribbon 可以继续复用 active list、instancing、cull 和 batch 路径。
- `Effect::supportsParticleTransparentSort()` 只在全部 output 非 opaque 时返回 true；`Runtime::encodeOutputEffectParticleBand()` 设置 `u_vfxParticleBand={min,max,1,0}`，band 外粒子 `gl_Position` 退化。
- Renderer 只在 `--vfx-particle-sort` 且 transparent DrawList 距离单调、所有 VFX effect 支持 band 时启用；按每个场景透明 item 之间的 gap 生成 band pass，fallback 到 V3.24/V3.16 路径。

### 验证

- parser 新增 mesh/ribbon 类型、默认 mesh=cube、未知 mesh 和 quad+mesh 字段错误测试；compiler 新增 cube 36 顶点、ribbon `Load_oldPosition`/segmentDirection、band uniform 源码断言。
- runtime **35/35, 870 assertions**（`hbg_vfx_tests` 99/38,300）：mesh output vertexCount=36、`u_vfxIndirectVertices=36`、1 个 draw；ribbon vertexCount=6、band API 写 `{1.25,3.5,1,0}`、1 个 draw；mesh/ribbon 均为透明输出且 `supportsParticleTransparentSort()` true。
- 新增 `mesh_visual`/`ribbon_visual` 资产、`vfx_mesh_ribbon.gltf/.hdrp.json` 和 `hbg_vfx_mesh_ribbon_*` CTest；新增 `hbg_vfx_particle_sort_*` 使用 `vfx_transparent_batch_order` 对比 effect-level 与 particle-band 像素。V3.27 已验证这两组 D3D11/Vulkan GPU CTest 全部通过。
- 35 个 checked-in `.vfx.json` 已用新 shader 重烘焙并逐个 `vfxbake --check` 通过；CTest 列表 **158**。

### Known limits

- Mesh 只支持内置 cube/triangle，不支持外部 mesh asset、submesh、材质槽或 mesh sampler；ribbon 只有单段，不支持多段 history、UV 沿 trail、fade/vertical texture 等 Unity strip 能力。
- V3.25 本身不支持 mesh/ribbon shadow/MV；V3.26 已补 mesh/ribbon shadow 与 mesh MV，ribbon MV 仍是段平移近似。
- 逐粒子透明是 **depth-band** v1：场景透明 item 仍是 item-level key，粒子按 camera distance 进入 band；同一 band 内没有与透明表面逐像素交错，也没有 pre-refraction/backface 合并。
- `--vfx-particle-sort` 为 opt-in；default VFX 顺序/V3.24 batch 行为不变。band 会增加 pass/draw 数，且 band 外粒子在 VS 退化而非 GPU compaction。

## 27. V3.26 Mesh/Ribbon shadow + motion vectors

### 目标

- 让 V3.25 的 `mesh`/`ribbon` output 进入 shadow atlas 与 motion-vector buffer，而不是在编译期拒绝。
- 补上 V3.25 漏掉的 mesh particle position：mesh 顶点应围绕每个粒子 `position` 展开。
- 为不同 per-particle 顶点数分别生成 shadow indirect args；沿用 V3.23 total-instance batch 语义。

### 参考

- Unity `Editor/Models/Contexts/Implementations/VFXMeshOutput.cs:16` 与 `VFXQuadStripOutput.cs:29` 都声明 `implementsMotionVector = true`。
- Unity `Shaders/ParticleMeshes/PassShadowCaster.template:17-18` 通过 `PassDepthOrMV.template` 的 `VFX_PASSDEPTH_SHADOW` 复用 mesh 顶点；`PassVelocity.template:12` 使用 `VFX_PASSDEPTH_MOTION_VECTOR`。
- Unity `Shaders/ParticleMeshes/Pass.template:73-103` 用 `GetElementToVFXMatrix` 把每个 mesh 顶点变换到粒子元素空间；`Shaders/VFXParticleCommon.template:198` 的 `VFXVertexComputeCurrentAndPreviousClipPos` 生成 current/previous clip。
- hdrp-bgfx 的 shadow/MV 仍是固定 shared program；因此 V3.26 在 VS 里增加 `u_vfxGeometryParams={vertexCount, mode}`，mode 0=quad、1=cube、2=triangle、3=ribbon。

### 实现

- Compiler：移除 mesh/ribbon 的 `castShadows`/`generateMotionVector` 拒绝；mesh 输出顶点仍为 36/3，ribbon 为 6。
- OUTPUTS：不扩记录；`flags:u32` 的 bit1 表示 ribbon（bit0 仍表示有 texture property），旧 quad/cube 字节保持 0/1。`.vfxb` v6 不变；`ribbon_visual.vfxb` 因 flag 重烘焙。
- Runtime：新增 `AssetProgram::ribbon`；`encodeShadow`/`encodeMotionVectors` 每个 output 上传 `u_vfxGeometryParams`。`prepareShadowIndirect()` 改为按 per-particle vertex count 缓存 `.shadow.indirect[.N]`；mesh 使用 `.shadow.indirect.36`/`.3`，ribbon 继续使用 6 顶点 args。
- Shaders：`vfx_shadow.vs.sc` 支持 quad/cube/triangle/ribbon；`vfx_motion_vectors.vs.sc` 同样按 mode 生成 current/previous 位置，mesh 用 `position`/`oldPosition` + 旋转/缩放后的 mesh 顶点。`u_vfxIndirectVertices` 在 shadow fill 中写对应 vertex count。
- Mesh 修正：V3.25 的 mesh output VS 只生成了旋转后的 local mesh 顶点，没有加 particle `position`；V3.26 改为 `rotated + position`，与 Unity `elementToVFX` 语义一致。`mesh_visual.vfxb` 因此重烘焙。
- Ribbon MV 是近似：没有多段 strip history，只能用 `oldPosition`→`position` 的段平移生成 previous clip；current/previous clip 仍有差异，但不等于 Unity 的完整 strip 历史。

### 验证

- runtime **36/36, 886 assertions**：mesh shadow 使用 `vfx.MeshParticles.shadow.indirect.36`，`u_vfxGeometryParams={36,1,0,0}`，`u_vfxIndirectVertices=36`，1 draw；ribbon load 后 `program.ribbon=true`；既有 shadow batching 测试继续通过。
- compiler **31/31, 660 assertions**：mesh/ribbon flags 可编译；mesh VS 包含 `rotated + position`；ribbon output 标记 ribbon。
- `hbg_vfx_tests` **99/99, 38,300**、adapter **8/8, 328**、`hbg_vfx_asset_check` **35/35**。
- `vfx_shadow`/`vfx_motion_vectors` 的 DXBC/SPIR-V 各 4 个 variant 全部编译通过。
- CTest **158**；V3.27 已补跑 `hbg_vfx_mesh_ribbon_*` 与 `hbg_vfx_particle_sort_*` 双后端 GPU CTest，4/4 通过。

### Known limits

- Ribbon motion vector 是段平移近似，不是 Unity strip history；多段 ribbon、逐段 UV/fade 仍待实现。
- 外部 mesh asset/submesh、mesh UV/tangent、材质槽仍不支持；当前 cube/triangle 的 UV 仍由面 corner 生成。
- Mesh/ribbon shadow 只使用当前 geometry，没有可选的 alpha-test 纹理采样之外的 depth/normal pass；不写 mesh normal depth。
- 不同 vertex count 的 shadow args 按 count 复用；同一 system 多个同 count mesh output 共享 args（语义等价）。GPU 仍无 cull compaction。
- `u_vfxGeometryParams` 是新 shared shader 契约；旧 shader binary 不包含该 uniform，需重新编译 `vfx_shadow`/`vfx_motion_vectors`。

## 28. V3.27 Mesh/Ribbon automatic bounds

### 目标

- 让 `bounds.mode:"automatic"` 对 V3.25 的 mesh/ribbon output 使用实际 3D 几何 extents，而不是只按 quad 的 2D billboard 半径估算。
- 保留 V3.20 的 quad camera-aware AABB 行为；同一 system 有多个不同 output 时取并集。
- 不新增 `.vfxb` 字段、版本、运行时 API 或静态 shader 契约。

### 参考

- Unity `Shaders/VFXBoundsUtils.hlsl:41-65` 的 `ComputeBoundingRadius3DFromMatrix()` / `GetBoundingRadius3D_Local()` 说明 3D 元素应包含三条轴；`:73-85` 的 `GetTightBoundingExtents_VFX()` 从 element-to-VFX 矩阵列计算 extents；`:150-168` 把结果写到 per-instance `instanceIndex * 6`。
- Unity `Editor/Data/VFXDataParticle.cs:928-938` 在 automatic bounds 的 system 上启用该路径。
- hdrp-bgfx 没有 Unity 的 `axisX/Y/Z`、`pivotX/Y/Z` 属性；本步只使用现有 `angle`（Z 轴旋转）、`size`、`scale`、`position`、`oldPosition`，因此是 mesh/ribbon 的专用 tightly-fitted AABB，而不是完整 OBB。

### 实现

- `vfx/src/compiler/codegen.cpp` 的 `makeBoundsSource()` 在编译期检查 system outputs：
  - quad-only system 仍走原 V3.20 生成路径，字节级行为不变；
  - mesh cube：`halfSize = 0.5*abs(size)*abs(scale)`，按 `angle` 做 Z 旋转后的轴向 extents 为 `(hx*|c|+hy*|s|, hx*|s|+hy*|c|, hz)`；
  - mesh triangle：使用同样的 x/y 旋转 extents，z extent 固定为 0；
  - ribbon：取 `position` 与 `oldPosition` 的 segment AABB，再向三个轴扩展 `0.5*ribbonWidth`；`ribbonWidth` 与输出 VS 一致，为 `max(abs(size)*max(abs(scale.x),1e-4),1e-4)`；
  - 多个 output 通过 `min/max` 合并后再做原有的 FloatFlip atomic min/max。
- 仅新烘焙自动 bounds 的 mesh/ribbon fixture；quad-only `auto_bounds` 的 bounds kernel 源码不变。`lit_visual`/`shadow_visual`/`soft_visual` 因当前 lit shader pack 更新而重烘焙，使 asset check 保持干净。
- 新增 `mesh_auto_bounds.vfx.json/.vfxb` 与 `ribbon_auto_bounds.vfx.json/.vfxb`，资产总数 35；新增 `run_vfx_bounds_asset.cmake` 及双后端 4 个 CTest。

### 验证

- compiler **32/32, 680 assertions**：新增 mesh/ribbon bounds 源码断言（`meshExtents`、`halfSize.z`、`ribbonWidth`、`position/oldPosition`），并确认 quad-only source 仍包含 `length(scale.xy)` 与 `u_vfxBoundsRight`。
- D3D11/Vulkan `hbg_vfx_reference_mesh_auto_bounds_*` 读回 `min=(-1,-2,-3) max=(1,2,3)`，证明 cube 的 z scale 参与；`hbg_vfx_reference_ribbon_auto_bounds_*` 读回 `min=(-1,-1,-1) max=(1,1,1)`，证明 segment + width 被合并。
- 既有 `auto_bounds` 双后端继续通过；`hbg_vfx_tests` **99/99, 38,300**、runtime **36/36, 886**、adapter **8/8, 328**。
- `hbg_vfx_asset_check` **35/35**（856s）；`hbg_vfx_editor_roundtrip` **35** 个资产通过（533s）；VFX fast suite **104/104**；CTest **158**。
- V3.26 的 `hbg_vfx_mesh_ribbon_{d3d11,vulkan}` 与 `hbg_vfx_particle_sort_{d3d11,vulkan}` 已补跑，4/4 通过，之前记录的 glTF loader 崩溃未再复现。

### Known limits

- 仍是 AABB，不是 Unity `axisX/Y/Z` + `angleX/Y/Z` + `pivotX/Y/Z` 的 tight OBB；padding 仍按轴对齐 AABB 扩展。
- Mesh extents 只覆盖内置 cube/triangle 和 Z 轴 `angle`/`scale`；外部 mesh asset/submesh、tangent/UV、材质槽仍未实现。
- Ribbon 的 segment AABB 把宽度向三轴保守扩展，并且包含 `oldPosition`；没有逐段 OBB 或完整 strip history。
- Automatic bounds 仍是 GPU reduction + 异步 readback；暂停时相机变化不会立即重新 dispatch bounds。不同 output 的并集是保守值，不做 per-output 独立 bounds。

## 29. V3.28 External mesh v1（OBJ, single primitive）

### 目标

- 让 `type:"mesh"` 的 `mesh` 字段接受相对 `.vfx.json` 的外部 `.obj` 文件，把三角化后的 position/normal/uv 顶点烘焙进 `.vfxb`，而不是只支持内置 cube/triangle。
- color、shadow、motion-vector 三条路径共用同一个 baked mesh vertex buffer；`bounds.mode:"automatic"` 使用该 mesh 的局部 AABB。
- 保持 `.vfxb` version 6 和既有 OUTPUTS 32B record；新增 optional `MESH` section、OUTPUTS flags bit2 与 runtime stage 11 binding。

### 参考

- Unity `Editor/Models/Contexts/Implementations/VFXMeshOutput.cs:10-22` 的 mesh particle output，以及 `VFXStaticMeshOutput.cs:13-50` 的 static mesh output；`Shaders/VFXCommon.hlsl:693-715` 的 `GetElementToVFXMatrix` 把局部顶点乘 `size/scale/angle` 后加 particle `position`。
- hdrp-bgfx 没有 Unity 的 mesh importer/submesh/material slot；V3.28 用 OBJ 作为外部 mesh 传输格式，单 primitive、无 tangent/UV 多套、无 skinning、无材质槽。

### 实现

- `vfx/src/compiler/mesh_obj.cpp` 支持 `v`/`vn`/`vt`/`f`，fan triangulate、按 face corner 展开顶点；缺 normal 时用三角面法线，缺 uv 时写 `(0,0)`；展开顶点上限 255。
- JSON：`"mesh":"external_mesh.obj"`；路径相对 graph 文件解析；一个 asset 只允许一个外部 mesh 文件；`cube`/`triangle` 仍走原路径。
- compiler：外部 mesh 的 `OutputProgram.vertexCount` 取展开顶点数，`externalMesh=true`；写入 `MESH` section（`u32 vertexCount, u32 stride=32, float8*count`）；OUTPUTS flags bit2；`makeBoundsSource()` 生成 `meshCenter`/`meshHalf` 并乘 `size*scale`、Z angle。
- runtime：`AssetProgram.externalMesh` 解码；`EffectImpl` 创建 `vfx.externalMesh` raw storage buffer；output binding stage 11、shadow/MV 也绑 stage 11；`u_vfxGeometryParams.y=4` 标记 external mesh。
- shaders：color VS 从 stage 11 读 position/normal/uv；shared shadow/MV VS 在 mode 4 读同一 buffer，MV 的 previous 仍用当前 mesh 顶点 + `oldPosition`。
- 新增 `external_mesh_visual`（color + shadow/MV flags）与 `external_mesh_auto_bounds` 资产、`external_mesh.obj`；scene `vfx_mesh_ribbon` 增加绿色 external mesh effect，`run_vfx_mesh_ribbon.cmake` 额外检查绿色像素。

### 验证

- compiler **33/33, 704 assertions**：OBJ 展开 12 顶点、MESH 数据/bounds、stage 11 binding、external 自动 bounds 源码。
- D3D11/Vulkan `hbg_vfx_reference_external_mesh_auto_bounds_*` 读回 `min=(-1,-2,-3) max=(1,2,3)`。
- `hbg_vfx_mesh_ribbon_*` 2/2 通过，额外 `check_green.py` 在 640×360 截图确认 external mesh 绿色像素存在；scene 3 个 active effects。
- runtime **36/36, 911 assertions**：external color buffer、`u_vfxIndirectVertices=12`、shadow `.shadow.indirect.12`、geometry mode 4、stage 11。
- `hbg_vfx_tests` **99/99, 38,300**；asset check **37/37**；focused external editor roundtrip **1** 通过；CTest **160**，VFX **116**；shadow/MV static stage 11 各 4 个 DXBC/SPIR-V variant 编译通过。
- 本轮未重跑 VFX fast/full smoke suite；只跑上述相关测试。

### Known limits

- 仅单 `.obj`、单 primitive、单 external mesh/asset、最多 255 展开顶点；无 submesh、材质槽、tangent、第二套 UV、skinning、morph target。
- OBJ 的 corner 展开会把共享顶点拆开；没有 index buffer；顶点数据写入 `.vfxb` 而不是运行时导入。
- external mesh 的 shadow/MV 复用 current mesh 顶点与当前 size/scale/angle；MV 只替换 particle `oldPosition`，不是 Unity 完整 mesh history。
- 仍为 AABB bounds；无 external mesh 的 per-output 独立 bounds 或 OBB。
- graph hash 只包含 OBJ 路径字符串，不跟踪 OBJ 内容修改；外部 mesh 变更后需重新 bake。

## 30. V3.29 Ribbon history v1（2 段 trail）

### 目标

- 将 ribbon 从 V3.25 的 `oldPosition`→`position` 单段扩展为 `position`/`oldPosition`/frame-history 三点、两段 camera-facing trail。
- 保持 `.vfxb` version 6、OUTPUTS 32B record 与 `u_vfxGeometryParams` 编码；ribbon per-particle vertex count 从 6 变为 12。
- 在 color、shadow、motion-vector 三条路径上共享同一 history 布局，并让 automatic bounds 包含 history 端点。

### 参考

- Unity `Editor/Models/Contexts/Implementations/VFXQuadStripOutput.cs:17` 与 `VFXComposedParticleStripOutput.cs:17` 的 strip/trail 语义；本步只实现固定 frame history，不实现 Unity particle-strip topology。
- V3.25 的 ribbon camera-facing side 计算、V3.26 的 shared shadow/MV mode 3、V3.27 的 segment AABB 继续复用。
- 没有新增 JSON 字段；history 是 ribbon system 的内部属性，用户不可见。

### 实现

- `defaultAttributeSet()` 在 graph 任意 system 含 ribbon output 时，于内置属性之后加入内部 `__vfxRibbonHistory` Float3；固定 offset 27，custom attributes 顺延。非 ribbon graph 的 layout/stride 不变。
- init/event-init 将 history 初始化为 `position`；update 在覆盖 `oldPosition` 前执行 `history = oldPosition`，因此输出点为 `[position, oldPosition, history]`。
- `outputVertexCount(Ribbon)=12`；color VS 用三个点计算连续 side（中间点用 `p0-p2` 中心切线），两个 quad 共享中间边；`v_uv.x` 跨两段覆盖 0..1。
- `vfx_shadow.vs.sc` 的 mode 3 使用同样三点/两段几何；`vfx_motion_vectors.vs.sc` 的 current 点用 `[p0,p1,p2]`，previous 点用 `[p1,p2,p2+(p2-p1)]`，替代 V3.26 的段平移近似。
- automatic bounds 的 ribbon extents 合并 `position`、`oldPosition`、history，再向三轴扩展 ribbon width。
- runtime 的 output-specific indirect args、shadow args 和 `u_vfxIndirectVertices` 自动使用 12；OUTPUTS/byte23 仍保存 12，无需新 section。

### 验证

- compiler **33/33, 712 assertions**：ribbon vertexCount=12、layout stride=30、history attribute/init/update 源码、两段 side 源码、history bounds 源码。
- runtime **36/36, 921 assertions**：ribbon indirect vertices=12、shadow `.shadow.indirect.12`、geometry mode 3；既有 mesh/external 路径继续通过。
- `hbg_vfx_tests` **99/99, 38,300**；`ribbon_visual`/`ribbon_auto_bounds` focused `vfxbake --check` 2/2；D3D11/Vulkan ribbon bounds 2/2。
- `hbg_vfx_mesh_ribbon_*` 2/2：相对 VFX-off 截图像素变化、绿色 external mesh 检查，以及新增橙色 ribbon 检查通过。
- shadow/MV static shader 各 4 个 DXBC/SPIR-V variant 编译通过；CTest 仍为 **160**，VFX label **116**。
- 全量 37 资产 `vfxbake --check` 不纳入本步结论：并行 worktree 的 lit/shadow/soft shader-pack 漂移会让这三项单独 diff；本步只重烘 ribbon 相关资产。

### Known limits

- 只有 2 段、固定 frame history；不是 Unity particle strip 的任意历史/拓扑，也没有 per-segment UV tiling、fade、vertical texture 或完整 strip motion-vector history。
- previous 端点 `p2+(p2-p1)` 是线性外推，不是真实上一帧历史；首帧/静止粒子会得到退化段。
- history 属性是内部保留名，用户不应依赖；layout 增加只影响含 ribbon output 的 system。
- `.vfxb` 仍为 version 6；旧 ribbon 资产需要重新 bake 以获得 12 顶点 shader/布局。

## 31. V3.30 Ribbon UV modes v1

### 目标

- 为 V3.29 的两段 ribbon 增加 Unity strip 对应的 `tilingMode`（`stretch` / `repeatPerSegment`）与 `swapUV`，让 UV 沿 trail 拉伸或每段重复，并支持交换 U/V。
- 不改变 `.vfxb` version 6、OUTPUTS 32B record 或 ribbon 12 顶点数量；默认 stretch + 不交换保持旧输出字节和 shader 源码。

### 参考

- Unity `Editor/Models/Contexts/Implementations/VFXQuadStripOutput.cs:13-17` 的 `tilingMode` / `swapUV` 设置，`:102-108` 的 shader defines。
- Unity `Shaders/ParticlePlanarPrimitives/PassVS.template:53-66` 与 `Editor/ShaderGraph/Templates/VFXConfigPlanarPrimitive.template.hlsl:65-81`：Stretch 用 strip 索引比例，PerSegment 用段内 0/1，swap 用 `float2(1.0 - uv.y, uv.x)`。
- V3.30 只实现 Stretch/RepeatPerSegment；Unity 的 Custom `texCoord` 输入由 V3.32 补为 output 级常量/float property。

### 实现

- `OutputDesc` 新增 `ribbonTiling=Stretch` 与 `ribbonSwapUV=false`；JSON 字段为 `"tilingMode":"stretch"|"repeatPerSegment"` 和 `"swapUV":bool`，仅 `type:"ribbon"` 可用；未知 mode/字段歧义报错。
- color VS 默认仍生成旧 `ribbonUV = (segment + corner.x) * 0.5`；PerSegment 生成 `ribbonUV.x = corner.x`；swap 生成 `vec2(1.0 - uv.y, uv.x)`。
- OUTPUTS `flags` 增加 bit3=swap、bit4-5=tiling mode（0/1）；runtime 解码到 `AssetProgram::ribbonSwapUV`/`ribbonTiling`，并在 shadow/MV 的 `u_vfxGeometryParams.z/.w` 上传 tiling/swap；默认资产 flags=0、uniform z/w=0，字节兼容。
- shadow/MV 的 mode 3 使用同一 UV 规则，保证透明 shadow alpha clip 与 color 一致。
- graph hash 只在非默认 UV 设置时加入字段，默认资产不因本步重烘；非默认设置会使 `.vfxb` shader 和 OUTPUTS flags 改变。

### 验证

- parser：默认 stretch/false、repeatPerSegment+swap、unknown mode、quad+swapUV 错误定位。
- compiler **34/34, 724 assertions**：默认/非默认 ribbon UV 源码、binary flags roundtrip；runtime **36/36, 923 assertions**：ribbon shadow `u_vfxGeometryParams={12,3,1,1}`。
- `vfxbake` 临时非默认 ribbon asset 编译通过；`ribbon_visual`/`ribbon_auto_bounds` focused `--check` 2/2；`hbg_vfx_mesh_ribbon_*` 2/2 默认路径通过。
- shadow/MV static shader 各 4 个 DXBC/SPIR-V variant 编译通过；`hbg_vfx_tests` 99/99（38,309）；CTest 160 / VFX 116。
- 未跑 full smoke；全量资产 check 仍受并行 lit/shadow/soft shader-pack 漂移影响，不作为本步结论。

### Known limits

- V3.30 仅 Stretch/RepeatPerSegment；V3.32 已补 output 级 Custom `texCoord`，仍无 flipbook/UV 动画或 per-segment 独立参数。
- 仍只有 2 段 frame-history ribbon；UV 规则作用在该两段上。
- 非默认 UV 模式目前没有 checked-in 资产，只有 parser/compiler/binary/临时 bake 覆盖；默认资产不需要重烘。

## 32. V3.31 Ribbon segments v2（2–7 段 frame history）

### 目标

- 将 V3.29 固定的两段 ribbon 扩展到 2–7 段，仍使用 frame history，不实现 Unity 任意长度 particle-strip topology。
- 保持 `.vfxb` version 6、OUTPUTS 32B record 与 `u_vfxGeometryParams` 模式编码；段数只写入既有 byte23 vertex count，不给 binary 增加字段。
- color、shadow、motion-vector、automatic bounds 和 internal history 布局共享同一段数。

### 参考

- Unity `Editor/Models/Contexts/Implementations/VFXQuadStripOutput.cs:13-17` 的 strip 输出和 `Shaders/ParticlePlanarPrimitives/PassVS.template` 的 strip 几何；Unity 使用逐粒子 strip topology，hdrp-bgfx 用固定上限的 frame history 近似。
- V3.29 的 `position`/`oldPosition`/history 点和 V3.30 的 Stretch/PerSegment/swap UV 继续复用；本步只增加历史和段数。

### 实现

- `OutputDesc` 新增 `ribbonSegments=2`；JSON 字段 `"segments":2..7` 仅 `type:"ribbon"` 可用；graph hash 只在非默认段数时加入字段。
- internal history 从 1 个扩展为 `segments-1` 个：`__vfxRibbonHistory`、`__vfxRibbonHistory1`…，固定从 offset 27 开始、每个 Float3；init 全部设为 position，update 反向链式复制后把第一个设为 oldPosition。
- ribbon `outputVertexCount = segments * 6`；color VS 生成 `segments+1` 个点和 `segments` 个共享边 quad；shadow/MV 从 `u_vfxGeometryParams.x/6` 推导段数；stretch UV 使用 `(segment + corner.x) / segments`，PerSegment/swap 规则不变。
- automatic bounds 合并 position、oldPosition 和所有 history；runtime 的 output/shadow indirect 与 `u_vfxIndirectVertices` 直接使用新的 vertex count。
- 新增 `ribbon_segments_visual` fixture（7 段、42 顶点）并加入 `vfx_mesh_ribbon` 场景/像素检查；默认 2 段资产 shader 源码与二进制保持不变。

### 验证

- parser：默认 2 段、7 段、quad/segments、8 段越界、小数段数错误定位。
- compiler **36/36, 751 assertions**（带 shaderc 环境）：42 顶点、layout stride 45、6 个 history、init/update 链、7 点 color source、bounds history；runtime **36/36, 934 assertions**：42 顶点 shadow indirect/`u_vfxIndirectVertices`。
- focused `vfxbake --check`：`ribbon_visual` / `ribbon_auto_bounds` / `ribbon_segments_visual` **3/3**；新资产 D3D11 DXBC + SPIR-V 烘焙通过。
- 手工 RelWithDebInfo `hbg_vfx_mesh_ribbon` 截图 D3D11/Vulkan 均检测到 magenta 183 像素，证明 7 段 color geometry 可见；当前 Debug hbg 在任意 `--no-vfx` 场景即 access violation，属于并行 worktree 的既有问题，不能作为本步 CTest 2/2 结论。
- static shadow/MV 4 个 DXBC/SPIR-V variant 编译通过；`hbg_vfx_tests` 99/99（38,317）；CTest 160 / VFX 116；资产 38。
- 未跑 full smoke；全量资产 check 仍受并行 lit/shadow/soft shader-pack 漂移影响，不作为本步结论。

### Known limits

- 上限 7 段；8 段会使 `VfxAttributes` 达到 22 个成员并触发当前 D3DCompile internal error，因此 parser 拒绝 8。
- 仍是固定 frame history，不是 Unity particle-strip 的任意拓扑/生命周期；previous 末端仍为线性外推。
- 仅 color 有手工像素证据；7 段 shadow/MV 只验证 runtime args 与静态 shader 编译，没有 checked-in GPU shadow/MV 结论。
- 8 段以上需要拆分 history 存储或减少 attribute 数量。


## 33. V3.32 Ribbon UV custom v1（texCoord constant/property）

### 目标

- 对齐 Unity `StripTilingMode.Custom`：ribbon 的 u 坐标由 output 级 `texCoord` 提供，v 仍由 strip 的上下边决定。
- `texCoord` 支持有限 float 常量或 graph float property；不增加 `.vfxb` section/record 字段，复用 OUTPUTS flags bit4-5 的 tiling 枚举值 2。
- 保持默认 2 段、stretch/repeat 资产 shader/字节不变；custom 只影响 color VS，shadow/MV 的 ribbon 几何不变。

### 参考

- Unity `Editor/Models/Contexts/Implementations/VFXQuadStripOutput.cs:41-69,113-124`：`CustomUVInputProperties.texCoord` 是 output slot，`CollectGPUExpressions()` 把它作为 shader 参数，`tilingMode == Custom` 时暴露该属性。
- Unity `Shaders/ParticlePlanarPrimitives/PassVS.template:53-67`：custom 模式 `varyingUV.x = texCoord`，`varyingUV.y = (id & 2) * 0.5`；swap 后为 `float2(1.0 - varyingUV.y, varyingUV.x)`。
- hdrp-bgfx v1 简化为输出级常量或 graph float property，未复刻 ShaderGraph slot/逐粒子 `texCoord`。

### 实现

- `RibbonTilingMode` 增加 `Custom`；`OutputDesc` 增加 `ribbonTexCoord=0` 与 `ribbonTexCoordProperty`；仅 `tilingMode:"custom"` ribbon 接受 `texCoord`，非 ribbon/非 custom 或未知 property 报错。
- graph hash 仅在非默认常量或 property 存在时加入字段；OUTPUTS flags bit4-5 写 tiling 枚举 2，旧 stretch/repeat 字节不变。
- color VS 对 custom 生成 `vec2(texCoord, corner.y)`；`swapUV` 生成 `vec2(1.0 - corner.y, texCoord)`；property 使用 `u_vfxProp_<name>.x` 并声明 uniform。
- runtime 仅对 custom output 绑定 property uniforms（原来只在 lit output 绑定），保证 unlit custom ribbon 的属性值生效；shadow/MV 仍只使用 `u_vfxGeometryParams.z/.w` 的 tiling/swap 编码，不读取 UV。
- 新增 `ribbon_custom_uv` fixture：3 段、`tilingMode:"custom"`、`texCoord:"UOffset"`（默认 0.25），资产总数 39。

### 验证

- parser：custom property、custom float、非 custom `texCoord`、未知 property、未知 tiling 的错误定位。
- compiler **36/36, 760 assertions**（带 shaderc）：18 顶点、custom tiling、property uniform/`vec2((u_vfxProp_UOffset.x), corner.y)`、常量 `vec2(0.75, corner.y)`；runtime **36/36, 948 assertions**：custom shadow args 18、geometry tiling 2、color pass 绑定 `u_vfxProp_UOffset=0.25`。
- `hbg_vfx_tests` 99/99（38,327）；focused `vfxbake --check` 默认 ribbon 3 个 + custom **4/4**；新资产 DXBC/SPIR-V 烘焙通过；CTest 160/VFX 116。
- 未跑 full smoke；未增加 custom 的 GPU 像素测试，color source/uniform/runtime args 已覆盖，GPU 结果留待后续 scene 扩展。

### Known limits

- `texCoord` 是 output 级常量或 graph float property，不是 Unity 的完整 slot 表达式/逐粒子 attribute；没有 editor Inspector 字段。
- custom 只改变 color UV；shadow/MV 不消费 UV，因此没有 custom shadow/MV 像素结论。
- custom 资产需要 V3.32 runtime；旧 runtime 会把 tiling 2 视为非法。仍没有任意段数/真实 strip topology/完整 strip MV。


## 34. V3.33 UV scale/bias v1

### 目标

- 对齐 Unity `UVMode.ScaleAndBias`：在 color VS 的最终 UV 上应用 `uv * uvScale + uvBias`，支持 quad/mesh/ribbon。
- 保持 `.vfxb` version 6 与 OUTPUTS 32B record；模式写入 flags bit6-7，scale/bias 常量或 vector2 property 在烘焙时嵌入，不新增 section。
- 默认 UV 模式不改变默认资产 shader/字节；shadow/MV 不消费 UV，保持现有几何。

### 参考

- Unity `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:346-385`：`UVMode.ScaleAndBias` 收集 `uvScale`/`uvBias` 两个 slot。
- Unity `Shaders/VFXParticleCommon.template:26-29`：`o.VFX_VARYING_UV.xy = o.VFX_VARYING_UV.xy * uvScale + uvBias;`。
- hdrp-bgfx v1 将 scale/bias 限制为 output 级常量或 graph vector2 property；未实现 flipbook/逐粒子 UV 动画。

### 实现

- `UVMode` 增加 `ScaleAndBias`；`OutputDesc` 增加 `uvScale`/`uvBias`、property 名；JSON `uvMode`, `uvScale`, `uvBias` 仅 scaleAndBias 接受数组或 vector2 property，默认 `[1,1]`/`[0,0]`。
- graph hash 仅在非默认模式/值/property 时加入字段；OUTPUTS flags bit6-7 写 UV mode，旧 assets 仍为 0。
- color VS helper 在 quad/mesh/ribbon 的 `v_uv` 赋值后追加 `v_uv = v_uv * ... + ...`；property 使用 `u_vfxProp_<name>.xy` 并声明 uniform。
- runtime 在输出为 scaleAndBias 时绑定 graph property uniforms（与 custom ribbon 共用路径）；shadow/MV 不读取模式或 UV。
- 新增 `uv_scale_visual` fixture：quad、`UVScale=[2,3]`、`UVBias=[0.1,0.2]`，资产总数 40。

### 验证

- parser：默认 UV mode、scaleAndBias vector2 property/常量、缺少 mode、未知 mode 的错误定位。
- compiler **36/36, 766 assertions**（带 shaderc；直接 642）：`uvScale`/`uvBias` property uniform 声明与 `v_uv = v_uv * (u_vfxProp_UVScale.xy) + (u_vfxProp_UVBias.xy);` source。
- runtime **36/36, 959 assertions**：从 `.vfxb` 读取 `AssetProgram::uvMode`，color encode 绑定 `u_vfxProp_UVScale` / `u_vfxProp_UVBias` 且值分别为 `[2,3]`、`[0.1,0.2]`。
- `hbg_vfx_tests` **99/99（38,339）**；focused `vfxbake --check` 默认 ribbon 3 个 + custom + uvScale **5/5**；新资产 DXBC/SPIR-V 烘焙通过；CTest 160/VFX 116。
- 未跑 full smoke；未增加 scaleAndBias GPU 像素测试；默认 UV 资产字节保持不变。

### Known limits

- 只有 output 级常量/vector2 property scale/bias，没有 flipbook、UV 动画、逐粒子 UV 或 ShaderGraph slot 表达式；没有 editor Inspector 字段。
- UV 只影响 color；shadow/MV 不消费 UV，因此没有 scale/bias shadow/MV 像素结论。
- 旧 runtime 不识别 flags bit6-7，会按默认 UV 绘制；scaleAndBias 资产需要 V3.33 runtime。


## 35. V3.34 UV flipbook v1（age/lifetime atlas）

### 目标

- 对齐 Unity `UVMode.Flipbook` 的 atlas 采样基础：`flipbookSize` 为网格尺寸，颜色 UV 按当前帧映射到子图。
- V3.34 用粒子 `age / lifetime` 在生命周期内选择一帧；不新增 `texIndex` 属性或 Flipbook Player，不做帧混合/循环/行列范围。
- 继续只影响 color UV；shadow/MV 几何不变；默认资产 shader/字节不变。

### 参考

- Unity `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:346-385,478-490`：Flipbook 使用 `texIndex`/`texIndexBlend` 属性和 `flipBookSize` slot。
- Unity `Shaders/VFXCommon.hlsl:786-834` 的 `GetUVData`/`GetSubUV`：网格 tile 为 `(fmod(index, cols), rows - 1 - floor(index * invCols))`，UV 再除以网格。
- Unity `Editor/Models/Blocks/Implementations/FlipBook/FlipbookPlay.cs` 通过 texIndex 做 framerate/cycles/range/blend；V3.34 未实现该 block，使用 age/lifetime 的简化版本。

### 实现

- `UVMode` 增加 `Flipbook`；`OutputDesc` 增加 `flipbookSize={1,1}` 与 property 名；JSON `uvMode:"flipbook"`、`flipbookSize` 接受两个正数或 graph vector2 property。
- OUTPUTS flags bit6-7 存 UV mode 值 2；无新增 section/record；graph hash 包含非默认网格/property。
- color VS 在 quad/mesh/ribbon 的基础 UV 后计算 `frame = min(floor(clamp(age/lifetime,0,0.999999) * cols * rows), frames-1)`，tile 行号翻转后执行 `v_uv = (tile + v_uv) / grid`；property 使用 `u_vfxProp_<name>.xy`。
- runtime 对 flipbook 输出绑定 graph property uniforms；shadow/MV 不读取 UV 或 flipbook 字段。
- 新增 `flipbook_visual` fixture：quad、`Grid=[2,2]`，资产总数 41。

### 验证

- parser：flipbook property/常量、默认网格、缺少 mode、非正网格错误定位。
- compiler **36/36, 773 assertions**（带 shaderc；直接 649）：`Load_age`/`Load_lifetime`、`u_vfxProp_Grid`、`(flipbookTile + v_uv) / flipbookDims` source。
- runtime **36/36, 966 assertions**：读取 `AssetProgram::uvMode=Flipbook`，color pass 绑定 `u_vfxProp_Grid` 为 `[2,2]`。
- `hbg_vfx_tests` **99/99（38,349）**；focused `vfxbake --check` 默认 ribbon 3 个 + custom + uvScale + flipbook **6/6**；新资产 DXBC/SPIR-V 烘焙通过；CTest 160/VFX 116。
- 未跑 full smoke；未增加 flipbook GPU 像素测试。

### Known limits

- 没有 Unity Flipbook Player / `texIndex`/`texIndexBlend` 属性，也没有帧混合、framerate、cycles、row/column range 或自定义 curve；当前只是 age/lifetime 单周期选帧。
- 没有 editor Inspector 字段或 GPU 像素结论；旧 runtime 忽略 flags bit6-7，会按默认 UV 绘制。
- shadow/MV 不消费 UV，仍没有 flipbook 阴影/MV 像素结果。

## 36. V3.35 texIndex + Flipbook Player v1

### 目标

- 对齐 Unity `texIndex` 标准 float 属性与 Flipbook Player 的基础帧驱动：输出不再直接读 `age/lifetime`，而由 update block 写 `texIndex`。
- `flipbook_play` 支持 `cycles` 和 `frameRate` 两种模式，仍只影响 color UV；shadow/MV 不变。
- 仅为含 flipbook output 的 graph 增加 `texIndex` layout，保持其他旧资产字节不变。

### 参考

- Unity `Editor/Models/VFXAttributesManager.cs:39`：`texIndex` 是 float、默认 0，注释明确用于 flipbook UV。
- Unity `Shaders/VFXCommon.hlsl:786-834` 的 `GetUVData`/`GetSubUV`：`frameIndex = texIndex - frac(texIndex)`，tile 为 `(fmod(frameIndex, cols), rows - 1 - floor(frameIndex / cols))`，UV 再除以网格。
- Unity `Editor/Models/Blocks/Implementations/FlipBook/FlipbookPlay.cs:18-24,339-414`：FrameRate/Cycles、frameRate/cycles/startOffset/reverse 与 range/blend；V3.35 只实现 FrameRate 常量速率和 Cycles 整本 flipbook。

### 实现

- `texIndex`（float，默认 0）作为 flipbook graph 的内部保留属性，插入在 ribbon history 之后、custom attributes 之前；`graphUsesFlipbook` 只扫描 `uvMode:"flipbook"` output，graph 的 property/custom attribute 不可占用该名字。
- color VS 改为读 `attributes.Load_texIndex()`：`frame = floor(mod(max(texIndex,0), cols*rows))`，再按 Unity `GetSubUV` 的行翻转 tile 映射；不再读 age/lifetime。
- update block `flipbook_play`：
  - `mode:"cycles"`（默认）：`texIndex = mod(startOffset ± cycles*age/lifetime*frameCount, frameCount)`；`startOffset` 单位为帧。
  - `mode:"frameRate"`：`texIndex = mod(texIndex ± frameRate*dt, frameCount)`。
  - `frameCount` 取同 system 第一个 flipbook output 的 `flipbookSize.x*y`；property 形式在运行时读取。`reverse` 为字面量 bool。
- parser/block catalog 增加 `flipbook_play` 默认块与字段校验；`set_random`/`custom_hlsl` 可写 `texIndex`。OUTPUTS flags 与 section/record 格式不变。
- `flipbook_visual` 增加 `flipbook_play` cycles 1；新增 `flipbook_texindex_visual`，使用 `set_random texIndex` 展示逐粒子静态帧，资产总数 42。

### 验证

- parser：`flipbook_play` 默认块、非法 mode 定位、`texIndex` 保留名冲突。
- compiler **36/36, 791 assertions**（带 shaderc；直接 667）：output `Load_texIndex`、layout offset 27、cycles update source、`set_random` 写 `texIndex`、无 flipbook output 的 block 报错。
- runtime **36/36, 973 assertions**：两个 flipbook 资产加载、`AssetProgram::uvMode=Flipbook`、Grid property 绑定。
- `hbg_vfx_tests` **99/99（38,358）**；focused `vfxbake --check` 默认 ribbon 3 个 + custom + uvScale + flipbook + texIndex **7/7**；两个 flipbook 资产 DXBC/SPIR-V 烘焙通过；CTest 162/VFX 116。
- 未跑 full smoke；未增加 flipbook GPU 像素测试。

### Known limits

- 没有 `texIndexBlend`、帧混合、row/column/start-end frame range、随机 frameRate/cycles、BySpeed/OverLifetime/Custom curve 或 Unity Flipbook Player 的完整设置。
- `frameRate` 模式不消费 `startOffset`；cycles 的 startOffset/reverse 是连续相位近似，不处理 Unity 的 blend clamp。
- 没有 editor Inspector 字段或 GPU 像素结论；shadow/MV 仍不消费 UV。

## 37. V3.36 Flipbook frame blending v1

### 目标

- 对齐 Unity `GetUVData` 的 flipbook 插值：当 `texIndex` 有小数部分时，同时采样当前帧和 `texIndex + texIndexBlend` 帧，并按 `frac(texIndex)` 混合。
- 新增 output 字段 `flipbookBlend` 和自动属性 `texIndexBlend`；仍只影响 color，shadow/MV 不变。
- 未开启 blending 的旧 flipbook 资产 shader/字节保持不变。

### 参考

- Unity `Shaders/VFXCommon.hlsl:793-806`：`frameBlend=frac(texIndex)`、`frameIndex=texIndex-frameBlend`，第二套 UV 为 `GetSubUV(frameIndex + texIndexBlend)`，并写 `data.blend=frameBlend`。
- Unity `Shaders/VFXParticleCommon.template:106-126`：`USE_FLIPBOOK_INTERPOLATION` 时写 `VFX_VARYING_UV.zw` 与 `VFX_VARYING_FRAMEBLEND`，FS 用两套 UV 采样。
- Unity `VFXAttributesManager.cs:39-40`：`texIndex` float、`texIndexBlend` float 默认 1。

### 实现

- `OutputDesc.flipbookBlend`/JSON `flipbookBlend`（仅 `uvMode:"flipbook"`）；graph hash 包含该位，OUTPUTS flags bit8，`AssetProgram.flipbookBlend` 解码；不新增 section/record。
- `texIndexBlend`（float，默认 1）仅在 blend graph 加入 layout，紧接 `texIndex`；名称保留，custom_hlsl 可读写。
- color VS 的 flipbook branch 生成两套 UV：`next = mod(floor(raw) + texIndexBlend, frameCount)`，输出 `v_uv2` 与 `v_frameBlend=frac(raw)`（新增 TEXCOORD2/3）；FS 用 `mix(sample(v_uv), sample(v_uv2), saturate(v_frameBlend))`。非 blend 分支保持 V3.35 source 文本。
- `flipbook_play` 在 blend layout 存在时写 `texIndexBlend = reverse ? -1 : 1`；未声明 blend 时不增加属性或代码。
- 新增 `flipbook_blend_visual`：Grid=[2,2]、cycles=2、blend=true，资产总数 43。

### 验证

- parser：blend=true、缺少 flipbook mode 错误、`texIndexBlend` 保留名。
- compiler **36/36, 805 assertions**（带 shaderc；直接 681）：layout offset 27/28、`Load_texIndexBlend`、双 varying、FS mix source、player `a_texIndexBlend=1.0`；非 blend layout 不含 `texIndexBlend`。
- runtime **36/36, 981 assertions**：blend 资产 `AssetProgram::flipbookBlend=true`、uvMode/Grid 绑定；V3.35 两个资产仍通过。
- `hbg_vfx_tests` **99/99（38,364）**；focused `vfxbake --check` 默认 ribbon 3 个 + custom + uvScale + flipbook + texIndex + blend **8/8**；非 blend flipbook 资产字节不变；CTest 162/VFX 116。
- 未跑 full smoke；未增加 flipbook GPU 像素测试。

### Known limits

- 没有 range/row/column/start-end、随机/curve 帧率、blend clamp 或 Unity Flipbook Player 的完整设置。
- 下一帧用 `mod` 回绕，和 Unity 某些 range/blend 边界行为可能不同；`texIndexBlend` 不是完整 range 逻辑。
- 没有 editor Inspector 字段或 GPU 像素结论；shadow/MV 仍不消费 UV。

## 38. V3.37 Flipbook range and blend clamp v1

### 目标

- 对齐 Unity `FlipbookPlay.cs` 的 Cycles range：整本、按行、按列、首尾帧范围，以及 `clampBlending` 边界帧固定。
- range 回绕时给 `texIndexBlend` 写有符号下一帧 delta，复用 V3.36 的双 UV/FS mix；不新增 output flag 或 section/record。
- 未设置新字段的旧 `flipbook_play` 资产 source/字节保持不变。

### 参考

- Unity `FlipbookPlay.cs:44-59`：`AnimationRange`（EntireFlipbook/FlipbookRow/FlipbookColumn/StartEndFrames）、`index`、`frameRange`、`clampBlending`。
- Unity `FlipbookPlay.cs:329-403`：`firstFrame`/`lastFrame`/`rangeLength`/`stride`、range 回绕、`texIndexBlend = firstFrame - currentFrame`（最后一帧回到第一帧）与 column `stride`。
- Unity `FlipbookPlay.cs:405-414`：`clampBlending` 用 `halfFrame = 0.5/framerateValue` 固定生命周期首尾帧。

### 实现

- `flipbook_play` 增加 `animationRange`（默认 `entireFlipbook`）、`index`（默认 0）、`frameRange`（默认 `[0,16]`，首尾包含）、`clampBlending`（默认 false）；`index`/`frameRange` 支持常量、property 或表达式，常量的 shape/顺序在 parser 校验。
- range 仅用于 Cycles：`flipbookRow` 用 `index` 选行（length=cols），`flipbookColumn` 选列（length=rows、stride=cols），`startEndFrames` 用 `[first,last]`，整本使用全图；范围在 shader 内 clamp 到 atlas。
- Cycles range 公式为 `first + mod(startOffset ± cycles*age/lifetime*length, length)*stride`。
- blend layout 存在时，range 路径写下一帧相对当前帧的有符号 delta；最后一帧回绕为负，FS 继续用 `mod` 定位第二套 UV。非 range 路径仍写 `±1`。
- `clampBlending` 计算 `flipbookFrameRate=cycles*length/lifetime`，在 `age <= 0.5/rate` 和 `lifetime-age <= 0.5/rate` 时固定到 start/end；reverse 交换起止。
- 新增 `flipbook_range_visual`：Grid=[2,2]、cycles=2、`startEndFrames` `[1,3]`、blend/clamp，资产总数 44。

### 验证

- parser：range 字段合法、非法 `animationRange`、逆序 `frameRange`、非 bool clamp 的错误路径。
- compiler **36/36, 832 assertions**（带 shaderc；直接 708）：row/column/startEnd source、range length/stride、有符号 blend、half-frame clamp 与 FrameRate+range 错误。
- runtime **36/36, 989 assertions**：range 资产加载、flipbookBlend/Grid 绑定、模拟与 output encode。
- `hbg_vfx_tests` **99/99（38,378）**；focused `vfxbake --check` 旧 8 个 + range **9/9**；旧 flipbook/UV/ribbon 资产字节不变；CTest 162/VFX 116。
- 未跑 full smoke；未增加 flipbook GPU 像素测试。

### Known limits

- range 只支持 Cycles；FrameRate 的 `useCustomRange`、随机/curve 帧率/圈数、曲线 remap 未实现。
- `clampBlending` 只在 Cycles 下生效；Unity 的部分 range/column 边界细节仍有近似。
- 没有 editor Inspector 字段或 GPU 像素结论；shadow/MV 仍不消费 UV。

## 39. V3.38 Flipbook FrameRate custom range v1

### 目标

- 对齐 Unity `FlipbookPlay.cs` 的 `useCustomRange`：FrameRate 也可用整本/行/列/首尾范围。
- 修正 Cycles column range 的子帧偏移丢失：`texIndex` 保留整数帧 + 小数相位，`texIndexBlend` 负责下一行/回绕。
- 未设置 `useCustomRange` 的旧 FrameRate 资产 source/字节保持不变。

### 参考

- Unity `FlipbookPlay.cs:42,67`：`useCustomRange` 让 FrameRate 走 range 逻辑，Cycles 始终走 range。
- Unity `FlipbookPlay.cs:327-401`：`frameRate*deltaTime` 在 range 内前进、range 回绕、column stride。
- Unity `FlipbookPlay.cs:69,391-414`：range 写 `texIndexBlend`，`clampBlending` 属于 Cycles 插值。

### 实现

- parser/block catalog 增加 `useCustomRange`（默认 false）；FrameRate 的非整本 `animationRange` 要求该开关为 true，`clampBlending` 在 FrameRate 下报错。
- 抽出共享 range setup；Cycles/Framerate 共用 first/length/stride。Cycles 公式改为 `first + floor(playhead)*stride + frac(playhead)`，column 的小数相位保留在 `texIndex` 小数部分。
- FrameRate custom range：范围外 `texIndex` 归一到 range 首帧，之后按 `frameRate*VFX_DT` 在 range 内前进；column 用 `frameOffset + frameFraction` 保留亚帧偏移并回绕。
- blend layout 存在时写有符号下一帧 delta；非 range FrameRate 路径仍写 ±1。未新增 output flag/section/record 或 runtime API。
- 新增 `flipbook_framerange_visual`：Grid=[2,2]、frameRate=24、row index=1、blend，资产总数 45。

### 验证

- parser：`useCustomRange` true、非法 bool 的错误路径。
- compiler **36/36, 843 assertions**（带 shaderc；直接 719）：FrameRate custom range source、range 初始化/前进、column 子帧、blend 下一帧；FrameRate 缺 `useCustomRange` 与 clamp 的错误。
- runtime **36/36, 997 assertions**：frameRange 资产加载、flipbookBlend/Grid 绑定、模拟与 output encode。
- `hbg_vfx_tests` **99/99（38,383）**；focused `vfxbake --check` 旧 9 个 + frameRange **10/10**；新增/重烘焙 range 资产 DXBC/SPIR-V 通过；CTest 162/VFX 116。
- 未跑 full smoke；未增加 flipbook GPU 像素测试。

### Known limits

- 仍无 FrameRate Random/OverLifetime/BySpeed/Custom rate、Cycles random/`RandomFullCycle`、curve remap。
- FrameRate custom range 的 `frameRate` 表达式按当前 dt 增量近似；不积分曲线。
- 没有 editor Inspector 字段或 GPU 像素结论；shadow/MV 仍不消费 UV。

## 40. V3.39 Flipbook random rate modes v1

### 目标

- 对齐 Unity Flipbook Player 的 Cycles `Random`/`RandomFullCycle` 与 FrameRate `Random`。
- 随机值必须逐粒子稳定、确定性；不新增 attribute 或 runtime API。
- 未设置 `cyclesMode`/`frameRateMode` 的旧资产 source/字节保持不变。

### 参考

- Unity `FlipbookPlay.cs:21-39`：FrameRateMode（Constant/Random/OverLifetime/BySpeed/Custom）与 CyclesMode（Constant/Random/RandomFullCycle）。
- Unity `FlipbookPlay.cs:60-65`：Random 模式需要 seed。
- Unity `FlipbookPlay.cs:352-364`：`FIXED_RAND(seed)` 插值 frameRate/cycles，`FIXED_RAND_INT(seed)` 做整数圈数。

### 实现

- parser/block catalog 增加 `cyclesMode`（默认 constant）与 `frameRateMode`（默认 constant）；`random` 时 `cycles`/`frameRate` 接受 `[min,max]`，constant 时仍为标量。
- 校验 mode 与 rate mode 匹配；`random` 需要 pair，错误定位到字段。
- update shader 使用 `a_seed ^ blockSeed(path,"flipbook_play")`：Cycles random 插值圈数，RandomFullCycle floor 端点后取整数，FrameRate random 插值稳定速率。随机值每粒子每 system 稳定，不逐帧抖动。
- 现有 Cycles range/custom range、signed blend 与 clamp 路径复用计算后的 rate；未新增 output flag/section/record 或 runtime API。
- 新增 `flipbook_random_visual`：Grid=[2,2]、cycles `[1,2]`、randomFullCycle、blend，资产总数 46。

### 验证

- parser：random cycles/frameRate 接受、非法 mode、random 却传标量的错误路径。
- compiler **36/36, 862 assertions**（带 shaderc；直接 738）：randomFullCycle source、FrameRate random source、`vfxRand(a_seed ^`、rate-mode 不匹配错误。
- runtime **36/36, 1005 assertions**：random 资产加载、flipbookBlend/Grid 绑定、模拟与 output encode。
- `hbg_vfx_tests` **99/99（38,391）**；focused `vfxbake --check` 旧 10 个 + random **11/11**；新资产 DXBC/SPIR-V 通过；CTest 162/VFX 116。
- 未跑 full smoke；未增加 flipbook GPU 像素测试。

### Known limits

- 没有用户 `seed` 字段；随机源使用逐粒子 `a_seed` + block salt。
- `randomFullCycle` 用 floor 端点近似 Unity 的整数模；无 curve/BySpeed/Custom rates 或 curve remap。
- 没有 editor Inspector 字段或 GPU 像素结论；shadow/MV 仍不消费 UV。

## 41. V3.40 Flipbook curve FrameRate modes v1

### 目标

- 对齐 Unity Flipbook Player 的 FrameRate `OverLifetime`/`BySpeed`/`Custom` curve 模式。
- curve 只选择已声明的 graph Curve property；不新增 attribute、output flag、section/record 或 runtime API。
- 现有 constant/random 路径与旧资产 source 保持不变。

### 参考

- Unity `FlipbookPlay.cs:21-30,352-360`：FrameRateMode 包含 Constant/Random/OverLifetime/BySpeed/Custom。
- Unity `FlipbookPlay.cs:352-358`：`SampleCurve(frameRate, age/lifetime)`、`SampleCurve(frameRate, saturate((length(velocity) - speedRange.x) * speedRange.y))`、`SampleCurve(frameRate, saturate(sampleTime))`。
- Unity `FlipbookPlay.cs:96-114`：OverLifetime/BySpeed/Custom 分别读取 age/lifetime、velocity、sampleTime；BySpeed 的 `speedRange.y` 烘焙为 `1/(max-min)`。

### 实现

- `frameRateMode` 扩展为 `constant`/`random`/`overLifetime`/`bySpeed`/`custom`；curve 模式的 `frameRate` 是 Curve property 名，不再是标量。
- `overLifetime` 用 `VFX_LIFETIME_RATIO` 采样；`bySpeed` 新增 `speedRange`（默认 `[0,1]`），按 `saturate((length(velocity)-min)/max(max-min,1e-5))` 采样；`custom` 新增 `sampleTime`（默认 0），按 `saturate(sampleTime)` 采样。
- 采样直接调用现有 `vfxSampleCurve_<name>` LUT 函数；bySpeed 的 velocity 读取加入 attribute usage；现有 Cycles range/custom range、signed blend 和 clamp 路径复用曲线速率。
- parser 校验曲线模式需要 Curve property 名、`bySpeed` 需要 `speedRange`、`custom` 需要 `sampleTime`；compiler 校验 property 存在且类型为 Curve。
- 新增 `flipbook_curve_visual`：Grid=[2,2]、`frameRateMode:"overLifetime"`、`RateCurve`、blend，资产总数 47。

### 验证

- parser：三种 curve mode 接受、非法 mode、curve 模式传标量、缺 `speedRange`/`sampleTime` 的错误路径。
- compiler **36/36, 881 assertions**（带 shaderc；直接 757）：OverLifetime source、BySpeed velocity/`speedRange` source、Custom `sampleTime` source、未知 curve property 错误。
- runtime **36/36, 1013 assertions**：curve 资产加载、flipbookBlend/Grid 绑定、模拟与 output encode。
- `hbg_vfx_tests` **99/99（38,406）**；focused `vfxbake --check` 旧 11 个 + curve **12/12**；新资产 DXBC/SPIR-V 通过；CTest 164/VFX 116。
- 未跑 full smoke；未增加 flipbook GPU 像素测试。

### Known limits

- curve 模式只接受已声明的 Curve property 名，不支持内联 curve 表达式；没有 curve wrap mode/元数据。
- V3.40 时没有用户 `seed` 字段；V3.41 已补随机 seed。仍无 curve remap、editor Inspector 字段或 GPU 像素结论；shadow/MV 仍不消费 UV。
- `bySpeed` 使用当前 velocity，不额外保存速度历史；`custom` 的 sampleTime 由用户表达式提供。

## 42. V3.41 Flipbook random seed input

### 目标

- 对齐 Unity Flipbook Player 的 `seed` 输入：random Cycles/FrameRate 允许用户覆盖 block 级随机种子。
- 缺省字段时保持旧 update shader source 与资产字节不变；不新增 attribute、output flag、section/record 或 runtime API。
- seed 只影响 random 模式，constant/curve 路径忽略。

### 参考

- Unity `FlipbookPlay.cs:60-65,100-114`：Random Cycles 和 Random FrameRate 暴露 `uint seed`。
- Unity `VFXCommon.hlsl:18-22`：`FIXED_RAND(h)`/`FIXED_RAND_INT(h)` 把 particleId、systemSeed 与用户 hash 混合。

### 实现

- `flipbook_play` 增加可选 `seed`（整数或表达式，默认缺省）；parser 要求整数形状，block catalog 增加字段定义。
- codegen 在 random Cycles/FrameRate 计算时使用 `a_seed ^ blockSeed(path,"flipbook_play") ^ (seed)`；无 `seed` 时仍生成原来的 `a_seed ^ blockSeed(...)`。
- seed 与现有 `cycles`/`frameRate` 随机插值、RandomFullCycle floor 和 blend 路径正交；constant/curve 路径不读取 seed。
- 新增 `flipbook_seed_visual`：Grid=[2,2]、cycles `[1,2]`、randomFullCycle、`seed:7`、blend，资产总数 48。

### 验证

- parser：seed 整数接受、非整数 seed 定位错误；原有 random 字段 shape 不变。
- compiler **36/36, 886 assertions**（带 shaderc；直接 762）：seed source 包含 `^ (7u)`，无 seed 的 random source 仍为旧形式。
- runtime **36/36, 1021 assertions**：seed 资产加载、flipbookBlend/Grid 绑定、模拟与 output encode。
- `hbg_vfx_tests` **99/99（38,412）**；focused `vfxbake --check` 旧 12 个 + seed **13/13**；新资产 DXBC/SPIR-V 通过；CTest 164/VFX 116。
- 未跑 full smoke；未增加 flipbook GPU 像素测试。

### Known limits

- V3.41 时没有 curve remap；V3.42 已补 Cycles custom curve remap。仍无 curve wrap 元数据或 seed editor Inspector 字段。
- seed 是 block 级 XOR 混合，不替换 per-particle `a_seed`；没有自定义 hash/随机流。
- 没有 GPU 像素结论；shadow/MV 仍不消费 UV。

## 43. V3.42 Flipbook Cycles custom curve remap v1

### 目标

- 对齐 Unity Flipbook Player Cycles 的 `customCurve`：用 curve 重映射每个 cycle 内的播放位置。
- 不新增 attribute、output flag、section/record 或 runtime API；旧资产 source/字节保持不变。
- 支持 `startOffset`/`reverse`、row/column/startEnd range 和已有 blend/clamp 路径。

### 参考

- Unity `FlipbookPlay.cs:39,64,158-162,369-408`：Cycles 的 `customCurve` 是 bool + AnimationCurve；source 用 `RemapCurve(customCurve, age*framerate/rangeLength, framerate*deltaTime)`。
- Unity `VFXCommon.hlsl:575-581`：`RemapCurve` 由 `SampleCurve` 的曲线差和整数 cycle 差组成。
- 本实现采用绝对 phase 版本：`phase=age/lifetime*cycles`，采样 `curve(frac(phase))` 后映射到 range 长度；避免累计误差，并对齐“每个 cycle 重复曲线”的语义。

### 实现

- `flipbook_play` 增加可选 `customCurve`（Curve property 名）；parser 校验字符串（空串禁用），compiler 校验非空 property 存在且类型为 Curve，并限制仅 Cycles。
- `customCurve` 强制使用 range 路径（即使 `entireFlipbook`）；`flipbookCurve = SampleCurve(frac(flipbookPhase))`，`flipbookPlayhead = mod(startOffset ± flipbookCurve*rangeLength, rangeLength)`。
- blend 仍从当前 `texIndex` 计算下一帧 delta；`clampBlending` 在 `customCurve` 路径用 Unity 的最后 0.9 cycle 规则固定到末帧（reverse 固定首帧），非 custom 路径保持半帧时间规则。
- 新增 `flipbook_customcurve_visual`：Grid=[2,2]、cycles=2、`Remap` 曲线、clamp、blend，资产总数 49。

### 验证

- parser：`customCurve` 非空字符串接受、非字符串错误；空串按禁用处理。
- compiler **36/36, 896 assertions**（带 shaderc；直接 772）：`vfxSampleCurve_Remap(frac(flipbookPhase))`、`flipbookCurve * flipbookLength`、最后 cycle clamp、curve + frameRate mode 错误。
- runtime **36/36, 1029 assertions**：customCurve 资产加载、flipbookBlend/Grid 绑定、模拟与 output encode。
- `hbg_vfx_tests` **99/99（38,416）**；focused `vfxbake --check` 旧 13 个 + customCurve **14/14**；新资产 DXBC/SPIR-V 通过；CTest 164/VFX 116。
- 未跑 full smoke；未增加 flipbook GPU 像素测试。

### Known limits

- 曲线只接受已声明的 Curve property 名，无 inline curve 表达式或 wrap mode/元数据。
- V3.42 时没有 curve remap 的 editor Inspector 字段；V3.43 已补 mode/curve 选择器与 optional `customCurve`。
- 自定义曲线使用绝对 phase 映射，不逐帧累计 Unity 的 `RemapCurve` delta；两者在单调 0..1 曲线上语义一致。
- 没有 GPU 像素结论；shadow/MV 仍不消费 UV。

## 44. V3.43 Flipbook Inspector fields v1

### 目标

- 让 Flipbook Player 的 mode/rate/range 与 curve property 在 Editor Inspector 中可发现、可选择，而不是只能手写 JSON。
- 不改变 asset format、compiler/runtime 语义或旧资产；空 `customCurve` 等同于禁用 remap。

### 参考

- Unity `FlipbookPlay.cs:14-65,158-162`：mode、FrameRateMode、CyclesMode、AnimationRange 是枚举；`frameRate`/`customCurve` 是 curve slot。
- V2 Inspector 现有 typed number/bool/string/array 编辑与 optional parameter 机制。

### 实现

- `customCurve` 增加 optional catalog 默认空串；parser 接受 `""`，compiler 将空串视为关闭。
- Inspector 对 `flipbook_play` 的 `mode`/`cyclesMode`/`frameRateMode`/`animationRange` 使用下拉框。
- `frameRate` 在 curve 模式、以及 `customCurve` 使用 graph Curve property 选择器；`customCurve` 含 “(none)” 选项。
- 仍复用 `Document::setBlockParameterString`、optional parameter 与 undo/redo；未新增 runtime API 或资产字段。

### 验证

- `hbg_vfx_tests` **99/99（38,417）**：block catalog 默认值/optional `customCurve` 通过。
- `hbg_vfx_editor_compile` 通过；hbg 重新链接成功。
- compiler **36/36（896 带 shaderc；直接 772）**、runtime **36/36（1029）**、focused **14/14**、资产 **49**、CTest 164/VFX 116。
- 未跑 full smoke 或 GPU 像素测试；未新增 CTest。

### Known limits

- V3.43 时 Inspector 仍不隐藏无关字段，也没有 curve key 编辑的专门 UI；V3.44 已补字段可见性裁剪与模式相关值转换。
- 没有 curve key 编辑的专门 UI；customCurve 仍需显式选择曲线（V3.43 之前需先添加 optional 字段）。
- 没有 GPU 像素结论；shadow/MV 仍不消费 UV。

## 45. V3.44 Flipbook Inspector field visibility/value coercion

### 目标

- Inspector 只显示当前 `mode`/`frameRateMode`/`cyclesMode`/`animationRange` 相关字段，避免在 Cycles 下看到 FrameRate 参数、在非 random 下看到 seed。
- 切换枚举时原子改写依赖字段，避免 `cyclesMode:"random"` + 标量 `cycles`、curve `frameRateMode` + 数字 `frameRate` 这类中间态被 parser 拒绝。

### 参考

- Unity `FlipbookPlay.cs:97-125`：`filteredOutSettings` 按 mode/range/frame blending 隐藏设置。
- Unity `FlipbookPlay.cs:140-205`：不同循环/帧率模式生成不同的 `cycles`/`frameRate`/`seed`/`speedRange`/`sampleTime` slot。

### 实现

- 新增 `vfx::editor::flipbookParameterVisible`：Cycles 才显示 `cycles`/`cyclesMode`/`customCurve`/`startOffset`/`clampBlending`；FrameRate 才显示 `frameRate`/`frameRateMode`/`useCustomRange`；`seed` 只在 random 模式显示；`speedRange`/`sampleTime` 只在 bySpeed/custom 显示；`index`/`frameRange` 只在对应 range 显示。
- 新增 `Document::setFlipbookSetting`：在单次 mutation 中设置 mode/cyclesMode/frameRateMode；random/randomFullCycle 自动把 `cycles` 转成 `[1,3]`，random frameRate 转成 `[24,30]`，constant 转回标量；curve 模式自动选择第一个 Curve property，必要时补 `speedRange`/`sampleTime`；无 Curve property 时失败并回滚。
- Inspector 使用上述 helper 过滤参数和 optional 参数；三个枚举下拉框改走 atomic setter，其他字符串字段仍走通用 setter。
- 新建 block 的 catalog 默认 `mode:"frameRate"` 对齐 Unity；parser 仍以 `cycles` 为缺省值，旧资产字节/语义不变。

### 验证

- `hbg_vfx_tests` **100/100（38,462）**：新增 visible 字段断言、random/bySpeed/custom/cycles 类型转换、无 Curve property 回滚测试。
- `hbg_vfx_editor_compile` 通过；hbg 重新链接成功。
- compiler **36/36（896 带 shaderc；直接 772）**、runtime **36/36（1029）**、focused **14/14**、资产 **49**、CTest 164/VFX 116。
- 未跑 full smoke 或 GPU 像素测试；未新增 CTest。

### Known limits

- V3.44 时 `clampBlending` 只按 Cycles 显示；V3.45 已补 system output 的 `flipbookBlend` 检测。
- 仍无 curve key 编辑 UI、mode 条件之外的输出/材质联动检查或 GPU 像素结论；shadow/MV 仍不消费 UV。

## 46. V3.45 Flipbook mode validation/blend-aware clamp

### 目标

- 让 parser 和 compiler 对 `flipbook_play` 的 mode 组合给出同样的结论，避免产生“能打开但编译失败”的资产。
- Inspector 只在 system 真有 `flipbookBlend` output 时暴露 `clampBlending`，避免显示无效设置。

### 参考

- Unity `FlipbookPlay.cs:97-125`：`filteredOutSettings` 用 mode/range/frame blending 过滤设置。
- Unity `FlipbookPlay.cs:58-67`：`needsFrameBlending` 要求 Cycles 且 `flipbookHasInterpolation`。
- V3.35–V3.44 的 compiler 侧 mode/curve/range 约束。

### 实现

- parser 在 `flipbook_play` 最终校验阶段拒绝：Cycles + 非 constant `frameRateMode`、FrameRate + 非空 `customCurve`、FrameRate + `clampBlending`、FrameRate 非 entire range 但 `useCustomRange:false`。
- 同处拒绝非 literal bool 的 `clampBlending`/`useCustomRange`，与 compiler 的 `must be a literal bool` 保持一致。
- `flipbookParameterVisible` 增加 `frameBlending` 参数；`clampBlending` 只在 Cycles 且该值为 true 时可见。Editor 遍历同 system outputs，检测 `uvMode:"flipbook"` 且 `flipbookBlend:true`。
- 不新增 asset 字段、binary section/record/runtime API 或资产；旧资产只要原本能编译，继续通过 parser。

### 验证

- `hbg_vfx_tests` **100/100（38,471）**：新增四类非法 mode 组合、non-literal bool 校验与 blend-aware clamp visibility 断言。
- `hbg_vfx_editor_compile` 通过；hbg 重新链接成功。
- compiler **36/36（896 带 shaderc；直接 772）**、runtime **36/36（1029）**、flipbook asset check **9/9**、资产 **49**、CTest 164/VFX 116。
- 未跑 full smoke 或 GPU 像素测试；未新增 CTest。

### Known limits

- Inspector 只看 system 内是否存在可混合 flipbook output，不区分 block 对应的具体 output。
- 仍无 curve key 编辑 UI、逐粒子 UV 或 GPU 像素结论；shadow/MV 仍不消费 UV。

## 47. V3.46 Flipbook shadow/MV UV v1

### 目标

- 让 shadow alpha clip 和 motion-vector alpha clip 使用当前 flipbook 帧的 atlas UV，而不是基础 0..1 UV。
- 不改变 OUTPUTS record/version；用 optional section 携带 shadow/MV 所需的 flipbook 元数据。

### 参考

- V3.34/V3.35：color VS 用 `texIndex` + `flipbookSize` 选择 atlas 帧并做行翻转。
- `vfx_shadow.fs.sc`/`vfx_motion_vectors.fs.sc`：已按 `v_uv` 采样主纹理 alpha 做 discard，但此前 `v_uv` 只有几何基础 UV。

### 实现

- 新增 optional binary section `FLIPBOOK`（id 14，20B/record）：program、`texIndex` offset words、constant cols/rows、vector2 property 索引；仅 flipbook output 写入。
- `AssetProgram` 增加 `flipbookShadow`/`flipbookTexIndexOffset`/`flipbookSize`/`flipbookSizeProperty`；runtime 解析 section，并在 shadow/MV draw 前上传 `u_vfxFlipbookParams`（offset、cols、rows、enabled）。
- `vfx_shadow.vs.sc`/`vfx_motion_vectors.vs.sc` 增加 `vfxFlipbookUV`：读 `texIndex`、按行翻转选择 tile，再替换 `v_uv`；FS 现有 alpha discard 自动采样当前帧。
- property 形式的 `flipbookSize` 在 runtime 从 `m_propertyValues` 读取；constant 形式用 section 值。
- 9 个 checked-in flipbook `.vfxb` 重烘焙以写入 section；旧 runtime 忽略未知 section，但新 shader 的 `u_vfxFlipbookParams.w=0` 时保持旧 UV。

### 验证

- `hbg_vfx_tests` **100/100（38,471）**：parser/editor/compiler 旧路径保持。
- runtime **36/36（1038）**：flipbook asset 的 program metadata、property 索引与 shadow uniform 断言。
- compiler **36/36（896 带 shaderc；直接 772）**、flipbook asset check **9/9**、资产 **49**、CTest 164/VFX 116。
- VFX shadow/MV shader 的 DXBC/SPIR-V 变体通过 shaderc；`hbg_shaders` 整体仍受并行 volumetric_lighting 失败影响，未作为本次通过项。
- 未跑 full smoke 或 GPU 像素测试。

### Known limits

- shadow/MV 只采样当前 `texIndex` 帧，不混合 `texIndexBlend` 的下一帧 alpha。
- property 形式依赖 runtime property value；没有 per-output shadow 专用 UV 覆盖。
- 仍无 GPU 像素结论；shadow/MV 的 atlas 旋转/翻转只复刻 color VS 的 row-flip 规则。

## 48. V3.47 Flipbook GPU 像素验证

### 目标

- 在 D3D11/Vulkan 真实渲染路径上验证 flipbook `texIndex` 会随时间推进，并锁定可见结果。
- 覆盖 GPU 截图 golden 与“早/晚帧必须不同”两项，避免静态着色或 flipbook 未更新仍通过 golden。

### 实现

- 新增 `flipbook_gpu_visual` fixture：8 个静态 quad、2×2 `flipbookSize`、Cycles 2.0、custom HLSL 把 `floor(texIndex)` 映射为红/绿/蓝/黄四色。
- 新增 `vfx_flipbook_gpu.gltf` + sidecar；不使用 atlas 纹理，white texture 保持颜色由 `texIndex` 驱动，避免依赖尚未支持的 scene texture property。
- 新增 `run_vfx_flipbook_gpu.cmake`：同一 scene 渲染 1 帧和 30 帧；第 30 帧与 per-backend golden 做 4px/1 容差比较；第 1/30 帧要求至少 1 个像素差异。
- 新增 `vfx_flipbook_gpu_d3d11.png`、`vfx_flipbook_gpu_vulkan.png`；两后端 30 帧 golden 当前 0 diff。
- CMake 新增 `hbg_vfx_golden_flipbook_gpu_{d3d11,vulkan}`，`HBG_EXPECTED_ASSETS=50`。

### 验证

- GPU flipbook **2/2** 通过：D3D11 3.18s、Vulkan 4.81s；早/晚帧差异 5202 px，说明 `texIndex` 在 GPU 上推进。
- flipbook asset check **10/10**；资产 **50**；CTest **170/VFX 118**。
- hbg_vfx_tests **100/100（38,471）**、compiler **36/36（896 带 shaderc；直接 772）**、runtime **36/36（1038）**。
- 未跑 full smoke、full asset check。

### Known limits

- 该测试验证 flipbook frame index/GPU 可见变化，不采样真实 atlas tile；`uvMode:"flipbook"` 的 tile 公式仍由 compiler shader source 与 runtime metadata 测试覆盖。
- scene sidecar 仍不支持 texture 属性，因此没有真实 2×2 atlas 纹理 golden。
- golden 固定 640×360、30 帧，换 GPU/驱动可能需 refresh。

## 49. V3.48 customCurve Unity RemapCurve 对齐

### 目标

- 让 Cycles `customCurve` 使用 Unity `VFXCommon.hlsl` 的 `RemapCurve(float4 curveData, float u, float t)` 语义，而不是绝对 `curve(frac(phase)) * rangeLength`。
- 保持 `startOffset`、range wrap、`texIndexBlend`、`clampBlending` 与 V3.37–V3.42 行为兼容。

### 参考

- `FlipbookPlay.cs:373-375`：`texIndex += RemapCurve(customCurve, age * framerateValue / rangeLength, framerateValue * deltaTime)`。
- `VFXCommon.hlsl:575-581`：`SampleCurve(curve, endFrac) - SampleCurve(curve, startFrac) + endInt - startInt`。

### 实现

- Curve helper 按需生成 `vfxRemapCurve_<property>(u, t)`：`floor(u)`/`floor(u+t)` 取整数周期，`u-floor`/`u+t-floor` 取 frac，返回曲线差分加周期差。
- Cycles customCurve 路径改为维护 `a_texIndex`：
  - 计算 `flipbookFrameRate = flipbookCycles * flipbookLength / lifetime`；
  - `flipbookCurveU = a_age * flipbookFrameRate / flipbookLength`；
  - `flipbookCurveStep = vfxRemapCurve_<prop>(flipbookCurveU, flipbookFrameRate * VFX_DT)`；
  - 首帧按 `startOffset` 初始化 `a_texIndex`，之后 `+=/-= flipbookCurveStep`；
  - 用 `(a_texIndex - first) / stride` mod range 后回写 `texIndex`，再计算下一帧 blend offset。
- `vfxRemapCurve` helper 只为引用 customCurve 的曲线属性生成，避免无关 curve 资产字节变化；`flipbook_customcurve_visual.vfxb` 已重烘焙。
- 保持 `clampBlending` 的 `phase > cycles - 0.9` 末帧 clamp；不增加 API/section。

### 验证

- compiler **36/36（898 带 shaderc；直接 774）**：断言生成 `vfxRemapCurve_Remap(flipbookCurveU, flipbookFrameRate * VFX_DT)`、`floor(u)` helper、`a_texIndex = a_texIndex + flipbookCurveStep`、首帧 `a_age <= VFX_DT` 初始化。
- runtime **36/36（1038）**：customCurve asset 读回、property 与 blend metadata 保持。
- hbg_vfx_tests **100/100（38,471）**、flipbook asset check **10/10**、资产 **50**、CTest **170/VFX 118**。
- 未跑 full smoke；未增加 GPU customCurve golden。

### Known limits

- 未实现 Unity `SampleCurve` 的 curve wrap/edge metadata（Repeat/Mirror/Clamp）；当前 LUT 采样仍使用 saturate。
- `flipbookColumn` stride 的 customCurve 边界未单独做 Unity 级逐行修复；当前 wrap 以 `(a_texIndex - first) / stride` 统一处理。
- 使用 `floor` 替代 Unity 的 `modf`，输入 `u>=0` 时等价；负 `u` 未覆盖。

## 50. V3.49 Per-particle UV / output slot expressions

### 目标

- 让 `uvScale`/`uvBias`（scaleAndBias）和 ribbon custom `texCoord` 从 output 常量/property 扩展到逐粒子 attribute/property/算术表达式。
- 不改变 `.vfxb` 格式、OUTPUTS record、runtime public API 或资产数量。

### JSON 语法

- `uvScale`/`uvBias` 仍是 2-float 数组、vector2 property 名，或表达式对象：
  ```json
  "uvScale": {"op":"attr","name":"uvScaleAttr"}
  "uvBias": {"op":"add","a":{"op":"property","name":"Bias"},"b":{"op":"attr","name":"uvBiasAttr"}}
  ```
- ribbon custom `texCoord` 仍是 number、float property 名，或 float 表达式：
  ```json
  "texCoord": {"op":"mul","a":{"op":"attr","name":"texCoordAttr"},"b":2.0}
  ```
- `flipbookSize` 也接受 vector2 表达式；color output 生效，shadow/MV 尚未消费逐粒子网格。

### 实现

- `OutputDesc` 增加 `uvScaleExpression`/`uvBiasExpression`/`flipbookSizeExpression`/`ribbonTexCoordExpression` 及编译后的 HLSL/`expressionProperties`；表达式参与 content hash。
- `generatePrograms` 在生成 output shader 前用 `ExpressionContext` 编译表达式，要求 `float2`/`float`；把 `VFX_ATTR(name)` 映射为 `attributes.Load_name()`，`VFX_PROP(name)` 映射为 `u_vfxProp_name` 并按 ExprType 取 `.x/.xy/.xyz`。
- output vertex uniform 声明自动加入表达式引用到的 property；runtime 在 `ScaleAndBias`/`Flipbook`/ribbon custom 路径继续上传全部 property uniform，无需新增 binding。
- 明确拒绝 time/dt/lifetime_ratio/random/noise/sample_curve/sample_gradient/sample_texture，避免输出 shader 缺 helper/uniform。
- 表达式只影响 color output 的 `v_uv` 和 ribbon `texCoord`；shadow/MV 仍使用 output 级基础 UV。

### 验证

- compiler **38/38（910 带 shaderc；直接 786）**：新增逐粒子表达式 fixture 检查和 unsupported expression 拒绝；临时 `vfxbake` DXBC/SPIR-V 通过。
- runtime **36/36（1038）**、hbg_vfx_tests **100/100（38,471）**、GPU flipbook **2/2**、flipbook asset check **10/10**、资产 **50**、CTest **170/VFX 118**。
- 未跑 full smoke；未新增 golden。

### Known limits

- 仅支持无状态算术、attr/property、min/max/clamp/lerp/remap/sin/cos/abs/saturate/select/swizzle/cast/splat；时间、随机、噪声、曲线/渐变、纹理采样未接。
- shadow/MV 未消费逐粒子 `uvScale`/`uvBias`/`texCoord`；semantics 仅在 color output 验证。
- Inspector 仍以 property 选择器编辑这些 slot，尚无表达式编辑器/属性槽 UI。

## 51. V3.50 Inspector curve preview + output-level flipbook controls

### 目标

- 让 Inspector 的 Curve property 有可读预览，并继续支持 key 添加/编辑/删除/undo。
- 在 Output Inspector 暴露 flipbook 的 blend 与 clamp 开关；clamp 开关只在当前 flipbook output 有 frame blending 时出现。

### 实现

- Curve property 面板增加 64 点线性采样 `PlotLines` 预览（`sampleCurveValue` 先按 time 排序再插值）；原有 key 时间/数值 Drag、Remove、`+ Curve Key` 和 Document undo 保持。
- Output Inspector 在 `uvMode:"flipbook"` 时显示 `Flipbook blend`；打开后显示 `Clamp blending (system)`，并查找首个启用的 `flipbook_play` block 读取/写入 `clampBlending`。
- 新增 `Document::setOutputFlipbookBlend(system, output, bool)`：校验 output UV mode，写/删 `flipbookBlend`。
- 新增 `Document::setFlipbookClampBlending(system, bool)`：查找 `flipbook_play` block，保留 Cycles-only 校验，写/删 `clampBlending`。
- 由于 update 共享一个 `texIndex`，clamp 仍是 system-wide block 设置；UI 的 output-level 开关只是把该共享设置暴露在选中 output 上，文档明确标注。

### 验证

- `hbg_vfx_tests` **102/102（38,506）**：新增 output blend/clamp round-trip 与 curve key edit/remove/undo 测试。
- `hbg_vfx_editor_compile` **1/1**；hbg 重新链接成功。
- compiler **38/38（910 带 shaderc；直接 786）**、runtime **36/36（1038）**、GPU flipbook **2/2**、资产 **50**、CTest **174/VFX 118**。
- 未跑 full smoke；没有新增 GPU 截图。

### Known limits

- 不是逐 output 独立 texIndex：clamp toggle 写入共享 `flipbook_play`，多 output 会一起生效。
- Curve 预览是线性插值，不是 Unity 曲线切线/切线类型预览；没有曲线框选或多选 key。
- Output Inspector 仍不编辑 UV mode/uvScale/flipbookSize；这些需 JSON/后续 UI。
- 没有 output-level clamp 的 runtime flag 或独立 shader 状态。

## 52. V3.51 Output Inspector UV mode / scale / bias / flipbook size

### 目标

- 按 Unity `VFXAbstractParticleOutput` 的 output 设置，让 Inspector 能编辑 `uvMode`、`uvScale`、`uvBias`、`flipbookSize`，而不只依赖 JSON。
- 保持 v1 只支持常量编辑：property/expression 驱动的 UV 字段在 UI 中只读展示，不静默覆盖。

### 实现

- Output Inspector 增加 `UV mode`（Default / Scale and bias / Flipbook）；切换 mode 会清理旧的 `uvScale`、`uvBias`、`flipbookSize`、`flipbookBlend`，避免 JSON 校验冲突。
- Scale and bias 模式显示 `UV scale`/`UV bias` DragFloat2；property 或 expression 存在时改为只读提示。
- Flipbook 模式显示 `Flipbook size` DragFloat2（1–64，整数显示）；property/expression 存在时只读提示；保留 V3.50 blend/clamp 控件。
- 新增 `Document::setOutputUVMode`、`setOutputUVScale`、`setOutputUVBias`、`setOutputFlipbookSize`；常量校验有限值，flipbook size 要求正数；mode 约束为 ScaleAndBias/Flipbook。
- 参考 Unity `Editor/Models/Contexts/VFXAbstractParticleOutput.cs`：`uvMode` 决定 slot 集合，ScaleAndBias 暴露 `uvScale`/`uvBias`，Flipbook 暴露 `flipBookSize`。

### 验证

- `hbg_vfx_tests` **103/103（38,533）**：新增 UV mode 切换、scale/bias、flipbook size、save/reload 与 mode reset 测试。
- `hbg_vfx_editor_compile` **1/1**；`hbg_app`/`hbg` 重新构建成功。
- compiler **38/38（910 带 shaderc；直接 786）**、runtime **36/36（1038）**、GPU flipbook **2/2**、资产 **50**、CTest **174/VFX 118**。
- 未跑 full smoke；没有新增 GPU 截图或资产重烘焙。

### Known limits

- UI 只编辑常量；property/expression 字段只读，不能从 Inspector 选择或编辑表达式。
- 切换 UV mode 会清空该 output 的旧 UV 参数，不保留跨模式值。
- 仍只有 Texture2D atlas flipbook，没有 Unity Texture2DArray layout、`flipbookBlendFrames`/`flipbookMotionVectors` 的完整 output 开关。
- Texture 为空时仍显示 UV mode；Unity 在无 map 时会隐藏相关设置。
- clamp 仍是系统共享 `flipbook_play` 设置，不是真正 per-output 状态。

## 53. V3.52 Curve wrap modes

### 目标

- 参考 Unity `AnimationCurve.preWrapMode/postWrapMode`：Curve property 可声明 0..1 范围外的采样行为。
- 保持 LUT 仍只烘焙 0..1；wrap 只作用于 shader 的曲线时间输入，避免重新烘焙全部资产。

### 实现

- `vfx::CurveWrapMode` 使用 Unity 数值（`Default=0`/`Once=1`/`Loop=2`/`PingPong=4`/`Clamp=8`）；Property 默认 pre/post 都是 `Clamp`，旧 JSON 行为不变。
- JSON `curve` property 新增 optional `preWrapMode`/`postWrapMode`，接受字符串 `default`/`once`/`loop`/`pingPong`/`clamp`/`clampForever` 或 Unity 数值；仅 curve property 可携带，其他类型报错。
- compiler 只为 Loop/PingPong 生成 `vfxWrapCurve_<name>(t)`：pre 用 `t < 0` 分支，post 用 `t > 1` 分支；Loop 使用 `fract(t)`，PingPong 使用 `1 - abs(fract(t*0.5)*2 - 1)`。`Default`/`Once`/`Clamp` 继续 saturate。
- 该 wrapper 被 `vfxSampleCurve_*` 使用，因此 `sample_curve`、Flipbook curve rate 和 Cycles customCurve 的越界时间都走同一规则；LUT 本身仍为 256 个 0..1 sample。
- `hashGraph` 只在 pre/post 非 Clamp 时加入 wrap，避免旧资产 hash/`.vfxb` 字节变化；不新增 section、record、version 或资产重烘焙。

### 验证

- `hbg_vfx_tests` **103/103（38,535）**：asset JSON 测试覆盖数值 Loop + 字符串 PingPong。
- `hbg_vfx_compiler_tests` **39/39（917 带 shaderc；直接 793）**：新增 wrap codegen 测试，检查 pre Loop/post PingPong 的 shader。
- runtime **36/36（1038）**、GPU flipbook **2/2**、资产 **50**、CTest **174/VFX 118**。
- 未跑 full smoke；没有新增 GPU 截图或资产重烘焙。

### Known limits

- `Effect::setCurve` 的运行时 API 仍只有 `[time,value]` span，curve wrap 只在 JSON/烘焙 shader 路径生效；运行时替换 curve 仍按 Clamp。
- `Once`/`Default` 近似为 Clamp；没有 Unity tangent/weighted key 语义。
- 没有 Inspector 编辑 wrap；没有 per-key 或 gradient wrap。
- 负时间/越界时间只在 `sample_curve` 等 shader 采样路径验证，CPU reference 仍按 0..1 clamp。

## 54. V3.53 Curve wrap Inspector editing

### 目标

- 让 V3.52 的 Curve pre/post wrap 不再只靠 JSON：Inspector 可查看和修改 wrap。
- 保持写入路径与 parser/compiler 一致，不引入新的运行时状态。

### 实现

- Curve property 面板增加 `Pre wrap` / `Post wrap` 下拉框（Default/Once/Loop/PingPong/Clamp）。
- 新增 `Document::setPropertyCurveWrapMode(property, preWrap, mode)`：校验 curve property，写 `preWrapMode`/`postWrapMode` 字符串，并支持 undo。
- Wrap 写入 JSON 后由 V3.52 parser 读取，compiler 生成对应 shader wrapper；UI 不改 runtime 或 `.vfxb`。
- Preview 仍显示 0..1 区间的线性采样；wrap 只影响越界采样，不在预览中模拟。

### 验证

- `hbg_vfx_tests` **104/104（38,548）**：新增 wrap 编辑、save/reload 测试。
- `hbg_vfx_editor_compile` **1/1**；`hbg_app`/`hbg` 构建成功。
- compiler **39/39（917 带 shaderc；直接 793）**、runtime **36/36（1038）**、GPU flipbook **2/2**、资产 **50**、CTest **174/VFX 118**。
- 未跑 full smoke；没有新增 GPU 截图或资产重烘焙。

### Known limits

- `Effect::setCurve` 仍按 Clamp；Inspector 只编辑 JSON 元数据。
- Preview 不展示 pre/post 区域；没有 tangent/weighted key 编辑。
- `Once`/`Default` 仍近似 Clamp；没有 gradient wrap。

## 55. V3.54 Shadow/MV scaleAndBias UV

### 目标

- 让 shadow alpha clip 与 motion-vector pass 使用与 color output 相同的 scaleAndBias UV，而不是只对 flipbook 做 atlas 变换。
- 参考 Unity `VFXAbstractParticleOutput` 的 `UVMode.ScaleAndBias`/`uvScale`/`uvBias` output slots；只实现常量或 vector2 property 的 shadow/MV 消费，逐粒子表达式仍只在 color VS。

### 实现

- 新增可选 `UVTRANSFORM` section（id 15，32B/record）：`{program:u32, scaleX:f32, scaleY:f32, biasX:f32, biasY:f32, scaleProperty:u32, biasProperty:u32, reserved:u32}`；仅 `uvMode:"scaleAndBias"` output 写入。
- `OutputProgram`/`AssetProgram` 携带 scale/bias 常量与 property 索引；runtime parser 校验 program、UV mode、property 类型。
- shadow/MV VS 新增 `u_vfxUVParams`（xy=scale，zw=bias）；`u_vfxFlipbookParams.w` 改为 0=default、1=flipbook、2=scaleAndBias。scaleAndBias 分支执行 `v_uv = v_uv * uvScale + uvBias`，flipbook 保持原 atlas tile 逻辑。
- `uv_scale_visual.vfxb` 重烘焙以包含 `UVTRANSFORM`；其他资产字节不变。静态 shadow/MV shader pack 重建（990 variants，0 failed）。
- runtime 对 property 形式读取 `m_propertyValues`；UV scale/bias 表达式仍不在 shadow/MV 求值。

### 验证

- `hbg_vfx_runtime_tests` **36/36（1047）**：`uv_scale_visual` 的 MV pass 断言 `u_vfxUVParams={2,3,0.1,0.2}`、`u_vfxFlipbookParams.w=2`。
- `hbg_vfx_compiler_tests` **39/39（919 带 shaderc；直接 795）**：检查 scale/bias output metadata 与 color VS。
- `hbg_vfx_tests` **104/104（38,548）**、GPU flipbook **2/2**、资产 **50**、CTest **174/VFX 118**。
- 未跑 full smoke；asset check 未全量重跑。

### Known limits

- shadow/MV 只支持 scaleAndBias 的常量/vector2 property；逐粒子 UV 表达式、ribbon custom texCoord 和完整 per-particle UV 仍只在 color VS。
- `u_vfxFlipbookParams.w` 复用为 UV mode 编码，属于 `.vfxb` v6 的 runtime 约定；老资产无 UVTRANSFORM section 时走 default/flipbook 原逻辑。
- 没有 shadow/MV 的 UV transform GPU 截图；验证为 mock uniform + shader 编译。
- 仍不是 per-output clamp 或 Texture2DArray flipbook。

## 56. V3.55 Shadow/MV ribbon custom texCoord

### 目标

- 让 shadow alpha clip 与 motion-vector pass 使用 ribbon `tilingMode:"custom"` 的 `texCoord`，不再回退到 Stretch UV。
- 参考 Unity `VFXConfigPlanarPrimitive.template.hlsl:73-74` 的 `uv.x = texCoord` 与 `VFXSubTarget.cs:281` 的 texCoord attribute load；只实现常量/float property，逐粒子表达式仍只在 color VS。

### 实现

- 新增可选 `RIBBONUV` section（id 16，16B/record）：`{program:u32, texCoord:f32, texCoordProperty:u32, reserved:u32}`；仅 `type:"ribbon"` 且 `tilingMode:"custom"` output 写入。
- `OutputProgram`/`AssetProgram` 增加 `ribbonTexCoord` 与 `ribbonTexCoordProperty`；runtime parser 校验 program、ribbon/custom tiling、float property 类型。
- shadow/MV VS 新增 `u_vfxRibbonUV`；`u_vfxGeometryParams.z == 2` 时按 `u_vfxGeometryParams.w` 选择 `vec2(texCoord, corner.y)` 或交换后的 `vec2(1-corner.y, texCoord)`；Stretch/RepeatPerSegment 保持原逻辑。
- runtime 在 shadow/MV draw 前解析 property 并上传 `u_vfxRibbonUV.x`；`ribbon_custom_uv.vfxb` 重烘焙以包含 `RIBBONUV`，其他资产字节不变。
- 静态 `vfx_shadow`/`vfx_motion_vectors` VS 定向重建（各 4 variants，0 failed）；未跑全量 shader pack。

### 验证

- `hbg_vfx_runtime_tests` **36/36（1055）**：`ribbon_custom_uv` shadow/MV 均断言 `u_vfxRibbonUV={0.25,0,0,0}`，并校验 `RIBBONUV` 解析字段。
- `hbg_vfx_compiler_tests` **39/39（921 带 shaderc；直接 797）**：检查 custom output 的 `ribbonTexCoord`/property 元数据。
- `hbg_vfx_tests` **104/104（38,548）**、GPU flipbook **2/2**、资产 **50**、CTest **174/VFX 118**。
- 未跑 full smoke；没有 shadow/MV custom UV 的 GPU 截图。

### Known limits

- shadow/MV 只支持 custom texCoord 的常量/float property；逐粒子 texCoord 表达式仍只在 color VS，二进制回退为常量 0。
- `RIBBONUV` 只服务 custom ribbon；flipbook/scaleAndBias 仍由 `UVTRANSFORM`/`FLIPBOOK` 负责。
- 没有 per-output clamp、Texture2DArray flipbook 或完整 ShaderGraph slot 节点。

## 57. V3.56 Inspector ribbon UV editing

### 目标

- 让 V3.32/V3.55 的 ribbon `tilingMode`、`swapUV`、`segments` 与 custom `texCoord` 可以在 Output Inspector 中查看和编辑，而不是只能手改 JSON。
- 参考 Unity `VFXConfigPlanarPrimitive.template.hlsl:73-74` 的 `uv.x = texCoord` 与 output shared settings 的 UV mode 字段；ribbon tiling 是本项目对 Unity planar/ribbon UV 的近似。

### 实现

- 新增 `Document::setOutputRibbonTiling`、`setOutputRibbonSwapUV`、`setOutputRibbonSegments`、`setOutputRibbonTexCoord`，均校验 output 为 `type:"ribbon"` 并支持 undo/redo。
- Tiling 写入 `stretch`/`repeatPerSegment`/`custom`；离开 `custom` 时删除 `texCoord`，回到 `custom` 默认常量 0。
- `segments` 限制在 `[2, 7]`；custom `texCoord` 只允许编辑常量，property/expression 保持只读并返回明确错误。
- Output Inspector 增加 `Ribbon tiling`、`Custom U`、`Swap ribbon UV`、`Ribbon segments` 控件；property/expression 显示为只读文本。
- 不改变 runtime、compiler、binary、asset 或 shader；无资产重烘焙。

### 验证

- `hbg_vfx_tests` **105/105（38,574）**：新增 ribbon output 编辑、非法 tiling/segment、property 只读、save/reload round-trip 测试。
- `src/app/vfx_editor_ui.cpp` 使用项目 include/define 单独编译通过；完整 `hbg_app` 未重链（并行构建占用 PDB）。
- compiler **39/39（921/797）**、runtime **36/36（1055）**、GPU flipbook **2/2**、资产 **50**、CTest **174/VFX 118** 未受本步影响。
- 未跑 full smoke。

### Known limits

- custom `texCoord` 的 float property/expression 仍不能在 Inspector 中改成常量；需要先手改 JSON。
- Ribbon tiling 是项目近似，不等同 Unity 的 planar primitive UV 生成。
- `segments` 变更会改变顶点数，但不自动重烘焙 canonical `.vfxb`；需要 Save/Compile。

## 58. V3.57 Output UV property binding

### 目标

- 让 Output Inspector 能在常量与 property 之间切换 `uvScale`/`uvBias`、`flipbookSize` 和 ribbon custom `texCoord`，不再把已有 property 当作只读文本。
- 参考 Unity output slots 支持 constant/property/expression 的用法；本步只开放匹配类型的 property，表达式仍只读。

### 实现

- 新增 `Document::setOutputUVScaleProperty`、`setOutputUVBiasProperty`、`setOutputFlipbookSizeProperty`、`setOutputRibbonTexCoordProperty`。
- Property 名称写入 JSON string；选择 `(constant)` 时写回当前常量并清空 property；property 必须分别是 vector2 或 float。
- 保持 mode 约束：scale/bias 需要 `scaleAndBias`，flipbook size 需要 `flipbook`，custom U 需要 ribbon `tilingMode:"custom"`。
- Inspector 增加 `UV scale source`、`UV bias source`、`Flipbook size source`、`Custom U source` 下拉框；只有 `(constant)` 时显示数值编辑。
- 表达式仍显示为只读；本步不改变 runtime/compiler/binary/asset/shader，无资产重烘焙。

### 验证

- `hbg_vfx_tests` **106/106（38,605）**：新增 scale/bias/flipbook size/custom U property 绑定、类型校验、save/reload round-trip 与清除 property 测试。
- `src/app/vfx_editor_ui.cpp` 使用项目 include/define 单独编译通过；完整 `hbg_app` 仍未重链（并行构建占用 PDB）。
- compiler **39/39（921/797）**、runtime **36/36（1055）**、GPU flipbook **2/2**、资产 **50**、CTest **174/VFX 118** 未受本步影响。
- 未跑 full smoke。

### Known limits

- 表达式不能通过 Inspector 替换为常量或 property；需要手改 JSON。
- 清除 property 时写回 parser 当前常量，若原资产从未保存常量则可能回到默认值。
- Property 选择只列出匹配类型，不自动创建 property。

## 59. V3.58 Flipbook motion blend v1

### 目标

- 对齐 Unity `UVMode.FlipbookMotionBlend`：在普通双帧 flipbook blend 上采样 motion vector map，分别偏移 previous/next frame 的 UV。
- 参考 `VFXCommonOutput.hlsl:3-17` 的 `GetFlipbookMotionVectors` 与 `VFXCommon.hlsl:742-751` 的 `SampleTexture(VFXUVData)`；v1 只接 color output，shadow/MV 仍使用 flipbook atlas alpha clip。

### 实现

- `UVMode` 增加 `FlipbookMotionBlend`；output JSON 增加 `motionVectorMap`（texture property）与 `motionVectorScale`（float 常量/float property）。
- 新增可选 `FLIPBOOKMOTION` section（id 17，16B/record）：`{program, motionVectorScale, motionVectorScaleProperty, reserved}`；仅 motion-blend output 写入。
- codegen 增加第二张 texture binding（stage 1，`s_vfxMotionMap`）与 `u_vfxMotionVectorParams`；fragment 按 Unity 公式采样 `v_uv + mvPrev * (-scale * blend)` 和 `v_uv2 + mvNext * (scale * (1-blend))`。
- `texIndex`/`texIndexBlend` 属性布局扩展到 motion-blend output；`FLIPBOOK` section 仍为该 output 写入，shadow/MV 走原 atlas 路径。
- 新增 `flipbook_motion_visual` fixture（51 个资产）；只烘焙该 `.vfxb`，不动其他资产。
- Inspector UV mode 增加 `Flipbook motion blend`，motion map/scale 目前只读显示。

### 验证

- `hbg_vfx_compiler_tests` **39/39（936 带 shaderc；直接 812）**：检查 motion blend enum、`s_vfxMotionMap`/`u_vfxMotionVectorParams`、stage 1 binding、texIndex/texIndexBlend layout。
- `hbg_vfx_runtime_tests` **36/36（1067）**：加载新 `.vfxb`，校验 motion-blend output、`motionVectorScaleProperty`、stage 1 fragment binding 与 `u_vfxMotionVectorParams.x=0.25`。
- `hbg_vfx_tests` **106/106（38,605）**；资产 **51**、CTest **174/VFX 118**；`vfxbake` 对新 fixture dxbc+spirv 成功。
- 未跑 full smoke/全量 asset check；没有 motion-blend GPU 截图。

### Known limits

- shadow/MV 不采样 motion map，仅使用 flipbook atlas；alpha clip 与 color motion blend 可能不同。
- motion map/scale 还不能在 Inspector 中编辑；map 缺失时回退白色纹理。
- 无 Texture2DArray layout、motion vector map 导入/压缩/streaming 或 GPU golden。
- 仍不是逐粒子 motion vector map 或 depth/MV pass 的完整 Unity 语义。

## 60. V3.59 Motion blend Inspector editing

### 目标

- 补齐 V3.58 的 authoring：Output Inspector 可编辑 `flipbookMotionBlend` 的 motion vector map 和 scale，而不是只读显示。
- 参考 Unity `VFXAbstractParticleOutput` 的 `motionVectorMap`/`motionVectorScale` output slots；本步只改 editor JSON，不改变 runtime/compiler/binary。

### 实现

- 新增 `Document::setOutputMotionVectorMap`、`setOutputMotionVectorScale`、`setOutputMotionVectorScaleProperty`，要求 `uvMode:"flipbookMotionBlend"`。
- Map 写入 texture property 名称或清空；scale 支持 float 常量和 float property，类型不匹配返回错误。
- Output Inspector 增加 `Motion vector map` texture 下拉框、`Motion vector scale source` property 下拉框和常量 `DragFloat`。
- 不改变 shader、binary、asset 或 runtime；无资产重烘焙。
- `setOutputUVMode` 切换到 motion blend 时清理旧 UV 字段，保持 JSON 可解析。

### 验证

- `hbg_vfx_tests` **107/107（38,627）**：新增 motion map/scale 编辑、类型校验、清除 property、save/reload round-trip 测试。
- `src/app/vfx_editor_ui.cpp` 使用项目 include/define 单独编译通过；完整 `hbg_app` 仍未重链（并行构建占用 PDB）。
- compiler **39/39（936/812）**、runtime **36/36（1067）**、资产 **51**、CTest **174/VFX 118** 未受本步影响。
- 未跑 full smoke。

### Known limits

- motion map 只接受 texture property，不支持直接文件路径或运行时 streaming。
- scale 表达式仍不能通过 Inspector 编辑；property 清理时写回当前常量。
- shadow/MV 仍不采样 motion map，仅 color output 使用。

## 61. V3.60 Motion blend shadow/MV alpha clip

### 目标

- 让 `flipbookMotionBlend` 的 alpha clip 与 color output 使用同一套 motion-map 双帧 UV，避免 shadow/MV silhouette 与可见颜色错位。
- 参考 Unity `VFXCommonOutput.hlsl:3-17` 的 `GetFlipbookMotionVectors` 和 `VFXCommon.hlsl:742-751` 的 `SampleTexture`：motion map 的 RG 解码为 `[-1,1]`，按 frame blend 分别偏移 previous/next UV。

### 实现

- `vfx_shadow.vs.sc`/`vfx_motion_vectors.vs.sc` 增加 `v_uv2`、`v_frameBlend` varying；motion blend 模式同时输出当前/下一帧 atlas UV，其他模式令 `v_uv2 = v_uv`。
- `vfx_shadow.fs.sc`/`vfx_motion_vectors.fs.sc` 增加 stage 1 `s_vfxMotionMap`、`u_vfxMotionVectorParams`、`u_vfxFlipbookParams`；`u_vfxFlipbookParams.w == 3` 时对双帧 alpha 做 motion-map 偏移并 mix，再执行 alpha clip。
- runtime 在 shadow/MV draw 中绑定 stage 1 motion texture（未配置时 white），上传 motion scale，并把 motion blend 的 `u_vfxFlipbookParams.w` 从 1 改为 3。
- 不修改 compiler/binary/asset；不重烘焙 `.vfxb`。仅重建 `vfx_shadow`/`vfx_motion_vectors` 的 DXBC/SPIR-V 共 8 个 variants。

### 验证

- `vfx_shadow`/`vfx_motion_vectors` 各 4 variants，DXBC+SPIR-V **8/8 compiled，0 failed**。
- `hbg_vfx_runtime_tests` **36/36（1,074）**：motion blend shadow 的 `u_vfxFlipbookParams.w=3`、motion scale=0.25、stage 1 texture = stage 0 texture fallback。
- `hbg_vfx_tests` **107/107（38,627）**、compiler **39/39（936/812）**、资产 **51**、CTest **174/VFX 118** 未变。
- 未跑 full smoke。

### Known limits

- 仅 alpha clip 使用 motion map；shadow 几何和 MV 位置仍由粒子历史决定。
- 非 motion blend 的 flipbook shadow/MV alpha 仍只采样当前帧，不做双帧 mix。
- 固定 shadow/MV shader 仍不支持逐粒子 UV 表达式。

## 62. V3.61 Output alpha threshold

### 目标

- 对齐 Unity `VFXAbstractParticleOutput.exposeAlphaThreshold`：透明 VFX output 的 shadow/MV alpha clip 阈值由 output 控制，而不是固定 `0.001`。
- 保持旧资产行为：未写 `alphaThreshold` 时仍使用 `0.001`，旧 `.vfxb` 字节不变。

### 实现

- `OutputDesc` 增加 `alphaThreshold`（0..1，默认 0.001）、`alphaThresholdSet`、`alphaThresholdProperty`；JSON 接受数值或 float property 名。
- 新增 optional `ALPHACLIP` binary section（id 18，12B/record `{program,threshold,property}`）；仅显式设置 threshold 的 output 写入。
- runtime `AssetProgram` 读取 threshold/property；shadow/MV 的 `u_vfxShadowParams.x`/`u_vfxMotionParams.x` 使用解析后的阈值，property 每帧从属性值读取。
- Editor 增加 `setOutputAlphaThreshold`/`setOutputAlphaThresholdProperty` 与 Output Inspector source/constant 控件。
- `flipbook_motion_visual` fixture 增加 `alphaThreshold:0.5` 并只重烘焙该 `.vfxb`；资产数仍 51。
- 未改 compiler shader、binary version 或 asset count；重新编译 `vfxbake`/tests。

### 验证

- `hbg_vfx_tests` **107/107（38,637）**：editor 阈值 set/clear、类型校验、save/reload；asset/editor 其他测试保持通过。
- compiler **39/39（939 带 shaderc；直接 815）**：motion blend output 的 `alphaThresholdSet`/`0.5` 元数据。
- runtime **36/36（1,079）**：motion blend shadow 的 `u_vfxShadowParams.x=0.5`，并保留 `u_vfxMotionVectorParams.x=0.25`。
- 独立 UI 单文件编译通过；`flipbook_visual.vfxb` 旧资产重烘焙 byte-identical（SHA-256 匹配）。
- 未跑 full smoke；未重烘焙其他资产。

### Known limits

- 仅 shadow/MV alpha clip 使用 threshold；color transparent output 仍不做 alpha clip。
- threshold property 字段类型只支持 float；不支持逐粒子表达式。
- 清除 property 时写回当前 parse 的常量（默认 0.001），不保留绑定前的旧常量。

## 63. 后续候选

- effect GPU instancing 后续：instance split、property/texture split、prefix-sum variable-size batch、独立 active→batch indirection 与 GPU cull compaction；V3.22 已补 color/MV fixed-size batch split，V3.23 已补 shadow total batch split。
- VFX 透明输出与场景 transparent DrawList 的进一步合并：V3.16 已完成 effect-level key，V3.24 已完成 active batch key，V3.25 已完成 depth-band 粒子近似；逐表面像素交错、pre-refraction/backface 合并仍待实现。
- 带 UNITY axis/angle/pivot 的 tight OBB bounds；V3.20 覆盖 camera-aware billboard AABB，V3.27 覆盖内置 mesh/ribbon AABB，但仍不是完整 OBB。
- 外部 mesh v2：多 primitive/submesh、材质槽、tangent/第二套 UV、skinning/morph target；V3.28 已支持单 OBJ/single primitive。多段 ribbon / 完整 strip MV：V3.29/V3.31 已支持 2–7 段 frame-history trail，V3.30 已支持 Stretch/PerSegment/swap UV；任意段数、真实 strip topology 与完整 strip MV 仍待实现；V3.32 已支持 output 级 Custom texCoord。
- UV/flipbook 后续：V3.32 已支持 output 级 Custom `texCoord`，V3.33 已支持 `uvScale`/`uvBias`，V3.34 已支持 atlas flipbook，V3.35 已支持 `texIndex` 与 Cycles/FrameRate player v1，V3.36 已支持 `texIndexBlend`/双采样帧混合，V3.37 已支持 Cycles row-column/start-end range 与 blend clamp，V3.38 已支持 FrameRate custom range，V3.39 已支持 Cycles/FrameRate random 速率，V3.40 已支持 OverLifetime/BySpeed/Custom curve 帧率，V3.41 已支持 random seed 输入，V3.42 已支持 Cycles custom curve remap，V3.43 已补 Inspector mode/curve 选择器，V3.44 已补字段可见性与模式值转换，V3.45 已补 mode 校验与 blend-aware clamp，V3.46 已让 shadow/MV alpha clip 消费 flipbook UV，V3.47 已补 flipbook GPU 像素验证，V3.48 已对齐 Cycles customCurve 的 Unity `RemapCurve` 累加语义，V3.49 已支持逐粒子 UV 表达式，V3.50 已补 Inspector curve preview/output flipbook blend 开关，V3.51 已补 Output Inspector UV mode/scale/bias/flipbook size 编辑，V3.52/V3.53 已补 curve pre/post wrap 元数据与 Inspector 编辑，V3.54 已让 shadow/MV 消费 scaleAndBias UV，V3.55 已让 shadow/MV 消费 ribbon custom texCoord，V3.56 已补 Inspector ribbon UV 编辑，V3.57 已补输出 UV property 绑定，V3.58 已补 flipbook motion blend v1，V3.59 已补 motion blend Inspector 编辑，V3.60 已补 motion blend shadow/MV alpha clip，V3.61 已补 output alpha threshold；完整 ShaderGraph slot 节点、shadow/MV 逐粒子 UV 表达式与真正 per-output clamp 仍待实现。
