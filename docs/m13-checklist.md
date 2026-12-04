# hdrp-bgfx M13 Volume 框架（Core Volume 移植）清单

> 工程根：`E:\Learn\hdrp-bgfx`。
> 状态：**M13.0–M13.7 已完成并验证**（2026-12-01）。实现记录见 §11。
> 前置：M3（PostProcessChain / PostProcessProfile / PostProcessSettings）已完成；M4 局部雾体的 box/sphere 距离场可复用。
> 对应 M12 台账边界：**A08 FrameSettings per-camera / Volume 栈 / FrameSettingsHistory**（本里程碑关闭 Volume 栈部分；per-camera FrameSettings/History 已由 M17 关闭）。
> 原则：先读 HDRP / Core / bgfx 源码再实现；文档只做索引，冲突时以源码为准；每个任务记录实际参考的 `file:line`，实现后回填；不把 M13 细节写回 M3 清单。

---

## 0. 目标与范围

### 0.1 目标

把 `com.unity.render-pipelines.core` 的 **Volume 运行时**移植到 hdrp-bgfx，把当前的「单相机全局 `PostProcessProfile`」升级为：

**多 Volume + 优先级排序 + 全局/局部（盒/球）+ blendDistance 距离混合 + weight 权重 + layerMask 过滤 → 每相机一个 `VolumeStack` → 烘焙回 `PostProcessSettings`**

`PostProcessChain` 保持只消费 `PostProcessSettings`，**不修改 shader、不修改 pass 顺序**；M3/M4 基线（`volumes` 为空时）必须 0 diff。

### 0.2 做

| 层 | 内容 |
|---|---|
| 参数 | `VolumeParameter<T>`（value + overrideState + interp + hash），Float/Int/Bool/Enum/Color/Vec2/3/4/NoInterp |
| 组件 | 每个效果一个 `VolumeComponent`，参数显式注册（C++ 无反射） |
| Profile | `VolumeProfile` = 组件列表；`PostProcessProfile` 作为「默认值来源」 |
| Volume | `RenderVolume`：isGlobal/priority/blendDistance/weight/layerMask/shape/profile |
| 管理 | `VolumeCollection`（按 mask 缓存 + 稳定插入排序）、`VolumeManager::update` |
| 栈 | `VolumeStack`：全组件实例 + `replaceData` + `bake()` |
| 接入 | scene sidecar JSON、ForwardRenderer 每帧求值、CLI、Debug 面板只读展示 |

### 0.3 不做（明确边界）

- Unity `ScriptableObject` / 反射序列化 / `VolumeProfile` 资产导入器。
- Volume 编辑器、Gizmo、`VolumeDebugSettings` 四列调试（只做只读诊断输出）。
- `ObjectParameter<T>`（场景引用参数）、`VolumeSceneObjectReference`。
- `KeyframeUtility`（Volume 参数动画曲线）。
- quality default profile / custom default profiles（保留接口，v2 再做）。
- 物理 `Collider`：局部 Volume 只用 box（OBB）/sphere/ellipsoid，等价 `Collider.ClosestPoint` 语义。
- 多相机同时求值（`RenderScene::cameras` 目前只取 `front()`，M13.7 可选）。
- HDRP 的 `VolumeManager` 静态性能标记、`UNITY_ENABLE_CHECKS` 分支。

---

## 1. 现状盘点

| 现有实现 | 位置 | 与 Unity 的差距 |
|---|---|---|
| `PostProcessProfile { name, PostProcessSettings }` | `src/render/postprocess/post_process_profile.h:10` | 只有一份扁平 settings，无组件列表、无 overrideState |
| `PostProcessSettings`（8 组 effect 字段） | `src/render/postprocess/post_process_settings.h:151` | 无「默认值 vs 覆盖值」区分 |
| `PostProcessChain::setProfile/setSettings` | `src/render/postprocess/post_process_chain.cpp:223/228` | 已是 key 驱动（`effectsKey`/`exposureKey`），可每帧调用 `setSettings` |
| `ForwardRenderer::setPostProcessProfile` | `src/render/passes/forward_renderer.cpp:918` | 一次性写入，无每帧 Volume 求值 |
| `ForwardRenderer::updateCamera` | `src/render/passes/forward_renderer.cpp:1341` | 只取 `scene.cameras.front()`，无 trigger/volumeLayerMask |
| `RenderScene::localFogVolumes` | `src/render/scene/render_scene.h:94` | 局部雾体数据模型可作为 Volume 的写法模板 |
| `applyLocalFogVolume` | `src/asset/scene_loader.cpp:495` | sidecar 数组解析/校验模板 |
| M3 明确不做 Volume | `docs/m3-checklist.md:45`、`:58` | 本里程碑关闭该边界（仅 Volume 部分） |

