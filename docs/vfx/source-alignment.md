# VFX 源码对齐清单

> 目的：每个实现任务都能追溯到原项目的行为/数据布局依据。
> 版本：当前 checkout（2026-11-20）。行号可能随上游变化，实现时用 `rg` 重新确认。
> 路径：
> - Unity 包：`E:\Learn\Graphics\Packages\com.unity.visualeffectgraph`
> - HDRP：`E:\Learn\Graphics\Packages\com.unity.render-pipelines.high-definition`
> - hdrp-bgfx：`E:\Learn\hdrp-bgfx`

---

## 1. 调度与输出

| 主题 | 原项目参考 | 行为 | 本项目落点 |
|---|---|---|---|
| 线程组大小 | `Editor/NewCompiler/VfxDispatch.cs:11-21` | `ThreadsPerGroup = 64`；capacity 向上对齐到整组 | `vfx/src/compiler/codegen.cpp`（`groupCount`）；所有 kernel `NUM_THREADS(64,1,1)` |
| quad 每实例粒子数 | `Editor/NewCompiler/Passes/VfxTemplateCodeGenerationPass.cs:12-15,554` | 每 draw instance 2048 粒子；`linearThreadIndex = (id >> 2) + instanceID * 2048` | `vfx/src/compiler/codegen.cpp`（output VS/FS + fillIndirect）；V1 偏差见 §5 |
| quad 顶点展开 | `Editor/ShaderGraph/Templates/VFXConfigPlanarPrimitive.template.hlsl:13-58` | `index = id/4`；UV 由 `id & 3`；offset = uv - 0.5 | `shaders/vfx/vfx_quad.vs.sc` |
| old fill indirect（quads） | `Shaders/VFXFillIndirectArgs.compute:58-70` | 索引绘制：`numIndices = count*6`；超过 16384 按 2048 分实例 | `vfx/src/compiler/codegen.cpp`（`fill_indirect` kernel；V1 非索引 6 顶点，见 §5） |
| output update 注册排序 | `Shaders/Temp/Templates/OutputUpdate.hlsl:14-33` | alive 才注册 `SortingKVP(key,index)`；V1.2.2 写 distance/custom key、KVP 与顺序 indirection | `vfx/src/compiler/codegen.cpp`（`makeOutputUpdateSource`） |
| output 顶点取粒子 | `Shaders/Temp/Templates/Output.hlsl:4-60`、`Editor/ShaderGraph/Templates/VFXConfigPlanarPrimitive.template.hlsl:13-58` | 通过 `RenderingDataBinding.GetRenderingIndex` 取 indirection | `vfx/src/compiler/codegen.cpp`（`makeOutputVertexSource`）+ `s_vfxIndirection` |
| 渲染计数/indirect | `Editor/NewCompiler/Data/RenderingData.cs:7-26,79-90`；`Editor/NewCompiler/Data/DescriptionWriter/RenderingDataDescriptionWriter.cs:54-96` | `RenderingData` 含 KVP counter/keys；`DrawIndirectionData` 含 counter + index buffer | `.vfxb` BUFFERS（9 条）+ 全局 `vfx.events`；runtime buffers |

## 2. 粒子数据、属性、生命周期

| 主题 | 原项目参考 | 行为 | 本项目落点 |
|---|---|---|---|
| attribute bucket 布局 | `Editor/GraphCommon/Compiler/AttributeSetLayout.cs:18-103` | 每个 group 一个 bucket；`offset/stride`；`GetBufferSize = lastOffset + capacity*lastSize`；capacity 按 64 对齐 | `vfx/src/compiler/attribute_layout.cpp`（`vfx::buildAttributeLayout`，单 group；V1.0b 默认含全部内置 + 自定义属性） |
| attribute 分组 | `Editor/NewCompiler/Passes/AttributeLayoutPass.cs:30-115` | 根据 task 读写亲和性分组；粒子 capacity 对齐 | V1 单 group；V1.1 可加亲和性分组（见 §5） |
| attribute 声明/读写 | `Editor/GraphCommon/Data/DescriptionWriter/AttributeDataDescriptionWriter.cs:6-43`；`Shaders/Temp/Data/AttributeBuffer.hlsl:8-29`；`Shaders/Temp/Data/ByteAddressBuffer.hlsl:9-120` | 生成 `VFX_ATTRIBUTE_DECLARE`；raw byte address 的 Load/Store，支持 1/2/3/4 分量 | `vfx/src/compiler/attribute_layout.cpp:242`（`generateAttributeShader`，`Load_*`/`Store_*` 等价）；`shaders/vfx/vfx_attributes.sc` |
| 每实例切片 | `Editor/NewCompiler/Data/DescriptionWriter/ParticleSystemDataDescriptionWriter.cs:61-82` | `particleBuffer.Init(attrBuffer, instanceIndex * attributeBufferSize, attributeBufferSize)`；deadList counter/copy/free 布局 | `vfx/src/runtime/runtime.cpp`（EffectImpl；V1 无实例切片） |
| dead list | `Shaders/Temp/Data/DeadListData.hlsl:6-31`；`Shaders/VFXCopyBuffer.compute:63-70` | `counter` 原子分配；`counterCopy` 上限；free list `size - index - 1`；计数器初值 `size` | `vfx/src/compiler/codegen.cpp`（dead_list_init kernel） |
| init 生命周期 | `Shaders/Temp/Templates/Init.hlsl:10-42` | 读 spawnCount/event list；`NewParticle`；写属性 | `vfx/src/compiler/codegen.cpp`（spawner/init kernel） |
| update 生命周期 | `Shaders/Temp/Templates/Update.hlsl:10-29` | 读 alive；处理 subtasks；写回；死亡 `DeleteParticle` | `vfx/src/compiler/codegen.cpp`（update kernel） |
| capacity/间接缓冲名 | `Editor/Data/VFXDataParticle.cs:224-247` | `indirectBuffer`/`sortedIndirectBuffer`；默认 capacity 128 | `.vfxb` system 字段 |
| deadList/AABB buffer desc | `Editor/Data/VFXDataParticle.cs:898-900,729-743` | deadList `capacity+2, stride 4`；AABB `stride 24` | `vfx/src/runtime/runtime.cpp`（buffer 创建/reset） |
| 排序缓冲 | `Editor/Data/VFXDataParticle.cs:1185-1206,1489` | `VFXSortBufferA/B`、`VFXScratchSortBuffer`；KVP stride 8 | V1.2.2 `.vfxb` renderKVP（kind 7）+ sortScratch（kind 8）+ indirection；KVP/sortScratch 在 bgfx 适配层用 StorageVertex |
| instancing 缓冲 | `Editor/Data/VFXDataParticle.cs:1505-1509` | instance indirection/prefix sum（V1 不做） | V2+ |

## 3. 事件、排序、前缀和

| 主题 | 原项目参考 | 行为 | 本项目落点 |
|---|---|---|---|
| CPU 事件列表 | `Shaders/Temp/Data/EventListData.hlsl:8-35` | events prefix sum + spawn count prefix sum；二分查找属性索引 | V1.2.4 `Effect::sendEvent` pending queue + `vfx.cpu.events` staging；`event_cpu_upload` 复制到全局 event buffer 后统一 prefix/init |
| GPU 事件列表 | `Shaders/Temp/Data/EventListData.hlsl:37-84` | `elementCount`/`totalCount`/`indexBuffer` 原子 append；`baseEventCount` | V1.2.3 `makeUpdateSource` append；`makeEventInitSource` 读 frameCount/prefix；全局 `vfx.events` |
| 事件生产者 | `Editor/NewCompiler/Builder/GpuEventBuilder.cs`；`ParticleSystemBuilder.cs:565-580` | `AppendEvents(eventCount, particleIndex)`；`baseEventCount` 用于 particleId | `vfx/src/compiler/codegen.cpp`（`makeUpdateSource` 的 auto-death/trigger_event append）；`CompiledEventLink` |
| sort KVP | `Shaders/Sort.compute:65-120` | `{float key; uint value;}`；key 相等按 value 升序；bitonic + merge | V1.2.2 `makeSortBitonicSource`/`makeSortMergeSource`；distance/custom key、ascending/descending、tie-break |
| bitonic kernel 尺寸 | `Shaders/Sort.compute:1-17` | 128/1024/2048/4096 + merge；不同线程数变体 | V1 先覆盖 128/1024/2048/4096；更大走 merge |
| prefix sum | `Shaders/VFXPrefixSum.compute:27-143` | Sklansky；1024/128 两种线程数；instancing 支持 | `makeEventPrefixSource`（128 threads，单 effect，每 link 一个 frameCount/prefix）；V1 不做 instancing |
| fill indirect args | `Shaders/VFXFillIndirectArgs.compute:31-120` | 每元素一个 uint 计数；quads/points/lines/meshes 分支 | `vfx/src/compiler/codegen.cpp`（fill_indirect kernel） |
| copy/zero/init dead list | `Shaders/VFXCopyBuffer.compute:40-86` | copy dword、zero init、dead list 初始化、bounds 初始化 | `vfx/src/runtime/runtime.cpp`（reset clear；deadListInit kernel） |
| 引擎内置 shader 绑定 | `Editor/Inspector/VFXManagerEditor.cs:43-47,184-188` | VFXManager 持有 Indirect/Copy/PrefixSum/Sort/StripUpdate compute | 适配层不再走 VFXManager；由 VFX runtime 直接持有 program |

## 4. 编译、资产、SRP

| 主题 | 原项目参考 | 行为 | 本项目落点 |
|---|---|---|---|
| 资产编译入口 | `Editor/Models/VFXGraph.cs:156-206`；`Editor/NewCompiler/VfxGraphCompiler.cs:30-48` | 引擎 importer 回调 `OnCompileResource` → graph 编译 → `VisualEffectAssetDesc`；编译 pass 顺序为 Output/AttributeLayout/DataLayout/... | `vfx/src/core/asset_json.cpp`（JSON → `vfx::Graph`）；`vfx/src/compiler/{codegen,compiler,binary}.cpp`（layout → kernel → shaderc → `.vfxb`）；`vfxbake` CLI 已实现 |
| 表达式 DAG/类型/折叠 | `VFXExpressionGraph.cs:59-113`；`VFXExpressionAbstract.cs:389-510`；`VFXExpressionMath.cs:9-604`；`VFXExpressionRandom.cs:38-104`；`VFXExpressionNoise.cs:9-203`；`VFXExpressionSampleCurve.cs:9-33` | 表达式图归约、逐通道运算、常量折叠、`Rand(attributes.seed)`/`SampleCurve`/noise codegen；类型含 float/floatN/int/uint/bool | `vfx/src/compiler/expression.cpp`（`compileExpression`/折叠/DAG 检测）；`vfx/include/vfx/expression.h`；parser 在 `asset_json.cpp:189-258` 校验；V1.0b.3 只生成宏表达式 |
| shader 创建 | `Editor/Models/VFXGraph.cs:1529-1535` | `ShaderUtil.CreateComputeShaderAsset/CreateShaderAsset` | `vfx/src/compiler/compiler.cpp` 调 `shaderc` 生成 dxbc/spirv blob；同源缓存；失败带 shaderc 输出 |
| 新编译器 Pass 顺序 | `Editor/NewCompiler/VfxGraphCompiler.cs:33-48` | Output/AttributeLayout/DataLayout/ParticleSystem/Spawner/BufferConversion/SystemTaskBindings/CodeGen/Lowering/Instancing | `vfx/src/compiler/codegen.cpp`（V1.0b.5 裁剪：layout→program、buffer；V1.2.2 sort、V1.2.3 GPU event、V1.2.4 CPU event、V1.3.1 parse 阶段 subgraph flatten、V1.3.2 custom HLSL、V1.4.1 lit、V1.4.2 soft particles）；`vfx/src/compiler/binary.cpp` 序列化 binary v6 |
| SRP 抽象 | `Editor/Core/VFXSRPBinder.cs:12-42` | 每 SRP 提供模板/兼容性/材质设置 | `vfx` 的 `ShadingProvider` + hdrp-bgfx shading pack |
| ShaderGraph VFX target | `Editor/ShaderGraph/VFXSubTarget.cs`（按需复核） | VFX 专用 target/pragma/keyword | 不复用；直接生成 `.sc` + lighting pack |
| 默认 shader 模板 | `Shaders/Temp/Templates/*.hlsl`、`Shaders/Temp/Data/*.hlsl` | init/update/output/fill 的模板化入口 | `shaders/vfx/*.sc` 重写 |
| Lit 输出参考 | `Editor/ShaderGraph/Templates/VFXConfig*.template.hlsl`；HDRP lit pass | surface/varying/lighting 组合 | hdrp-bgfx `shaders/lighting/light_loop.sc` |

## 5. 计划中的偏差（必须保留在 checklist）

| ID | 偏差 | 原项目 | 本项目 V1 | 原因 / 关闭条件 |
|---|---|---|---|---|
| D1 | quad 绘制拓扑 | 索引绘制 6 index/quad（`VFXFillIndirectArgs.compute:60-68`） | 非索引 **6 顶点/粒子**（`vertexID / 6`，无 index buffer） | V0 确认 4 顶点非索引无法组成两个三角形；6 顶点与原 6 index 语义等价。bgfx `submitIndirect` 无 16-bit index 限制；减少 index buffer |
| D2 | indirect 分块 | quads >16384 才按 2048 分实例 | V3.11 起 output draw 固定按 2048 粒子/instance 分块，保留非索引 6 顶点；`numVertices = 6*min(count,2048)`、`numInstances=ceil(count/2048)` | V0 已用单 draw 验证；V3.11 已关闭大粒子数分块，Unity 的 indexed/instance-split 语义仍见 D1/D5 |
| D3 | attribute 分组 | 读写亲和性分组（`AttributeLayoutPass.cs:30-115`） | V1 单 group（顺序 offset）；V1.0b 默认布局含全部内置属性 + 顶层自定义属性 | 先保证正确性；V1.1 若 profiling 显示 bucket 收益明显再加；后续按 block 读写集合收窄 |
| D4 | fill indirect | 引擎 VFXManager 用 `VFXFillIndirectArgs.compute` + CPU draw desc（`VFXManagerEditor.cs:184`） | runtime 直接生成 args（简化 kernel） | 自有 runtime 无 Unity 引擎的 draw desc 结构；V1 只需 quad |
| D5 | effect instancing | 多实例共享仿真 + instance split（`VFXDataParticle.cs:1505-1509`） | 每 effect 独立 buffer | 降低 V1 复杂度；V2+ 再加 |
| D6 | 自动 bounds | GPU AABB + readback | 手动 bounds + 编译期 spawner bounds | V1 不做 readback；后续加 GPU AABB |
| D7 | 自定义 HLSL | Unity 允许较完整 HLSL/子图 | 受限 `.sc` 语句片段；`VFX_ATTR`/`VFX_SET_ATTR`/`VFX_PROP` 宏；不可声明 buffer/uniform/texture | 保证双后端可编译与可移植性 |
| D8 | 渲染 pass 排序 | VFX 透明与场景透明物体统一排序 | VFX 输出 pass 位于 `Forward Transparent` 之前，透明 mesh 不与粒子逐对象交错 | V1 先保证顺序稳定；V3.16 已实现 opt-in effect-level 深度键；完整逐粒子/indirect batch 插入仍需后续 |
| D9 | random seed 状态 | `Rand(attributes.seed)` 每求值推进粒子 seed（`VFXCommon.hlsl:465`） | V1.0b.3 固定 seed 的确定性 `VFX_RAND`；暂不推进 seed | V1.0b.5 仍使用固定 seed 的确定性 code；seed 推进/每节点 hash 留到 V1.1 生成器完善时关闭 |
| D10 | 粒子质量 | Drag/Force/Turbulence 使用 `mass` 属性并除以 mass | V1.1.2 固定 `mass=1.0`；没有 mass 属性/Set Mass | 避免为未使用的属性扩大全部 asset layout；增加 mass block 后关闭 |
| D11 | Turbulence 噪声 | `VFXNoise.hlsl` 的 Value/Perlin/Cellular curl + float cell hash；`FieldTransform` 变换 | 仅 Value curl；整数 Wang cell hash；无 FieldTransform；`scroll` 为扩展的 field 时间偏移 | 原 float hash 在 CPU/GPU 乘加重排下会超过 1e-3；整数 hash 保证双后端确定性。后续需要时再补 Perlin/Cellular/FieldTransform |
| D12 | Force space | Unity 力向量在 system 空间求值（没有显式 space slot） | 保留 `space` 字段但当前忽略，统一按 system 空间处理 | 避免在 compute 阶段引入未上传的 local→world 矩阵；后续加入 world transform 时关闭 |
| D13 | 碰撞半径/事件/阈值 | `CollisionBase` 支持 radiusMode/FromSize/Custom、BounceSpeedThreshold、LifetimeLoss、roughSurface、碰撞事件；sphere 支持 TSphere transform/椭球 | 当前 schema 只提供 normal/distance 或 center/radius、mode/restitution/friction；粒子半径 0；不写碰撞事件；sphere 固定为 system 空间球 | 先完成 CPU/GPU 一致的解析平面/球和三种响应；后续增加 radius/事件/transform 字段时关闭 |
| D14 | Over-life 组合/采样模式 | `ColorOverLife` 默认 ColorAndAlpha + Multiply，支持 Color/Alpha composition；`AttributeFromCurve` 支持 OverLife/BySpeed/Random/Custom 与 composition | `color_over_life`/`alpha_over_life`/`size_over_life` 固定按 `age/lifetime` 覆盖 RGB/alpha/size；无 composition、BySpeed/Random/Custom | 保持 schema、CPU reference 与 GPU 三处语义一致；后续扩展 block 字段时关闭 |
| D15 | Curve/Gradient LUT 格式 | Unity 使用 baked texture + curve metadata（128 宽）、wrap mode 和可选随机/按速度采样 | 每条 property 256×1 RGBA16F，运行时按类型打包 256×N，双线性/clamp；不支持 wrap mode/元数据 | 简化确定性、绑定和 CPU reference；后续需要时扩展 LUT 头和采样模式 |
| D16 | GPU event payload | Unity event list 只存 source index，consumer 按 source attribute buffer 读取 | V1.2.3 在 emit 时复制最多 4 个属性到 vec4 slots；index 仍保留 | 解耦 producer/consumer 属性布局，代价是 uint/int/bool 走 float 精度；后续可改回 source-index 绑定 |
| D17 | GPU event 范围 | Unity 支持 instancing prefix sum 与多层事件图 | V1.2.3 单 effect、单层 producer→consumer、receiver 不能有 CPU spawner、总 event buffer ≤64 KiB | V1 先保证正确性/双后端；V1.3 子图/事件链和分块后关闭 |
| D18 | event 诊断 | Unity/后续 `vfx_events` 统计精确事件数 | V1.2.3/4 `Diagnostics::eventCount` 为事件链数；精确 `frameCount/totalCount/dropped` 在 event buffer，reference 读回 | V1.4.4 帧诊断暴露 `vfx_events`（事件链数）；精确计数仍走 reference readback，默认帧循环不读回以避免 GPU stall（V2 异步计数环） |
| D19 | CPU event 属性/上限 | Unity 支持 event attribute 集合/多 spawner | V1.2.4 每 receive 一个 payload（≤4 属性），缺省值取 consumer 属性默认，类型不兼容拒绝；容量 = receiver 64 对齐 capacity，超出记 dropped | V1 保持单层/单 payload；V1.3+ 扩展属性集/多事件 |
| D20 | 粒子 motion vector | Unity 由 output feature 控制，输出更新保存上一帧 element-to-VFX 变换；支持 flipbook/逐顶点 MV | V3.0 每个 output 在 `FrameSettings::MotionVectors` 开启时写入场景 MV buffer；codegen 在 init/update 维护 `oldPosition` 作为上一帧位置，输出用其重建 previous clip；V3.2 增加 per-output `generateMotionVector` gate；仍无 flipbook/逐顶点/soft-particle 边缘裁剪 | 先以同一 `.vfxb` v6 结构接入 TAA/motion blur（需重烘焙 checked-in binary）；后续增加 effect transform 历史与 alpha 设置时关闭 |

## 6. HDRP 对齐

| 主题 | 参考 | 行为 | 本项目落点 |
|---|---|---|---|
| VFX camera 准备 | `Runtime/RenderPipeline/HDRenderPipeline.cs:1706-1711` | `VFXManager.PrepareCamera` | 适配层 `FrameContext`（view/proj/camera） |
| 体积雾 CB | `Runtime/RenderPipeline/HDRenderPipeline.cs:3044` | `PrepareAndPushVolumetricCBufferForVFXUpdate` | M16.3 v1 用 effect bounds → local fog，不写 VFX volumetric CB；逐粒子 V2+ |
| VFX 渲染命令 | `Runtime/RenderPipeline/HDRenderPipeline.cs:3049-3054` | `VFXManager.ProcessCameraCommand` | `VfxRenderer::encodeSimulation/encodeOutput` + RenderGraph |
| camera buffers | `Runtime/RenderPipeline/HDRenderPipeline.RenderGraph.cs:1932-1970,2050-2100` | 按需绑定 depth/normal/color | V1 输出 pass 显式 `readTexture(depth)`；color 作为 attachment |
| VFX fog voxelization | `Runtime/Lighting/VolumetricLighting/HDRenderPipeline.VolumetricLighting.cs:765,1141-1204` | `s_VolumetricFogVFXName` pass | M16.3 v1 复用 local fog/VBuffer，不做 HDRP 逐粒子 raster voxelization |
| 透明门控 | `Runtime/RenderPipeline/Settings/FrameSettings.cs:107,137-138` | `TransparentObjects = 3` | hdrp-bgfx `src/render/pipeline/frame_settings.h:60` 同 bit |

