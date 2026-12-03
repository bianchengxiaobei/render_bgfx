# Shader 构建与增量编译（E:\Learn\hdrp-bgfx）

本仓库的 shader 构建使用 **计划文件 + 执行**：

```text
tools/shader_build.py --plan-check  shaders/variants.json   # CMake 每次先校验计划
tools/shader_build.py --execute-plan shaders/variants.json  # 再执行计划
```

`shaders/variants.json` 是 checked-in 的编译计划（task/source/output/defines/varyingDef/
optimization）。CMake 的 `hbg_shaders` target 会先 `--plan-check`，再 `--execute-plan`。

## 1. 缓存规则

缓存按**每个 output 自己的内容哈希**判断，不再看时间戳：

- 入口 shader 和递归解析到的所有 `#include`（`"..."` 和 `<...>`）的**文件内容**；
- `varyingDef`（如 `varying_shadow.def.sc`、`motion_varying.def.sc`）内容；
- bgfx 的 `bgfx_shader.sh` / `bgfx_compute.sh` 内容；
- task 的 `stage` / `backend` / platform / profile / `defines` / `optimization` /
  `d3dSkipOptimization`；
- `shaderc` 的路径、大小和 mtime（换编译器自动失效）。

include 解析会忽略注释，查找顺序为：当前文件目录、`shaders/`、`shaders/include/`、
`bgfx-src/src/`；`#ifdef` 分支不展开，所有 include 都计入（保守，只会多编不会漏编）。
哈希写入每个 bin 旁边的 `<output>.bin.hash` sidecar；sidecar 与当前哈希一致且 output
非空时直接 cache。`--force` 忽略 cache 并重写 sidecar。

迁移：旧缓存没有 sidecar，第一次运行在 output 不早于依赖 mtime 时会**直接认领**并补写
sidecar（等价于旧的 mtime 行为），不会因为切到哈希缓存而全量重编。

效果：

- 改 `shaders/passes/forward.fs.sc`：只重编 forward 的 output；
- 改 `shaders/lighting/light_loop.sc`：只重编 include 链包含它的 output；
- 改 C++/config、切分支、`git checkout`、touch 文件但不改内容：不触发 shader 编译；
- CMake target 每次 build 都会跑，但无内容变化时只读 hash + cache。

## 2. 为什么慢

- 计划里同时有 `dxbc` 和 `spirv`，变体数量多（forward/prepass/gbuffer/shadow/deferred/
  debug/post 等）。
- `deferred_lighting_variant*.fs`、`forward.fs`、`volumetric_fog.fs` 是巨型 shader；
  FXC/glslang 单变体可能数分钟。P1 已对 dxbc 的 area-light 变体使用
  `d3dSkipOptimization`（`D3DCOMPILE_SKIP_OPTIMIZATION`）降低 FXC 时间。
- 默认 `--timeout 1800`、`--retries 1`、`--jobs min(8, cpu_count)`。
- 同一个 `shaders/build` 目录有 `.shader_build.lock`，并发构建会串行等待，避免写坏同一个 bin。

## 3. CMake 选项

计划里的 optimization/backends 由 `shaders/variants.json` 决定；以下选项只控制计划执行：

| 选项 | 默认 | 说明 |
|---|---|---|
| `HBG_SHADER_JOBS` | 空 | 空表示脚本默认 `min(8, cpu_count)` |
| `HBG_SHADER_TIMEOUT` | `1800` | 每变体超时秒数，`0` 表示不超时 |
| `HBG_SHADER_RETRIES` | `1` | 失败变体重试次数 |
| `HBG_SHADER_FORCE` | `OFF` | 忽略 cache 全量重编；缓存异常时用一次 |
| `HBG_SHADER_DEV` | `OFF` | 迭代模式：只编 dxbc、O1、不写 `shaders/manifest.json` |
| `HBG_SKIP_MAIN_SHADER_BUILD` | `OFF` | `ON` 时跳过主 shader target，手动构建 |

```powershell
cmake -S "E:\Learn\hdrp-bgfx" -B "E:\Learn\hdrp-bgfx\build\vs2022" `
  -DHBG_SHADER_JOBS=12 -DHBG_SHADER_TIMEOUT=1800 -DHBG_SHADER_RETRIES=1

cmake --build "E:\Learn\hdrp-bgfx\build\vs2022" --target hbg_shaders
```

缓存键已经包含 task 的 optimization/defines/后端和 shaderc 身份；重新生成计划或换编译器后
不需要手动 `--force`。只有 sidecar 损坏、缓存目录被外部改写等异常情况才需要
`-DHBG_SHADER_FORCE=ON` 或删除 `shaders/build/<backend>`。

## 4. 开发用 O1 / 只编单后端

快速迭代用 `--dev`（或 CMake `-DHBG_SHADER_DEV=ON`）：只编 dxbc、把 task 优化级别覆盖为
O1、并且**不写** `shaders/manifest.json`。缓存仍然生效，所以只会重编受影响的变体：

```powershell
py -3 tools/shader_build.py `
  --root "E:\Learn\hdrp-bgfx" `
  --dev --execute-plan "E:\Learn\hdrp-bgfx\shaders\variants.json" `
  --shaderc "E:\Learn\hdrp-bgfx\build\vs2022\_deps\bgfx.cmake-build\cmake\bgfx\Release\shaderc.exe" `
  --bgfx-src "E:\Learn\hdrp-bgfx\build\vs2022\_deps\bgfx-src"