---

## 2. 参考源码索引（实现前必读）

### 2.1 Core Volume

| 主题 | 参考 |
|---|---|
| `Volume` 字段与 `profileRef` | `Packages/com.unity.render-pipelines.core/Runtime/Volume/Volume.cs:15/23/38/45/51/77/108` |
| 碰撞体收集 | 同上 `:160 UpdateColliders()` |
| 按 mask 缓存 + 稳定插入排序 | `VolumeCollection.cs:7/23/45/66/78/96/130/143` |
| 每帧重置（只重置被覆盖参数） | `VolumeManager.cs:674 ReplaceData` |
| Volume → Stack 覆盖 | `VolumeManager.cs:639 OverrideData` |
| 主循环（排序、global/local、距离公式） | `VolumeManager.cs:779 Update(VolumeStack, Transform, LayerMask)` |
| blend 边界（`blendDistance==0` 必须满权重） | `VolumeManager.cs:806-830` |
| 默认值求值（global/quality/custom default） | `VolumeManager.cs:515 EvaluateVolumeDefaultState` |
| 组件覆盖 + override 语义 | `VolumeComponent.cs:330 Override`、`:352 SetAllOverridesTo`、`:385 AnyPropertiesIsOverridden` |
| 参数基类 / Interp / SetValue | `VolumeParameter.cs:30/60/68/85/202` |
| Profile 组件列表 / TryGet | `VolumeProfile.cs:14/19/92/231` |
| Stack 生命周期 | `VolumeStack.cs:33/46/49/65/106` |

### 2.2 HDRP 调用点（证明接入形态）

| 主题 | 参考 |
|---|---|
| 每相机 VolumeStack | `Packages/com.unity.render-pipelines.high-definition/Runtime/RenderPipeline/Camera/HDCamera.cs:130-135` |
| 每帧更新 | 同上 `:2312 VolumeManager.instance.Update(volumeStack, volumeAnchor, volumeLayerMask)` |
| 一次性预取组件 | `Runtime/RenderPipeline/HDRenderPipeline.PostProcess.cs:348-371` |

---

## 3. 目标数据契约

### 3.1 参数层（`src/render/volume/volume_parameter.h`）

```cpp
struct VolumeParameterBase {
    const char* name;           // JSON 键名，唯一契约
    bool overrideState = false;
    virtual ~VolumeParameterBase() = default;
    virtual void interp(const VolumeParameterBase& from, const VolumeParameterBase& to, float t) = 0;
    virtual void copyValueFrom(const VolumeParameterBase& other) = 0;   // == VolumeParameter.SetValue
    virtual uint64_t hash() const = 0;
};

template <typename T>
struct VolumeParameter : VolumeParameterBase {
    T value{};
    void interp(const VolumeParameterBase& from, const VolumeParameterBase& to, float t) override {
        value = lerp(static_cast<const VolumeParameter<T>&>(from).value,
                     static_cast<const VolumeParameter<T>&>(to).value, t);
    }
};
```

- `interp(from, to, t)`：`from` = stack 当前值，`to` = Volume 值（Core 语义，`VolumeParameter.cs:68`）。
- **枚举 / 整型 / 布尔必须 NoInterp**（直接 `copyValueFrom`），否则会插出非法值。
- 项目已有 `Vec2/Vec3/Vec4`（`core/math.h`），不引入 Unity `Color`。

### 3.2 组件层（`src/render/volume/volume_component.h`）

```cpp
struct VolumeComponent {
    bool active = true;
    std::vector<VolumeParameterBase*> parameters;   // 构造函数注册，顺序 = 声明顺序
    void overrideWith(const VolumeComponent& src, float t);   // == VolumeComponent.Override
    void resetOverrides();                                    // 只重置 overrideState==true
    bool anyPropertyOverridden() const;
};
```

组件与现有 settings 一一对应：

| 组件 | 对应 POD | 参数量（估） |
|---|---|---|
| `ExposureVolume` | `ExposureMode` + `PostProcessSettings` 曝光字段 | 9 |
| `TonemappingVolume` | `TonemappingMode` | 1 |
| `BloomVolume` | `BloomSettings` | 8 |
| `ColorGradingVolume` | `ColorGradingSettings` | ~22 |
| `VignetteVolume` | `VignetteSettings` | 7 |
| `TaaVolume` | `TaaSettings` | 8 |
| `DepthOfFieldVolume` | `DepthOfFieldSettings` | ~10 |
| `MotionBlurVolume` | `MotionBlurSettings` | ~6 |
| `FxaaVolume` | `FxaaSettings` | 1 |

