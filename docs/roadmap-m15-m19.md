# hdrp-bgfx M15–M19 路线图（A05 / A08 / A10 / A06 / A07 / B07）

> 工程根：`E:\Learn\hdrp-bgfx`。
> 状态：**执行中**（2026-12-02）；M14/A04 已完成；Phase 0 进行中，M15 未开工。
> 目标：把 M12 台账剩余的主要 A 类边界按依赖排成可验收的里程碑，避免在一个里程碑里同时改 VBuffer、资产管线和 GPU-driven。
> 详细任务见 `docs/m15-checklist.md`；边界状态以 `docs/m12-checklist.md` 为准。

---

## 1. 现状

- **已完成**：M13 Volume（A08 的 Volume 栈部分）、M14 Reflection Probe v2（A04，含 M14.5 debug + `--dump-probes`）、M17 FrameSettings（A08 收口）。
- **进行中/并行**：
  - A06 资产管线 v2：大部分已落（skin/morph/animation、Draco、BasisU、压缩纹理、mask 重打包、GPU skinning），剩余收尾。
  - A07 GPU-driven v2：opaque/透明 culling、bindless、材质纹理数组、透明排序/prepass 已落，剩余透明 refraction/depth copy、lightmap/advanced/bindless 覆盖、D3D11 indirect count 等。
  - A10 构建/CI/回归基线：shader build 工具、增量缓存、部分 fixtures 已有；全量 clean O3/统一 perf baseline 未收口。
  - 其他 B 类（B01/B05/B09/B07）按需偿还。
- **外部并行**：shadergraph、VFX、Dawn GI 是独立轨道（V/D/S 编号），不在本 M15–M19 主线内；改动 `shaders/manifest.json`、`material_system`、`render_scene` 等公共文件时需要先协调，避免与 A06/A07 冲突。

---

## 2. 总览

| 里程碑 | 对应边界 | 内容 | 依赖 | 规模 | 状态 |
|---|---|---|---|---|---|
| **Phase 0** | A10 | 干净 O3 shader build、fixtures、perf baseline、3D gfx 可行性 | 无 | S–M | `in-progress`（3D gfx done；964 O3 cache 基线；fixtures 脚本；--force clean 待跑） |
| **M15** | A05 核心 | 3D VBuffer/froxel：voxelization、volumetric lighting、filtering/temporal、atmospheric sampling、debug/验收 | Phase 0、M4/M6/M7/M10/M11 | L | `done`（M15.0–M15.6 done；M15.5 双后端矩阵/A05 核心回填；M15.2 点/聚光 CPU 与 1080p 性能通过；M15.3 depth/normal history reject 与收敛验收通过；M15.4 VBuffer sampling + far fallback + transparent v1 通过；M15.6 density hook 默认 no-op；逐层透明留 M16） |
| **M16** | A05 剩余 | 体积云、PBR atmosphere、局部 VFX fog volume、cloud density hook 完整化 | M15 VBuffer | L | `done`（M16.0–M16.5 done：PBR sky v1、clouds v1、VFX fog v1、area light volumetrics v1；off/双后端/1080p 显存性能验收完成，A05 关闭） |
| **M17** | A08 | per-camera FrameSettings、FrameSettingsHistory、Debug 四列（A10 已在 Phase 0 收口） | M13 Volume、M15/M16（建议） | M | `done`（M17.0–M17.3 done：config/sidecar 相机 override + mask、default→camera→sanitize 聚合、切换/覆盖变化 reset TAA/exposure/SSAO/SSR/SSGI/fog history、Debug 四列；单相机旧行为 0 diff；A08 关闭） |
| **M18** | A06 | 资产管线 v2 收尾（GPU morph/bounds、HDR/BC6H、真实场景矩阵） | M15/M17 基线稳定 | M | `done`（M18.0–M18.7 done；A06 closed；Sponza/商业资产 frozen） |
| **M19** | A07 + B07 | GPU-driven 剩余覆盖 + debug/tooling（probe debug 已完成，其余项） | M17/M18 | M–L | `done`（A07/B07 可交付项关闭；透明/refraction/bindless 覆盖/D3D11 count/GPU readback 冻结；Water GBuffer/WaterLine 转 B09；motion arrows done） |

---

## 3. 推荐顺序与依赖

```text
Phase 0 (A10 baseline + 3D gfx feasibility)
        │
        ▼
M15  A05 core (VBuffer/voxelization/lighting/filtering/sampling)
        │
        ├──────────────► M16  A05 rest (clouds / PBR atmosphere / local VFX fog)
        │
        ▼
M17  A08 per-camera FrameSettings + History
        │
        ▼
M18  A06 asset pipeline closeout
        │
        ▼
M19  A07 GPU-driven closeout + B07 debug/tooling
```

