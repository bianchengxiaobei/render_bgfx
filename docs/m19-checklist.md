# M19 A07 + B07 收尾清单

> 状态：**M19 done（A07/B07 可交付项关闭，剩余项冻结或转 B09）**（2026-12-04）；不改变正常渲染路径。

## 1. 范围

M19 收尾 A07 GPU-driven 剩余覆盖和 B07 debug/tooling。原则：

- 已有 v1/v2 路径保持；本轮只补可验证的诊断/收尾，不重写透明、材质和 water 架构。
- 与单批 indirect/bindless 不兼容的能力明确冻结，避免用错误的正确性换取覆盖率。
- Water GBuffer/WaterLine/完整 rough refraction 转 B09 的后续范围。

## 2. A07 收尾

### 2.1 已交付并验证

- opaque forward + deferred GBuffer GPU frustum/Hi-Z culling、两阶段 opaque depth prepass、双缓冲 max Hi-Z pyramid。
- 透明 forward per-item GPU culling、标准 Lit Blend GPU 排序、透明 motion vectors、透明 pre-color depth prepass、pre-refraction/refraction 队列 + depth copy。
- bindless forward/transparent：固定 32 材质数组、真实材质 Texture2DArray、压缩/多 mip/异构尺寸、Vulkan `submitIndirectCount`。
- `mask` 变体已包含在 bindless transparent/forward eligibility 中。
- Box 128×128、2 帧、`--gpu-driven` 冒烟：D3D11/Vulkan 均 `active=true hi_z=true forward=true prepass=true bindless=true items=1`；baseline vs GPU-driven 截图 **0 diff**。
- 同一冒烟记录 `indirect_count_cap=false`（D3D11） / `true`（Vulkan）；证明当前后端能力检测和逐 record fallback 生效。

### 2.2 冻结项

1. **透明 refraction/depth-copy 与 GPU-driven/bindless 组合**：保留 CPU 排序 + depth copy/stencil 路由。GPU-driven 的单批记录无法同时表达 per-pixel pre-depth/refraction-depth 分支；冻结，不作为正确性缺陷。
2. **bindless lightmap/advanced/double-sided/dynamic mesh**：
   - lightmap atlas 是 per-renderer 数据，advanced 是独立 shader 分支，double-sided 需要 per-item cull state，dynamic mesh 需要每帧重写全局 pool；
   - 单批 bindless 不能无损表达，继续使用 non-bindless/CPU fallback；冻结，等待 C05 descriptor indexing 解冻后再评估。
3. **D3D11 indirect count/multi-draw**：当前 bgfx D3D11 caps 不含 `BGFX_CAPS_DRAW_INDIRECT_COUNT`；保留 per-record `submitIndirect`，不伪造能力。
4. **两阶段 prepass 的 GPU readback**：当前 CPU exact bounds/history/readback 已提供正确性；GPU readback 只增加同步和延迟，冻结。
5. **透明 GPU 排序与 per-pixel refraction 同时启用**：两者使用不同的排序/深度路由；保持独立 opt-in，冻结组合。
6. **Water GBuffer/WaterLine/完整 rough refraction**：转 B09 后续；当前 water absorption/surface/refraction v1、rough refraction v2 保持。

### 2.3 验收

- A07 可交付路径：baseline vs `--gpu-driven` 双后端 0 diff；现有 A07 场景回归继续以 m12 checklist 记录为准。
- 冻结项均有正确性 fallback，不改变默认渲染结果。

## 3. B07 收尾

### 3.1 已交付

- GPU cluster 可视化（`DebugDisplayMode::LightCluster`）。
- shadow atlas directional/punctual、shadow cascade、shadow filter debug 视图。
- depth pyramid debug 视图。
- ReflectionProbe debug（M14.5）。
- **motion arrows**：`debug_motion_vectors.fs.sc` 在 motion-vector 颜色图基础上叠加 24 px 网格方向箭头；CesiumMan 256×256、3 帧、D3D11/Vulkan `--debug-view=motion-vectors` 均通过，跨后端 **4 px/max1**（debug-only 采样差异）。

### 3.2 冻结/延后

- 独立 shadow overlay：现有 raw atlas/cascade/filter 已覆盖诊断；不做额外合成 overlay。
- Depth pyramid mip 手动选择：当前固定 mip0；作为低优先级 debug 便利项延后。
- 全屏 debug color picker / 鼠标采样 readback：需要最终帧回读和 UI 生命周期改造，延后。
- RenderDoc/F11：外部工具/SDK 不可用，冻结；需要时单独接。

### 3.3 验收

- motion arrows 不改变正常渲染路径；debug 视图双后端可用。
- B07 台账 closed（工具型延后项已明确）。

## 4. 修改文件

- `shaders/passes/debug_motion_vectors.fs.sc`（debug-only motion arrows）
- `docs/m19-checklist.md`、`docs/m12-checklist.md`、`docs/roadmap-m15-m19.md`、`docs/implementation-plan.md`

## 5. 限制

- 本轮未跑全量 smoke/ctest；A07 以现有 v1/v2 场景和 Box GPU-driven 冒烟为收尾证据。
- 冻结项不是已实现功能；后续若解冻 C05/透明架构，应重新开任务和验收矩阵。