> v2 可选：按 HDRP 把 `ColorGradingVolume` 拆成 `ColorAdjustments/WhiteBalance/ChannelMixer/LiftGammaGain/ShadowsMidtonesHighlights/SplitToning`，`bake` 时汇总。M13 不做。

### 3.3 Volume / Stack

```cpp
struct VolumeProfile {                                   // == VolumeProfile
    std::string name;
    std::vector<std::unique_ptr<VolumeComponent>> components;
    const VolumeComponent* find(std::string_view type) const;
};

struct RenderVolume {                                    // == Volume
    std::string name;
    bool enabled = true;
    bool isGlobal = false;
    float priority = 0.0f;          // 升序应用，后应用覆盖先应用
    float blendDistance = 0.0f;     // 0 = 进入即满权重
    float weight = 1.0f;            // [0,1]
    uint32_t layerMask = 0xffffffffu;
    VolumeShape shape = VolumeShape::Box;     // Box / Sphere
    Vec3 center{}, rotation{}, size{1,1,1};
    std::shared_ptr<const VolumeProfile> profile;
};

class VolumeStack {
  public:
    void resetToDefault();                 // == ReplaceData（只重置被覆盖参数）
    void overrideWith(const RenderVolume&, float interpFactor);   // == OverrideData
    void bake(PostProcessSettings& out) const;                    // 组件 → POD
    const PostProcessSettings& baked() const;
    bool requiresReset = true;
    bool requiresResetForAllProperties = true;
};
```

### 3.4 求值语义（必须逐条对齐）

```cpp
void VolumeManager::update(VolumeStack& stack, const Vec3& triggerPos,
                           uint32_t layerMask, bool onlyGlobal) {
    stack.resetToDefault();                                    // VolumeManager.cs:674
    auto& volumes = m_collection.grabVolumes(layerMask);        // 按 priority 升序、稳定
    for (const RenderVolume* v : volumes) {
        if (!v || !v->enabled || !v->profile || v->weight <= 0.0f) continue;
        if (v->isGlobal) { stack.overrideWith(*v, clamp01(v->weight)); continue; }
        if (onlyGlobal) continue;

        const float closestDistSqr = closestPointDistanceSqr(*v, triggerPos);
        const float blendDistSqr = v->blendDistance * v->blendDistance;
        if (closestDistSqr > blendDistSqr) continue;            // 注意用 >，不能用 >=
        float interp = 1.0f;
        if (blendDistSqr > 0.0f) interp = 1.0f - closestDistSqr / blendDistSqr;
        stack.overrideWith(*v, interp * clamp01(v->weight));     // VolumeManager.cs:806-830
    }
}
```

边界表（全部要有单测）：

| 情况 | 期望 |
|---|---|
| `volumes` 为空 | 输出 == 默认 profile，与 M3 基线 0 diff |
| `weight <= 0` | 完全跳过 |
| `isGlobal`, `weight = 1` | 全部 override 参数取 Volume 值 |
| `isGlobal`, `weight = 0.5` | 参数线性插值 50% |
| local，trigger 在形状内 | `closestDistSqr = 0` → `interp = 1` |
| local，`dist == blendDistance` | 无影响（`>` 判断保留，`=` 时 interp=0） |
| local，`blendDistance == 0` | `interp = 1`（进入即满权重） |
| 层 mask 不匹配 | 完全忽略 |
| 同 priority 两个 Volume | 注册顺序稳定，后注册后应用 |
| 参数 `overrideState == false` | 保持默认值 / 上一层值 |
| 枚举参数 | 不插值，取 `to` 值 |

---

## 4. 任务分解

> 状态：`open` / `in-progress` / `done` / `blocked`。实现后在此表回填「实际参考 file:line」与验证结果。

### M13.0 参数与组件基类（Bloom 垂直切片）

| 项 | 内容 |
|---|---|
| 状态 | `done` |
| 实现位置 | `src/render/volume/volume_parameter.h`、`volume_component.h/.cpp`、`volume_stack.h/.cpp` |
| 参考 | Core `VolumeParameter.cs:30/60/68/85/202`、`VolumeComponent.cs:330/352/385`、`VolumeStack.cs:33/46/49/65` |
| 内容 | 参数模板；`interp/copyValueFrom/hash`；`VolumeComponent` 注册表；`VolumeStack::resetToDefault/overrideWith/bake`；只接 `BloomVolume` |
| 验收 | 单测：overrideState 语义、`t=0/0.5/1`、枚举 NoInterp、hash 稳定；`volumes=[]` 时 Bloom 输出与 `baselinePostProcessProfile()` 逐字段相等 |

