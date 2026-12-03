# 修复方案：外厂 3MF 涂色对象触发 Flow::spacing() 负间距（Lil Drake 12/13 盘）

> 状态：**方案已记录，未实施**（2026-12-01）。目标分支 `feature-2.2.2`。
> 复现输入：`Lil_Drake_Snapmaker_U1_All_Plates.3mf`（195 MB，13 盘多色，"other vendor" 3MF）。
> 失败证据：`~/Downloads/package-2.2.1/Lil_Drake_Snapmaker_U1_All_Plates.{log,json}`
> （package-2.2.1 引擎，12 盘 `SLICING_EXCEPTION`，rc=4，仅第 8 盘成功）。

## 现象

引擎在 5% "Slicing mesh" 阶段对 12/13 盘抛出：

```
Plate N slicing exception: Flow::spacing() produced negative spacing.
Did you set some extrusion width too small?
```

JSON：`exit_code=4`，`error_code` 为 12 个 `SLICING_EXCEPTION`；
issues 另有 `PROCESS_NOT_SUBSTITUTED`、`GEOM_SELF_INTERSECT`、
`GEOM_MULTI_COMPONENT` 等 warning。唯一成功的第 8 盘（EGG 两件）
对象 **0 个 `paint_color` 属性**；12 个失败盘对象全部涂色
（如 D.ARMS 139 万涂色三角形）。

## 根因链（已实证）

1. 厂商 `Metadata/project_settings.config`（JSON，131 键）只携带
   ~20 个 process 键，**无任何线宽键**（`line_width` /
   `outer_wall_line_width` 等全部缺失）。
2. `print_settings_id = "LIL DRAKE U1 import"`（制作者自建 preset，
   非系统 preset，无 `inherits_group`）→
   `SliceEngine::apply_process_official_preset()` 的 else 分支 →
   `PROCESS_NOT_SUBSTITUTED`，process 键保持项目值/默认值。
3. `SliceEngine::normalize_loaded_config()` 把缺失键回填为
   `FullPrintConfig` 代码默认值 —— `outer_wall_line_width` 默认 **0**
   （fork `PrintConfig.cpp:1827`，0="auto" 约定）。
4. 只有涂色对象进 MMU 分段（fork `PrintObjectSlice.cpp:5324` 的
   `mmu_segmentation_facets` guard）。MMS 的 `layer_color_stat`
   （fork `MultiMaterialSegmentation.cpp:1369`）用
   `config.get_abs_value("outer_wall_line_width", nozzle)` **直取值**，
   绕过了 `Flow::new_from_config_width()` 的 0→auto 兜底：
   `rounded_rectangle_extrusion_spacing(0, 0.2) = −0.215·h < 0`
   → `FlowErrorNegativeSpacing`。
5. 第 8 盘成功的唯一原因：EGG 两对象未涂色，不进 MMS。

**gdb 实证（2026-12-01 本地复现）**：在
`FlowErrorNegativeSpacing::FlowErrorNegativeSpacing()` 断点栈为
`rounded_rectangle_extrusion_spacing` ←
`segmentation_top_and_bottom_layers` lambda ← TBB worker；
寄存器快照对应 spacing = −0.04295 = −0.2 × (1 − π/4)，即
width=0、height=0.2。

## 判例族定位

P-15 / P-30 / P-31 "替换语义 / 默认值冒充" 家族的缺位成员：

- P-31 修的是"preset 找到但键没创建"；
- 本案是"preset 根本找不到 → 0 默认值冒充线宽 → MMS 抛异常"。

新判例号：**P-38**（实现后落
`docs/precedents/process-preset-missing-line-width-mms-crash.md`）。

## 修复方案（引擎侧；不动 fork）

仓库惯例：fork 缺陷记 FIXME，rebase 时处理，本次不重建 fork 静态库。

### Change 1 — process preset 兜底（主修复，对齐桌面 GUI 行为）

`src/SliceEnginePresets.cpp` `apply_process_official_preset()` else 分支
（约 L1155-1170）：

1. 读 `m_config.option<ConfigOptionString>("default_print_profile", false)`
   —— 厂商 JSON 自带（本文件值：
   `"0.20 Standard @Snapmaker U1 (0.4 nozzle)"`），且官方打印机
   preset 覆写也会写入（时序：printer 先于 process；现有 L1044-1046
   注释已记录此事实，但 L1047 实际读的是 `print_settings_id`，
   注释与代码不一致 —— **顺带修正注释**）。
2. `find_official_process_preset(该值)` 解析（已内置 `renamed_from`
   兜底：`"0.20 Standard…"` → `"0.20mm Standard @Snapmaker U1
   (0.4 nozzle)"`，preset 文件已验证存在，其 `renamed_from` 含该旧名）。
3. 找到 → 构造 `preserve_set = official->config.keys() ∩ m_config.keys()`
   （此刻 `m_config` 的 process 键恰为项目实际携带键 —— P-29/P-31
   已记录的时序：backfill 在后），复用现有
   `overwrite_all_keys_from_except(m_config, official->config, preserve_set)`
   （L89，P-31 修复后语义：src 有 dst 无的键会创建）；
   `m_last_process_preset_name` 设为兜底 preset 名。
4. 报 issue（warning）新 code `PROCESS_FALLBACK_APPLIED`；
   `default_print_profile` 缺失或不可解析 → 维持现有
   `PROCESS_NOT_SUBSTITUTED` 路径不变。