## 7. hdrp-bgfx 对齐

| 主题 | 参考 | 行为 | 本项目落点 |
|---|---|---|---|
| storage buffer 绑定 | `src/gfx/encoder.h:49-52`；`src/gfx/encoder.cpp:241-274` | `bgfx::setBuffer`；offset 256B 对齐；stage < 16 | runtime buffer bind；按 baseIndex 而非 offset 切片 |
| indirect submit | `src/gfx/encoder.h:53-54`；`src/gfx/encoder.cpp:282-297` | `bgfx::submit(view, program, IndirectBufferHandle, start, num)` | `CommandSink::drawIndirect` |
| compute dispatch | `src/gfx/encoder.h:55-58`；`src/gfx/encoder.cpp:299-324` | `dispatch`/`dispatchIndirect` | `CommandSink::dispatch` |
| indirect 32B | `src/gfx/buffer.cpp:132-138,192-196` | `BGFX_CONFIG_DRAW_INDIRECT_STRIDE = 32`；`createIndirectBuffer(count)` | `.vfxb` args 写入 8×uint |
| storage 类型 | `src/gfx/buffer.h` `BufferType::Storage/StorageVertex/Indirect` | `StorageVertex` 可被 VS/CS 读 | attribute buffer 用 `StorageVertex` |
| Backend 接口 | `docs/vfx/backend-api.md:28-182`；`src/gfx/resource_manager.h`；`src/gfx/encoder.h:49-58` | opaque handle；VFX 库不出现 bgfx/hbg 类型 | `vfx/include/vfx/device.h`、`command_sink.h`、`shading.h` |
| Backend 适配 | `src/gfx/resource_manager.h:37-260`；`src/gfx/encoder.h:30-61`；`src/render/vfx/vfx_spike.cpp:648-655` | buffer/texture/program/uniform 创建；encoder 绑定；dummy 6 顶点 | `src/render/vfx/hbg_vfx_backend.{h,cpp}`（`hbg_vfx_adapter`） |
| Mock/资源测试 | `tests/render/test_render_graph.cpp` | doctest + 资源生命周期 | `vfx/tests/support/mock_backend.h`、`vfx/tests/test_vfx_backend.cpp`、`vfx/tests/test_vfx_hbg_backend.cpp` |
| 编译器/二进制测试 | `tests/render/test_render_graph.cpp`（doctest 模式） | kernel plan、section 布局、确定性、`--check` | `vfx/tests/test_vfx_compiler.cpp`、`vfx/tests/assets/minimal_unlit.vfxb` |
| RenderGraph buffer | `src/render/graph/render_graph.h:85-91,120-121` | `readBuffer/writeBuffer`、compute/raster pass、`allowCulling` | 适配层 pass 声明（V1.0b.7 接线） |
| 前向 pass | `src/render/passes/forward_renderer.cpp:4828-4880` | color attachment + depth read/attachment + light/shadow 绑定 | VFX 输出 pass 复用同一资源 |
| 帧顺序（forward） | `src/render/passes/forward_renderer.cpp:4670-4682` | Sky → Contact → BakedGI → Forward Opaque → Transparent | 仿真插在 Sky 前/后、输出插在 Opaque 与 Transparent 之间 |
| 帧顺序（deferred） | `src/render/passes/forward_renderer.cpp:4731-4756` | Sky/Decal/GBuffer/Contact/Lighting/SSR → ForwardOnly → Transparent | 输出插在 Deferred Lighting 后、ForwardOnly/Transparent 前 |
| compute pass 范例 | `src/render/passes/forward_renderer.cpp:3273-3500,3551` | `addComputePass` + `setStorageBuffer` + `dispatch` | VFX 仿真 pass 模板 |
| 光照循环 | `shaders/lighting/light_loop.sc:339` | `hbgEvaluateLightLoop(SurfaceData, viewWS, worldPosition, ...)` | VFX Lit FS 直接调用 |
| SurfaceData | `shaders/material/surface_data_types.sc:6` | baseColor/alpha/metallic/roughness/normal 等 | VFX Lit FS 填充 |
| 前向光照 stage | `src/render/passes/forward_renderer.cpp:6270-6310`；`shaders/lighting/shadows.sc:7-18`；`shaders/lighting/environment.sc:6-7` | 0-4 material；5 light data；6 directional shadow；7 light list；8 shadow context；9 punctual；10 environment；11 contact；12/13 point/area depth；14 probe maps；15 cookie atlas | VFX Lit 复用光照资源；VFX 变体关闭 point/area sampler，12/13 留给 attribute/indirection buffer |
| shader 后端 | `tools/shader_build.py:49-51` | dxbc `s_5_0`；spirv | `vfx/src/compiler/compiler.cpp` 调同一 shaderc 参数；`vfxbake` 入口 |
| 绑定上限 | `build/vs2022/_deps/bgfx-src/src/config.h:498-500`；`src/bgfx_p.h:211` | 16 samplers / 16 compute bindings | 绑定预算表 |
| 场景 sidecar | `src/asset/scene_loader.cpp:1316-1345,1479-1488` | `.hdrp.json` 解析/加载 | 新增 `"vfx"` 数组 |
| 测试模式 | `tests/render/test_contact_shadow.cpp` | doctest + 参数/资源测试 | `vfx/tests/`；adapter `vfx/tests/test_vfx_hbg_backend.cpp` |

**额外约束（V0/V1 都必须遵守）**：D3D11 的 texture/buffer SRV 共用 `m_textureStage.m_srv[stage]`（`build/vs2022/_deps/bgfx-src/src/renderer_d3d11.cpp:8018-8108`），所以同一 draw/dispatch 内 **buffer stage 与 texture stage 不能重叠**。V0 分配见 `architecture.md` §4.4：compute buffer 0–8 / texture 9–15；raster attributes/indirection buffer 12–13 + shadow context 8，texture 0–7/9–11/14–15。VFX lit 变体必须**不定义** `HBG_SHADOW_POINT_SAMPLER`/`HBG_SHADOW_AREA_SAMPLER`，否则 point/area shadow sampler 会占用 12/13。

**V0 额外发现**：D3D11 的 bgfx draw 路径只有在 `streamMask != 0` 时才提交；`submitIndirect` 仅提供 args、不提供 vertex stream 时不会产生 draw。VFX 输出必须绑定一个 dummy vertex buffer（V0 用 6 顶点）或等价的非空 stream。`startVertex/startInstance` 在 V0 args 中固定为 0；后续若使用非零值，需要单独截图验证。

## 8. Runtime 对齐（V1.0b.6）

| 主题 | 原项目参考 | 行为 | 本项目落点 |
|---|---|---|---|
| `.vfxb` 读取 | 编辑器 description writer / buffer desc | 校验 magic/version/hash/section/双后端，按 backend 选 blob | `vfx/src/runtime/runtime_asset.cpp:472` |
| effect 资源 | `ParticleSystemDataDescriptionWriter.cs:61-82` | 每 effect 独立 attribute/deadList/indirection/renderCount/spawnCount/indirect/bounds/renderKVP/sortScratch buffer | `vfx/src/runtime/runtime.cpp` |
| dead list 初始化 | `Shaders/Temp/Data/DeadListData.hlsl:6-31` | 初始化 counter=capacity、free list 逆序；reset 时重新 dispatch | generated `dead_list_init`; `runtime.cpp:781` |
| 常量/Burst spawn | `Shaders/Temp/Templates/Init.hlsl:10-42`；`VFXSpawnerState` 行为；`VFXSpawnerConstantRate.cs`/`VFXSpawnerBurst.cs` | double 累积 rate + 单次/周期 Burst（period/repeat、同帧合并、1e-6 边界），GPU spawner 写 spawnCount；CPU reference 同步语义 | `runtime.cpp` `burstOccurrences`/`update`；`reference.cpp` `updateSpawner` |
| 力场 | `Gravity.cs:39-45`；`Drag.cs:50-64`；`Force.cs:61-67`；`ForceHelper.cs:32-40`；`Turbulence.cs:67-78`；`VFXNoise.hlsl:44-76` | Gravity/Drag（含 useSize）/Force（absolute/relative）/Attractor/Turbulence；`mass=1`；Turbulence 默认 Relative、Value curl noise、scroll=VFX_TIME 偏移；CPU reference 与 GPU 相同顺序和参数 | `codegen.cpp` `compileUpdateBlock`；`cpu_reference.cpp` `applyUpdateBlock`；`tests/assets/forces_1024.vfx.json` | 
| 碰撞 | `CollisionPlane.cs:34-56`；`CollisionSphere.cs:55-159`；`CollisionBase.cs:214-269` | 平面 signed distance / 球射线求交；inside 投影到表面；bounce/friction；kill/bounce/stick | `codegen.cpp` `compileUpdateBlock`/`makeCollisionResponseCode`；`cpu_reference.cpp` `intersectPlane`/`intersectSphere`；`tests/assets/collision_1024.vfx.json` |
| simulation 顺序 | `Init.hlsl`/`Update.hlsl`/`OutputUpdate.hlsl`/`RenderingData` | spawner→init→update→outputUpdate→fillIndirect，reset 时加 deadListInit | `runtime.cpp:781` |
| output | `Output.hlsl:4-60`；`VFXConfigPlanarPrimitive.template.hlsl:13-58` | 绑定 attribute/indirection/texture，按 output blend 状态 indirect draw | `runtime.cpp:861` |
| local transform | Unity local-space system | output VS `u_vfx_world`；local 用 effect transform，world 用 identity | `codegen.cpp:1059,1086` |
| Curve/Gradient | `ColorOverLife.cs:93`；`AttributeFromCurve.cs:332-358`；`SampleCurve.cs:7-27`；`SampleGradient.cs:7-27`；`VFXCommon.hlsl:536-558` | 每个 property 256×1 RGBA16F LUT；同类型打包 `256×N`；compute stage 9/10 双线性采样；over-life 按 `age/lifetime` | `binary.cpp:265-296`；`codegen.cpp:186/195,415,1196,1251`；`runtime.cpp:778,931-997`；`cpu_reference.cpp:526-605` |
| 资源生命周期 | `VFXDataParticle.cs` buffer 创建/释放 | destroyEffect 释放 effect 自建 buffer/program/texture；外部 texture 不释放 | `runtime.cpp` `releaseResources` |


## 9. VFX 集成（V1.0b.7）

| 主题 | 原项目参考 | 行为 | 本项目落点 |
|---|---|---|---|
| VFX 实例 sidecar | HDRP `HDRenderPipeline.RenderGraph.cs:1932-1970,2050-2100`；VFX camera buffer 绑定 | `.hdrp.json` `vfx` 数组 -> scene instances；asset 相对 sidecar 解析 | `src/asset/scene_loader.cpp:610,697,1621`；`src/render/scene/render_scene.h:48` |
| 仿真插入点 | HDRP VFX camera buffer / render graph | sky 后、opaque 前 compute；`allowCulling(false)` | `src/render/passes/forward_renderer.cpp:4834,4912` |
| 输出插入点 | HDRP VFX 透明输出 | opaque 与 transparent 之间；color/depth attachment | `src/render/passes/forward_renderer.cpp:4846,4931` |
| 设置/CLI | Pipeline settings | `supportVFX` 默认 false；`--vfx/--vfx-test/--no-vfx` | `src/render/pipeline/pipeline_settings.{h,cpp}`；`src/app/backend.cpp:666` |
| 诊断 | HDRP frame diagnostics | vfx effects/systems/particles/draws/dispatches | `src/render/passes/forward_renderer.h:142`；`src/app/render_test.cpp:124` |
| 示例 | VFX Graph output | camera-only scene + minimal_unlit | `vfx/tests/assets/vfx_scene.gltf`、`vfx_scene.hdrp.json` |

## 10. VFX reference/golden（V1.0b.8）

| 主题 | 原项目参考 | 行为 | 本项目落点 |
|---|---|---|---|
| dead list 分配/回收 | `Shaders/Temp/Data/DeadListData.hlsl:20-38`；`VFXCopyBuffer.compute:63-70` | counter/counterCopy/free list 语义；1024 粒子单次 burst 后 counter=0 | `vfx/src/reference/cpu_reference.cpp`；`src/render/vfx/vfx_reference.cpp` |
| init/update CPU 对照 | `Shaders/Temp/Templates/Init.hlsl:10-42`、`Update.hlsl:10-29` | 复用 Wang hash、block seed、position/velocity/age 公式；固定 seed/dt/帧数 | `vfx/include/vfx/reference.h` |
| GPU readback | Unity `VFXManager`/buffer readback 仅用于工具/测试 | `bgfx::read` attributes/deadList/indirection/renderCount/renderKVP/sortScratch/indirect；sorted order 与 CPU KVP sort 对照；不进入交互循环 | `src/render/vfx/vfx_reference.cpp` |
| golden | 固定相机/种子/帧数截图 | 基础场景 D3D11/Vulkan 640×360、3 帧、逐字节 0-diff；V1.1.5 feature golden 为 640×360、90/30/30/300 帧、每后端 golden（forces 跨后端最大 1 LSB） | `vfx/tests/golden/vfx_scene.png`、`vfx/tests/golden/vfx_{bursts,forces,collision,curves}_*.png`、`vfx/tests/run_vfx_golden.cmake` |
| 资产名 roundtrip | description writer name | header `assetNameOffset` 指回 strings；兼容旧 0 值 | `vfx/src/compiler/binary.cpp`、`vfx/src/runtime/runtime_asset.cpp` |

## 11. 实现时必须重新确认的源码点

- `HDRenderPipeline.RenderGraph.cs` 中 VFX camera buffer 的绑定时机（与我们的 output pass 前后关系）。
- `Sort.compute` 的 merge pass uniform 与 dispatch 组合（V1.2 迁移时逐段对照）。
- `VFXPrefixSum.compute` 的 instancing 宏（V1 先单实例，V1.2 事件多 system 时复核）。
- `VFXConfigPlanarPrimitive.template.hlsl` 的 `ShouldCullElement` / indirection 索引规则（输出 VS 必须一致）。
- `forward_renderer.cpp` 的 `bindShadowImsParams`/`bindShadowMomentSat` stage（Lit 可选路径）。
- `config/uniforms/*.idl` 的生成命名/前缀规则（新增 `vfx.idl` 时）。

## 12. V1.3.3 diagnostics / reload

| Topic | Unity reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Error reporting | `Editor/Models/VFXErrorManager.cs:20-49,68-82,120-145` | Compilation/invalidation reporters collect `ReportError(model,type,error,description)`; compile reporter is cleared/refreshed after compilation. | `vfx::ParseError{path,message,source,line,column,location}` + `formatParseError`; JSON path locator and HLSL line/column in `vfx/src/core/asset_json.cpp` / `custom_hlsl.cpp`. |
| Compile error refresh | `Editor/Models/VFXGraph.cs:156-197,1447-1457` | `OnCompileResource` refreshes compilation report; `Compile()` runs compiler then `errorManager.GenerateErrors()`. | `compileGraph(json, options, sourceName)` fills `CompileResult.errors`; codegen `path: message` errors are annotated with JSON line/column. |
| Hot reload | `Editor/Models/VFXGraph.cs:1664-1674` | `CompileAndUpdateAsset` clears preview assets, recompiles, then replaces `VisualEffectAssetDesc`. | `Runtime::reloadEffect` creates a replacement effect first and destroys the old effect only on success; V1 is destroy/recreate, not incremental graph reload. |
| Asset lifetime | Unity importer owns `VisualEffectAsset`; material resync after compile (`VFXGraph.cs:1685`). | `Runtime::pruneAssets` drops assets no longer referenced by any effect; caller `shared_ptr` remains valid; diagnostics are recomputed. |

## 13. V1.3.4 subgraph/custom HLSL acceptance

| Topic | Unity reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Subgraph flatten | `Editor/Models/Blocks/VFXSubgraphBlock.cs:135-168,196-216` | RecreateCopy copies nested blocks; PatchInputExpressions recursively substitutes inputs and nested subgraph calls. | `vfx/src/core/subgraph.cpp` flattens pure-function outputs and init/update block subgraphs before codegen; `subgraph_visual` combines a pure function (`Tint`) and a block subgraph (`SeedParticles`). |
| Subgraph inputs/outputs | `Editor/Models/Operators/VFXSubgraphOperator.cs:14-34,214-227` | TransferExpressionToParameters and input/output properties remap call arguments to subgraph inputs and select outputs. | `asset_json.cpp` parses `{"op":"subgraph"}` and `{"type":"subgraph"}`; `subgraph_visual` uses input substitution plus nested pure-function call; declarations/nesting/cycles are covered by `test_vfx_asset_json.cpp`. |
| Custom HLSL | `Editor/Models/Blocks/Implementations/HLSL/CustomHLSL.cs:11-42,389-447` | Validates void/VFXAttributes/input shape; BuildSource initializes attributes, invokes the function, and writes declared attributes back. | `vfx/src/core/custom_hlsl.cpp` validates `code`/`reads`/`writes`, injects `VFX_ATTR`/`VFX_SET_ATTR`/`VFX_PROP`; `custom_hlsl_visual` writes color/alpha/size from position and bakes dxbc+spirv. |
| Dual-backend golden | Fixed camera/seed/frame screenshots | D3D11/Vulkan renders are compared byte-for-byte per backend. | `vfx/tests/golden/vfx_subgraph_{d3d11,vulkan}.png` and `vfx/tests/golden/vfx_custom_hlsl_{d3d11,vulkan}.png`; both pairs are currently identical. |
| Asset check | Unity importer/reimport keeps baked asset consistent | Recompile all checked-in graphs and compare binary byte-for-byte. | `vfxbake --check vfx/tests/assets` covers 21 assets at V1.3.4, 22 after the V1.4.1 lit fixture, 24 after the V1.4.2 soft fixtures, 27 after the V1.4.4 performance fixtures, and 28 after the V1.4.5 empty-effect fixture; see §14–§18. |

## 14. V1.4.1 lit VFX output

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Lit quad SurfaceData | `Editor/ShaderGraph/Templates/VFXConfigPlanarPrimitive.template.hlsl:13-58`; `Shaders/Temp/Templates/Output.hlsl:4-60` | VFX output builds PBR surface from particle color/alpha/size; billboard normal faces camera. | `makeOutputFragmentSource` in `vfx/src/compiler/codegen.cpp` fills `SurfaceData` from `v_color`/`s_vfxMain`, with billboard normal/tangent. |
| Light loop | `shaders/lighting/light_loop.sc:339`; `shaders/lighting/direct_lighting.sc` | Evaluate ambient + directional/punctual/area lights, contact shadow and IBL. | Lit FS includes `lighting/light_loop.sc` and calls `hbgEvaluateLightLoop`; `hbgSampleDirectionalShadow` supplies directional visibility. |
| Forward lighting bindings | `shaders/passes/forward.fs.sc:1-36`; `forward_renderer.cpp:6270-6310` | Pass/global/object/cluster/environment/probe uniforms and stages 5/6/7/8/9/10/11/14/15. | Shared `ForwardLightingContext`/`bindForwardLighting()` in `src/render/passes/forward_lighting.h`; forward draw paths and `HbgVfxBackend::bindLighting` both call it. |
| Stage budget | HDRP forward sampler layout; VFX attribute stage contract | Point/area shadow samplers would occupy 12/13, conflicting with VFX attribute/indirection buffers. | VFX lit variant does not define `HBG_SHADOW_POINT_SAMPLER`/`HBG_SHADOW_AREA_SAMPLER`; 12/13 remain VFX buffers. |
| Material properties | material metallic/roughness semantics | Lit output exposes metallic/roughness with 0/0.5 defaults. | `OutputDesc` accepts 0..1 constants or float property names; property uniforms are uploaded at output time. |
| Golden | Fixed camera/seed/frame screenshots | Compare forward/deferred D3D11/Vulkan lit VFX with a lit mesh and shadow caster. | `vfx/tests/assets/vfx_lit.gltf` + `vfx_lit.hdrp.json`; four goldens; lit tolerance <=4 px, max 1 LSB. |