### M13.1 全组件参数化 + bake

| 项 | 内容 |
|---|---|
| 状态 | `done` |
| 实现位置 | `src/render/volume/components/*.h/.cpp`（8 个组件） |
| 参考 | 现有 `src/render/postprocess/post_process_settings.h:42-176`；HDRP `Runtime/PostProcessing/Components/*.cs`（字段名/默认值对照） |
| 内容 | 每个 POD 一组参数 + `bake(XxxSettings&)`；默认值与 `baselinePostProcessProfile()`（`post_process_profile.cpp:429`）逐项对齐 |
| 验收 | 全组件单遍 bake 与 `PostProcessProfile::settings` 相等；`--render-test` effects off 0 diff |

### M13.2 VolumeCollection + VolumeManager

| 项 | 内容 |
|---|---|
| 状态 | `done` |
| 实现位置 | `src/render/volume/volume_collection.h/.cpp`、`volume_manager.h/.cpp` |
| 参考 | `VolumeCollection.cs:7/23/45/66/78/96/130/143`、`VolumeManager.cs:639/674/779` |
| 内容 | register/unregister；按 mask 缓存 `unordered_map<uint32_t, vector<const RenderVolume*>>`；`sortNeeded` 脏标记 + **稳定插入排序**；global/local 求值；`onlyGlobal` 分支 |
| 验收 | 第 3.4 节边界表全部通过；排序稳定性由「同优先级正反注册顺序」两个用例锁定 |

### M13.3 JSON / 场景接入

| 项 | 内容 |
|---|---|
| 状态 | `done` |
| 实现位置 | `src/render/scene/render_scene.h`（`volumes`）、`src/render/volume/volume_profile_io.h/.cpp`、`src/asset/scene_loader.cpp`（`applyVolume`） |
| 参考 | `applyLocalFogVolume`：`scene_loader.cpp:495-560`；`parsePostProcessProfile`：`post_process_profile.cpp:435` |
| 内容 | sidecar `volumes` 数组；volume profile 复用 `postprocess.json` 键名；错误信息带索引前缀 |
| 验收 | `--asset-test`：合法 3 种形状/2 个 profile 通过；非法 shape/ref/JSON 类型定位到 `volumes[i].xxx`；缺省字段回退默认值 |

Volume profile JSON（字段出现即 `overrideState = true`；组件级 `"active": false` 可整体禁用）：

```json
{
  "name": "interior",
  "tonemapping": "aces",
  "exposure": { "mode": "fixed", "fixedEv100": 8.0 },
  "bloom": { "enabled": true, "intensity": 0.6 },
  "colorGrading": { "enabled": true, "contrast": 12.0 }
}
```

Scene sidecar：

```json
"volumes": [
  { "name": "Interior", "isGlobal": false, "priority": 1, "weight": 1.0, "blendDistance": 2.0,
    "layerMask": 1, "shape": "box", "position": [0,1,0], "rotation": [0,0,0], "size": [4,3,4],
    "profile": "config/volumes/interior.json" },
  { "name": "Global", "isGlobal": true, "layerMask": 4294967295,
    "profile": "config/postprocess.json" }
]
```

### M13.4 渲染管线接线 + CLI

| 项 | 内容 |
|---|---|
| 状态 | `done` |
| 实现位置 | `src/render/passes/forward_renderer.h/.cpp`、`src/app/application.cpp`、`src/app/backend.h/.cpp` |
| 参考 | `forward_renderer.cpp:918 setPostProcessProfile`、`:1341 updateCamera`；`post_process_chain.cpp:228 setSettings` |
| 内容 | ① `setPostProcessProfile` 保留，语义改为「设置默认 profile」；② 新增 `setVolumes()`；③ `updateCamera` 后每帧 `m_volumeManager.update(m_volumeStack, cameraPos, layerMask, false)` → `m_volumeStack.bake(m_postProcessSettings)` → `m_postProcessChain.setSettings(...)`；④ CLI `--volumes=<json>`、`--volume-layer-mask`、`--volume-trigger=x,y,z`、`--no-volumes` |
| 验收 | 单 global volume weight=1 与旧 `setPostProcessProfile` 0 diff；每帧只走 `setSettings`；`colorGrading`/`tonemapping` 未变化时不重建 LUT（`ensureColorGradingLut` 的 `m_lutGrading` 短路，`colorGradingLutUploadCount` 不变） |

### M13.5 诊断