**顺序理由**

1. **Phase 0 先做 A10**：M15 要新增多个 compute shader，当前工作区 shader build 仍有过失败/超时/并发构建问题；没有干净 O3/manifest/fixtures 基线，M15 的 0 diff 和性能数据不可信。A10 不阻塞 M15.0 的 gfx 3D 可行性验证，可并行。
2. **M15 先做核心 VBuffer**：A05 的 clouds/PBR atmosphere 都依赖 VBuffer 与采样路径；先完成可验证的 height/local fog + lighting + sampling，再扩 clouds。
3. **M16 再关闭 A05**：体积云/PBR atmosphere 是独立大模块，不塞进 M15 核心验收，避免 M15 长期不能收口。
4. **M17 做 A08**：Volume 栈已完成；per-camera FrameSettings/History 会影响 fog/clouds/probe 的每相机设置，放在 M15/M16 后可以一次接好，避免在 M15 中反复改 settings 契约。若 M15 需要 per-camera fog 质量，可先做 A08 的最小 `FrameSettingsHistory` 子集（见风险）。
5. **M18/M19 收尾 A06/A07**：这两个边界已有大量并行改动，等 M15–M17 的公共资源/管线稳定后收尾，减少与主线的冲突；不可行的 meshlet/VRS/D3D12 明确冻结，不占工期。

---

## 4. 各里程碑退出条件

### Phase 0（A10）

- 干净 O3 shader build 可重复完成，manifest/zero-byte 校验通过；3D image/3D sampler 最小测试在 D3D11/Vulkan 通过。
- 至少把 M10 area、M9 64/transparent、M8.7 base32、M14 probe、1080p full post 的 fixtures/perf baseline 入仓或脚本化。
- 输出 `docs/shader-build.md`/`docs/m12-checklist.md` 的基线记录；后续 M15 验收复用。

### M15（A05 核心）

- VBuffer 分辨率/格式/深度分布/显存日志与回退完整；fog off 0 diff；M4 路径可回退。
- height/local fog density、方向/点/面光 in-scattering、shadow、filtering/temporal、forward/deferred/透明采样全部通过 D3D11/Vulkan 矩阵。
- 1080p 性能记录（VBuffer-only 与 full post）；`hbg_tests` 相关过滤、IDL、双后端 gfx 通过。
- `docs/m15-checklist.md` 回填；`docs/m12-checklist.md` A05 标记“核心 done，clouds/PBR atmosphere 留 M16”。

### M16（A05 剩余）

- 体积云/PBR atmosphere/局部 VFX fog volume 各自 opt-in、off 0 diff、双后端；与 M15 fog 正确合成。
- A05 关闭（APV 仍按 C04 冻结）；文档记录 cloud/atmosphere 的显存与性能。

### M17（A08）— done

- per-camera FrameSettings override/override mask；FrameSettingsHistory；DebugMenu 四列。Volume 栈保持 M13 的 per-camera stack/优先级语义。
- config `cameras[]`、sidecar `cameras[]`、`--camera-cycle`；单相机旧行为 0 diff；D3D11/Vulkan 切换 reset 验证；A08 关闭。

### M18（A06）

- 资产管线 v2 剩余项逐项关闭或标记冻结；真实场景/压缩纹理/动画/skin/morph 双后端回归。
- A06 关闭（Unity-only authoring 保持 C 类冻结）。

### M19（A07 + B07）

- A07 可交付项关闭；透明 refraction/depth-copy 与 GPU-driven/bindless 组合、lightmap/advanced/double-sided/dynamic bindless、D3D11 indirect count、GPU readback 冻结；Water GBuffer/WaterLine 转 B09；meshlet/mesh shader/VRS/D3D12 继续冻结。
- B07：probe/GPU cluster/shadow/debug 视图已有；motion arrows 已落地；shadow overlay、pyramid mip 选择、color picker、RenderDoc 冻结/延后。
- A07/B07 台账回填；冻结项保留正确 fallback。

---

## 4.1 M16–M19 任务明细（候选，开工前再按台账复核）

### M16 A05 剩余