## 15. V1.4.2 soft particles

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Soft option | `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:108,280-343,460-461,573-574` | `useSoftParticle` requires a transparent blend; exposes `softParticleFadeDistance` (min 0.001) and derives inverse fade distance. | `OutputDesc.softParticles`/`softDistance` (default 0.1, min 0.001); `asset_json.cpp` validation and graph hash; `.vfxb` v6 output record. |
| Scene depth | HDRP `Runtime/VFXGraph/Shaders/VFXCommon.hlsl:180-183` | `VFXSampleDepth(posSS)` loads camera depth at screen position. | FS declares `s_vfxSceneDepth` at stage 4; runtime binds `FrameContext::sceneDepth`; missing depth uses white fallback. |
| Fade | `Shaders/VFXCommonOutput.hlsl:108-159` | Perspective uses `LinearEyeDepth`; orthographic has separate path; `fade=saturate(delta/distance)`, then `fade*fade*(3-2*fade)`. | `hbgVfxSoftFade` reconstructs scene world from raw depth and `u_global_invViewProj`, converts both scene/particle to eye depth via `u_global_view`, and applies smoothstep. |
| Varying budget | `ParticlePlanarPrimitives/PassForwardCommon.template:20-21,68`; `VFXParticleCommon.template:15-17` | Per-vertex `invSoftParticlesFadeDistance` is interpolated in `builtInInterpolants.x`. | V1 uses one per-output uniform `u_vfxSoftParams.x` instead of a new varying; `u_vfxSoftParams.yz` stores inverse viewport for depth UV. |
| Read-only depth | HDRP forward transparent prepass keeps depth bound while sampling. | Output pass samples depth while depth attachment remains read-only. | `RenderGraphBuilder::setDepthAttachment(depth, 0, true)` and `FrameBufferKey` read-only-depth flag; D3D DSV uses `BGFX_ATTACHMENT_READ_ONLY_DEPTH\|STENCIL`. |
| Golden | Fixed camera/seed/frame screenshots | Compare soft on/off. | `soft_visual`/`soft_visual_off`, `vfx_soft*.gltf`, four goldens; same-backend repeat 0 diff; D3D/VK soft differs by 721 px max 1 LSB. |

## 16. V1.4.3 frame order and sorting

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Particle sort criteria | `Editor/Models/Contexts/VFXSortingUtility.cs:9-56`, `Editor/NewCompiler/Builder/OutputUpdateTaskBuilder.cs:79-127` | Four criteria: distance to camera, camera depth, youngest in front, custom scalar; per-camera criteria require a view. | V1.2.2 KVP sort implements distance/custom with deterministic tie-break; V3.8 adds cameraDepth/youngest on the shared system sort; V3.9 adds per-output direction while keeping the shared key list. V3.16 adds opt-in effect-level insertion into the scene transparent DrawList; particle-level interleaving remains open. |
| Output sort activation | `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:110-120` | Transparent alpha/premultiplied outputs sort automatically; custom sorting is an output setting. | Alpha/additive outputs use the existing system sort; no new schema field in V1.4.3. |
| Transparent frame order | HDRP `Runtime/RenderPipeline/HDRenderPipeline.cs:3465-3498`, `HDRenderPipeline.RenderGraph.cs:1899-1911` | All transparent forward objects share a renderer list sorted with `CommonTransparent \| RendererPriority` before forward transparent. | Scene transparent DrawList uses `kTransparentSortingCriteria`; V3.16 opt-in inserts each VFX effect at an effect-level key; default remains VFX-before-transparent (D8). |
| Lit clustered lighting | HDRP transparent forward uses punctual light lists/clusters. | Lit transparent VFX binds the cluster light list rather than the global fallback. | `prepareVfxClusterLighting` reuses the texture cluster or builds a CPU cluster-texture mirror when the GPU light-list buffer path is active; VFX output reads `clusterLightList`. |
| Frame insertion | HDRP VFX update/output order. | Simulation before opaque/GBuffer; output after deferred lighting/SSR and forward-only opaque, before transparent by default. | Forward/deferred use the shared `addTransparentFramePasses()`; default VFX pass is before transparent, V3.16 opt-in inserts effect-level passes among sliced transparent segments. |
| Golden | Fixed camera/seed/frame screenshots. | Order + transparent + point-light cluster fixture. | `vfx_order.gltf` + `vfx_order.hdrp.json`; forward/deferred D3D11/Vulkan goldens; `vfx_order_off` baseline and no-VFX compare. |

## 17. V1.4.4 diagnostics, performance and resource lifetime

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| CPU effect timing | `Editor/GraphView/Profiling/VFXProfilingBoard.cs:470-485,566-582,605-611` | Profile `FullUpdate`/`EvaluateExpressions` plus per-system recorders; display averaged milliseconds. | `Runtime` records `updateMs`, `simulationMs`, `outputMs`, `encodeMs`, `totalMs`; `render performance` emits `vfx_update_ms`/`vfx_sim_ms`/`vfx_output_ms`/`vfx_ms`. |
| GPU memory/time | `VFXProfilingBoard.cs:617-621` | `VFXManager.GetBatchedEffectInfo` reports GPU size/capacity; GPU recorder aggregates effect time. | V1 exposes `gpu_frame_ms` (sim+draw+sort) and draw/dispatch/sort-pass counts; per-effect GPU timers remain out of scope. |
| Alive/capacity | `Editor/GraphView/Profiling/VFXSystemProfilerUI.cs:200-212,294-301`; `Editor/Debug/VFXUIDebug.cs:882-896` | Show alive count, capacity and efficiency; capacity is the hard particle limit. | `Diagnostics.particles`/`systems`/`effects`; performance fixtures use 10240/102400/1048576 capacities and report `vfx_particles`. |
| Capacity validation | `Editor/Models/Contexts/Implementations/VFXBasicInitialize.cs:92-100`; `Editor/Data/VFXDataParticle.cs:246-247` | Capacity over `VFXManager.maxCapacity` is a compile error; spawned particles beyond capacity are discarded. | JSON/compiler reject `>1048576`; runtime `validateDeviceLimits` rejects invalid capacity before allocating; CPU event overflow records `dropped`. |
| Binding limits | Device capability contract | Shader/binding limits are checked before resource creation. | `validateDeviceLimits` checks current backend blob and compute/vertex/fragment binding stages against `Device::Limits`; error includes program/stage/limit. |
| Effect lifetime | Unity asset/manager owns batched GPU resources | Create/reload/destroy must release programs, buffers and textures; shutdown must be leak-free. | `createEffect` prunes unused assets on failure; `releaseResources` covers destroy/reload/shutdown; tests repeat 16 create/destroy and 4 backend/runtime sessions; `--resize-test` covers full/half size switches. |
| Event diagnostics | Unity `VFXManager` event counters | Exact event counts come from event-buffer counters. | V1.4.4 exposes event link count as `vfx_events`; exact `frameCount/totalCount/dropped` stay in `--vfx-event-reference` readback to avoid a synchronous GPU stall in the default frame loop. |
| Benchmark | Unity profiler CPU/GPU views | 10k/100k/1M quad scaling, sort on/off. | `perf_10k`/`perf_100k` (distance sort), `perf_1m` (sort off due V1 limit), `vfx_perf_*.gltf`, dual-backend perf smoke; 640×360×60 Debug data recorded in `v1-checklist.md`. |

## 18. V1.4.5 release gate

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Empty effect | `Editor/NewCompiler/Passes/OutputPass.cs:229-235` | Spawner systems without tasks are skipped and emit no system/task descriptions. | `empty_visual.vfxb` has zero rate, zero bursts and zero alive; `hbg_vfx_empty_*` verifies it is pixel-identical to the no-VFX baseline. |
| No-VFX buffer gating | HDRP `HDRenderPipeline.RenderGraph.cs:1937,1959-1961,2062-2069,2092-2097` | Normal/depth/color buffers are sent to VFX only when `VFXManager.IsCameraBufferNeeded` requests them. | `--no-vfx` and empty effect keep the existing frame output; both release tests compare byte-for-byte on D3D11/Vulkan. |
| Lifecycle stress | `Tests/Editor/VisualEffectGraphEditorTests.cs:17-31` | Repeated component add/undo must not leave a VisualEffect or VFXRenderer behind. | Runtime repeats 16 create/destroy and 4 backend/runtime sessions; `--resize-test` covers full/half switches; shutdown has 0 live buffer/program/texture. |
| Golden matrix | Existing V1.1–V1.4 references | Unlit/lit, additive/alpha, soft, bursts, collision, events, sort, subgraph, custom HLSL, order | D3D11/Vulkan CTest matrix all pass; `hbg_vfx_order_off_*` and `hbg_vfx_empty_*` are exact comparisons. |
| Release checks | Unity VFX package tests are mostly editor lifecycle sanity; project gate is stricter | CTest, IDL check, baked-asset check, CPU reference, resource/validation checks | `hbg_idl_check`, `hbg_vfx_asset_check` (28 assets), full CTest 111/111, CPU 1024×10 reference pass. |

## 19. V2.0–V2.5 editor foundation

| Topic | Unity reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Editor layout serialization | `Editor/Models/VFXUI.cs:33-106` (`UIInfo.position`, system context association), `Editor/Models/VFXUI.cs:108-132` (sanitize invalid UI nodes), `Editor/Models/VFXGraph.cs:529-544` (`m_UIInfos` serialized with graph) | Node positions/collapse state persist with the graph asset; stale UI references are removed on load. | `vfx/include/vfx/editor.h` + `vfx/src/editor/document.cpp` store `systems/<i>/...` positions in `<asset>.editor.json`, plus `graphHash`; stale paths are pruned. Deviation: sidecar instead of graph field keeps `.vfx.json`/`.vfxb` unchanged. |
| Graph validation | `Editor/GraphView/Views/Controller/VFXGraphValidation.cs:25-46` (validate children then slot links) | Invalid models/links are surfaced before save/compile. | Every typed mutation re-runs `parseGraphJson()`; failure restores the previous JSON and keeps `ParseError{path,line,column}`. |
| Error reporter | `Editor/Models/VFXErrorManager.cs:20-49,94-130` (refresh/generate, per-model dedupe) | Errors are collected per model and shown in editor/dirty badges. | `Document::errors()`/`lastError()` + ImGui diagnostics/Compile panel; `editor::errorFocus()` maps `ParseError.path` to context/block/property and centers the canvas. |
| Node creation | `Editor/GraphView/Views/VFXView.cs:575-611`, `Editor/GraphView/Views/Controller/VFXViewController.cs:1274-1304` | Create operator/context/parameter, then sync controller/group. | V2.2 adds system/block/output/property create/remove/move; operators/subgraphs remain out of V2. |
| Block insertion | `Editor/GraphView/Elements/VFXContextUI.cs:751-775`, `:786-833` | Compute insertion index from mouse Y, then `controller.AddBlock` through the block provider. | V2.2 appends blocks from the shared `vfx::detail` block catalog with editable defaults; mouse-position insertion is not yet wired. |
| Save/compile | `Editor/GraphView/Views/VFXView.cs:1977-2004`; `Editor/Models/VFXGraph.cs:1664-1674`; `Editor/GraphView/VFXViewWindow.cs:395-443` | `OnSave` writes asset; dirty graph auto-compiles; compile updates asset desc and errors. | V2.3 `Save`/`Compile` write `.vfx.json` + sidecar, call `compileGraphFile`, atomically-ish replace sibling `.vfxb`; `On Save` toggle. `--vfx-shaderc`/`--vfx-bgfx-src`/`--vfx-shader-pack` + env/CMake defaults supply toolchain. |
| Hot reload | `VFXViewWindow.cs:395-443` (compile then refresh errors); V1 `Runtime::reloadEffect` | Dirty graph recompiles and errors refresh without closing the window. | `ForwardRenderer::reloadVfxAsset()` matches scene VFX instance path, calls `Runtime::reloadEffect`, reapplies instance properties; failures keep old effect and appear in status. No matching instance = compile succeeds, reload skipped. |
| Playback controls | `Editor/Inspector/VisualEffectEditor.cs:21-44` (`ControlStop/PlayPause/Step/Restart`), `:507-531` (Scene View toolbar), `:546-564` (play-rate percent/presets); `Editor/GraphView/VFXComponentBoard.cs:149-160,390-445`; `Editor/Inspector/VFXAssetEditor.cs:283-303` | Play/pause toggles pause; step pauses then advances one frame; restart reinits and plays; play-rate is a multiplier. | V2.4 `Effect::advanceOneFrame()` + `ForwardRenderer` playback APIs; Inspector Playback panel exposes Play/Pause, Step, Replay, Time scale (0–4x), fixed scene seed and aggregate bounds. Multiple matching instances share commands. |
| Preview | `Editor/Inspector/VFXAssetEditor.cs:130-310` (PreviewRenderUtility + preview VisualEffect, pause/Reinit) | Asset preview is a transient effect; play/pause/restart do not dirty the asset. | `Preview` compiles unsaved graph to temp `.vfxb`, then `ForwardRenderer::previewVfxAsset()` replaces matching scene effect or creates editor-only effect; canonical graph/layout/`.vfxb` untouched; failures preserve old effect. `--vfx-editor-preview` covers CI. |
| Runtime diagnostics | `Editor/GraphView/Profiling/VFXProfilingBoard.cs:13` (profiling board); V1.4.4 `FrameDiagnostics` | CPU/GPU per-pass timing and particle/draw counters. | Editor Runtime panel displays effects/systems/particles/draws/dispatches/sorts/events and update/sim/output/total ms from existing `FrameDiagnostics`; no new runtime pass. |
| UI technology | Unity UIElements/GraphView (`VFXView`, `VFXContextUI`) | Node canvas, selection, pan/zoom, inspector, blackboard. | `src/app/vfx_editor_ui.cpp` uses Dear ImGui and the existing DebugUI context; custom canvas, no Qt, no new render pass. |
| Undo/redo | `Tests/Editor/VisualEffectGraphEditorTests.cs:17-31` covers editor lifecycle; Unity uses graph undo stack | Edits are undoable without corrupting the graph. | V2.2 snapshot undo/redo of `root`/dirty/layout-stale, 128-entry cap, 500ms coalescing; graph revalidated on restore. |
| Text input | Unity GraphView/UIElements text fields | Names, paths and block string parameters are keyboard-editable. | GLFW key/char callbacks feed `ImGuiKey`/`AddInputCharacter`; system name/new property/block strings/texture paths use `InputText`. |
| Block defaults | Unity block variants expose serialized default properties and optional input slots (`VFXPlanarPrimitiveOutput.cs:84-98`, `VFXMeshOutput.cs:67-103`) | New blocks start with valid defaults defined once; optional fields can be added explicitly. | `vfx/src/core/block_catalog.{h,cpp}` shares parser field specs and editor default JSON; optional fields carry `defaultJson`; `trigger_event`/over-life use graph context; V2.2b adds subgraph invocation and optional-parameter insertion with raw defaults. |
| Clipboard/duplicate | `Editor/GraphView/Views/VFXCopy.cs:27-47` (`Copy`/`CopyBlocks`), `:311-390` (node flags/input slots/block copy); `Editor/GraphView/Views/VFXPaste.cs:145-234` (block target: selected block + 1 or context append); `Editor/GraphView/Views/VFXView.cs:2546-2560,2705-2735` | Copy/paste/duplicate blocks and blackboard properties; selection stays valid. | V2.2b raw block/property JSON clipboard; paste block after selected block or append to init/update context; duplicate block/property/system/output; toolbar + `Ctrl+C/V/D`. Single-selection scope. |
| Subgraph invocation | `Editor/GraphView/Views/VFXView.cs:575-611` (subgraph node creation), `Editor/Models/VFXSubgraphBlock.cs:124-183` (resource copy/resync) | A subgraph block/operator is inserted as a node; runtime graph is expanded separately. | `GraphParseMode::PreserveSubgraphs` keeps raw invocations in `Document`; compiler still flattens. `addSubgraphBlock()` builds args from raw input defaults and UI lists stage-compatible definitions. |
| Expression editing | Unity slot/operator graph (`VFXExpression`), not raw text | Values can be edited through typed slots and expression nodes. | V2.2b Inspector raw JSON editor for block `Expression`/`Object`/non-numeric arrays (`blockParameterJson`/`setBlockParameterJson`), with parse/rollback and undo. Deviation: no operator node graph yet. |
| Recovery/dirty state | `Editor/GraphView/Views/VFXView.cs:188-207` (`Save`/`Cancel`/`Discard Changes` dialog), `Editor/GraphView/VFXViewWindow.cs:289-301,354-379` (save/discard/window close) | Unsaved edits are not silently lost; Cancel keeps the window open. | Dirty graph debounce-writes temp recovery; opening prompts Recover/Discard; window close is intercepted and shows Save/Cancel/Discard modal; Save writes graph+layout, Discard clears recovery, Cancel keeps editing; layout sidecar is not in recovery. |
| Editor release checks | Unity editor tests cover open/add/undo/save lifecycle (`Tests/Editor/VisualEffectGraphEditorTests.cs:17-31`) | Editor load/edit/save must not corrupt graph or runtime assets. | `hbg_vfx_tests` 95/95 (38,249 assertions), `hbg_vfx_runtime_tests` 24/24 (566 assertions), `hbg_vfx_compiler_tests` 27/27 (559 assertions), `hbg_vfx_editor_{d3d11,vulkan}` smoke, `hbg_vfx_editor_compile` canonical+preview CTest; V2.5 `hbg_vfx_editor_roundtrip` saves/reloads 30 assets then `vfxbake --check` per asset (dxbc+spirv), plus D3D11/Vulkan 1280×720 screenshots; full CTest not used as a gate. V2.3 hot reload verified with temp scene + `--vfx` + Ctrl+S; V2.4 preview verified with `--vfx-editor-preview` and graph/canonical SHA256 checks. No checked-in editor sidecar or generated test binary. |

## 20. V3.0 particle motion vectors

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Output feature gate | `Editor/Models/Contexts/VFXAbstractRenderedOutput.cs:62-90` (`generateMotionVector`, `hasMotionVector`), `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:227-228` | Motion vectors are generated only when the output implements and enables them; transparent outputs use alpha clipping. | V3.0 writes MV when `FrameSettings::MotionVectors` is enabled and the fixed program resolves; V3.2 adds per-output `generateMotionVector` (default true for V3.0 compatibility; explicit false skips the MV draw). |
| Current/previous clip | `Shaders/VFXParticleCommon.template:199-220,217-218`; `Shaders/VFXCommonOutput.hlsl:311-323`; HDRP `Runtime/VFXGraph/Shaders/VFXCommon.hlsl:113-122`, `Runtime/ShaderLibrary/ShaderVariablesFunctions.hlsl:152-155` | Vertex stage computes current and previous clip positions; previous transform comes from output-update history. | `vfx/shaders/vfx_motion_vectors.vs.sc` reads `oldPosition` and, since V3.3, transforms it with `u_vfx_prevWorld` before `u_global_prevViewProj`. Deviation: previous billboard offset still uses current size/angle and there is no per-particle previous element matrix. |
| Encoding | `Shaders/VFXParticleCommon.template:243-258`; HDRP `Runtime/Material/Builtin/BuiltinData.hlsl:49-56`; `Runtime/RenderPipeline/ShaderPass/ShaderPassMotionVectors.hlsl:91-106` | `currentNDC - previousNDC`, clamp, multiply by 0.5, write RG16F. | `vfx/shaders/vfx_motion_vectors.fs.sc` follows the existing `shaders/passes/motion_vectors.fs.sc` convention; `addVfxMotionVectorsPass` reuses the scene motion-vector buffer. |
| Pass ordering | HDRP VFX output/motion-vector passes run after simulation and before post-process. | VFX color remains in its existing pass; MV is a separate pass with scene depth. | `ForwardRenderer::addVfxMotionVectorsPass()` records after VFX Output and before transparent forward; debug `motion-vectors` still runs VFX simulation/output. |
| Verification | Unity editor tests do not compare VFX MV pixels. | Need proof that VFX contributes to the MV buffer. | D3D11/Vulkan `hbg_vfx_motion_vectors` render `vfx_forces.gltf` with `--vfx-test` and `--no-vfx` and require ≥100 differing pixels in the motion-vector debug image. |

## 21. V3.1 particle shadows

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Per-output gate | `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:132,149,600` (`castShadows`, `hasShadowCasting`, `USE_CAST_SHADOWS_PASS`) | Only outputs with `castShadows` enter shadow caster passes; transparent outputs use alpha test. | JSON optional `castShadows`; `.vfxb` v6 OUTPUTS reserved byte 21; editor Inspector checkbox. |
| Shadow shader | `Shaders/ParticlePlanarPrimitives/PassShadowCaster.template`, `PassDepthOrMV.template:91-106` | `ZWrite On`, `Blend Off`; `VFX_PASSDEPTH_SHADOW` with `VFXApplyShadowBias`. | Fixed `vfx/shaders/vfx_shadow.{vs,fs}.sc`: camera billboard, world transform, shadow VP, depth write; alpha clip for transparent, no clip for opaque. Deviation: no normal-bias function, uses request slope/depth bias. |
| Integration | HDRP culls/draws VFX shadow casters into its shadow atlases. | VFX must be simulated before shadow pass and exempt from static shadow cache when dynamic. | `ForwardRenderer` records VFX simulation before `addShadowPass`; each request calls `renderVfxShadow` after mesh shadows; `Runtime::hasShadowOutputs()` suppresses directional/punctual/area caches. |
| Verification | Unity shadow tests are editor-level. | Need proof that particles write the shadow atlas and that flag false writes nothing. | D3D11/Vulkan `hbg_vfx_shadows` compares `directional-shadow-atlas` between `vfx_shadow.gltf` (`castShadows:true`) and `vfx_lit.gltf` (`false`): ≥100 differing pixels, on log `vfx_shadow_draws=4`, off `0`. |

