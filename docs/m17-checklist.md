# M17 A08：per-camera FrameSettings / FrameSettingsHistory / Debug 四列

> 状态：**M17.0–M17.3 done，A08 关闭**（2026-12-04，v1）。本里程碑只处理 FrameSettings 的相机维度、历史重置和调试可见性；M13 的 Volume 栈（参数混合、局部 Volume、优先级、每相机 stack）保持不变。

## 1. 范围

把现有“一份全局 Camera FrameSettings”扩展为：

```text
全局默认 FrameSettings
        + per-camera FrameSettings override（带 override mask）
        -> sanitize（PipelineSettings 能力门控）
        -> final FrameSettings
```

同时保留 HDRP 的 4 列诊断：Default / Camera / Sanitized / Final。Volume 栈仍由 M13 `VolumeManager`/`VolumeStack` 按相机、优先级、weight、blendDistance 更新；FrameSettings 不新增 VolumeComponent（HDRP 也没有用 Volume 混合 FrameSettings 的组件），因此 Volume 对后处理参数的优先级规则不变。

## 2. 数据契约

### 2.1 相机

`src/render/scene/render_scene.h` 的 `Camera`：

```cpp
bool hasCustomFrameSettings = false;
FrameSettings frameSettings;
FrameSettingsOverrideMask frameSettingsMask;
```

字段含义：

- `frameSettings`：候选值（部分字段也可以是默认值）。
- `frameSettingsMask`：只有被 mask 标记的字段会覆盖全局默认；其余字段保留默认。
- `hasCustomFrameSettings=false`：不应用相机覆盖，旧全局行为完全不变。

### 2.2 `--frame-settings` JSON

保留原有全局对象格式，新增可选 `cameras` 数组：

```json
{
  "litShaderMode": "deferred",
  "fields": {"SSAO": false},
  "cameras": [
    {
      "index": 0,
      "frameSettings": {
        "litShaderMode": "forward",
        "fields": {"SSAO": true, "SSR": false}
      }
    },
    {
      "name": "Right",
      "frameSettings": {
        "fields": {"Postprocess": false}
      }
    }
  ]
}
```

- 相机条目必须提供 `index` 或 `name`。
- `frameSettings` 中出现的每个字段都会自动加入 override mask；未出现的字段保留 Camera 默认值，不参与覆盖。
- 标量字段（`litShaderMode`、`lodBias`、`msaaMode`、`materialQuality` 等）同样会进入 mask。
- config camera override 在场景 sidecar 之后应用；两者同时存在时 config 版本替换 sidecar 版本。

### 2.3 场景 sidecar

sidecar 顶层新增可选 `cameras` 数组，结构与 config 的 `cameras` 相同：

```json
{
  "cameras": [
    {"index": 0, "frameSettings": {"litShaderMode": "forward", "fields": {"SSAO": false}}},
    {"name": "Right", "frameSettings": {"fields": {"Postprocess": false}}}
  ]
}
```

按 `index` 匹配 glTF camera 数组，否则按 camera name 匹配；越界/找不到名字会报错。config 的相机条目最终覆盖 sidecar 条目。

## 3. 聚合与历史

### 3.1 `FrameSettingsHistory`

`src/render/pipeline/frame_settings.h`：

```cpp
struct FrameSettingsHistory {
    FrameSettings defaultSettings;   // 全局默认
    FrameSettings cameraSettings;    // 应用相机 mask 后
    FrameSettings sanitizedSettings; // pipeline sanitize 后
    FrameSettings finalSettings;     // 当前实际使用值
    FrameSettingsOverrideMask cameraMask;
    bool hasCameraOverride = false;
};
```

`resolveFrameSettings()` 实现：

```text
defaults
  -> (hasCameraOverride ? overrideWith(camera, mask) : defaults)
  -> sanitize(PipelineSettings)
  -> final = sanitized
```

HDRP 参考：`FrameSettingsHistory.cs:170-203` 的 `AggregateFrameSettings`（default → override → sanitize → debug/final）。本项目暂不提供 DebugMenu 写回，`final` 等于 `sanitized`。

### 3.2 重置

`ForwardRenderer::updateCameraFrameSettings()` 在以下情况调用 `resetFrameSettingsHistory()`：

- 活动相机 index 改变；
- 相机 override mask/值改变；
- `setSettings()` 传入的新全局默认改变（首次解析不重置）。

重置内容：