- **体积云**：HDRP `Runtime/Lighting/VolumetricClouds/*`（Map/Lighting/LowResolution/Accumulation/FullResolution/Sky/Shadows）；cloud layer 参数（coverage/density/altitude/thickness/attenuation/ambient/light）、cloud shadow、temporal；先做低分辨率 + 上采样，再补 cloud shadow。
- **PBR atmosphere**：HDRP `Runtime/Sky/PhysicallyBasedSky/*`；**M16.1 已做 sky-only v1**（CPU Rayleigh/Mie 单次散射 + 现有 sky/IBL/SH，`--pbr-atmosphere`；无云/多次散射/臭氧/太阳盘）。后续接 M15 大气透视、参数配置与环境探针烘焙。
- **局部 VFX fog volume**：把 VFX runtime 的粒子/体积密度写入 M15 voxelization（M15.6 hook）；资产/排序/剔除与 VFX 轨道协调。
- **验收**：每项 opt-in、off 0 diff；cloud/atmosphere 双后端、1080p 性能/显存；A05 关闭（APV 仍冻结）。

### M17 A08

- **per-camera FrameSettings**：`FrameSettingsOverrideMask`、camera/volume 覆盖、JSON/sidecar、`--frame-settings` 的相机维度；与 M13 Volume 优先级混合。
- **FrameSettingsHistory**：相机切换/覆盖变化时 reset TAA/exposure/SSAO/SSR/SSGI/fog history。
- **DebugMenu 四列**：默认/Volume/相机/最终值；CLI/JSON 诊断。
- **验收**：单相机旧行为 0 diff；多相机切换/覆盖矩阵；history reset；A08 关闭。

### M18 A06

- **M18.0 done**：KTX2 UASTC HDR 4×4 → BC6HU、BC6H/BC6HU gfx 格式与 bindless 16 B block、BC6H 线性采样；见 `docs/m18-checklist.md`。
- **M18.1 done**：morph-only GPU compute（dense delta、previous weights、exact CPU bounds、ForwardRenderer/DebugUI/render-test 诊断）。
- **M18.2 done**：每 mesh 64-thread bounds reduce + ordered-key readback + history fallback；D3D11/Vulkan morph/skin 双后端验收 0 diff。
- **M18.3 done**：morph+skin 共用一次 GPU skinning compute（自动绑定 morph slot）、组合 exact bounds fallback；D3D11/Vulkan 开关 shadows 均 0 diff。
- **M18.4 done**：真实 BC5 KTX2 normal map 双后端验证；修复 bindless BC5 block **8→16 B**（两个 BC4 block）；常量图 0 diff，源图 52.57 dB/max9。
- **M18.5 done**：12 个可用 Khronos 资产 D3D11/Vulkan forward 矩阵全部 exit 0；9 个 0 diff，其余 max1；AnimatedMorphCube 12 帧 CPU/GPU 0 diff。
- **M18.6 done**：OFF 配置下 `hbg_asset`/`hbg_tests`/`hbg` 完整构建通过；focused loader/texture/bounds tests 全过；Box、optional Draco、BasisU→PNG fallback 在 D3D11/Vulkan 1 帧均通过且 0 diff；required Draco 按预期失败。
- **M18.7 done**：OFF 12 个 Khronos 资产 128×128/2 帧 D3D11/Vulkan 全部通过且逐资产 0 diff；Sponza/商业资产 frozen；A06 **closed**。
- **不做**：Unity 编辑器/烘焙/AssetBundle/ShaderGraph 资产 authoring（C 类冻结）。
- **验收**：A06 closed（Sponza frozen）。

### M19 A07 + B07

- **A07 已收尾**：Box 128×128/2 帧 `--gpu-driven` D3D11/Vulkan 冒烟 active/hi_z/forward/prepass/bindless=true，baseline 0 diff；D3D11 `indirect_count_cap=false`、Vulkan true。
- **A07 冻结**：透明 refraction/depth-copy 与 GPU-driven/bindless 组合、lightmap/advanced/double-sided/dynamic bindless、D3D11 indirect count/multi-draw、两阶段 prepass GPU readback、透明排序与 per-pixel refraction 组合；meshlet/mesh shader/VRS/D3D12/descriptor indexing（C05）继续冻结。
- **Water 转 B09**：Water GBuffer/WaterLine/完整 rough refraction 不在 A07 继续扩张。
- **B07 已收尾**：probe debug、GPU cluster、shadow atlas/cascade/filter、depth pyramid 已有；motion arrows 已落地并双后端验证；shadow overlay/pyramid mip 选择/color picker/RenderDoc 冻结或延后。
- **验收**：A07/B07 台账回填；冻结项保留正确 fallback。

## 5. 任务规模与风险