## 22. V3.2 per-output motion-vector gate

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Gate semantics | `Editor/Models/Contexts/VFXAbstractRenderedOutput.cs:62,78-86` (`generateMotionVector`, `hasMotionVector`); `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:227-228` | MV output is enabled only when the sub-output supports it, the output implements it, and the toggle is on. | `OutputDesc::generateMotionVector` defaults true for V3.0 compatibility; explicit false skips `encodeMotionVectors`. |
| Binary compatibility | Unity serializes the setting in the asset. | Existing assets should keep their behavior. | `.vfxb` v6 OUTPUTS byte 22: `0` = generate, `1` = disabled (old assets have 0); no record size/version change. |
| Editor | Inspector toggle. | Users can opt out per output. | `Document::setOutputGenerateMotionVector`; Inspector `Generate motion vectors`; node summary `motion on/off`; graphHash includes it. |
| Verification | Unity editor tests do not compare VFX MV pixels. | Need proof gate-on writes and gate-off writes nothing. | `hbg_vfx_motion_vectors` keeps gate-on coverage; `hbg_vfx_motion_gate` uses `shadow_visual` gate off and requires VFX on/off motion debug 0 diff. |

## 23. V3.3 effect transform motion history

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Previous object transform | `VFXParticleCommon.template:217-218` (`VFXGetPreviousElementToVFX`), HDRP `VFXCommon.hlsl:113-122` (`TransformPreviousObjectToWorld` + previous VP), `ShaderVariablesFunctions.hlsl:152-155` | Previous world position uses the previous object-to-world matrix, not the current transform. | `EffectImpl` keeps `m_previousTransform`; `setTransform()` commits one history per frame and `update()` clears the frame marker. First frame/reset uses current as previous. |
| Shader binding | `VFXCommonOutput.hlsl:311-323` (per-element previous matrix buffer) | Previous matrix is available during motion-vector vertex shading. | `vfx_motion_vectors.vs.sc` adds `u_vfx_prevWorld`; local systems bind prior effect transform, world systems bind identity. Missing uniform skips the MV pass. |
| Verification | Unity editor-level motion-vector behavior. | Prove transform movement changes previous clip, not current-only. | `hbg_vfx_runtime_tests` asserts current/previous uniform matrices 1/1→2/1→3/2 on local `curve_visual`; existing `hbg_vfx_motion_vectors`/`motion_gate` and dxbc+spirv shader builds stay green. |

## 24. V3.4 automatic bounds

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Bounds mode | `Editor/Data/VFXDataParticle.cs:215-299` (`BoundsSettingMode`, `needsComputeBounds`, `boundsMode`), `:928-938` (`SystemNeedsComputeBounds`/`SystemAutomaticBounds`) | Per-system bounds can be manual, recorded, or computed from alive particles. | `BoundsMode::Automatic`; JSON `"bounds":{"mode":"automatic"}`; `.vfxb` SYSTEMS reserved byte 60; editor Inspector mode combo. Missing mode/old byte 0 = manual. |
| GPU reduction | `VFXUpdate.template:182-203`; `VFXBoundsUtils.hlsl:109-168` | Update reads alive position/size, computes a local bound, and interlocked-min/max packs FloatFlip words into `boundsBuffer`. | Automatic systems add `bounds_init` and `bounds` kernels (64 threads) after Update; V3.4 used `0.5*abs(size)*length(scale)`, V3.13 uses the flat-billboard `0.5*abs(size)*length(scale.xy)`, and V3.20 uses camera-aware oriented extents with the 2D radius as fallback. V3.5 adds CPU padding; OBB remains deferred. |
| Readback | Unity runtime asynchronously reads the bounds buffer and exposes the AABB. | CPU sees a slightly delayed AABB. | `Device::readBufferAsync`/`readbackReady`/`copyReadback`/`releaseReadback`; Hbg uses `bgfx::read` + sentinel polling; runtime polls and decodes FloatFlip AABB, then transforms local bounds by the effect matrix. |
| Verification | Unity editor-level bounds checks. | Prove GPU data reaches `Effect::bounds()`. | `hbg_vfx_tests` JSON/editor tests; `hbg_vfx_runtime_tests` mock readback AABB + local transform; `hbg_vfx_compiler_tests` bounds kernels/binary mode; D3D11/Vulkan `hbg_vfx_reference_auto_bounds` validates real readback and finite bounds. Hbg D3D11 headless unit test is skipped, but the reference CTest covers the path. |

## 25. V3.5 automatic bounds padding

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Padding setting | `Editor/Models/Contexts/Implementations/VFXBasicInitialize.cs:64-72` (`InputPropertiesPadding.boundsPadding`; range includes negative values) | Additional size added to the culling bounds; mainly useful for recorded bounds. | JSON `bounds.padding` defaults to zero and is accepted for finite values, including negative values (which may shrink/invert the AABB). |
| CPU mapping | `Editor/Data/VFXDataParticle.cs:956-976` | Manual mode maps `bounds`, Recorded/Automatic map `boundsPadding`. | Padding is applied only to `BoundsMode::Automatic` in `EffectImpl::refreshBounds`; manual bounds ignore it. |
| Recorder semantics | `Editor/GraphView/BoundsRecorder/VFXBoundsRecorder.cs:211-212,275-276` | `currentBounds.extents += padding` for the displayed/padded bounds. | Runtime adds the padding vector to the readback/fallback AABB before local-to-world transform. No GPU codegen change. |
| Binary/editor | Unity serializes the padding value in the graph. | Old assets keep zero padding. | Optional `BOUNDS` section (id 11, `u32 count + count*3*f32`); omitted when all automatic padding is zero. `.vfxb` v6 record/version unchanged; `Document::setSystemBoundsPadding`; automatic Inspector field; graphHash includes nonzero padding. |
| Verification | Unity editor-level bounds. | Prove padding reaches `Effect::bounds()` and local transform, with D3D11/Vulkan parity. | `hbg_vfx_tests` JSON/editor round-trip; `hbg_vfx_runtime_tests` mock AABB `[(-1.25,-0.5,-2.0),(0.75,0.5,1.0)]` + padding `[0.25,0.5,0.75]` + x=10 transform; compiler/BINARY round-trip; reference logs show z `±0.173` → `±0.923` on both backends. |

## 26. V3.6 culling flags

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Asset flags | `Editor/Inspector/VFXAssetEditor.cs:441-451` (`k_CullingOptionsContents`/`k_CullingOptionsValue`; three option combinations) | Asset-level flags choose whether simulation and bounds update stop when the effect is not visible. | JSON `culling`: `"none"` (0), `"simulation"` (1), `"visible"` (3); `Graph::cullingFlags`; default 0 preserves existing assets. |
| Automatic bounds | `Editor/Data/VFXDataParticle.cs:287-299` forces `VFXCullingFlags.CullNone` when bounds mode becomes Automatic. | Automatic systems always simulate and update bounds. | JSON/reader reject automatic bounds plus non-zero culling; editor clears culling when switching to automatic. |
| Runtime | Unity native runtime culls effects by camera visibility and honors the asset flags. | Off-screen effects stop simulation/bounds according to flags; output is not submitted. | `Effect::setCulled`; `EffectImpl` skips simulation when `CullSimulation` is set, skips output and motion-vector draws when culled, and refreshes `isCulled()`. Manual bounds have no separate bounds update; automatic culling is rejected. |
| Renderer | HDRP gathers visible VFX instances and submits only visible output. | Camera frustum test uses effect world bounds. | `ForwardRenderer::updateVfx` converts `Effect::bounds()` and tests `frustumPlanes`; shadows remain on their independent shadow-request path. |
| Binary/editor | Unity serializes culling flags in the asset info. | Old assets default to always simulate; new assets can opt in. | Optional `CULLING` section (id 12, `u32 flags`), omitted for zero; `Document::setCullingFlags`; Inspector `Effect culling` combo. |
| Verification | Unity editor-level visibility behavior. | Prove simulation and draw suppression, plus compatibility. | Runtime mock test covers `CullSimulation` dispatch suppression and output suppression; parser/compiler/editor tests cover flags and BINARY round-trip; D3D11/Vulkan reference auto bounds and motion tests remain green. |

## 27. V3.7 output sort priority

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Output order | `Editor/Models/Contexts/IVFXSubRenderer.cs:9-16`, `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:110-111,246-256`, `Editor/Inspector/VFXAssetEditor.cs:98-154` | Output contexts are ordered by an integer priority; the reorder list assigns indices. | JSON output `sortPriority` (int32); runtime stable-sorts output submissions by ascending priority. Default 0 preserves declaration order. |
| Runtime mapping | `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:792` maps `sortPriority` to the runtime; `Editor/Models/Contexts/Implementations/VFXStaticMeshOutput.cs:261` does the same for static mesh outputs. | Output order is per asset, across systems. | `AssetProgram::sortPriority`; `EffectImpl::m_outputOrder`; color, motion-vector, and shadow encode paths share the sorted list. |
| Serialization/editor | Unity serializes the priority on output contexts. | Old assets default to 0; no record/version change. | OUTPUTS offset 28 `i32`; reader defaults to 0; graphHash includes only non-zero; `Document::setOutputSortPriority`; Inspector `Sort priority`. |
| Verification | Unity Output Order editor list. | Prove cross-system output ordering and old-asset compatibility. | Runtime test patches `vfx_event.vfxb` priorities to reverse Emitter/Receiver draw order; parser/compiler/editor round-trip plus D3D11/Vulkan order/force goldens stay green. |

## 28. V3.8 camera depth and youngest sorting

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Sort criteria | `Editor/Models/Contexts/VFXSortingUtility.cs:9-56` | Four criteria: distance to camera, camera depth, youngest in front, custom scalar. | JSON/editor `sort.mode` adds `cameraDepth` and `youngest`; `distance`/`custom` are unchanged. |
| Sort keys | `Shaders/VFXParticleCommon.template:337-365`, `Editor/NewCompiler/Builder/OutputUpdateTaskBuilder.cs:95-125` | Lowest key renders first; camera depth is camera-forward distance; youngest is `age`; `SORTING_SIGN` handles reverse sorting. | `output_update` writes `dot(cameraRelativePosition, cameraForward)` for `cameraDepth` and `attributes.Load_age()` for `youngest`; `ascending`/`descending` maps to the existing KVP comparator. |
| Camera data | `VFXParticleCommon.template:349-357` | Depth uses the current view's forward axis and camera-relative position. | Kernel binds `u_vfx_world`, `u_global_cameraPos`, and `u_global_invView`; runtime passes the inverse of `FrameContext::view`. |
| Serialization | `VFXAbstractParticleOutput.cs:110-120`; Unity stores the criterion on the output. | `.vfxb` sort enum is additive. | SYSTEMS/OUTPUTS `sortMode` values 3=cameraDepth, 4=youngest; reader accepts them; old 0/1/2 bytes and assets are unchanged. |
| Verification | Unity sorting templates and output UI. | Prove key generation, binary round-trip, and GPU ordering. | Parser/compiler tests cover both modes and BINARY round-trip; `--vfx-reference` with 1024 particles passes on D3D11 and Vulkan for both modes; existing distance/custom goldens remain green. |

## 29. V3.9 per-output sort direction

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Output sort order | `Editor/Models/Contexts/VFXAbstractParticleOutput.cs:117-122` (`sortMode`, `revertSorting`); `Editor/Models/Contexts/VFXOutputUpdate.cs:207-218` | Each output can reverse its particle draw order independently of the system's sort criterion. | JSON output `sortOrder` (ascending/descending); omitted means inherit system order. `.vfxb` v6 reuses OUTPUTS offset 11 `sortOrder`; record/version unchanged. |
| Shared key list | `Shaders/VFXParticleCommon.template:337-365` (`SORTING_SIGN`) | Reverse changes draw order but not the sorted key values or system sort pass. | Runtime keeps one system KVP/indirection; color VS reads stage 14 `RenderCount` and reverses `drawParticle`; MV/shadow passes reverse using existing params `.z`/`.w`. |
| Editor | Unity output inspector exposes revert sorting. | Old assets inherit; explicit override is editable. | `Document::setOutputSortOrder()`; Output Inspector `Sort order` with Inherit/Ascending/Descending; `setSystemSort()` leaves per-output overrides intact. |
| Compatibility | Unity settings serialize per output. | Old assets byte-identical. | Parser defaults to inherit; graphHash only includes explicit `sortOrder`; compiler writes effective order to OUTPUTS offset 11; old binaries retain system order. |
| Verification | Unity output sort controls. | Prove parser/compiler/runtime direction and default compatibility. | `hbg_vfx_tests` 96/96, compiler 28/28, runtime 25/25; reverse temp asset bakes and `--vfx-reference` passes D3D11/Vulkan; 30 assets byte-identical; order/force/motion/shadow goldens green; CTest 137. |

## 30. V3.10 per-output sort criteria

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Per-output criterion | `Editor/Data/VFXDataParticle.cs:614-666` (`NeedsGlobalSort`, `OutputNeedsOwnSort`); `Editor/Models/Contexts/VFXSortingUtility.cs:73-82` | Outputs with a different criterion need their own sorted list; outputs sharing a criterion use a global sort. | JSON output `sort` may differ from `system.sort.mode`; compiler emits an extra reset/output-update/sort pipeline per distinct extra criterion. |
| Sort key generation | `Editor/Models/Contexts/VFXOutputUpdate.cs:41,215`; `Shaders/VFXParticleCommon.template:337-365` | Each output's update uses its own criterion and `SORTING_SIGN`. | Extra pipeline reuses one KVP/indirection; `SortReset` (task 16) clears `RenderCount`, then output update/sort/fillIndirect run before the draw. |
| Ordering | Unity performs one global sort for the majority criterion and per-output sorts for the rest. | Output order remains declaration/priority order. | Runtime re-sorts on criterion changes while walking `m_outputOrder`; consecutive outputs with the same criterion reuse the list. |
| Binary | Unity serializes criterion/revert per output. | Existing v6 assets remain byte-identical. | OUTPUTS offset 10 stores the effective criterion; KERNELS offset 7 tags extra pipelines (0/old = base); no buffer/section/version change. Existing assets without extra pipelines are unchanged. |
| Uniform isolation | Output update and color/MV passes use separate uniforms. | Avoid duplicate-uniform assertions when sort compute and raster passes share an encoder. | Assets with extra pipelines compile base/extra output-update shaders with `u_vfxSortWorld`/`u_vfxSortCameraPos`/`u_vfxSortInvView`; runtime selects them via a per-system flag. |
| Verification | Unity per-output sorting. | Prove parser/compiler/runtime/GPU behavior. | `hbg_vfx_tests` 98/98, compiler 30/30 (616), runtime 26/26 (628); `sort_outputs` asset bakes dxbc+spirv; D3D11/Vulkan smoke tests pass; CTest 139. |
| Limits | Unity can keep independent lists. | V3.12 keeps independent sorted indirection per extra criterion while sharing KVP/RenderCount; no concurrent GPU sort. | Criterion switches still dispatch output update/sort once per extra list, but color/MV/shadow reuse the list without re-sorting. Assets with extra pipeline task 16 are rejected by older runtimes. |

## 31. V3.11 output draw instancing

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Draw chunk size | `Editor/NewCompiler/Passes/VfxTemplateCodeGenerationPass.cs:12-15`: `k_QuadParticlesPerDrawInstance = 2048`, matching native `RenderQuadCommand::kNbParticlePerInstance`. | One output draw covers at most 2048 particles per draw instance. | `fill_indirect` writes `numVertices = 6 * min(count, 2048)` and `numInstances = ceil(count / 2048)`; start vertex/instance stay 0. |
| Particle mapping | `VfxTemplateCodeGenerationPass.cs:546-576`: output `linearThreadIndex = (id >> 2) + input.instanceID * 2048`. | The instance ID selects the particle slice. | Output VS and shared MV/shadow VS compute `linearParticle = vertexID / 6 + gl_InstanceID * 2048`; the project keeps its 6-vertex quad instead of Unity's 4 vertices + index buffer. |
| Tail handling | Unity's fixed-size output path pads each instance to a whole dispatch. | Invalid tail particles must not index outside the shared indirection. | VS always binds stage 14 `RenderCount`; `linearParticle >= renderCount` writes a degenerate vertex, and reverse sorting is applied only after the guard. |
| Runtime/binary | Unity uses native per-instance output draws. | One indirect draw per output, with instanceCount from the GPU. | No API or v6 section/record change; `drawIndirect` consumes the new args. Shader/fillIndirect changes require rebaking every checked-in asset. |
| Verification | Unity quad output instancing. | Prove multi-instance and partial-tail behavior on both backends. | `reference_sorted_8192` D3D11/Vulkan reference passes with `[12288, 4]`; `reference_sorted_262144` passes with 128 instances; a temporary 2560-particle partial asset passes with `[12288, 2]`; sort/MV/shadow smokes pass; old HEAD 8192 asset and current 4-instance asset render byte-identical D3D11/Vulkan screenshots; compiler 30/30 (614 assertions), runtime 26/26 (592 assertions); CTest 139. |
| Limits | Unity also instances effect simulation/instance splits. | This step only chunks output draws. | Scene instances still own separate simulations/buffers; no instance split/property split; no indexed quad; last partial chunk may submit up to 2047 guarded vertices. |

## 32. V3.12 per-output sorted indirection lists

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Per-output sort task | `Editor/Data/VFXDataParticle.cs:1470-1500` | Each output sort task writes to its own `dstBuffer` (`sortedIndirect + j`); outputs with an own criterion do not overwrite another output's list. | Runtime allocates one sorted indirection buffer per extra criterion (`vfx.<system>.sorted.<mode>`), shared by outputs with the same criterion. |
| Sort key storage | `VFXDataParticle.cs:1478-1493` (`srcBuffer`/`dstBuffer`) and `Shaders/Sort.compute` | The sorted indirection is the per-output draw list; KVP keys are transient sort input. | V3.12 shared KVP/RenderCount/indirect args; V3.14 gives each extra criterion its own KVP/RenderCount/indirect and writes them through `SortBufferSet`. |
| Draw binding | `VFXOutputUpdate` selects the output list for its draw. | Color, MV, and shadow passes use the output's own sorted list. | `outputBuffers()` chooses stage 13/14 and indirect args; color binds them through vertex bindings, MV/shadow bind them explicitly. |
| Lifecycle | Unity refreshes output lists from simulation/output update. | Lists must not be reused after simulation changes. | `m_sortGeneration` increments on simulation; extra lists are sorted once per generation on first use; base list comes from the simulation base pipeline. |
| Verification | Unity per-output sorting. | Prove list separation and reuse. | `sort_outputs` is distance → youngest → distance; runtime test observes stage 13/14/args base → youngest → base and zero extra MV sorts. D3D11/Vulkan smokes pass. |
| Limits | Unity performs per-output GPU sort scheduling. | No concurrent/partitioned sorting in this step. | Lists are per criterion, not per output; different criteria are still sorted serially; V3.14 adds independent KVP/RenderCount/indirect per criterion and paused camera changes reuse the previous distance/cameraDepth list. |

## 33. V3.13 tight billboard automatic bounds

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Flat-element radius | `VFXBoundsUtils.hlsl:52-59` `ComputeBoundingRadius2DFromMatrix()` uses `0.5*sqrt(xAxisSqrLength + yAxisSqrLength)` | A flat element's bounding sphere uses only the two in-plane axes; its normal/z axis does not contribute. | `makeBoundsSource()` writes `0.5 * abs(size) * length(scale.xy)`; `scale.z` remains in the attribute layout but is excluded from automatic bounds. |
| 3D/OBB boundary | `VFXBoundsUtils.hlsl:61-65` `GetBoundingRadius3D_Local()` includes all three axes; `GetTightBoundingExtents_VFX()` uses the element-to-VFX matrix. | Unity has a 3D sphere path and a separate tight-extents path for oriented elements. | This step specializes only the camera-facing quad path; V3.20 adds camera-aware AABB extents, while mesh/3D outputs and tight OBB with axis/angle/pivot remain deferred. |
| Binary/assets | Unity recomputes bounds from the compiled graph. | The radius change must be reflected in the generated kernel and baked asset. | No section/version/API change; only `auto_bounds.vfxb` is rebaked; `vfxbake --check` keeps the other 30 assets byte-identical. |
| Verification | Unity editor-level bounds. | Prove the generated formula and real GPU readback on both backends. | Compiler 30/30 (616 assertions) checks `length(scale.xy)` and rejects `length(scale)`; runtime 26/26 (605); `hbg_vfx_tests` 98/98 (38,286); D3D11/Vulkan auto-bounds reference pass; D3D11 readback `min=(-1.3821943,-0.6414214,-0.8914214)` / `max=(1.3291512,0.6414214,0.8914214)` with fixture `scale.z=4` confirms z does not contribute and matches radius `0.1414` plus padding `[0.25,0.5,0.75]`; CTest 139. |
| Limits | Unity can compute 3D/tight bounds for oriented elements. | V3.13 is a billboard-specific tightening, not a general OBB. | Bounds remain an AABB readback; V3.20 adds camera-aware billboard extents, but there is no per-particle tight OBB, mesh extents, or OBB padding. |