- `ViewState` previous view/projection/jitter history；
- `PostProcessChain` TAA/exposure history；
- SSAO/SSR/SSGI temporal history；
- volumetric fog/VBuffer history。

日志：

```text
frame settings: camera=1 name='CameraB' custom=true lit=forward ...
frame settings history reset: camera=1 cameraChanged=true settingsChanged=true
```

`--camera-cycle` 是 render-test 验收开关，每帧切换 `0..N-1` 相机；默认关闭，不影响生产路径。

## 4. Debug UI 四列

`DebugUI` 新增 “Frame settings history” 折叠面板（在 Rendering 区域）：

| Field | Default | Camera | Sanitized | Final |
|---|---|---|---|---|
| Shadow Maps | on | on | on | on |
| SSAO | on | off* | off | off |
| ... | | | | |

`*` 表示该字段被相机 mask 覆盖。VM 当前展示 Lit Shader Mode、Shadow Maps、Opaque/Transparent、Postprocess、Motion Vectors、SSR/SSAO/SSGI、Decals、Volumetrics、Volumetric Clouds、Reflection Probe、Water。面板只在 renderer 已解析过 history 后显示。

## 5. 验证

只跑相关测试，未跑全量 smoke/ctest。

### 5.1 单元/资产测试

- `hbg_tests -tc="*FrameSettings*"`：**14/14 cases，706 assertions**。
- `hbg_tests -tc="*camera frame settings*"`：**1/1，10 assertions**（index/name 匹配、越界错误）。
- `hbg_tests -tc="*glTF loader reads mesh material camera and light*"`：**1/1，101 assertions**（sidecar `cameras[].frameSettings` 写入 Camera）。
- `hbg_tests -tc="*prepass debug views and camera orbit*"`：**1/1，7 assertions**（`--camera-cycle` 解析）。
- 新增 `FrameSettings override parser` / `FrameSettings aggregation` / `document camera overrides` CPU 用例。

### 5.2 单相机旧行为 0 diff

`vfx_fog_scene.gltf` 抄本，64×64、8 帧、D3D11、`--no-shadows`、`--no-fog-temporal --no-fog-vbuffer-temporal`、`--camera-orbit`：

- 无 camera sidecar vs `cameras[0].frameSettings.litShaderMode=deferred`（与全局相同）：
  **99.00 dB / changed_px=0 / max=0**。
- 即：启用 per-camera 路径但覆盖值等于全局默认时，输出逐像素一致。

### 5.3 两相机/切换矩阵

两相机临时 glTF + sidecar：

- `CameraA`：`litShaderMode=deferred`；
- `CameraB`：`litShaderMode=forward`。

`--camera-cycle --frames=8 --width=64 --height=64`：

- D3D11：exit 0、无 leak；每帧切换均输出
  `frame settings history reset: camera=1/0 cameraChanged=true settingsChanged=true`；
- Vulkan：exit 0、无 leak；同样每帧 reset；
- 相机 A 解析为 deferred，相机 B 解析为 forward，证明不同 camera 使用不同 FrameSettings，且切换时历史被重置。

### 5.4 config 相机维度

`--frame-settings` 文档中加入 `cameras[0].frameSettings.litShaderMode=forward`，全局仍为 deferred：

- `frame settings: camera=0 name='Camera' custom=true lit=forward ...`；
- 说明 config 的相机条目进入 active FrameSettings，而不是只影响全局默认。

## 6. 边界

- FrameSettings 不做 VolumeComponent 混合；Volume 栈的优先级仅作用于 M13 的后处理参数。若后续需要“Volume 覆盖 FrameSettings”，应新增明确契约，而不是把布尔字段塞进现有 `VolumeStack` 插值。
- Debug UI 的 Final 列当前只读；未实现 HDRP DebugMenu 的逐字段写回。
- 相机 sidecar/config 均为静态设置；未实现运行时编辑器/动画绑定。
- 相机切换会重置全部相关 temporal history（安全优先）；尚未做“同一个相机切走再切回时保留 history”的优化。
- capture/probe 渲染继续使用活动相机的 FrameSettings；未为 reflection/custom 渲染类型单独聚合。
- 未跑全量 ctest/smoke；本里程碑只验证 FrameSettings、sidecar、camera cycle 和相关 render-test 路径。

## 7. 后续

- A08 关闭；M18 做 A06 资产管线收尾，M19 做 A07/B07。
- 若需完整的 HDRP DebugMenu，可在 M19/B07 增加字段级写回和 Default/Camera/Sanitized/Final 的 tooltip/分组。