5. 语义论证：Orca 全量导出的 3MF 的 preserve_set ≈ 全部 process 键
   → 兜底几乎不改变现状（无回归）；外厂部分配置 → 官方值补洞
   （线宽/速度等）。`different_settings_to_system` 单独不可靠
   （外厂 3MF 不携带，P-36 族），故用 `m_config` 键集定义 preserve-set。

### Change 2 — 线宽 0→auto 物化（防御纵深，杀掉整类崩溃）

`src/SliceEnginePresets.cpp` `normalize_loaded_config()`（L428）
新增 (c) 段：

- 8 个 `ConfigOptionFloatOrPercent` 线宽键：`line_width`、
  `inner_wall_line_width`、`outer_wall_line_width`、
  `sparse_infill_line_width`、`internal_solid_infill_line_width`、
  `top_surface_line_width`、`initial_layer_line_width`、
  `support_line_width`
- 有效值（percent 按 nozzle 折算）≤ 0 → 物化为
  `Slic3r::Flow::auto_extrusion_width(role, nozzle_diameter[0])`
  （复用 fork 现成静态方法 `Flow.cpp:21`；角色映射镜像
  `Flow.cpp:40` `opt_key_to_flow_role`：墙/填充类 1.125×nozzle=0.45，
  support / top_surface = nozzle = 0.4）
- 与各消费点 auto 语义等值（0→auto 与物化值一致），只影响 MMS
  这类绕过 auto 的裸读点
- 报 issue（warning）新 code `LINE_WIDTH_AUTO_DEFAULTED`（列出被
  物化的键）
- 修复点注释按仓库 CLAUDE.md 带四要素（症状→根因→为何这样修→
  不这样修会怎样）+ 证据（2026-12-01 判例 P-38 / 12 盘复现 / A/B
  数字）+ `FIXME(libslic3r-upstream)`：fork
  `MultiMaterialSegmentation.cpp:1369` `get_abs_value` 绕过 auto
  解析为上游同源缺陷，rebase 时对齐 `Flow::extrusion_width` 语义。

### Change 3 — 文档

- 新判例 `docs/precedents/process-preset-missing-line-width-mms-crash.md`
  （P-38，格式对齐 `preset-keys-backfill-masquerade.md`：
  现象 / 根因链 / 影响 / 修复 / 验证锚）
- `docs/requirements/exit-codes.md` L72 附近补
  `PROCESS_FALLBACK_APPLIED` / `LINE_WIDTH_AUTO_DEFAULTED` 两行

## 测试（`tests/test_preset_substitution.cpp`，模式对齐现有用例）

- 新 fixture ×2（python 生成后提交，~几 KB）：
  ① 外厂风格部分配置 3MF（`print_settings_id` 非系统名 +
  `default_print_profile` 指向官方 + 无线宽键 + 一个小立方体）；
  ② 同款但无 `default_print_profile`。
- 新 TEST_CASE（用 `run_preset_substitution_only()` 驱动 +
  `engine.config()` / `engine.stats().issues` /
  `last_process_preset_name()` 断言，同 L685 模式）：
  - a. 兜底应用：`outer_wall_line_width` 落官方 0.42、
    `layer_height` 保留项目 0.2、issue `PROCESS_FALLBACK_APPLIED`
    存在、last name = 官方兜底 preset
  - b. 终端路径 + 物化：fixture ② 的 0 线宽 → 0.45/0.4 物化值 +
    `LINE_WIDTH_AUTO_DEFAULTED`
  - c. 无回归：现有 preset suite 全绿（官方 preset 可解析路径不得
    触发兜底）

## 验证（外部证据优先）

1. `ninja -C build-static`（增量：SliceEnginePresets.cpp →
   engine-tests + orca-slice-engine）
2. `ctest` / `tests/run_tests.py` preset 子集
3. 原始未修改 `Lil_Drake_Snapmaker_U1_All_Plates.3mf` 端到端：
   `TMPDIR=/dev/shm/<dir> ./orca-slice-engine <原3mf> -r resources/ -o <out>`
   （memory 中的 /dev/shm 配方）→ 预期 13/13 盘 success、无
   `Flow::spacing`、gcode 头线宽 = 官方 0.42 族、issue 列表含
   `PROCESS_FALLBACK_APPLIED` + `LINE_WIDTH_AUTO_DEFAULTED`
   （若兜底后仍 0 则只有后者）
4. 构建出二进制替换 `package-2.2.1/orca-slice-engine` 供用户复测
   （用户决定是否正式打包 `scripts/package_linux.sh`）

## 前序实证（2026-12-01 中断会话，待本轮复验）

A/B 对照：向 3MF 副本的 `project_settings.config` 注入 7 个线宽键
→ 全部盘切片+导出成功（后台运行 9/9 绿，含 230 MB 网格的 BODY 盘，
无 P-37 OOM）。补丁运行产物在 `/dev/shm/slice_test/`。

## 停止条件

- 构建环境损坏 → 代码完成但验证标 NOT VERIFIED，附手动验证命令
- e2e 中若出现 MMS OOM（P-37 已知独立问题）→ 不计为本次修复失败，
  记录观测数据
- 后台 A/B 补丁运行（9/9 绿）继续跑完作旁证

## 范围外（明确不做）

- fork `MultiMaterialSegmentation.cpp` 的上游修复（需重建 fork
  静态库、重链引擎；记 FIXME 于判例，下次 rebase 处理）
- P-37 MMS 内存优化