## 34. V3.14 per-output sort state

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Per-output indirect state | `Shaders/VFXOutputUpdate.template:31-45` (`Kvp`, `IndirectOutputType`, `outputBuffer0..N`); `Editor/Data/VFXDataParticle.cs:1478-1493` (`srcBuffer`/`dstBuffer`) | Each output update/sort has its own KVP and indirect buffer state. | Runtime allocates an independent KVP, RenderCount, and indirect args buffer per extra criterion; names are `vfx.<system>.sorted.<mode>[.kvp|.count|.indirect]`. |
| Fill and draw | `Shaders/VFXFillIndirectArgs.compute:60-68` writes args from the active output's count. | The output draw consumes the args belonging to its own sorted list. | `SortBufferSet` overrides compute bindings; `fillIndirect` writes the criterion's KVP/count/args; color/MV/shadow draw from that criterion's indirect handle. |
| Isolation | Outputs with different criteria do not mutate each other's list or args. | Base and extra outputs can be drawn in any order. | Extra sort/reset/fill no longer touches the base KVP/count/args; the simulation base list remains valid. |
| Binary/assets | Unity stores sort/output state in the runtime asset. | No serialization change for this step. | `.vfxb` v6, compiler, shaders, and all checked-in assets are unchanged; the new buffers are runtime-only. |
| Verification | Unity per-output sort state. | Prove stage 13, stage 14, and indirect args isolation on both backends. | Runtime 26/26 (628) checks base → youngest → base for stage 13, stage 14, and draw args, plus MV reuse; `hbg_vfx_tests` 98/98 (38,286), compiler 30/30 (616), adapter 8/8 (328); 12 D3D11/Vulkan smokes pass; CTest 139. |
| Limits | Unity can schedule per-output GPU sorts. | V3.14 is state isolation, not concurrent sorting. | Sort state is per unique criterion; extra sorts are serial on first use; scratch is shared; no per-output sort state for equal criteria or serialized runtime buffers. |

## 35. V3.15 effect simulation instancing v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Instancing state | `Shaders/VFXInstancing.hlsl:1-115` (`instancingCurrentCount`, `instancingActiveCount`, `instancingBatchSize`, current/active/batch indirection) | A batch keeps per-instance spawn/count state and resolves current → active → batch indices. | Runtime keeps one current/previous transform, local bounds, and cull bit per effect instance; no prefix-sum or batch indirection. |
| Buffer layout | `Editor/Data/VFXDataParticle.cs:918-920` (`instancingIndirectAndActiveIndirect`), `:1505-1509` (`1 + instanceSplitDescs.Count` indirection and prefix-sum sizes) | Instance split descriptions allocate shared per-system instancing buffers. | All compatible instances share the existing system attribute/dead-list/event/sort buffers; no new GPU instancing buffers. |
| Batch discovery | `Editor/NewCompiler/Passes/OutputPass.cs:300-312` sets `SystemUsesInstancedRendering` and emits `instanceSplitDescs`. | The compiler records which CPU/GPU values require separate batches. | Renderer groups consecutive instances at scene init by asset path, seed, playRate, playOnAwake, and property list; no compiled split data. |
| Init/update indexing | `Shaders/VFXInit.template:74-112`, `Shaders/VFXUpdate.template:58`, `Shaders/VFXParticleCommon.template:313-325` call `VFXInitInstancing` per dispatch/draw. | Instance index selects the spawn/count slice for the batch. | Simulation runs once; output/MV/shadow iterate instances on the CPU and set `u_vfx_world`/`u_vfx_prevWorld` per draw. |
| Eligibility | Unity supports split properties and per-camera sorting within batches. | Instancing is not limited to one sort mode or one property set. | v1 only accepts local-space assets with `none`/`youngest` output sorting; other criteria and mismatched properties fall back to separate effects. |
| Verification | Unity `VFXInstancing.hlsl`/`VFXDataParticle` instancing path. | Prove shared simulation with distinct per-instance transforms and byte-identical fallback rendering. | Runtime 29/29 (671) covers two-instance bounds/draws, previous transforms for MV, and world-space rejection. D3D11/Vulkan `hbg_vfx_instancing` logs effects 2 → 1 with two instances and compares screenshots byte-for-byte; 32 goldens + 12 smokes + CTest 141. |
| Limits | Unity also batches instanced draws and splits by property/texture. | This step is simulation sharing, not full instancing. | V3.15 per-instance `drawIndirect`; V3.17 batches all-visible instances. No instance split/prefix-sum/batch indirection, no GPU culling compaction, no hot-reload regrouping. |

## 36. V3.16 VFX transparent effect-level ordering v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Transparent list key | `Runtime/RenderPipeline/HDRenderPipeline.cs:3460-3499` uses `SortingCriteria.CommonTransparent \| SortingCriteria.RendererPriority`; `HDRenderPipeline.RenderGraph.cs:955-965,1899-1911` builds/draws the forward transparent RendererList. | Transparent renderers are sorted by layer/queue/priority/order/depth. | Effect key uses transparent queue 3000, distance from bounds center, and `kTransparentSortingCriteria`; no per-renderer queue/priority metadata exists for a VFX effect. |
| VFX internal order | `Editor/Models/Contexts/VFXSortingUtility.cs:9-56`, `Shaders/VFXParticleCommon.template:337-365`. | Particles are sorted by distance/camera depth/youngest/custom before output draw. | Unchanged: each effect still uses its V3.8–V3.14 per-output KVP/indirection state. |
| Effect insertion | HDRP transparent RendererList contains scene renderers; VFX Graph submission is handled by `VFXManager.ProcessCameraCommand` / VFX output scheduling. | VFX and transparent scene renderers share a frame order, but VFX particles are not individually merged into the RendererList. | V3.16 inserts one VFX pass per effect between sliced transparent DrawList segments; opt-in only. |
| DrawList slicing | HDRP RendererList owns the sorted transparent set. | Transparent renderers can be drawn in sorted order. | `DrawList::buildRange()` copies a sorted item range and rebuilds batches; segments live in `m_vfxTransparentSegments`. |
| Runtime API | VFX output is submitted as a batch. | One effect can be encoded independently. | `Runtime::beginOutputFrame()` and `Runtime::encodeOutputEffect()` added; full `Runtime::encodeOutput()` uses the same path. |
| Frame paths | HDRP forward/deferred transparent lists. | Both paths use the same transparent sorting criteria. | Shared `addTransparentFramePasses()` for forward/deferred; pre-refraction/backface/GPU-driven paths fall back to old ordering. |
| Verification | Unity transparent RendererList and VFX output behavior. | Prove effect-level order changes while particle order stays stable. | New `vfx_transparent_order` scene has far/near effects around a transparent panel; D3D11/Vulkan off/on tests and goldens pass; off/on differs by 4,680 pixels (max delta 81). |
| Limits | Full DrawList integration would require per-particle/indirect batch keys. | V3.16 does not merge particles with transparent meshes. | Effect-level only; approximate bounds-center depth; default queue; no refraction/backface merge; CPU segmented transparent fallback when GPU-driven is active. |

## 37. V3.17 effect GPU instancing v2: instanced draw v1

| Topic | Unity VFX Graph reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Instance indexing | `Shaders/VFXInstancing.hlsl:1-115` (`instancingCurrentCount/ActiveCount/BatchSize`, current → active → batch indirection, `VFXInitInstancing()`). | Fixed/variable-size batches select an instance and then its active/batch index. | Effect instance is derived from `gl_InstanceID / particleChunks`; particle chunk is the remainder. No active/batch indirection or variable-size prefix sum. |
| Transform data | `Shaders/VFXOutputUpdate.template:147-152`, `Shaders/ParticlePlanarPrimitives/PassVS.template:113-142` use per-instance `elementToVFX` and attributes. | Each instance has its own element matrix and state. | One `vfx.instance.transforms` buffer stores current + previous `Mat4` per effect instance at stage 15; raw columns are applied in output/MV/shadow VS. |
| Indirect draw count | `Editor/NewCompiler/Passes/OutputPass.cs:300-312` sets `SystemUsesInstancedRendering`/`instanceSplitDescs`; output update/fill indirect emits per-instance draw args. | Unity batches output draws using instanced properties/index buffers. | `fill_indirect` writes `particleChunks * effectInstances` as `numInstances`; all instances submit through one `drawIndirect` per output when visible. |
| Culling | Unity supports active/batch indirection and GPU culling. | Culled instances can be omitted from the batch. | All-or-nothing CPU fallback: any culled instance makes the whole effect use per-instance draws; no GPU compaction. |
| Verification | Unity instanced output draw path. | Prove batched draws preserve distinct transforms and fallback behavior. | Runtime 30/30 (699) covers color/MV/shadow batch + cull fallback; D3D11/Vulkan instancing color and MV screenshots are 0 diff with rotation/scale; `vfx_draws` 4 → 2. |
| Limits | Full instancing includes property/texture splits, variable-size batches, active/batch indirection, and per-instance sort state. | Unity is broader than this v1. | Fixed-size compatible groups only; V3.18 adds active indirection and V3.19 active-count args, but no split/prefix-sum/compaction; `distance`/`cameraDepth`/`custom` outputs are not grouped. |

## 38. V3.18 effect GPU instancing v3: active instance indirection

| Topic | Unity VFX Graph reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Fixed-size indexing | `Shaders/VFXInstancing.hlsl:37-54` derives `instanceIndex` from the current draw/dispatch index and clamps to the current count. | Outputs use one instance per fixed-size chunk. | `gl_InstanceID / particleChunks` remains the current effect instance; the particle chunk is the remainder. |
| Active indirection | `Shaders/VFXInstancing.hlsl:69-80` maps current -> active through `instancingIndirectAndActiveIndirect[instancingActiveIndirectOffset + instanceCurrentIndex]`; `Editor/Compiler/VFXCodeGenerator.cs:962-988` enables active indirection; `Editor/Data/VFXDataParticle.cs:1505` allocates the indirection buffer. | Unity removes culled instances from active compute/draw work. | CPU rebuilds a visible-instance list each frame and appends it to stage 15 after N transform slots; the output/MV VS maps `instanceIndex` through `u_vfxInstanceParams.z` when `w > 0.5`. |
| Output path | Unity output VS reads `_InstanceActiveIndex`/`_InstanceIndex` per-instance properties (`Editor/ShaderGraph/Templates/VFXConfig.template.hlsl`). | Material instancing supplies active and batch indices. | No material instancing; one effect-level buffer holds current/previous transforms plus the active list. |
| Partial culling | Active instances can be drawn while inactive ones are omitted. | One draw covers the active subset. | Visible count >1 uses one batch draw; `fill_indirect` still submits `totalInstances` slots and inactive slots degenerate. Visible count 1 keeps per-instance fallback. |
| Shadow | Unity shadow output can ignore camera culling for shadow casters. | Shadow keeps all effect instances. | `encodeShadow()` uses `totalInstances` with active indirection disabled and always batches N>1 instances. |
| Verification | Unity instance indexing/active indirection semantics. | Prove partial culling preserves output and MV. | New `vfx_instancing_cull` (3 instances, one off-screen): D3D11/Vulkan color and MV 0 diff; off `vfx_draws=4`, on `vfx_draws=2`; runtime 31/31 (725) and compiler 30/30 (626). |
| Limits | Unity supports batch indirection, instance/property splits, variable-size prefix sums, and GPU compaction. | This step only adds an active list. | V3.18 itself has no GPU compaction, active-count indirect args, batch indirection, property/texture split, or prefix sum; active slots beyond the visible count still execute a degenerate VS; shadow bypasses the active list. V3.19 adds active-count args but keeps the other limits. |

## 39. V3.19 effect GPU instancing v4: active-count indirect args

| Topic | Unity VFX Graph reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Batch sizes | `Shaders/VFXInstancing.hlsl:10-12` exposes `instancingCurrentCount`, `instancingActiveCount`, and `instancingBatchSize`. | Draw/dispatch work is bounded by the active batch size. | `m_activeArgsRequired` is `instancing && 0 < active < total`; color/MV args use active count, full batches keep total args. |
| Batch indirection | `Shaders/VFXInstancing.hlsl:29-31` stores active→batch and per-split current→active sections; `:81-92` maps active→batch when `instancingActiveCount < instancingBatchSize`. `Editor/Compiler/VFXCodeGenerator.cs:984-988` enables both defines; `Editor/Data/VFXDataParticle.cs:1505` allocates the indirection buffer. | Unity can address a batch smaller than the active set. | No instance split, so batch order equals active order; the V3.18 active list is the batch→current mapping and no active→batch buffer is needed. |
| Args generation | Unity output/fill-indirect path derives per-instance draw args from active/batch state. | Active count affects the draw instance count. | `prepareActiveIndirect()` lazily creates `.active.indirect` per system/sort list and dispatches the existing `fill_indirect` with `u_vfxInstanceParams.x = active`; shadow keeps the simulation-generated total args. |
| Single visible | Unity output still uses its active/batch path. | A one-instance batch should not submit all effect instances. | Visible count 1 uses active args with `particleChunks * 1` and the `u_vfx_world` fallback, avoiding the V3.17/V3.18 total-count duplicate submission. |
| Verification | Unity active-count/batch semantics. | Prove partial culling preserves output and MV, including non-contiguous active instances. | `vfx_instancing_cull` and `vfx_instancing_cull_gap` (active `[0,2]`) are D3D11/Vulkan color/MV 0 diff, off `vfx_draws=4`, on 2; runtime 31/31 (743), compiler 30/30 (626). |
| Limits | Unity supports splits, property/texture splits, variable-size prefix sums, and GPU compaction. | This step only narrows fixed-size args. | No split/batch-smaller-than-active active→batch mapping, property/texture split, prefix-sum batch, or GPU cull compaction; active list remains CPU-owned and shadow ignores it. |

## 40. V3.20 tight billboard automatic bounds v2: camera-aware AABB

| Topic | Unity VFX Graph reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Tight extents | `Shaders/VFXBoundsUtils.hlsl:73-85` `GetTightBoundingExtents_VFX()` uses the element matrix columns: `extents.x = max(abs(m00), abs(m01))`, etc. `:52-56` keeps the 2D radius fallback. | An oriented flat element gets tighter AABB extents than its bounding sphere. | Bounds kernel uses camera right/up, particle `angle`, `scale`, and `size` to build `billboardRight/Up` and `extents = 0.5*|size|*(|right|*|scale.x| + |up|*|scale.y|)`. |
| Camera basis | Unity's element matrix already contains the element orientation. | Orientation is camera-dependent for billboards. | Runtime uploads `FrameContext::cameraRight/Up` only for automatic-bounds systems via `u_vfxBoundsRight/Up`; `u_vfxBoundsParams.x` enables the tight path. |
| Fallback | Unity keeps `ComputeBoundingRadius2DFromMatrix()`. | Old/unsupported elements remain conservative. | V3.13 `radius = 0.5*|size|*length(scale.xy)` remains fallback when the tight flag is off or `angle` is absent (angle=0). |
| Assets | Unity recompiles the graph for bounds changes. | The generated bounds kernel is embedded per system. | Only `auto_bounds.vfxb` is rebaked; `auto_bounds` reference logs tight y/z `±0.6/±0.75` instead of the old sphere `±0.6414/±0.8914`. |
| Verification | Unity editor-level bounds. | Prove generated formula and real GPU readback on both backends. | Runtime 31/31 (751) checks camera uniforms/readback; compiler 30/30 (631) checks the source; new `run_vfx_auto_bounds.cmake` checks D3D11/Vulkan bounds and tight y/z; 90 VFX CTest, 31 assets, CTest 146. |
| Limits | Unity supports axis/angle/pivot tight OBB and mesh bounds. | V3.20 only tightens the billboard AABB. | Still AABB, not OBB; no mesh/3D extents or OBB padding. Camera changes while paused do not dispatch new bounds; readback remains asynchronous. |

## 41. V3.21 cull-aware visible instance bounds

| Topic | Unity VFX Graph/renderer reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Per-instance bounds | `Shaders/VFXBoundsUtils.hlsl:150-168` writes min/max at `boundsBufferBaseIndex = instanceIndex * 6`; `Editor/Data/VFXDataParticle.cs:928-938` marks automatic bounds. | Bounds are owned per instance and can be resolved against visibility. | `instanceBounds(i)` remains the per-instance transformed AABB; V3.21 adds `visibleBounds()` as the union of non-culled valid instance bounds. |
| Effect-level sort | Unity renderer culls instances before submitting visible renderers. | A culled instance must not influence the visible set's sort position. | `ForwardRenderer::addTransparentFramePasses()` uses `visibleBounds()` for the V3.16 sort center; invalid visible bounds fall back to the primary instance position. |
| Full bounds | Renderer diagnostics/debug still expose the complete effect extent. | Culling and debug may need different aggregates. | `bounds()` remains the all-instance union; only transparent ordering and the new API use the culled subset. |
| Cull updates | Visibility changes are consumed when the renderer updates culling. | Sort should follow the latest cull state available in the frame. | `refreshBounds()` and `setCulled()`/`setInstanceCulled()` refresh the cached visible bounds; the next `updateVfx` consumes camera changes. |
| Verification | Unity per-instance bounds/culling. | Prove the visible aggregate excludes culled instances and recovers. | Runtime 31/31 (761) checks all-visible, one-culled `[2,4]`, all-culled invalid, and restored bounds; 90 VFX CTest, 98/98 VFX tests, 8/8 adapter, 318/33,587 hbg tests, 31 assets, CTest 147. |
| Limits | Unity can interleave individual VFX renderers with transparent objects. | This step only corrects the aggregate key. | Still one effect-level key per instanced group; no per-instance/per-particle transparent interleave, GPU cull compaction, or shadow active list. |

## 42. V3.22 fixed-size active instance split

| Topic | Unity VFX Graph reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Batch sizes | `Shaders/VFXInstancing.hlsl:10-12` exposes current/active/batch counts; `:81-92` maps active→batch when the batch is smaller than active. | Draw work can be bounded by a batch size. | `EffectDesc::instanceBatchLimit` / `PipelineSettings::vfxInstanceBatchSize` / `--vfx-instance-batch=<n>`; 0 means one full active batch. |
| Active→batch mapping | `Shaders/VFXInstancing.hlsl:29-31` stores active→batch and current→active indirection; `Editor/Compiler/VFXCodeGenerator.cs:984-988` enables it. | Active and batch indices can differ. | No instance split, so batch order equals active order; batch-local index is resolved as `activeBase + batchOffset`. No separate active→batch buffer. |
| Args | Unity derives per-batch draw args from the batch state. | Each batch gets its own instance count. | `BatchIndirectRuntime` creates `.active.indirect` / `.active.indirect.1...`; `fill_indirect` writes each batch's `particleChunks * localInstances`. |
| Shader | Unity output VS receives `_InstanceActiveIndex`/`_InstanceIndex` per instance. | Batch-local index must map to a current instance. | Existing generated output/MV VS is unchanged; `u_vfxInstanceParams.z` carries `activeBase + batchOffset` and the V3.18 active list maps to current. |
| Shadow | Shadow output can keep all effect instances. | Camera culling need not split shadow batches. | V3.22 itself leaves shadow at one total batch; V3.23 applies the same limit to total-instance shadow batches while still ignoring the active list. |
| Verification | Unity active/batch semantics. | Prove split preserves pixels and cull mapping. | Runtime 32/32 (792): limit 2 on 3 active gives args `{3,2,96,1}` / `{3,1,98,1}`; culling the middle gives `[0,2]`. Instancing fixture limit 1 emits 4 draws and is 0 diff on D3D11/Vulkan color/MV; cull fixtures also remain 0 diff, including active `[0,2]`. |
| Limits | Unity supports instance/property/texture splits, variable-size prefix sums, and GPU compaction. | This step only slices the active list. | Fixed-size contiguous batches; no property/texture split, prefix-sum batch, independent active→batch buffer, or GPU cull compaction. `instanceBatchLimit` is creation-time only. |

## 43. V3.23 fixed-size shadow instance split

| Topic | Unity VFX Graph reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Draw offset | `Shaders/VFXInstancing.hlsl:5,10-17` exposes current/active/batch counts and `instancingCurrentOffset`; `:37-54` adds the offset to a fixed-size current index. | A shadow batch-local instance must resolve to the global transform slot. | `vfx_shadow.vs.sc` adds `u_vfxInstanceParams.z` to the batch-local instance index. |
| Batch sizing | `Editor/Compiler/VFXCodeGenerator.cs:185-186` emits `instanceIndex` at task entry; shadow is another instanced task. | Shadow can use the same batch limit but must include every effect instance. | `refreshDrawInstancing()` computes `shadowBatchSize/Count` from total instance count and `instanceBatchLimit`, independent of active color/MV batches. |
| Args | Unity derives per-draw args from its current/batch state. | Each shadow batch needs its own instance count. | `SystemRuntime::shadowIndirect` holds `.shadow.indirect[.N]`; `prepareShadowIndirect()` fills each with `particleChunks * localInstances` and caches by `m_shadowArgsSerial`. |
| Submission | Shadow receives the same instance offset semantics as other draws. | Camera culling must not remove shadow instances. | `encodeShadow()` loops total batches with `{totalInstances, localInstances, batchOffset, 0}` and never reads the active list. |
| Verification | Unity instancing offset semantics. | Prove batch-local shadow instances map to the right transforms. | Runtime 33/33 (814): 3 instances, limit 2 gives two shadow draws and params `{3,2,0,0}` / `{3,1,2,0}`; culling does not change shadow batching. DXBC/SPIR-V shader compile passes. Manual D3D11/Vulkan smoke on 3 local shadow instances, limit 1: `vfx_shadow_draws` 4 → 12 and 0-diff shadow atlas; the shared manifest needed temporary color-pyramid placeholders due to a parallel edit. |
| Limits | Unity supports property/texture splits, variable-size prefix sums, and GPU compaction. | This step only slices shadow by total instance count. | No shadow active list, GPU cull compaction, property/texture split, prefix-sum batch, or active→batch buffer. `instanceBatchLimit` is creation-time only. |