| 项 | 内容 |
|---|---|
| 状态 | `done` |
| 实现位置 | `src/render/passes/forward_renderer.cpp`（stats）、`src/app/debug_ui.cpp`、`src/app/backend.cpp` |
| 内容 | `--dump-volume-stack`（文本/JSON 输出全参数 + overrideState + 各 Volume 贡献的 interpFactor）；Debug 面板只读展示「生效 Volume 数 / 最高优先级 / stack hash」 |
| 验收 | 与单测期望一致；截图测试可用 dump 定位「为什么是这个值」 |

### M13.6 测试与验收

| 项 | 内容 |
|---|---|
| 状态 | `done` |
| 实现位置 | `tests/render/test_volume.cpp`（并加入 `tests/CMakeLists.txt:2-36` 列表） |
| 参考 | `tests/render/test_local_fog_volume.cpp`（形状/距离用例样式）、`tests/render/test_post_process.cpp` |
| 内容 | 单元：参数插值/NoInterp、边界表、排序稳定性、bake 等价性、JSON round-trip |
| 渲染 | fixture：global-only / 局部盒 / 两重叠 / 三层层叠；D3D11 + Vulkan 截图 |
| 验收 | `ctest -R hbg_tests`；`volumes=[]` 与 M3/M4 基线 0 diff；双后端 fixture PSNR ≥ 60 dB；`py -3 tools/idl_gen.py --check`、`--gfx-test` 双后端通过 |

### M13.7 可选增强（已收尾）

| 项 | 内容 |
|---|---|
| 状态 | `done` |
| 内容 | ① 每相机一个 `VolumeStack`（按 camera index 保存独立 stack/hash），并通过 `--camera=<index>` 选择活动相机；② ColorGrading 拆为 `whiteBalance` / `channelMixer` / `liftGammaGain` / `shadowsMidtonesHighlights` / `splitToning` / `colorAdjustments` 六个组件，`colorGrading` 保留为 legacy 组合入口；③ global/quality/custom default profiles（顺序 global → quality → custom，CLI `--volume-default-profile` / `--volume-quality-profile` / `--volume-custom-profile`）；④ 动画绑定不做（Volume 结构仍由外部每帧修改）。 |

---

## 5. 接入点改动清单

| 文件 | 改动 | 风险 |
|---|---|---|
| `src/render/postprocess/post_process_settings.h` | 不改（Volume 层的输出目标） | 无 |
| `src/render/postprocess/post_process_profile.h` | 增加「从 `VolumeProfile` 取默认值」的构造辅助 | 低 |
| `src/render/postprocess/post_process_chain.cpp` | 不改；确认每帧 `setSettings` 路径无副作用 | 中（需验证 `applySupportGates` 只读） |
| `src/render/passes/forward_renderer.cpp:918` | `setPostProcessProfile` 改为设置 default profile，内部包一个 global volume | 中（旧行为兼容） |
| `src/render/passes/forward_renderer.cpp:1341` | `updateCamera` 末尾追加 volume 求值 + bake + `setSettings` | 高（每帧热路径） |
| `src/render/scene/render_scene.h:94` | 新增 `std::vector<RenderVolume> volumes` | 低 |
| `src/asset/scene_loader.cpp:495` | 新增 `applyVolume` + sidecar 分派 | 低 |
| `src/app/backend.h` | 新增 CLI 字段 + usage | 低 |

---

## 6. 性能预算

| 指标 | 目标 | 观测方式 |
|---|---|---|
| `VolumeManager::update` CPU（32 Volume × 9 组件） | < 0.10 ms | `--render-test` + `postprocess_ms` / 新增 `volume_ms` |
| stack 未变化时 | 不重建 LUT、不重传 uniform、不 reset TAA | `colorGradingLutUploadCount`、`taaHistoryFrameCount` |
| 每帧分配 | 0（复用 `m_collected` / 排序数组） | 代码审查 + 现有分配统计 |
| `volumes` 为空 | 与 M3 路径完全等价（可早退） | 0 diff + `postprocess_ms` 不回归 |

---

## 7. 风险与坑

1. **C++ 无反射**：`VolumeParameterBase::name` 成为资产契约；改名即破坏 JSON。建议加「组件参数名快照」单测。
2. **默认值双份**：组件构造函数默认值必须与 `baselinePostProcessProfile()` 一致；最终目标是 baseline 由 `VolumeStack` 全 bake 生成，消灭双份来源。
3. **枚举插值**：必须 NoInterp，否则 `ExposureMode` 出现非法中间值。
4. **`blendDistance == 0`**：`interp` 必须为 1，不能因为除零得到 0。
5. **排序确定性**：必须稳定排序；否则截图测试随机抖动。
6. **每帧 `setProfile` 是陷阱**：会重建 LUT/资源；只允许 `setSettings`。
7. **TAA history**：Volume 切换导致 `taa.enabled/upscale` 变化时需要 reset history，其余参数变化不 reset（需显式定义并测试）。
8. **reset 优化**：`ResetToDefault` 只重置 `overrideState == true` 的参数；default profile 变更时置 `requiresResetForAllProperties`（`VolumeManager.cs:674`）。
9. **仅 global 模式**：`volumeTrigger` 未指定时对应 `onlyGlobal = true`，不要退化成「所有局部 Volume 全部失效但 global 仍按 weight」（当前实现两者等价，但分支要显式）。