| 项 | 规模 | 主要风险 | 缓解 |
|---|---|---|---|
| Phase 0/A10 | S–M | 全量 O3 构建时间长、并发工作区 | 分批/增量；固定 shaderc/manifest；CI 脚本 |
| M15.0 gfx 3D | S–M | bgfx 3D image/format 差异 | 最小 compute 写入+采样测试；失败回退 M4 |
| M15.1 voxelization | M | local volume 语义与 M4.2 对齐 | 复用 CPU 公式；density slice vs reference |
| M15.2 lighting | L | compute 采样 shadow atlas/context | 先方向光-only；必要时新增 compute 可读 shadow 入口 |
| M15.3 filtering | M | history 重投影/depth rejection | 先解析/静态验证；resize/scale reset |
| M15.4 sampling | M | 透明 v1/远处 fallback | transparent v1 沿用 M4 opaque depth；逐层透明留 M16 |
| M15.6 density hook | S | 默认路径回归 | 单一 `fog_density_hook.sc`，默认 no-op |
| M16 clouds/PBR atmosphere | L | 体量大、性能/显存 | 独立 opt-in，不阻塞 A05 核心 |
| M17 A08 | M | per-camera 历史与 Volume 优先级 | 复用 M13 Volume 栈；先只读/JSON 资产 |
| M18 A06 | M | 外部并行改动冲突 | 与 shadergraph/VFX 协调公共文件；分项验收 |
| M19 A07/B07 | M–L | 与 A06 的 material/shader 改动冲突 | 排后；冻结不可行项，避免无限扩张 |

**建议的并行关系**

- Phase 0（A10）与 M15.0 的 gfx 3D 测试可并行。
- M16 与 M17 可在 M15 后并行，但 M17 的 FrameSettings 改动会触及 fog/clouds 的 settings，建议 M17 先读后改，或 M16 只做不与 FrameSettings 重叠的 clouds。
- M18/M19 与外部 shadergraph/VFX 并行时，只改 M 系列文件，公共 shader/manifest 由主线统一生成。

---

## 6. 台账映射

| 边界 | 现状 | 目标 |
|---|---|---|
| A05 Volumetric Fog v2 | M4 已有 screen-space/low-res/local/temporal；无 3D VBuffer | **M15**（核心）+ **M16**（clouds/PBR atmosphere） |
| A08 FrameSettings per-camera / History | Volume 栈由 M13 关闭；per-camera FrameSettings/History/Debug 四列由 **M17 done** 关闭 | **M17** |
| A10 构建/CI/回归基线 | shader build v1/增量缓存；全量 O3/fixtures 未收口 | **Phase 0 / M15.0a** |
| A06 资产管线 v2 | 大部分已落；剩余收尾 | **M18** |
| A07 GPU-driven | v1/v2 大量已落；A07 可交付项关闭，剩余覆盖冻结/Water 转 B09 | **M19 done** |
| B07 Debug/tooling | probe/GPU cluster/shadow/depth 已落；motion arrows done，其余工具项冻结/延后 | **M19 done** |

> 台账目标列需要同步更新：A05 M13→M15、A08 M13→M17、A10 M12.0→M15.0a、A06 M12.4→M18（收尾）、A07 M12.5→M19（收尾）、B07 目标 M19（probe debug 已完成）。

---

## 7. 并行独立轨道（不在本路线图内）

- **Shadergraph**：`docs/shadergraph/*`、`S` 系列；与 M15 的 shader build 共用工具链，但不共享功能范围。
- **VFX**：`docs/vfx/*`、`V` 系列；M16 的局部 VFX fog 需要与 VFX runtime 对接。
- **Dawn GI**：`docs/dawn-gi-*`、`D` 系列；离线 GI，与 M15 fog 独立；剩余 D0.9/D0.12/D7.8 等按该清单推进。

这些轨道与 M15–M19 的公共文件（`shaders/manifest.json`、`src/render/material/*`、`render_scene`）需要协调，避免并发构建/混合对象导致假故障（M14.5 验证期间已出现过）。

---

## 8. 立即可执行的下一步

1. 建立 `docs/m15-checklist.md`（已完成）并把 `docs/m12-checklist.md` 的 A05/A08/A10/B07 目标列同步。
2. 先做 Phase 0：确认 shader build 可重复、3D gfx 测试可跑；若 3D image 写入不可用，M15 降级为 M4.2 扩展（local volumes 增强）并记录能力限制。
3. M15.0 只做 gfx/IDL/settings/debug skeleton，不改 M4 默认路径；确认 fog off 0 diff 后再进 M15.1。
4. M15.1–M15.4 按清单逐项验收；M16 再开 clouds/PBR atmosphere，避免 M15 长期不收敛。