## 44. V3.24 VFX transparent per-batch insertion

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Transparent ordering | HDRP `Runtime/RenderPipeline/HDRenderPipeline.cs:3460-3475` builds transparent RendererLists with `SortingCriteria.CommonTransparent \| RendererPriority`; `HDRenderPipeline.RenderGraph.cs:1872,1902` submits all transparent forward categories through the same sorted list. | Transparent items are sorted at draw/submesh granularity, not whole materials/effects. | V3.24 keeps the V3.16 transparent key but emits one submission per active instance batch; `n=1` gives per-instance granularity. |
| Batch mapping | Unity `Shaders/VFXInstancing.hlsl:5,10-17,37-54` defines fixed-size current offset; V3.22/V3.23 use it for color/MV/shadow. | The transparent split must use the same active batch/args as the color pass. | `Effect::outputBatchCount/outputBatchSize` expose the V3.22 active batch; `Runtime::encodeOutputEffectBatch` reuses `prepareActiveIndirect()` and `.active.indirect[.N]`. |
| Batch bounds | Unity VFX culling/sorting uses per-instance bounds; `Shaders/VFXBoundsUtils.hlsl:150-168` writes per-instance results. | Each submission needs a representative transparent depth. | ForwardRenderer unions non-culled `instanceBounds()` per active batch and uses the union center as the transparent key; culled instances are skipped. |
| Visibility | Shadow keeps all instances; camera culling affects visible color/MV. | Batch insertion must not change shadow or MV semantics. | Only color output passes are per-batch; MV runs once after transparent segments and shadow still draws total instances. |
| Defaults | HDRP transparent sorting is pipeline behavior. | Existing effect-level behavior must remain stable. | Requires `--vfx-transparent-sort` plus non-zero `--vfx-instance-batch`; `0` keeps V3.16 effect-level key. No new setting/asset/shader. |
| Verification | HDRP transparent RendererList + Unity batch semantics. | Prove order changes and mapping survives cull. | Runtime 34/34 (843): limit-1 batch 1 uses `active.indirect.1` and `{3,1,97,1}`; cull middle → 2 batches over `[0,2]`. New D3D11/Vulkan `vfx_transparent_batch_order`: 3 grouped instances + panel, `batches=1/3`, `vfx_draws=2/6`, order diff 4,680 px/max81, cross-backend max1. |
| Limits | Unity has per-renderer transparent ordering and particle-internal sorting. | Batch granularity is still coarser than per-particle. | V3.24 itself has no per-particle insertion; V3.25 adds a depth-band approximation. Pre-refraction/backface merge and GPU-driven transparent merge are still missing; batch size >1 cannot interleave transparent objects inside the batch. |

## 45. V3.25 Mesh/Ribbon outputs + per-particle transparent bands

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Mesh output | Unity `Editor/Models/Contexts/Implementations/VFXMeshOutput.cs:10` defines mesh output; `VFXPlanarPrimitiveOutput.cs:26-55` covers planar output variants. | A mesh output uses per-particle mesh geometry, not a billboard quad. | V1 of this feature supports built-in `cube` (36 vertices) and `triangle` (3 vertices); external mesh asset/submesh/material slots remain future work. |
| Ribbon output | Unity `Editor/Models/Contexts/Implementations/VFXComposedParticleStripOutput.cs:17` and `VFXQuadStripOutput.cs:8` define ribbon/strip output families. | A ribbon is a strip along particle history. | V1 emits one camera-facing segment from `oldPosition`→`position` with `size/scale` width; multi-segment history is not implemented. |
| Asset encoding | Unity outputs carry vertex/index buffers and output-specific geometry. | The output needs a vertex count distinct from the quad's 6. | OUTPUTS reserved byte 23 stores per-particle vertex count (0=legacy 6, cube=36, triangle=3, ribbon=6); record size/version unchanged. |
| Per-particle transparent merge | HDRP `HDRenderPipeline.cs:3475,3498` sorts transparent renderers by CommonTransparent/RendererPriority. | The desired granularity is particle depth, not whole effect/batch. | `--vfx-particle-sort` compares particle camera distance against distance-monotonic scene transparent items and emits depth-band passes; band-outside particles are degenerate in VS. |
| Runtime encoding | Unity particle sorting uses per-particle sort data and GPU draws. | Avoid CPU readback of every particle while still allowing objects between particles. | `Effect::supportsParticleTransparentSort` gates on all-transparent outputs; `encodeOutputEffectParticleBand` writes `u_vfxParticleBand` and keeps active-list/instancing/cull paths. |
| Limits | Unity has full mesh asset support, strip history, and renderer sorting. | v1 should remain bounded. | No external mesh asset, multi-segment ribbon, true strip history/MV, pre-refraction/backface merge, true per-surface pixel interleave, or GPU particle compaction. V3.26 adds built-in mesh/ribbon shadow and mesh MV. |

## 46. V3.26 Mesh/Ribbon shadow + motion vectors

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Shadow/MV applicability | Unity `Editor/Models/Contexts/Implementations/VFXMeshOutput.cs:16` and `VFXQuadStripOutput.cs:29` return true for `implementsMotionVector`; mesh `PassShadowCaster.template:17-18` and `PassVelocity.template:12` reuse the same mesh vertex generator. | Mesh/ribbon outputs need shadow and motion-vector programs, not only a color VS. | `castShadows` and `generateMotionVector` are accepted for built-in mesh/ribbon; the shared `vfx.shadow`/`vfx.motionVectors` programs expand the selected geometry. |
| Geometry selection | Unity mesh `Pass.template:73-103` builds `elementToVFX` and uses the mesh's own vertex stream; its `VFXVertexComputeCurrentAndPreviousClipPos` handles MV. | Every pass must agree on local vertex count and geometry mode. | `u_vfxGeometryParams={vertexCount, mode}` where 0=quad, 1=cube, 2=triangle, 3=ribbon; runtime sets it per output for shadow and MV. |
| Shadow args | Unity indirect draw state is per output/task. | Mesh shadow needs `count * 36` vertices rather than `count * 6`. | `prepareShadowIndirect()` caches per vertex count: `.shadow.indirect.36`/`.3` for mesh, `.shadow.indirect` for six-vertex quad/ribbon; V3.23 total-instance batching is preserved. |
| Mesh position | Unity `GetElementToVFXMatrix` includes particle `position`; V3.25 omitted it in the generated mesh VS. | Mesh vertex must be offset by the particle position before the effect/instance transform. | V3.26 emits `rotated + position`; `mesh_visual.vfxb` is rebaked. |
| Ribbon MV | Unity strip output uses strip history for previous positions (`VFXQuadStripOutput.cs:29` + strip data). | Historical strip vertices are unavailable in the one-segment V3.25 model. | V3.26 approximates previous ribbon clip by translating the current segment by `previousEndpoint - currentEndpoint`; this is explicitly not full strip history. |
| Asset encoding | Unity serializes output-specific geometry. | A six-vertex ribbon must be distinguishable from a six-vertex quad in a fixed OUTPUTS record. | OUTPUTS `flags:u32` bit1 marks ribbon; bit0 remains texture-presence. `.vfxb` v6 record size/version unchanged; only `ribbon_visual.vfxb` changes for the flag. |
| Verification | Unity compiles shadow/MV variants per geometry. | Prove shader compilation, runtime args, and output flags. | runtime 36/36 (886), compiler 32/32 (680), VFX 99/99, adapter 8/8 (328), 35 asset checks, 4+4 shadow/MV shader variants; CTest 158; the V3.25 mesh/ribbon and particle-sort GPU CTests pass 4/4 on D3D11/Vulkan. |

## 47. V3.27 Mesh/Ribbon automatic bounds

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| 3D element extents | `Shaders/VFXBoundsUtils.hlsl:41-65` (`ComputeBoundingRadius3DFromMatrix`, `GetBoundingRadius3D_Local`); `:73-85` (`GetTightBoundingExtents_VFX`) | An automatic bound must include the element's actual 3D extent, not only its flat billboard radius. | `makeBoundsSource()` expands cube/triangle extents from `halfSize=0.5*abs(size)*abs(scale)` with Z-axis `angle`; triangle uses `z=0`. |
| Ribbon segment | `Shaders/VFXBoundsUtils.hlsl:150-168` writes per-instance bounds; Unity strip outputs render finite-width segments. | A one-segment ribbon must include both endpoints and its width. | Bounds use `min/max(position, oldPosition)` expanded by `0.5*ribbonWidth`; `ribbonWidth` matches the ribbon VS (`max(abs(size)*max(abs(scale.x),1e-4),1e-4)`). |
| Mixed outputs | Unity computes bounds from compiled output/geometry data. | A system with several outputs needs the union of their extents. | Per-particle `boundsMin/boundsMax` start at infinities and are unioned across quad/mesh/ribbon output types before FloatFlip atomics. |
| Quad compatibility | `Shaders/VFXBoundsUtils.hlsl:52-59` keeps the 2D billboard radius; V3.20 adds camera-aware extents. | The new mesh/ribbon paths must not alter existing quad bounds. | Quad-only systems emit the V3.20 source verbatim; `auto_bounds` remains byte-identical and its D3D11/Vulkan reference test passes. |
| OBB boundary | Unity `GetElementToVFX` uses `axisX/Y/Z`, `angleX/Y/Z`, and `pivotX/Y/Z`. | Unity can build a tight oriented element matrix. | hdrp-bgfx only has `angle` (Z) and `scale`; V3.27 is a tightly-fitted AABB, not full OBB. |
| Verification | Unity editor-level bounds. | Prove generated source and real GPU readback. | Compiler 32/32 (680); mesh reference `min=(-1,-2,-3)/max=(1,2,3)` and ribbon `min=(-1,-1,-1)/max=(1,1,1)` on D3D11/Vulkan; VFX 99/99 (38,300), runtime 36/36 (886), adapter 8/8 (328), asset check 35/35, editor roundtrip 35 assets, CTest 158. |
| Limits | Unity supports axis/angle/pivot OBB and external mesh geometry. | V3.27 must remain a bounded AABB extension. | No external mesh/submesh, tangent/UV/material slots, pivot/axis attributes, OBB padding, multi-segment ribbon, or per-segment OBB. Bounds remain async GPU readback. |
## 48. V3.28 External mesh v1（OBJ）

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Mesh output source | `Editor/Models/Contexts/Implementations/VFXMeshOutput.cs:10-22`; `VFXStaticMeshOutput.cs:13-50` | Mesh outputs render a mesh per particle or a static mesh with a dedicated shader. | `type:"mesh", "mesh":"file.obj"` loads one external OBJ; built-in cube/triangle remain. |
| Element transform | `Shaders/VFXCommon.hlsl:693-715` (`GetElementToVFXMatrix`) | Local mesh vertices are scaled/rotated and offset by particle position. | Color/shadow/MV apply `size*scale`, Z `angle`, then particle `position`; external vertices come from stage 11. |
| Asset transport | Unity imports a Mesh asset/submesh/material. | The baked asset must carry enough geometry for runtime draws. | Optional `MESH` section stores expanded position/normal/UV floats; `.vfxb` version 6 and OUTPUTS 32B unchanged; flags bit2 marks external. |
| Bounds | `Shaders/VFXBoundsUtils.hlsl:41-85` | Automatic bounds include the element's 3D extent. | `meshCenter`/`meshHalf` from the OBJ AABB are scaled by `size*scale`, Z-rotated, and unioned with other outputs. |
| Shadow/MV | Unity provides mesh shadow and motion-vector variants. | External mesh must use the same geometry for shadow/MV. | Static shadow/MV VS read stage 11 in geometry mode 4; MV reuses the current vertex with `position`/`oldPosition`. |
| Verification | Unity mesh importer and renderer tests. | Prove baked data, runtime binding, GPU bounds, and visible color. | Compiler 33/33 (704), runtime 36/36 (911), external bounds 2/2, mesh/ribbon 2/2 with green-pixel check, asset check 37/37, CTest 160/VFX 116. |
| Limits | Unity supports multi-mesh, submeshes, materials, tangents, skinning, and morph targets. | v1 must remain bounded. | Single OBJ primitive, one external mesh per asset, ≤255 expanded vertices, no index buffer, submesh/material/tangent/skinning/morph targets; AABB bounds only. |

## 49. V3.29 Ribbon history v1（2 段 trail）

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Strip output source | Editor/Models/Contexts/Implementations/VFXQuadStripOutput.cs:17; VFXComposedParticleStripOutput.cs:17 | Unity has dedicated particle-strip outputs with strip topology and history. | Only ribbon output is extended; no new JSON/output type and no true particle-strip system. |
| History | Unity strip particles keep a strip history. | Geometry needs more than the previous frame endpoint. | Internal Float3 __vfxRibbonHistory at layout offset 27; init sets position, update copies oldPosition before oldPosition is overwritten. |
| Geometry | Unity's strip template builds a multi-vertex strip. | A trail needs at least two segments for the first history step. | Ribbon vertexCount 6→12; color/shadow build two camera-facing quads with a shared middle edge; UV.x spans 0..1. |
| Motion vectors | Unity has strip-specific previous geometry. | Previous strip should use the prior strip points. | Current [p0,p1,p2], previous [p1,p2,p2+(p2-p1)]; third previous point is extrapolated. |
| Bounds/runtime | Unity bounds cover strip geometry. | Include all history endpoints and use 12 vertices in indirect/shadow args. | Bounds include history; output args and u_vfxIndirectVertices are 12; u_vfxGeometryParams={12,3}. |
| Verification | Unity strip tests. | Prove layout lifecycle, geometry source, bounds, and visible ribbon. | Compiler 33/33 (712), runtime 36/36 (921), ribbon bounds 2/2, mesh/ribbon 2/2 with orange-pixel check, static shadow/MV 4+4 variants, CTest 160/VFX 116. |
| Limits | Unity supports arbitrary strip history/topology and per-segment UV. | Keep the increment bounded. | Two segments, fixed frame history, linear previous extrapolation, no per-segment tiling/fade/vertical texture/full strip MV; full asset check excluded due parallel lit/shadow/soft drift. |

## 50. V3.30 Ribbon UV modes v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Strip UV settings | `VFXQuadStripOutput.cs:13-17`; `VFXComposedTopology.cs:86-90` | `tilingMode` defaults to Stretch; `swapUV` defaults false. | JSON `tilingMode:"stretch"` / `"repeatPerSegment"` and `swapUV:bool` only for ribbon. |
| Stretch UV | `PassVS.template:53-54`; `VFXConfigPlanarPrimitive.template.hlsl:65-67` | UV.x is the strip index ratio across the whole strip. | Two-segment ribbon writes `(segment + corner.x) * 0.5`; this is the default and preserves V3.29 source/bytes. |
| Per-segment UV | `PassVS.template:55-56`; `VFXConfigPlanarPrimitive.template.hlsl:67-68` | Each segment repeats UV.x 0..1. | `tilingMode:"repeatPerSegment"` writes `corner.x`. |
| Swap UV | `PassVS.template:65-66`; `VFXConfigPlanarPrimitive.template.hlsl:80-81` | UVs are swapped with `float2(1.0 - uv.y, uv.x)`. | `swapUV:true` applies the same formula after stretch/per-segment. |
| Transport/runtime | Unity uses material/shader defines. | UV mode must survive baking and shadow alpha clipping. | OUTPUTS flags bit3=swap, bit4-5=tiling; shadow/MV receive `{12,3,tiling,swap}` in `u_vfxGeometryParams`; default flags/uniform are 0. |
| Verification | Unity strip shader variants. | Prove parser, baked source, binary roundtrip, and runtime uniforms. | Parser tests; compiler 34/34 (724); runtime 36/36 (923); temporary non-default ribbon bake; default mesh/ribbon 2/2; static shadow/MV 4+4 variants; CTest 160/VFX 116. |
| Limits | Unity also supports Custom texCoord, flipbooks, and per-segment controls. | Keep this increment to two tiling modes and swap. | V3.32 later added output-level Custom texCoord; still no flipbook/UV animation, independent segment UV, arbitrary segment count, or checked-in non-default UV asset in this step. |

## 51. V3.31 Ribbon segments v2

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Strip history | `VFXQuadStripOutput.cs:13-17`; `VFXComposedTopology.cs` strip particles | Unity keeps a per-particle strip topology/history. | Fixed frame history with 2–7 segments; no arbitrary topology or lifetime. |
| Segment count | `PassVS.template` strip index and UV ratio | Output needs one point per strip endpoint. | JSON `"segments":2..7`; vertex count is `segments * 6` (7 segments = 42). |
| History storage | Unity strip attributes are per-particle strip data. | Each extra segment needs an older endpoint. | Internal Float3 histories at word 27 + 3*i; `__vfxRibbonHistory` through `...5` for seven segments. |
| Geometry | `PassVS.template` strip quads | Shared-edge camera-facing quads over the point list. | `segments+1` points and `segments` quads; shadow derives count from `u_vfxGeometryParams.x / 6`. |
| Motion vectors | Unity strip previous geometry | Previous strip should use prior points. | Current point set and previous shifted set; final previous point is linear extrapolation. |
| Bounds | Unity bounds cover strip history. | Include every history endpoint. | Automatic bounds merge position/oldPosition/all histories plus width. |
| Verification | Unity strip tests. | Prove parser, layout, shader source, args, and visible geometry. | Compiler 36/36 (751); runtime 36/36 (934); hbg_vfx_tests 99/99 (38,317); focused asset check 3/3; D3D11/Vulkan magenta 183 px; static shadow/MV 4 variants; CTest 160/VFX 116. |
| Limits | Unity supports arbitrary strip counts and topology. | Keep this increment bounded. | Max seven segments; eight hits a D3DCompile internal error; V3.32 adds output-level Custom texCoord but still no flipbook/per-segment controls; seven-segment shadow/MV are compile/runtime-mock only. |

## 52. V3.32 Ribbon UV custom v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Custom UV setting | `VFXQuadStripOutput.cs:41-69`; `VFXComposedTopology.cs:91-109` | `StripTilingMode.Custom` exposes a `texCoord` slot and adds it to GPU expressions. | `tilingMode:"custom"` plus finite `texCoord` number or graph float property name; ribbon-only and custom-only. |
| UV generation | `PassVS.template:53-67` | Custom sets UV.x to `texCoord`; UV.y is `(id & 2) * 0.5`; swap uses `float2(1 - uv.y, uv.x)`. | Color VS emits `vec2(texCoord, corner.y)` or swapped `vec2(1 - corner.y, texCoord)`; property form uses `u_vfxProp_<name>.x`. |
| Transport | Unity shader/material property. | UV mode must survive baking without changing geometry or shadow/MV. | OUTPUTS flags bit4-5 tiling=2; no new section/record. Shadow/MV ignore UV and keep the same ribbon geometry. |
| Runtime binding | Unity binds the output slot. | Unlit custom output needs its property uniform. | Color pass binds property uniforms when `program.lit`, `ribbonTiling == Custom`, or (V3.33) `uvMode == ScaleAndBias`; no public API change. |
| Fixture/verification | Unity material variants. | Prove parser, generated source, binary flags, and runtime property uniform. | `ribbon_custom_uv` (3 segments, `UOffset=0.25`); compiler 36/36 (760), runtime 36/36 (948), hbg_vfx_tests 99/99 (38,327), focused asset check 4/4, CTest 160/VFX 116, 39 assets. |
| Limits | Unity supports editable slots/expressions. | Keep the increment to output-level values. | No per-particle `texCoord` or ShaderGraph slot expression; no editor field; no custom UV GPU pixel test; Custom assets require V3.32 runtime. |

## 53. V3.33 UV scale/bias v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| UV mode | `VFXAbstractParticleOutput.cs:346-385`; `VFXParticleCommon.template:26-29` | `UVMode.ScaleAndBias` collects `uvScale`/`uvBias` slots and applies `uv * scale + bias`. | `uvMode:"scaleAndBias"` with constants or graph vector2 property names. |
| Output scope | Unity supports all UV-capable outputs. | Apply to quad/mesh/ribbon color UVs. | Quad, mesh and ribbon color VS append the transform after their base UV; shadow/MV ignore UV. |
| Transport | Unity shader parameters. | Keep binary/record unchanged. | OUTPUTS flags bit6-7 store mode; constants are baked, property uniforms are declared and bound at runtime; no new section/API. |
| Fixture/verification | Unity material variants. | Prove parser, generated source, flags and runtime uniform values. | `uv_scale_visual` (`UVScale=[2,3]`, `UVBias=[0.1,0.2]`); compiler 36/36 (766), runtime 36/36 (959), hbg_vfx_tests 99/99 (38,339), focused check 5/5, CTest 160/VFX 116, 40 assets. |
| Limits | Unity supports flipbook and per-particle UV data. | Keep this to output-level scale/bias. | No flipbook/UV animation, per-particle UV, editor field, or GPU pixel test; old runtime ignores flags bit6-7. |