```

`--dev` 不会清理或重写 manifest，运行时继续读上一次完整构建的 manifest；只有当前变体集合
没有新增/删除时可直接用。新增变体后仍需跑一次完整 `--execute-plan`。默认优化级别仍由计划
决定（O3）；也可以在单次执行上用 `--optimization-override N` 覆盖，用 `--backends dxbc`
只编单后端。

只编某一个后端的 output：

```powershell
py -3 tools/shader_build.py `
  --root "E:\Learn\hdrp-bgfx" `
  --execute-plan "E:\Learn\hdrp-bgfx\shaders\variants.json" `
  --shaderc "E:\Learn\hdrp-bgfx\build\vs2022\_deps\bgfx.cmake-build\cmake\bgfx\Release\shaderc.exe" `
  --bgfx-src "E:\Learn\hdrp-bgfx\build\vs2022\_deps\bgfx-src" `
  --only "dxbc/forward.fs" --no-manifest
```

`--only` 是 output 路径子串；`--only` 必须配 `--no-manifest`，不会校验/重写完整 manifest。
新增/删除变体后要重新生成计划并跑一次完整 `--execute-plan`。

## 5. 变体白名单

`shaders/variant_whitelist.json` 可选；存在时只编译列出的 material mask，用于项目已经确认
不会用到的组合（例如没有 double-sided 材质）。格式：

```json
{
  "version": 1,
  "passes": {
    "forward": [0, 1, 3],
    "gbuffer": [0, 1, 3],
    "prepass": [0, 1, 3],
    "shadow": [0, 1]
  }
}
```

可用 pass：`forward`（含 forwardInstanced）、`forwardAdvanced`（0..3，bit0=double-sided，
bit1=normal/mask map）、`bindlessForward`（0..3）、`bakedGI`、`prepass`、
`gbuffer`（含 gbufferInstanced/light layers）、`gbufferDecals`、`shadow`（含
shadowInstanced）、`debugAlbedo`、`debugRoughness`。每个 pass 必须包含 mask 0（运行时回退）。

未列出的组合在 manifest 中保留空字符串占位，output 不编译；运行时 `ShaderLibrary` 请求到
空占位会告警并回退到 variant 0。启用/修改白名单后必须重新生成计划并跑一次完整构建：

```powershell
py -3 tools/shader_build.py --root "E:\Learn\hdrp-bgfx" `
  --dump-plan "E:\Learn\hdrp-bgfx\shaders\variants.json"
```

白名单是项目级承诺：确认材质不会用到被裁掉的 mask 后再启用，默认（文件不存在）编译全部组合。

## 6. 排查

- `--plan-check` 失败：脚本 schedule 与 `variants.json` 不一致，用 `--dump-plan` 重新生成并提交计划。
- 失败清单在脚本末尾 `shader build failed: ...`，包含 command/stdout/stderr；`--retries` 可重试偶发失败。
- 构建结束会打印 `shader build slowest: ...`（本次实际编译最慢的 5 个 output），用来定位长尾变体。
- `--Werror` 由脚本固定传入；warning-as-error 需修 shader，或在临时脚本副本中去掉后验证。
- O1 只用于开发迭代；发布/性能验收用计划中的 O3。

## 7. A10 基线校验

`tools/verify_shader_build.py` 校验 plan/manifest 一致性、O3、missing/zero-byte/stale 和 hash sidecar；`--verify-cache` 会用当前 shaderc/include/defines 重算 cache key，确认现有 bin 就是当前 O3 计划的产物：

```powershell
py -3 tools\verify_shader_build.py --verify-cache --require-sidecars --strict-stale --ignore-stale=sg_spike
```

2026-12-02 基线：**964/964 outputs，missing=0，zero=0，stale=0，cache mismatches=0**；其中 759 个 O3，205 个 dxbc area-light 变体按 `d3dSkipOptimization` 跳过 FXC 优化（不是把 O0 冒充 O3）。

3D gfx 可行性测试（test-only shader，不进主 manifest）：

```powershell
py -3 tools\build_gfx3d_test_shaders.py
.\build\vs2022\Debug\hbg.exe --gfx-test --backend=d3d11 --no-vsync
.\build\vs2022\Debug\hbg.exe --gfx-test --backend=vulkan --no-vsync
```

详见 `docs/phase0-checklist.md`。