---

## 8. 验收矩阵

| 维度 | 用例 | 判定 |
|---|---|---|
| 单元 | 参数插值 / NoInterp / hash | 全部 `CHECK` 通过 |
| 单元 | 边界表 11 条 | 全部通过 |
| 单元 | 排序稳定性 | 正/反注册同优先级结果一致 |
| 单元 | bake 等价 | `bake()` == baseline settings（逐字段/浮点近似） |
| 资产 | sidecar 解析 | 合法/非法/缺省三组 |
| 渲染 | global-only vs 旧接口 | D3D11/Vulkan 0 diff |
| 渲染 | 局部盒 edge blend | 距边缘 0.5m 处参数 ≈ 50% |
| 渲染 | 两重叠 Volume | 高优先级未覆盖参数回落低优先级 |
| 回归 | `volumes=[]` | M3/M4 基线 0 diff |
| 性能 | 32 Volume 1080p | `volume_ms < 0.10`，帧率不回归 |

---

## 9. 常用命令

```powershell
cmake --build --preset vs2022-debug
ctest --test-dir build/vs2022 -C Debug -R hbg_tests --output-on-failure
.\build\vs2022\Debug\hbg.exe --backend=d3d11 --asset-test=assets\scenes\volume_layers.gltf
.\build\vs2022\Debug\hbg.exe --backend=d3d11 --scene=assets\scenes\volume_layers.gltf --frames=3 --screenshot=out_vol_d3d11.png
.\build\vs2022\Debug\hbg.exe --backend=vulkan --scene=assets\scenes\volume_layers.gltf --frames=3 --screenshot=out_vol_vulkan.png
.\build\vs2022\Debug\hbg.exe --backend=d3d11 --scene=assets\scenes\volume_layers.gltf --frames=1 --dump-volume-stack
.\build\vs2022\Debug\hbg.exe --backend=d3d11 --render-test=assets\scenes\volume_layers.gltf --frames=3 --no-volumes --screenshot=out_vol_off.png
```

---

## 10. 回填约定

- 每个任务完成后补：实际参考 `file:line`、实现文件、验证命令与结果、剩余偏差。
- 关闭 M12 台账 A08 的 Volume 部分时，在 `docs/m12-checklist.md` A08 行追加「Volume 栈已由 M13 关闭，per-camera FrameSettings 仍 open」；后续 M17 已将其关闭。
- 不把 M13 细节写回 `docs/m3-checklist.md`；M3 的「明确不做 Volume」保留原文，由 M12 台账做跨里程碑收敛。

---

## 11. 实现记录（2026-12-01）

### 11.1 新增文件

| 文件 | 内容 | 参考 |
|---|---|---|
| `src/render/volume/volume_parameter.h` | `VolumeParameterBase` / `VolumeParameter<T>` / `NoInterpParameter<T>`；Float/Color/Vector2/3/4/Bool/Int/Enum 别名；FNV-1a hash | `VolumeParameter.cs:30/60/68/85/202` |
| `src/render/volume/volume_component.h/.cpp` | 显式参数注册表、`overrideWith` / `resetOverrides` / `copyValuesFrom` / `hash` | `VolumeComponent.cs:330/352/385` |
| `src/render/volume/volume_components.h/.cpp` | 9 个组件（exposure/tonemapping/bloom/colorGrading/vignette/taa/depthOfField/motionBlur/fxaa）+ `PostProcessVolumeComponents::fromSettings/bake` | `post_process_settings.h:42-176` |
| `src/render/volume/volume.h/.cpp` | `RenderVolume`（isGlobal/priority/blendDistance/weight/layerMask/shape/center/rotation/size/profile）、`sanitizeRenderVolume`、OBB/椭球最近距离 | `Volume.cs:15/23/38/45/51/77` |
| `src/render/volume/volume_profile.h/.cpp` | 组件列表 + `find` / `add` | `VolumeProfile.cs:14/19/92/231` |
| `src/render/volume/volume_stack.h/.cpp` | defaults/current 双份；`resetToDefault` 只重置被覆盖参数；`bake` | `VolumeManager.cs:674` |
| `src/render/volume/volume_collection.h/.cpp` | 按 layerMask 缓存 + 稳定插入排序 | `VolumeCollection.cs:78/96/130` |
| `src/render/volume/volume_manager.h/.cpp` | global/局部距离混合、`onlyGlobal`、weight clamp、统计 | `VolumeManager.cs:639/779/806` |
| `src/render/volume/volume_profile_io.h/.cpp` | 部分 post-process profile JSON → `VolumeProfile`；字段出现即 override；`active` 支持 | `VolumeProfile.cs`、`post_process_profile.cpp:435` |
| `tests/render/test_volume.cpp` | 15 个用例：override 语义、weight/距离边界、优先级与稳定性、mask、reset、baseline 等价、JSON | 本文件 §3.4/§8 |