## 54. V3.34 UV flipbook v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Flipbook mode | `VFXAbstractParticleOutput.cs:346-385,478-490` | `UVMode.Flipbook` uses `flipBookSize` and `texIndex`/`texIndexBlend` attributes. | `uvMode:"flipbook"` with `flipbookSize` grid; no `texIndex` attribute. |
| Frame selection | `FlipbookPlay.cs` uses framerate/cycles/range/blend via texIndex. | Frame can be animated per particle. | V3.34 derives one frame from `age / lifetime` over the atlas; no player block, cycles, blend, or ranges. |
| SubUV mapping | `VFXCommon.hlsl:786-834` `GetSubUV` | `tile=(fmod(index,cols), rows-1-floor(index/cols))`, then `(tile+uv)/grid`. | Same row-flipped tile mapping in generated color VS. |
| Transport/runtime | Unity renderer parameters. | Keep binary geometry and shadow/MV unchanged. | OUTPUTS flags bit6-7=2; grid baked or `u_vfxProp_<name>.xy`; property uniforms bound for flipbook outputs; no new section/API. |
| Fixture/verification | Unity flipbook material variants. | Prove parser, generated source, binary mode, and runtime property uniform. | `flipbook_visual` (`Grid=[2,2]`); compiler 36/36 (773), runtime 36/36 (966), hbg_vfx_tests 99/99 (38,349), focused check 6/6, CTest 160/VFX 116, 41 assets. |
| Limits | Unity supports texIndex animation, blending, cycles, rows/columns. | Keep this increment to age-driven atlas selection. | No texIndex/texIndexBlend, Flipbook Player, frame blending, cycles/range, editor field, or GPU pixel test; old runtime ignores flags bit6-7. |

## 55. V3.35 texIndex + Flipbook Player v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| texIndex attribute | `VFXAttributesManager.cs:39` | Standard Float default 0; animation frame for Flipbook UV. | Optional internal `texIndex` Float inserted after ribbon history for graphs with a flipbook output; name reserved; old graphs unchanged. |
| SubUV mapping | `VFXCommon.hlsl:786-834` `GetUVData`/`GetSubUV` | `frameIndex=texIndex-frac(texIndex)`, `tile=(fmod(index,cols), rows-1-floor(index/cols))`. | Color VS reads `Load_texIndex()`, wraps by `cols*rows`, floors, then same row-flipped tile; V3.34 age/lifetime read removed. |
| Flipbook Player | `FlipbookPlay.cs:18-24,339-414` | FrameRate/Cycles with ranges, random/curve modes, blending and reverse. | `flipbook_play`: Cycles (default) and constant FrameRate; `cycles`, `frameRate`, `startOffset`, `reverse`; frameCount from first flipbook output. |
| Transport/runtime | Unity renderer parameters. | Keep binary geometry and shadow/MV unchanged. | OUTPUTS flags bit6-7=2, no section/record; runtime binds flipbook property uniforms; `set_random`/`custom_hlsl` can write texIndex. |
| Fixture/verification | Unity flipbook material variants. | Prove parser, generated source, layout, player source and runtime property binding. | `flipbook_visual` cycles=1 plus `flipbook_texindex_visual` random texIndex (4x4); compiler 36/36 (791), runtime 36/36 (973), hbg_vfx_tests 99/99 (38,358), focused check 7/7, CTest 162/VFX 116, 42 assets. |
| Limits | Unity supports texIndexBlend, ranges, random/curve rates and blends. | Keep this to a player v1. | No texIndexBlend/frame blending, row/column/start-end ranges, random/curve rates, editor field, or GPU pixel test; FrameRate ignores startOffset. |

