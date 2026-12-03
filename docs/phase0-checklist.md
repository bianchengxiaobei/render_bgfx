# hdrp-bgfx Phase 0（A10 基线）清单

> 状态：**进行中**（2026-12-02）。Phase 0 提前做 M15 依赖的 3D gfx 可行性、shader 基线校验和 fixtures/perf 脚本；全量 `--force` clean O3 尚未重跑。
> 对应 M12 台账 A10；后续 M15 见 `docs/m15-checklist.md`，跨里程碑见 `docs/roadmap-m15-m19.md`。

---

## 1. 目标

- 3D texture / `IMAGE3D_WO` / `SAMPLER3D` 在 D3D11/Vulkan 最小 compute 路径通过。
- shader plan/manifest/输出可重复校验：O3、无 missing/zero-byte、cache key 与当前 shaderc/输入一致。
- 把 M8.7/M9/M10/M14/1080p full post 的 fixture/perf 跑法脚本化，避免手工命令漂移。

---

## 2. 3D gfx 可行性（完成）

实现/测试：

- `src/gfx/texture.cpp` 已有 `bgfx::createTexture3D` 路径；新增 `Texture::update3D` + `ResourceManager::updateTexture3D`（`bgfx::updateTexture3D`）。
- 新增 test-only shader：`tests/shaders/gfx_3d_write.cs.sc`（`IMAGE3D_WO` 写 4×4×4 RGBA16F）、`tests/shaders/gfx_3d_sample.cs.sc`（`SAMPLER3D` 采样后 `IMAGE2D_WO` 写 4×4 RGBA8）。
- `--gfx-test` 新增 3D 子测试：创建 3D texture、两 dispatch、blit + `bgfx::read` 回读，逐像素校验。
- 编译脚本：`py -3 tools/build_gfx3d_test_shaders.py`（默认 O3，dxbc/spirv 各两个 bin，输出到 `tests/shaders/build/<backend>/`，已加入 `.gitignore`）。

验证结果（2026-12-02）：

```powershell
py -3 tools/build_gfx3d_test_shaders.py
.\build\vs2022\Debug\hbg.exe --gfx-test --backend=d3d11 --no-vsync   # gfx3d=true
.\build\vs2022\Debug\hbg.exe --gfx-test --backend=vulkan --no-vsync  # gfx3d=true
```

- D3D11：`M0.2 gfx resource test passed (draw=true, compute=true, gfx3d=true)`，exit 0。
- Vulkan：同上，exit 0。
- caps：D3D11/Vulkan 均 `compute=true imageRW=true`；`maxTextureSize` 16384/32768。

---

## 3. Shader O3/manifest 基线（完成校验，`--force` clean 未重跑）

工具：

- `tools/verify_shader_build.py`：校验 plan/manifest 一致性、optimization=3、missing/zero-byte、stale、hash sidecar，并可 `--verify-cache` 重算当前 cache key（包含 shaderc 身份、include 链、defines、O3）。
- `--shaderc` 默认从 `build/vs2022/CMakeCache.txt` 的 `HBG_SHADER_COMPILER` 读取，避免选错 Debug/Release shaderc 导致全量误报。
- `--ignore-stale` 可排除外部轨道（如 shadergraph `sg_spike`）的 test-only bin。

验证结果（2026-12-02）：

```powershell
py -3 tools\shader_build.py --root . --plan-check shaders\variants.json
# OK (964 tasks (dxbc 482, spirv 482))

py -3 tools\verify_shader_build.py --verify-cache --require-sidecars --strict-stale --ignore-stale=sg_spike
# plan=964 tasks, manifest=964 outputs
# O3 tasks=759, dxbc skip-optimization=205
# missing=0 zero=0 stale=0
# cache mismatches=0
```

说明：

- `dxbc skip-optimization=205` 是 `shaders/variants.json` 里 `d3dSkipOptimization` 的 FXC area-light 变体，脚本显式跳过 `-O`（不是把 O0 冒充 O3）；其余 759 个 task 均为 O3。
- 当前 964 个 bin 的 sidecar 与当前 plan、shaderc、include/defines 完全一致，可作为 A10 的 **O3 cache 基线**。
- 若 `shaders/include/generated/uniforms.sc` 被外部 clean 删除，先 `py -3 tools/idl_gen.py --root .` 再跑校验。
- 真正的 `--force` 全量 clean 重编尚未执行；命令为：

```powershell
py -3 tools/shader_build.py --root . --execute-plan shaders\variants.json `
  --shaderc <HBG_SHADER_COMPILER> --bgfx-src build\vs2022\_deps\bgfx-src `
  --force --jobs 8 --retries 2 --timeout 3600
```

`--force` 会重写 manifest 并清理 stale 输出；当前外部 shadergraph 的 `sg_spike` 临时 bin 不纳入主 manifest，运行前需先确认没有并行任务依赖。

---

## 4. Fixtures / perf baseline 脚本（完成脚本，fixture 仍外部）

- `tools/phase0_baseline.py`：按 case 搜索 fixture，跑 D3D11/Vulkan，保存 stdout/stderr、截图 SHA256、`render performance` 的 `avg_frame_ms/fps` 到 `out/phase0-baseline/results.json`。
- 默认 case：`m87_base32`、`m9_64_1080p`、`m10_area`、`m14_probe16`、`fullpost_1080p`。
- fixture 根默认搜索 `%TEMP%` / `%TEMP%\codemaker`，也可 `--fixture-root` 多次指定；找不到时标记 `missing`，`--require-all` 时失败。

```powershell
py -3 tools\phase0_baseline.py --fixture-root "C:\path\to\fixtures" --backend=d3d11 --backend=vulkan
```

当前仓库内没有上述外部 fixture；脚本已可运行，M15 前把实际 fixture 路径/命令固定到 CI 或 `tests` 目录。

2026-12-02 Debug 试跑（外部 fixture，仅记录，不作为发布基线）：m87_base32 D3D11/Vulkan `50.3/40.8 fps`；m9_64_1080p `32.0/47.0`；m10_area `21.2/2.8`；fullpost_1080p `24.2/13.9`；`m14_probe16` 两后端 exit -1（render test 启动后崩溃，待查）。完整日志/截图哈希在 `out/phase0-baseline/results.json`（gitignored）。

---

## 5. 退出条件对照

| 条件 | 状态 |
|---|---|
| 3D image/3D sampler D3D11/Vulkan 最小测试 | **done**（`--gfx-test`，gfx3d=true） |
| plan/manifest/O3/zero-byte/stale/cache 校验 | **done**（964/964，0 mismatch） |
| 全量 `--force` clean O3 | **pending**（基线 cache 已校验；长任务未启动） |
| M8.7/M9/M10/M14/1080p fixtures/perf 脚本化 | **scripted**（fixture 外部；脚本/结果格式已定） |
| 文档回填 | 本清单 + A10/路线图状态 |