### 11.2 现有文件改动

| 文件 | 改动 |
|---|---|
| `src/render/scene/render_scene.h` | 新增 `std::vector<RenderVolume> volumes` |
| `src/asset/scene_loader.cpp` | 新增 `applyVolume` + sidecar `volumes` 数组解析（`profile` 支持路径与内联 object） |
| `src/render/passes/forward_renderer.h/.cpp` | `setVolumes/setVolumesEnabled/setVolumeTrigger/clearVolumeTrigger/updateVolumes`；`updateCamera` 内先 Volume 求值再 `ViewState::update`，保证 TAA 参数同帧生效；`setPostProcessSettings` 改为设置默认基线 |
| `src/app/backend.h/.cpp` | `--no-volumes`、`--volume-layer-mask`、`--volume-trigger`、`--dump-volume-stack` |
| `src/app/application.h/.cpp` | 接线 + 首帧 dump |
| `src/app/render_test.h/.cpp` | `--render-test` 路径接入 volumes / mask / trigger / dump |
| `CMakeLists.txt`、`tests/CMakeLists.txt` | 源文件与测试注册 |

### 11.3 验证结果

- 单元：`hbg_tests` **352 cases / 33970 assertions 全过**（含新增 volume 用例；`ctest` 门禁不变）。
- 渲染 fixture：复制 `out/runtime_sidecar_sky/Triangle.*`，sidecar 追加 global color grading + 局部 sphere bloom（半径 4，blendDistance 3）；`--pipeline-settings=config/pipeline.json`。
  - `--no-volumes` 与「无 volumes 的基线 sidecar」截图 **SHA256 完全相同（0 diff）**。
  - 默认相机：`sceneVolumes=2 evaluated=2 applied=2 top='NearBloom'`，`post_bloom=true post_uber=true`。
  - `--volume-trigger=5.5,0,0`：`interp = 1 - 1.5² / 3² = 0.75`，dump 实测 `bloom intensity=0.750`。
  - `--volume-trigger=1000,0,0`：`applied=1`、`bloom=false`、`grading=true`（局部卷被距离剔除）。
  - D3D11 vs Vulkan（带 volumes）**PSNR 60.12 dB**。
- 诊断：`--dump-volume-stack` 输出 volume 统计 + 关键效果值，可直接用于截图回归定位。

### 11.4 与规划的偏差

1. 组件集中放在 `volume_components.h/.cpp` 单文件，而不是 `components/*.h` 每效果一文件（与现有 `post_process_settings.h` 风格一致）。
2. 未实现 `--volumes=<path>` 外部卷列表；场景 sidecar 的 `volumes`（路径或内联 object）已覆盖当前需求。
3. 球体距离采用「归一化径向最近点」（椭球近似），不是解析欧氏距离；Unity 对缩放 SphereCollider 同样非精确。
4. DebugUI 每帧调用 `setPostProcessSettings` 会重置默认基线，volume 在其上叠加；语义等同 HDRP「Default Profile」，不是 bug。
5. 默认值仍有两处来源（组件构造值 / `baselinePostProcessProfile()`），当前由「baseline bake 等价」单测锁定；统一产出留待后续。

### 11.5 后续

- M13.7 已收尾；剩余可选项：Volume 动画绑定（当前由外部每帧修改结构）、ColorGrading curves/external LUT（属 B05 后处理 v2）。
- M12 台账 A08 的 **Volume 栈部分已关闭**；per-camera FrameSettings / FrameSettingsHistory 已由 M17 关闭（见 `docs/m17-checklist.md`）。

### 11.6 M13.7 实现记录（2026-12-01）

**ColorGrading 拆分**