## 56. V3.36 Flipbook frame blending v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Blend mode | `VFXAbstractParticleOutput.cs` flipbook interpolation setup | Flipbook output can enable frame interpolation. | `flipbookBlend:true` only with `uvMode:"flipbook"`; flags bit8 and `AssetProgram.flipbookBlend`. |
| Frame pair | `VFXCommon.hlsl:793-806` `GetUVData` | `frameBlend=frac(texIndex)`, current UV from `frameIndex`, second from `frameIndex+texIndexBlend`, `data.blend=frameBlend`. | VS computes current/next tiles with `mod(floor(raw)+texIndexBlend, frameCount)` and `v_frameBlend=frac(raw)`; extra TEXCOORD2/3. |
| FS sampling | `VFXParticleCommon.template:106-126` | Interpolates two texture samples when `USE_FLIPBOOK_INTERPOLATION`. | Unlit/lit/soft color FS use `mix(sample(v_uv), sample(v_uv2), saturate(v_frameBlend))`; non-blend source stays V3.35. |
| Attribute/player | `VFXAttributesManager.cs:39-40`; `FlipbookPlay.cs` | `texIndexBlend` default 1; player adjusts blend at range boundaries. | Blend graphs add reserved `texIndexBlend` after `texIndex`; `flipbook_play` writes ±1 for reverse. No range/clamp logic. |
| Fixture/verification | Unity flipbook interpolation materials. | Prove parser, binary flag, dual-UV source, runtime flag, and asset baking. | `flipbook_blend_visual` (Grid=[2,2], cycles=2), 43 assets; compiler 36/36 (805), runtime 36/36 (981), hbg_vfx_tests 99/99 (38,364), focused 8/8, CTest 162/VFX 116. |
| Limits | Unity supports ranges, blend clamp and per-range strides. | Keep this as basic frame blending. | No range/row-column/start-end, random/curve rates, blend clamp, editor field, or GPU pixel test; modulo wrap. |
## 57. V3.37 Flipbook range and blend clamp v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Range settings | `FlipbookPlay.cs:18-59` | Range mode, row/column/start-end, clamp, reverse. | `animationRange`/`clampBlending` literals plus `index`/`frameRange` expressions on `flipbook_play`; constants validated. |
| Range setup | `FlipbookPlay.cs:329-401` | `firstFrame`, `lastFrame`, `rangeLength`, `stride`; row/column/start-end inclusive. | Shader derives first/length/stride from first flipbook output; `flipbookRow`, `flipbookColumn`, `startEndFrames`; atlas bounds clamped. |
| Player math | `FlipbookPlay.cs:339-403` | Cycles range wrap and `texIndexBlend` at range boundaries; clamp pins first/last half-frame. | Cycles uses `first + mod(startOffset ± cyclePhase*length, length)*stride`; blend writes signed next-frame delta; clamp uses `0.5/(cycles*length/lifetime)`. |
| Fixture/verification | Unity Flipbook Player materials. | Prove parser, range source, blend delta, runtime bake. | `flipbook_range_visual` (Grid=[2,2], startEnd=[1,3], clamp), 44 assets; compiler 36/36 (832/708), runtime 36/36 (989), hbg_vfx_tests 99/99 (38,378), focused 9/9, CTest 162/VFX 116. |
| Limits | Unity also has FrameRate custom range, random/curve rates, curve remap. | Keep range to Cycles v1. | No FrameRate range/`useCustomRange`, random/curve rate, curve remap, editor field, or GPU pixel test; shadow/MV ignore UV. |
## 58. V3.38 Flipbook FrameRate custom range v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Custom range switch | `FlipbookPlay.cs:42,67` | `useCustomRange` enables range for FrameRate; Cycles always uses range. | Literal `useCustomRange` (default false); FrameRate ranges require it, Cycles ignores it. |
| Range playback | `FlipbookPlay.cs:327-401` | FrameRate advances by `framerateValue*deltaTime` and wraps inside the selected range. | Normalizes out-of-range `texIndex` to range first, advances `frameRate*VFX_DT` in range units, wraps within first/length/stride; column retains its sub-frame fraction in `texIndex`. |
| Blend/clamp | `FlipbookPlay.cs:69,391-414` | Range writes `texIndexBlend`; clamp is a Cycles interpolation setting. | Range paths write signed next-frame delta; `clampBlending` remains Cycles-only; FrameRate custom range reuses the V3.36 mix. |
| Fixture/verification | Unity Flipbook Player materials. | Prove parser, range source, runtime bake. | `flipbook_framerange_visual` (Grid=[2,2], frameRate=24, row=1, blend), 45 assets; compiler 36/36 (843/719), runtime 36/36 (997), hbg_vfx_tests 99/99 (38,383), focused 10/10, CTest 162/VFX 116. |
| Limits | Unity also has Random/OverLifetime/BySpeed/Custom rates and curve remap. | Keep FrameRate range v1. | No random/curve rates or cycles, `RandomFullCycle`, curve remap, FrameRate clamp, editor field, or GPU pixel test; shadow/MV ignore UV. |
## 59. V3.39 Flipbook random rate modes v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| FrameRate modes | `FlipbookPlay.cs:21-30,352-360` | Constant or random frame rate; curve/by-speed/custom modes. | `frameRateMode:"constant"` or `"random"`; random uses a `[min,max]` pair and stable per-particle random. |
| Cycles modes | `FlipbookPlay.cs:32-39,60-65,361-364` | Constant, Random, RandomFullCycle. | `cyclesMode:"constant"`, `"random"`, or `"randomFullCycle"`; random pair is scalar in constant mode and `[min,max]` otherwise. |
| Random source | `FIXED_RAND(seed)` / `FIXED_RAND_INT(seed)` in `FlipbookPlay.cs:355,363` | Per-particle random from block/system seed. | `vfxRand(a_seed ^ blockSeed(path,"flipbook_play"))`; no user seed field yet. RandomFullCycle floors endpoints before inclusive integer selection. |
| Fixture/verification | Unity Flipbook Player materials. | Prove parser, random source, runtime bake. | `flipbook_random_visual` (Grid=[2,2], randomFullCycle [1,2], blend), 46 assets; compiler 36/36 (862/738), runtime 36/36 (1005), hbg_vfx_tests 99/99 (38,391), focused 11/11, CTest 162/VFX 116. |
| Limits | Unity also has curve/BySpeed/Custom rates, custom curves and seed inputs. | Keep random modes v1. | No user seed, curve/BySpeed/Custom rates, randomFullCycle exact Unity modulo, curve remap, editor field, or GPU pixel test; shadow/MV ignore UV. |
## 60. V3.40 Flipbook curve FrameRate modes v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| FrameRate curve modes | `FlipbookPlay.cs:21-30,352-360` | OverLifetime/BySpeed/Custom sample the frameRate curve. | `frameRateMode:"overLifetime"`, `"bySpeed"`, or `"custom"`; `frameRate` names a graph Curve property. |
| OverLifetime | `FlipbookPlay.cs:356` | `SampleCurve(frameRate, age/lifetime)`. | `vfxSampleCurve_<name>(VFX_LIFETIME_RATIO)`; lifetime ratio is clamped by the LUT sampler. |
| BySpeed | `FlipbookPlay.cs:357` and `:96-114` | Normalize speed by `(length(velocity)-min)/(max-min)`, then sample the curve. | New `speedRange` pair (default `[0,1]`); generated code uses `saturate((length(a_velocity)-min)/max(max-min,1e-5))` and marks `velocity` as read. |
| Custom | `FlipbookPlay.cs:358` | `SampleCurve(frameRate, saturate(sampleTime))`. | New `sampleTime` expression (default 0); generated code uses `saturate(sampleTime)`. |
| Reuse | `FlipbookPlay.cs:367-414` | Curve rate feeds the same range/blend/clamp paths. | Existing Cycles range, FrameRate custom range, signed `texIndexBlend`, and clamp paths consume the curve expression unchanged. No new output flag/section/record or runtime API. |
| Fixture/verification | Unity Flipbook Player materials. | Prove parser, curve LUT source, runtime bake. | `flipbook_curve_visual` (Grid=[2,2], OverLifetime RateCurve, blend), 47 assets; compiler 36/36 (881/757), runtime 36/36 (1013), hbg_vfx_tests 99/99 (38,406), focused 12/12, CTest 164/VFX 116. |
| Limits | Unity supports curve expressions and curve remap/custom curve. | Keep named Curve properties v1. | No inline curve expression, curve wrap metadata/remap, user seed, editor field, or GPU pixel test; shadow/MV ignore UV. |
## 61. V3.41 Flipbook random seed input

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Seed inputs | `FlipbookPlay.cs:60-65,100-114` | Random Cycles and Random FrameRate expose a `uint seed` slot. | Optional `seed` integer/expression on `flipbook_play`; absent keeps the old source and assets. |
| Hash mix | `VFXCommon.hlsl:18-22` | `FIXED_RAND(h)` mixes particleId, systemSeed, and the user hash. | Random source becomes `a_seed ^ blockSeed(path,"flipbook_play") ^ (seed)`; `a_seed` already carries per-particle/system entropy. |
| Scope | `FlipbookPlay.cs:60-65` | Seed appears only for Random modes. | Seed is consumed only by random Cycles/FrameRate; constant and curve modes ignore it. |
| Fixture/verification | Unity Flipbook Player materials. | Prove parser, seed source, runtime bake. | `flipbook_seed_visual` (Grid=[2,2], randomFullCycle [1,2], seed=7, blend), 48 assets; compiler 36/36 (886/762), runtime 36/36 (1021), hbg_vfx_tests 99/99 (38,412), focused 13/13, CTest 164/VFX 116. |
| Limits | Unity seed participates in its fixed random stream. | Keep XOR seed v1. | No curve remap, seed editor field, custom hash/random stream, or GPU pixel test; shadow/MV ignore UV. |
## 62. V3.42 Flipbook Cycles custom curve remap v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Custom curve slot | `FlipbookPlay.cs:39,64,158-162` | Cycles `customCurve` is a bool + AnimationCurve input. | Optional `customCurve` names a graph Curve property; presence enables remap and forces the range path. |
| Remap math | `FlipbookPlay.cs:369-377`; `VFXCommon.hlsl:575-581` | `RemapCurve` accumulates curve differences and integer cycle deltas. | Absolute phase version: `flipbookCurve = SampleCurve(frac(phase))`, `playhead = mod(startOffset ± flipbookCurve*rangeLength, rangeLength)`. |
| Blend and clamp | `FlipbookPlay.cs:391-408` | Signed `texIndexBlend`; custom curve clamps near the final cycle. | Existing signed-next-frame blend is reused; `clampBlending` uses `phase > cycles - 0.9` to pin the last/first frame on the custom path. |
| Range interaction | `FlipbookPlay.cs:327-401` | Custom curve works with row/column/start-end ranges. | `customCurve` forces range setup even for `entireFlipbook`; row/column/start-end and `startOffset`/`reverse` share the same playhead code. |
| Fixture/verification | Unity Flipbook Player materials. | Prove parser, remap source, runtime bake. | `flipbook_customcurve_visual` (Grid=[2,2], cycles=2, `Remap`, clamp, blend), 49 assets; compiler 36/36 (896/772), runtime 36/36 (1029), hbg_vfx_tests 99/99 (38,416), focused 14/14, CTest 164/VFX 116. |
| Limits | Unity supports curve wrap metadata and per-node curve slots. | Keep named Curve properties v1. | No inline curve expression, curve wrap metadata, editor field, or GPU pixel test; absolute phase is not Unity's per-frame `RemapCurve` accumulation. Shadow/MV ignore UV. |
## 63. V3.43 Flipbook Inspector fields v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Enum fields | `FlipbookPlay.cs:14-59` | Mode/rate/cycles/range are enum settings in the Inspector. | `mode`, `cyclesMode`, `frameRateMode`, `animationRange` render as dropdowns for `flipbook_play`. |
| Curve fields | `FlipbookPlay.cs:158-162` | `frameRate`/`customCurve` are curve slots. | Curve property picker is used for curve FrameRate fields and `customCurve`; `(none)` disables custom remap. |
| Optional fields | V2 optional parameter mechanism | Hidden settings can be added later. | `customCurve` has an empty-string optional default; parser accepts empty and codegen treats it as disabled. |
| Verification | V2 Inspector and V3.42 graph tests. | Prove defaults/editing still parse. | hbg_vfx_tests 99/99 (38,417); `hbg_vfx_editor_compile` passes; compiler 36/36 (896/772), runtime 36/36 (1029), focused 14/14, 49 assets, CTest 164/VFX 116. |
| Limits | Unity can hide irrelevant mode fields dynamically. | Keep flat Inspector list v1. | No mode-based field hiding, no curve-key editor UI, and no GPU pixel test; shadow/MV ignore UV. |
## 64. V3.44 Flipbook Inspector field visibility/value coercion

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Conditional settings | `FlipbookPlay.cs:97-125` | `filteredOutSettings` hides frameRate/cycles/range fields that do not apply. | `flipbookParameterVisible` filters flipbook parameters and optional parameters by mode/rate/range. |
| Random value shape | `FlipbookPlay.cs:140-205` | Random modes expose Vector2 ranges; constant modes expose scalars. | `setFlipbookSetting` atomically converts `cycles`/`frameRate` between scalar and `[min,max]`; random/custom fields are added when needed. |
| Curve slot | `FlipbookPlay.cs:158-162` | Curve frameRate/customCurve use curve slots. | Curve modes select the first graph Curve property; failure without a Curve property reverts the whole edit. |
| Defaults | `FlipbookPlay.cs:18-24` | New Flipbook Player defaults to FrameRate. | Catalog `flipbook_play` default mode is `frameRate`; parser keeps `cycles` default for old assets. |
| Verification | V2 Inspector and V3.42 graph tests. | Prove visible fields and type-safe enum edits. | hbg_vfx_tests 100/100 (38,462); `hbg_vfx_editor_compile` passes; compiler 36/36 (896/772), runtime 36/36 (1029), focused 14/14, 49 assets, CTest 164/VFX 116. |
| Limits | Unity also filters by output blending and offers curve-key editing. | V3.44 keeps Cycles-based clamp visibility; V3.45 adds `flipbookBlend` detection. | No curve-key editor or GPU pixel test; shadow/MV ignore UV. |
## 65. V3.45 Flipbook mode validation/blend-aware clamp

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Mode consistency | `FlipbookPlay.cs:97-125`; V3.35–V3.44 compiler checks | Fields only apply to their playback mode. | Parser rejects Cycles+nonconstant frameRateMode, FrameRate+nonempty customCurve, FrameRate+clampBlending, and FrameRate range without useCustomRange. |
| Literal booleans | Compiler literal bool checks | `clampBlending`/`useCustomRange` are compile-time switches. | Parser rejects expression values for both, matching compiler diagnostics. |
| Blend-aware clamp | `FlipbookPlay.cs:58-67` | Clamp only applies when the output blends frames. | Inspector hides `clampBlending` unless the system has a Flipbook output with `flipbookBlend:true`. |
| Verification | V2 Inspector and V3.42 graph tests. | Prove invalid combinations and visibility fail early. | hbg_vfx_tests 100/100 (38,471); `hbg_vfx_editor_compile` passes; compiler 36/36 (896/772), runtime 36/36 (1029), flipbook asset check 9/9, 49 assets, CTest 164/VFX 116. |
| Limits | Unity maps the setting to a specific output context. | Keep system-level output detection v1. | Does not distinguish which output a block feeds; no GPU pixel test. |
## 66. V3.46 Flipbook shadow/MV UV v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Shadow alpha clip | Unity flipbook outputs sample the current atlas frame for shadow clip. | Shadow/MV already sampled texture alpha but used base UV. | `vfx_shadow`/`vfx_motion_vectors` map `v_uv` through `texIndex` before the existing alpha discard. |
| Metadata | Flipbook frame index is an attribute; atlas dimensions are output settings. | Runtime needs per-output offset/dims without changing OUTPUTS. | Optional `FLIPBOOK` section stores program, `texIndex` offset, cols/rows, vector2 property index; runtime uploads `u_vfxFlipbookParams`. |
| Property size | Atlas dimensions may be a vector2 property. | Use the current property value at draw time. | Runtime resolves `flipbookSizeProperty` from `m_propertyValues`; constant fallback is in the section. |
| Compatibility | Existing assets should keep working. | Old runtime ignores the optional section and shader disables atlas when `w=0`. | 9 flipbook `.vfxb` files rebaked; non-flipbook assets unchanged. |
| Verification | Unity flipbook shadow/MV materials. | Prove metadata, runtime uniform, and shader compile. | runtime 36/36 (1038), compiler 36/36 (896/772), hbg_vfx_tests 100/100 (38,471), flipbook asset check 9/9, 49 assets, CTest 164/VFX 116. |
| Limits | Unity can alpha-test the blended next frame. | Keep current-frame alpha v1. | No `texIndexBlend` shadow/MV sampling; no GPU pixel test. |
## 67. V3.47 Flipbook GPU pixel verification

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Flipbook playback | Unity Flipbook Player advances the atlas index over time. | GPU should visibly change when the player advances. | `flipbook_gpu_visual` maps `texIndex` to four colors in update custom HLSL; frame 1 vs 30 must differ. |
| Golden | HDRP flipbook visual regression. | Lock the rendered result per backend. | `vfx_flipbook_gpu.gltf` at 640×360/30 frames compared to D3D11 and Vulkan goldens (4 px / 1 channel). |
| Atlas tile | Unity maps index to atlas cells. | Index visibility does not replace UV math. | Current GPU test is color-coded index only; tile mapping remains covered by compiler shader source/runtime metadata tests. |
| Verification | D3D11/Vulkan actual render. | Both backends must pass. | GPU flipbook 2/2; flipbook asset check 10/10; 50 assets; CTest 170/VFX 118; hbg_vfx_tests 100/100 (38,471); compiler 36/36 (896/772); runtime 36/36 (1038). |
| Limits | Unity renders a real atlas texture. | Sidecar texture properties are not available yet. | No real 2×2 atlas texture golden; white texture + custom color; no full smoke. |
## 68. V3.48 customCurve Unity RemapCurve alignment

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Per-frame remap | `FlipbookPlay.cs:373-375` | Cycles custom curve advances `texIndex` by `RemapCurve(curve, age * frameRate / rangeLength, frameRate * deltaTime)`. | Update shader computes `flipbookCurveStep` and accumulates `a_texIndex`, initialized from `startOffset`. |
| Helper | `VFXCommon.hlsl:575-581` | Difference of curve samples at start/end frac plus integer cycle delta. | Generated `vfxRemapCurve_<property>(u, t)` uses floor/frac; only emitted for customCurve properties. |
| Range/blend | `FlipbookPlay.cs:383-421` | Apply range wrap, next-frame offset, optional last-cycle clamp. | Existing range/stride wrap, `texIndexBlend`, and `phase > cycles - 0.9` clamp retained. |
| Compatibility | Old curve assets should not change. | Helper is opt-in per property. | Only `flipbook_customcurve_visual.vfxb` rebaked; old curve shader bytes unchanged. |
| Verification | Unity playback. | Generated source should show remap accumulation, not absolute curve mapping. | compiler 36/36 (898 shaderc / 774 direct), runtime 36/36 (1038), hbg_vfx_tests 100/100 (38,471), asset check 10/10, 50 assets, CTest 170/VFX 118. |
| Limits | Unity curve wrap metadata. | Remap does not replace LUT edge modes. | LUT still saturates; column customCurve stride edge and negative u not separately audited. |
## 69. V3.49 Per-particle output UV expressions

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Output UV slots | Unity output `UV Scale`/`UV Bias` and ribbon custom `Tex Coord` can consume attributes/operators. | Slots should be evaluated per particle, not only as output uniforms. | JSON expression objects compile to output-shader HLSL using `attributes.Load_*()` and `u_vfxProp_*`. |
| Attribute mapping | VFX attribute slots. | Per-particle values come from the attribute buffer. | `VFX_ATTR(name)` becomes `attributes.Load_name()`; attribute must exist in the compiled layout. |
| Property mapping | VFX property slots. | Graph properties remain uniforms. | `VFX_PROP(name)` becomes `u_vfxProp_name` with type-appropriate `.x/.xy/.xyz`; uniforms auto-declared. |
| Supported ops | VFX expression nodes. | Keep output expressions stateless and shader-safe. | Literal/attr/property + arithmetic/min/max/clamp/lerp/remap/sin/cos/abs/saturate/select/swizzle/cast/splat; time/random/noise/curve/gradient/texture sampling rejected. |
| Verification | Unity output slots. | Generated shaders must compile for both backends. | compiler 38/38 (910 shaderc / 786 direct), runtime 36/36 (1038), hbg_vfx_tests 100/100 (38,471), GPU flipbook 2/2, asset check 10/10, 50 assets, CTest 170/VFX 118. |
| Limits | Unity shadow/MV materials can share output slots. | Per-particle UV should eventually apply everywhere. | Current expressions affect color/output UV and ribbon texCoord only; shadow/MV still use output-level UV. |
## 70. V3.50 Inspector curve preview and output flipbook controls

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Curve editing | Unity AnimationCurve inspector. | Curve key times/values can be edited, added, removed, undone. | Curve property panel has key Drag/Remove/+ and undo via Document; V3.50 adds a 64-point linear `PlotLines` preview. |
| Output flipbook blend | Unity output `flipbookHasInterpolation`. | Blend is an output feature while clamp is a block setting. | Output Inspector exposes `Flipbook blend`; `setOutputFlipbookBlend` writes/erases the output JSON field. |
| Clamp switch | `FlipbookPlay.cs:58-67,391-414`. | Clamp only matters for Cycles with frame blending. | Output Inspector shows `Clamp blending (system)` only for a flipbook output with blend; it reads/writes the first enabled `flipbook_play` block. |
| Shared state | Unity has one block per update context. | Clamp is system-shared, not an independent output flag. | V3.50 is an output-level UI control over the shared block; no per-output texIndex variant. |
| Verification | Unity editor/inspector. | Prove curve edits and output flipbook round-trip. | hbg_vfx_tests 102/102 (38,506); hbg_vfx_editor_compile 1/1; compiler 38/38 (910/786); runtime 36/36 (1038); GPU flipbook 2/2; 50 assets; CTest 174/VFX 118. |
| Limits | Unity can present independent output interpolation settings. | True per-output clamp needs independent state. | No per-output runtime flag/texIndex; no Unity tangent handles/box selection; UV mode/scale not yet editable in Output Inspector. |
## 71. V3.51 Output Inspector UV mode and values

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| UV mode | `VFXAbstractParticleOutput.cs` exposes `uvMode` with Default, ScaleAndBias, Flipbook. | The visible output slots depend on the selected mode. | Output Inspector adds a `UV mode` combo and `Document::setOutputUVMode`; mode changes remove incompatible JSON fields. |
| Scale and bias | Original output exposes `uvScale` and `uvBias` slots, both Vector2 and potentially expressions. | Values can be constants, properties, or expressions. | UI edits finite constants via `setOutputUVScale`/`setOutputUVBias`; property/expression fields are shown read-only and are not overwritten. |
| Flipbook size | Original `flipBookSize` slot describes the atlas grid. | Size is a positive 2D value. | UI edits a positive constant via `setOutputFlipbookSize`; property/expression fields are read-only; existing blend/clamp controls remain. |
| Mode transition | Original changes the available property set with the mode. | Stale fields for the previous mode must not remain. | Switching mode erases `uvScale`, `uvBias`, `flipbookSize`, and `flipbookBlend`, then lets the parser apply defaults. |
| Verification | Unity output inspector. | Prove mode/value round-trip. | hbg_vfx_tests 103/103 (38,533); hbg_vfx_editor_compile 1/1; compiler 38/38 (910/786); runtime 36/36 (1038); GPU flipbook 2/2; 50 assets; CTest 174/VFX 118. |
| Limits | Unity supports expression slots and multiple flipbook layouts. | Keep editor v1 constants-only. | No property/expression picker; only Texture2D atlas; mode switch discards old values; UV settings remain visible without a texture; clamp remains system-shared. |
## 72. V3.52 Curve wrap modes

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Curve metadata | `VFXSerializer.cs` serializes `AnimationCurve.preWrapMode`/`postWrapMode`; `VFXExpressionSampleCurve.Evaluate` calls `curve.Evaluate(time)`. | A curve can define behavior before 0 and after 1. | `Property` gains `preWrapMode`/`postWrapMode`; JSON accepts Unity numeric values or string names. Default is Clamp so existing assets are unchanged. |
| Loop | Unity `WrapMode.Loop`. | Time outside [0,1] repeats the curve. | Codegen emits `fract(t)` behind a `t < 0`/`t > 1` branch. |
| PingPong | Unity `WrapMode.PingPong`. | Time reflects at the endpoints. | Codegen emits `1 - abs(fract(t * 0.5) * 2 - 1)`. |
| Once/Default/Clamp | Unity clamp-like modes. | Outside times saturate. | All three remain `saturate(t)`; no wrapper is emitted. |
| LUT | Curve LUT rows sample normalized 0..1. | Wrap affects the time passed to the LUT, not the LUT itself. | LUT remains 256 samples; `vfxSampleCurve_*` wraps `t` only when Loop/PingPong is requested. |
| Verification | Unity curve evaluation. | Prove parsing and generated shader. | hbg_vfx_tests 103/103 (38,535); compiler 39/39 (917/793); runtime 36/36 (1038); GPU flipbook 2/2; 50 assets; CTest 174/VFX 118. |
| Limits | Unity also stores tangents/weights and can use runtime curves. | Keep v1 linear metadata. | `Effect::setCurve` still clamps; no Inspector wrap editing; Once/Default approximate Clamp; no CPU-reference wrap beyond 0..1. |
## 73. V3.53 Curve wrap Inspector editing

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Wrap editing | Unity AnimationCurve inspector exposes pre/post wrap context. | Users can select wrap without editing serialized JSON. | Curve property panel adds `Pre wrap`/`Post wrap` combos. |
| Persistence | `VFXSerializer` stores pre/post wrap on the AnimationCurve. | Wrap is part of the curve value. | `Document::setPropertyCurveWrapMode` writes `preWrapMode`/`postWrapMode` strings and records undo. |
| Compiler path | Wrap is consumed by curve evaluation. | UI metadata must reach shader generation. | V3.52 JSON parser/compiler path reads the edited fields; no runtime/asset format change. |
| Preview | Unity curve field previews the visible curve range. | The 0..1 preview need not simulate out-of-range wrap. | Existing 64-point preview remains clamped to control-key range; wrap applies only to out-of-range sampling. |
| Verification | Unity inspector. | Prove edit and round-trip. | hbg_vfx_tests 104/104 (38,548); hbg_vfx_editor_compile 1/1; compiler 39/39 (917/793); runtime 36/36 (1038); GPU flipbook 2/2; 50 assets; CTest 174/VFX 118. |
| Limits | Unity also has tangents/weights and runtime curve evaluation. | Keep v1 metadata editing. | `Effect::setCurve` still clamps; preview ignores pre/post; no gradient wrap. |
## 74. V3.54 Shadow/MV scaleAndBias UV

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Output UV mode | `VFXAbstractParticleOutput` exposes `UVMode.ScaleAndBias` with `uvScale`/`uvBias` slots. | Shadow alpha clip and motion vectors should use the same transformed UV as color. | Shadow/MV VS apply `v_uv * uvScale + uvBias` for scaleAndBias outputs. |
| Data path | Output slots can be constants, properties, or expressions. | Constants/properties can be evaluated per draw; expressions need per-particle code. | New optional `UVTRANSFORM` section stores constants and vector2 property indexes; expressions remain color-only. |
| Flipbook compatibility | Flipbook has its own atlas transform. | Do not break existing flipbook shadow/MV. | `u_vfxFlipbookParams.w` encodes 0=default/1=flipbook/2=scaleAndBias; flipbook path remains unchanged. |
| Runtime binding | Output material uniforms. | Bind per-output scale/bias for shadow/MV draws. | `u_vfxUVParams` = `{scale.xy, bias.xy}`; runtime resolves property values through `m_propertyValues`. |
| Verification | Unity shadow sampling. | Prove parser/binding. | runtime 36/36 (1047): `uv_scale_visual` MV emits `{2,3,0.1,0.2}` and mode 2; compiler 39/39 (919/795); hbg_vfx_tests 104/104 (38,548); GPU flipbook 2/2; 50 assets; CTest 174/VFX 118. |
| Limits | Unity evaluates UV slot expressions in shadow paths. | Keep v1 constants/properties only. | No per-particle UV expressions or ribbon custom texCoord in shadow/MV; no GPU screenshot for shadow UV; no per-output clamp/Texture2DArray. |
## 75. V3.55 Shadow/MV ribbon custom texCoord

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Custom texCoord | `VFXConfigPlanarPrimitive.template.hlsl:73-74` loads `texCoord` and writes `uv.x = texCoord`; `VFXSubTarget.cs:281` exposes the texCoord attribute load. | Ribbon shadow alpha clip and motion vectors should use the same custom U coordinate as color. | Shadow/MV VS use `u_vfxRibbonUV.x` for `tilingMode:"custom"`, with the same swap-UV handling as color. |
| Data path | Output slot can be a constant, property, or expression. | Constants/properties can be evaluated per draw; expressions need per-particle code. | Optional `RIBBONUV` section id 16 stores a float constant and property index; expressions remain color-only. |
| Tiling compatibility | Stretch/RepeatPerSegment keep segment UVs. | Do not change existing ribbon modes. | `u_vfxGeometryParams.z == 2` selects custom; the previous `==1` and swap branches are nested under the non-custom path. |
| Runtime binding | Ribbon output material uniform. | Bind custom U for shadow/MV draws. | `u_vfxRibbonUV = {texCoord,0,0,0}`; property values resolve through `m_propertyValues`. |
| Verification | Unity planar primitive UV path. | Prove metadata, parser, and uniform. | runtime 36/36 (1055): `ribbon_custom_uv` shadow/MV emit `u_vfxRibbonUV.x=0.25`; compiler 39/39 (921/797); hbg_vfx_tests 104/104 (38,548); targeted `vfx_shadow`/`vfx_motion_vectors` 4/4 each; 50 assets; CTest 174/VFX 118. |
| Limits | Unity evaluates slot expressions in shadow paths. | Keep v1 constant/property only. | No per-particle texCoord expression in shadow/MV; no GPU screenshot for custom UV; no per-output clamp/Texture2DArray. |
## 76. V3.56 Inspector ribbon UV editing

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Custom texCoord | `VFXConfigPlanarPrimitive.template.hlsl:73-74` writes `uv.x = texCoord`. | Output settings should be editable without touching JSON. | Output Inspector edits ribbon tiling, custom U, swap UV, and segment count. |
| Document API | Unity output settings drive generated shader variants. | Edits must round-trip through JSON and undo/redo. | `Document::{setOutputRibbonTiling,setOutputRibbonSwapUV,setOutputRibbonSegments,setOutputRibbonTexCoord}` mutate ordered JSON and reparse. |
| Validation | Unity clamps/configures output fields. | Invalid outputs should reject cleanly. | Ribbon-only checks; segments `[2,7]`; custom U rejects property/expression values. |
| Tiling transition | Unity output mode changes invalidate dependent fields. | Leaving custom must not leave a stale `texCoord`. | Switching to Stretch/RepeatPerSegment erases `texCoord`; switching back defaults to constant 0. |
| Verification | Unity inspector behavior. | Prove edit, validation, and round-trip. | hbg_vfx_tests 105/105 (38,574); standalone `vfx_editor_ui.cpp` compile; compiler/runtime/assets unchanged; CTest 174/VFX 118. |
| Limits | Unity can evaluate slot expressions. | Keep v1 constant editing. | Property/expression custom U is read-only in the inspector; segment changes require Save/Compile to rebake. |
## 77. V3.57 Output UV property binding

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| UV slots | Unity output UV mode uses constant/property/expression slots. | Inspector should bind matching graph properties without hand-editing JSON. | Scale/bias, flipbook size, and ribbon custom U each expose a source combo. |
| Document API | Unity serializes slot bindings in the asset. | Bindings must round-trip and preserve mode constraints. | `Document::setOutputUVScaleProperty/UVBiasProperty/FlipbookSizeProperty/RibbonTexCoordProperty` write JSON strings and clear back to constants. |
| Validation | Unity uses typed slots. | Reject wrong property types and expression replacement. | Vector2 required for scale/bias/size; float required for custom U; expressions remain read-only. |
| Inspector | Unity output inspector selects properties. | Show values only for constants and read-only text for properties. | Source combos list `(constant)` plus matching graph properties; numeric editors appear only for constants. |
| Verification | Unity inspector behavior. | Prove bind, clear, type rejection, and round-trip. | hbg_vfx_tests 106/106 (38,605); standalone `vfx_editor_ui.cpp` compile; compiler/runtime/assets unchanged; CTest 174/VFX 118. |
| Limits | Unity evaluates slot expressions. | Keep v1 property/constant binding. | Expressions cannot be replaced; clearing a property uses the current parsed constant; no auto-created properties. |
## 78. V3.58 Flipbook motion blend v1

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Motion UV data | `VFXCommonOutput.hlsl:3-17` samples `motionVectorMap` at previous/next frame UVs, decodes RG to [-1,1], and scales by `motionVectorScale`. | Color output should warp each flipbook frame before blending. | Fragment samples stage-1 `s_vfxMotionMap` twice and offsets `v_uv`/`v_uv2` with `u_vfxMotionVectorParams.x`. |
| Blend formula | `GetFlipbookMotionVectors` uses `mvPrev * (-scale * blend)` and `mvNext * (scale * (1-blend))`; `SampleTexture(VFXUVData)` lerps the two samples. | Preserve Unity sign and blend weighting. | Generated expression follows the same formula and reuses `saturate(v_frameBlend)`. |
| Output mode | Unity `UVMode.FlipbookMotionBlend` combines flipbook layout and frame blending. | No new section for the texture binding; only scale metadata. | `UVMode::FlipbookMotionBlend`; optional `FLIPBOOKMOTION` id 17 stores scale/property; `FLIPBOOK` still provides atlas/texIndex. |
| Shadow/MV | Unity depth/MV paths can consume UV data. | Keep v1 color-only. | Shadow/MV use the existing flipbook atlas alpha clip and ignore the motion map. |
| Verification | Unity texture sampling. | Prove metadata, shader source, bindings, and runtime uniform. | compiler 39/39 (936/812); runtime 36/36 (1067) with `u_vfxMotionVectorParams.x=0.25`; hbg 106/106 (38,605); 51 assets; CTest 174/VFX 118. |
| Limits | Unity supports separate map import and array layout. | Keep v1 2D color-only. | No GPU screenshot, no map/scale Inspector editing, no Texture2DArray or motion-map import/compression. |
## 79. V3.59 Motion blend Inspector editing

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Motion map slot | Unity `VFXAbstractParticleOutput` exposes a motionVectorMap texture slot for FlipbookMotionBlend. | Inspector should bind a texture property instead of requiring JSON edits. | `Document::setOutputMotionVectorMap` writes/erases the texture property name; UI lists texture properties. |
| Motion scale slot | Unity exposes motionVectorScale as a float slot. | Support constant and float-property binding. | `setOutputMotionVectorScale` and `setOutputMotionVectorScaleProperty` write numeric/string JSON values. |
| Validation | Unity hides/shows fields by UV mode. | Reject edits on non-motion outputs and wrong property types. | All setters require `uvMode:"flipbookMotionBlend"`; map must be texture, scale property must be float. |
| Mode transition | Unity invalidates mode-specific fields. | Switching UV mode must not leave stale motion fields. | `setOutputUVMode` erases `motionVectorMap`/`motionVectorScale`. |
| Verification | Unity output inspector. | Prove edits and round-trip. | hbg_vfx_tests 107/107 (38,627); standalone UI compile; compiler/runtime/assets unchanged; CTest 174/VFX 118. |
| Limits | Unity supports expression slots and texture import. | Keep v1 property/constant binding. | No scale expression editing, no direct file path/streaming, shadow/MV still ignore motion map. |
## 80. V3.60 Motion blend shadow/MV alpha clip

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Flipbook motion UVs | `VFXCommonOutput.hlsl:3-17` computes previous/next motion-map offsets; `VFXCommon.hlsl:742-751` adds them before the two-frame lerp. | Alpha sampling should use the same warped UVs as color. | Shadow/MV VS writes `v_uv`, `v_uv2`, `v_frameBlend`; motion blend computes both atlas tiles and blend. |
| Alpha clip | Unity samples the main texture through `VFXUVData` before alpha/depth tests. | Shadow and MV alpha discard must match color sampling. | Shadow/MV FS binds stage 1 motion map, decodes RG to `[-1,1]`, offsets each frame, mixes alpha, then discards. |
| Per-output data | Motion scale can be a constant or float property. | Runtime must upload per-output scale. | Runtime resolves `motionVectorScale`/property and uploads `u_vfxMotionVectorParams` for shadow/MV draws. |
| Fallback | Unity uses the configured motion map. | Unconfigured map must not break alpha clip. | Runtime binds stage 1 to the configured motion texture or white fallback. |
| Verification | Unity shadow/MV passes. | Prove 8 shader variants and runtime uniform/texture bindings. | 8/8 variants compiled; runtime 36/36 (1,074); hbg 107/107 (38,627); compiler 39/39 (936/812); 51 assets; CTest 174/VFX 118. |
| Limits | Unity supports texture arrays and per-particle UV expressions. | Keep 2D atlas v1. | No array layout, no shadow/MV per-particle UV expression, non-motion alpha still samples current frame only. |
## 81. V3.61 Output alpha threshold

| Topic | Unity/HDRP reference | Behavior | hdrp-bgfx landing |
|---|---|---|---|
| Alpha threshold slot | `VFXAbstractParticleOutput.exposeAlphaThreshold` exposes `alphaThreshold` for transparent outputs that cast shadows or write motion vectors. | Shadow/MV clip should use the output value, not a hardcoded constant. | JSON `alphaThreshold` (number/float property), optional `ALPHACLIP` id 18, and runtime shadow/MV uniforms. |
| Defaults | Unity defaults alpha threshold to 0.5. | Adding a threshold must not change old assets. | Absent field keeps legacy 0.001; only explicit threshold writes `ALPHACLIP`; old `.vfxb` unchanged. |
| Authoring | Unity output inspector exposes the slot. | Constant and float-property source should be editable. | `Document::setOutputAlphaThreshold/Property`; Output Inspector source combo and DragFloat. |
| Binary | Unity bakes output slots into render state. | Avoid OUTPUTS record/version churn. | Optional section: `u32 count` + 12B `{program,threshold,property}`. |
| Verification | Unity shadow/MV alpha tests. | Prove metadata, runtime threshold and old-byte stability. | hbg 107/107 (38,637); compiler 39/39 (939/815); runtime 36/36 (1,079); UI compile; old `flipbook_visual.vfxb` SHA-256 match; 51 assets. |
| Limits | Unity supports per-particle alpha threshold paths. | Keep output constant/property v1. | No expression; color output does not alpha clip; clearing property falls back to default constant. |