- 新增 `WhiteBalanceVolume` / `ChannelMixerVolume` / `LiftGammaGainVolume` / `ShadowsMidtonesHighlightsVolume` / `SplitToningVolume` / `ColorAdjustmentsVolume`；`ColorGradingVolume` 只保留 `enabled` 门控，作为 legacy `colorGrading` 组的入口。
- `PostProcessVolumeComponents::fromSettings/bake` 在 6 个组件与扁平 `ColorGradingSettings` 之间双向映射：ChannelMixer 组件用 HDRP 百分比（100 = 单位行），SplitToning balance 用 HDRP `[-100,100]`，SMH limits 拆成 4 个标量；LGG 的 `w` 不参与当前 LUT。
- `bake` 规则：只要任一拆分组件被 Volume 覆盖，`colorGrading.enabled` 自动置 true；若 Volume 显式覆盖 `colorGrading.enabled`，以显式值为准。因此旧 pipeline profile 的 `enabled=false` 不会阻止 Volume 启用调色。
- `volume_profile_io.cpp`：接受 `whiteBalance` / `channelMixer` / `liftGammaGain` / `shadowsMidtonesHighlights` / `splitToning` / `colorAdjustments` 六个 HDRP 风格组；legacy `colorGrading` 组的键被翻译到对应拆分组件（`splitShadows`→`shadows`、`channelMixerRed`→3 个 `redOut*`、`shadowsMidtonesHighlightsLimits`→4 个 limit 等）。拆分数组接受 3 或 4 个分量（第 4 个忽略）。
- 新增单测覆盖：拆分组件独立 bake、按 weight 混合、legacy 映射、HDRP 组解析/未知键、`active:false`、显式 gate 覆盖。

**Default profiles**

- `VolumeDefaultProfiles { global, quality, custom[] }`；`VolumeManager::applyDefaultProfiles` 按 HDRP `EvaluateVolumeDefaultState` 顺序以 interp=1 写入 stack 默认态（`VolumeStack::applyDefaultProfile`）。
- default profile 含调色组件时自动打开 LUT；显式 `colorGrading.enabled=false` 优先。
- CLI：`--volume-default-profile` / `--volume-quality-profile` / `--volume-custom-profile`（可重复）；加载失败在进入 render/scene 前报错退出。
- 新增单测覆盖：三级顺序、inactive 组件、scene Volume 覆盖默认态、移除 Volume 后回退默认态、default grading 自动启用与显式关闭。

**Per-camera stack**

- `ForwardRenderer` 改为 `cameraIndex -> {VolumeStack, hash}`，每个相机独立 stack/hash/默认态；`setCameraIndex()` + `--camera=<index>` 选择活动相机，越界时一次性告警并 clamp。
- `setPostProcessSettings` / `setVolumeDefaultProfiles` 重建所有已存在 stack 的默认态；Volumes/trigger 变化只失效 hash。
- 清理 `m_volumeStack` / `m_volumeHash` 单实例成员；`volumeStack()` 访问器按当前相机取。

**验证**

- `hbg_tests -tc="*volume*,*grading*,*profile*"`：**49 cases / 409 assertions** 全过；`-tc="*backend*,*cli*,*command*"`：**57/760** 全过。
- legacy `colorGrading` fixture（`with_vol.png`）重跑与新代码 **SHA256 完全一致**（`F90494CC…`）。
- 拆分组件 sidecar 与 legacy sidecar 输出 **SHA256 完全一致**。
- default profile（contrast 35 / saturation 30 / postExposure 0.4）与等值 global Volume **SHA256 完全一致**；`--volume-default-profile` + `--volume-quality-profile` 与单 quality profile 一致；再加 custom 与等价单 profile 一致。
- 无 Volume/无 default profile 的基线重跑与 M3/M4 基线 **SHA256 完全一致**（`F1224084…`）。
- 两相机 fixture：`--camera=0`（远离局部 Volume）`applied=1`、`bloom=false`；`--camera=1`（球内）`applied=2`、`bloom=true`。
- 拆分组件 D3D11 vs Vulkan **60.12 dB**。

**偏差/限制**

1. LGG 的 `lift/gamma/gain` 沿用本引擎扁平语义（lift 默认 0 为中性），不是 HDRP 的 gamma-space `Vector4` 默认 `(1,1,1,0)`；`w` 忽略。
2. SplitToning balance 采用 HDRP `[-100,100]`，legacy `colorGrading.splitBalance` 仍为 `[-1,1]`，解析时自动换算。
3. default profiles 通过 CLI 文件表达，不导入 Unity Quality Settings 资产；`SetCustomDefaultProfiles` 的「首个 custom 提升为 global」quirk 未复制（结果等价）。
4. 每相机 stack 以 camera index 为 key，当前 renderer 仍一次只渲染 `cameras[index]`；多相机同帧渲染/每相机 anchor 仍属后续。
5. Volume 动画绑定未实现（保持外部每帧修改结构）。
