# 需求：退出码与 Issue Code 契约

> 来源实现：`src/Types.hpp`（EXIT_* 常量）、`src/SliceEngine.cpp`（issue
> 发射点）。**[anchor] 级契约**：调用方以退出码做流程分支，以 issue code
> 做用户呈现，二者均不可漂移。

## 退出码

| 码 | 常量 | 语义 | 典型来源 |
|---|---|---|---|
| 0 | EXIT_OK | 全部成功（含 gcode.3mf 打包）；多盘**部分成功**（其余盘为良性空盘跳过）同样返回 0（P-19） | 正常切片 |
| 1 | EXIT_INVALID_ARGS | CLI 参数无效 | main.c |
| 2 | EXIT_FILE_NOT_FOUND | **保留未发射**（2026-11-12 实测定案，决策 A）：全树无发射点，main.c 无存在性检查，缺文件实际落 rc=3 `LOAD_3MF_ERROR`（read_from_file 异常被折叠进通用消息，not-found 与损坏不可区分且消息有误导） | — |
| 3 | EXIT_LOAD_ERROR | 3MF 加载/格式失败 | FORMAT_REJECTED、LOAD_3MF_ERROR 类 |
| 4 | EXIT_SLICING_ERROR | 切片阶段失败（某盘或整体） | SLICING_* 类 |
| 5 | EXIT_EXPORT_ERROR | G-code 导出失败 | GCODE_EXPORT_ERROR |
| 6 | EXIT_PREPROCESS_ERROR | 切片前校验失败（config/输入/预设/盘选择）；**零产物守卫**（所有请求盘被跳过/失败，无任何产物时兜底非零，P-19；不遮蔽已记录的更具体码） | 预设替换、几何校验、print_sequence 阻断、盘选择校验、零产物 |
| 7 | EXIT_POSTPROCESS_ERROR | 切片成功但产物不可用 | TOOLPATH_OUTSIDE、空层 |

139 = SIGSEGV，**不是合法退出码**，出现即引擎缺陷（见判例 P-01/P-02/P-09/P-10）。

> 2026-10-20 调试逃生舱 `--keep-failed-gcode3mf`（CLI 选项 / C API params
> 同名 key，默认关）：仅当最终 rc=7 且至少一盘 gcode 文件在盘时，额外
> 打包 gcode.3mf 供人工查验 toolpath（证实/证伪 TOOLPATH_OUTSIDE、
> TOOLPATH_CONFLICT）。**契约不变**：rc 仍为 7、JSON 仍 success=false 且
> `output_file=""`；rc=4/5/6 即使开开关也不产出。与 ORCA_KEEP_FAILED_GCODE
> （保留 plate_N.gcode 散文件，P-27）互补：本开关给的是完整 gcode.3mf。

> 2026-10-19 起退出码同步镜像进 JSON 统计报告顶层 `exit_code` 字段
> （原样发射，棘轮语义；rc=1/99 不产出报告），语义详见
> docs/requirements/json-output.md。同日 P-28：**文件通道**对显式
> json_output_path 无条件写——CLI（main.c 恒预填路径）下任何引擎执行过
> 的失败（含 rc=3/6）都落盘 JSON；"无文件=无报告"仅剩 rc=1/99 与
> 未传路径的 C API 直调方失败运行。

## Issue level 四级

`error`（阻断，决定退出码）/ `serious_warning` / `warning` / `tip`。
注意：几何缺陷检查（GEOM_*）历史上**全为 warning 不阻断**，
`has_geom_error` 阻断分支是死代码（判例 P-12）。

## Issue Code 全表（75 个，按域分组）

### 输入/加载（→ exit 3）

| Code | Level | 说明 |
|---|---|---|
| FORMAT_REJECTED | error | 扩展名/格式拒绝（.4mf、.zip 等） |
| LOAD_3MF_ERROR* | error | read_from_file 抛异常 / empty 检测（注意：no_model_objects 实测归此类而非 MODEL_EMPTY） |
| FILE_SIZE_EXCEEDED | error | 超 max_size_mb |
| MODEL_EMPTY | error | 模型无对象 |
| NO_PRINTABLE_OBJECTS | warning | 盘上无可打印对象（apply 后归零）——良性跳过不阻断（P-19；本行级别曾误标 error，2026-09-20 对齐代码实测 make_warning） |
| EMPTY_PLATE | warning | 盘无任何可打印实例，良性跳过（P-19）；零产物场景由 run() 零产物守卫兜底 exit 6 |
| PLATE_DATA_MISSING | error | 载入后无任何盘数据（内部不变量，按构造不可达的防御性报错） |
| PLATELESS_NO_PRINTABLE_INSTANCES | error | 无 plate 元数据且全文件无可打印实例（printable="0"）→ exit 6（真实空盘仍走 warning+skip，P-19 选项 A） |
| PLATE_DATA_SYNTHESIZED | tip | 3MF 无 plate 元数据，已按桌面语义合成单盘（可切片，信息级） |

### 盘选择与归属（P-19/P-23/P-24）

| Code | Level | 说明 |
|---|---|---|
| ~~PLATE_NOT_FOUND~~ | ~~error~~ | **已移除（2026-11-11）**：盘选择随 C API `plate_id` 参数一并移除（引擎恒全切，与 CLI `-p` 移除对齐），`plate_id > 0` 在 C API 边界即拒绝（SLIC3R_ERR_ARGS），本 issue code 不再可达。历史行为：指定盘不存在（validate_input 盘选择校验，plate_id=-1）→ exit 6（e2e Case 6 曾锚定，已删） |
| NO_PLATES_PRODUCED | error | 零产物兜底观测：所有请求盘被跳过/失败且无任何产物时发（run() 末尾，plate_id=-1）→ exit 6；已有 error/serious_warning 级 issue 时**抑制**（保持单一归因，P-23 Fix B） |
| PLATE_MEMBERSHIP_REBUILT | tip | 3MF 盘元数据与几何不符，实例归属已按桌面语义几何重排（P-24 always-rebuild，plate_id=-1，message 含 reassigned/dropped 计数）；仅在归属实际变化时发，一致文件零噪音 |
| INSTANCE_NOT_ON_ANY_PLATE | warning | 实例不与任何盘相交，被丢弃不打印（plate_id=-1，带 object_name 与 suggestion）。桌面 parity：完全出界不阻断切片其余盘（GLCanvas3D 仅 partly-outside 走 build-volume 阻断；P-24） |
| PLATE_THUMBNAIL_MISSING | error | 模型站审核契约：非空盘在约定名采纳（见下一行）之后仍无可用主缩略图 → exit 6，逐盘发，日志每盘一行（`PLATE_THUMBNAIL_MISSING: plate N: ...`，N 与 JSON `plate_id` 同为 1 起始；另有一条既有的汇总 error 行，只含首个被拒盘的消息）；空盘豁免（豁免信号与 EMPTY_PLATE 同源）。消息区分两种缺失，修复方式不同：**声明了 `thumbnail_file` 但归档内无该文件**（重新导出工程即可）；**既无声明也无 `Metadata/plate_N.png`**（需先在切片软件里打开各盘生成缩略图，再导出）；合成盘无 `plate_1.png` 另有单独文案。headless 引擎不渲染缩略图，产物缩略图全由输入透传，故在输入侧设卡（2026-12-04；2026-12-07 增约定名采纳与消息拆分） |
| PLATE_THUMBNAIL_ADOPTED | tip | `<plate>` 块未声明 `thumbnail_file`，但归档内有约定名 `Metadata/plate_N.png`（合成盘为 `plate_1.png`）：引擎按约定名采纳为主缩略图并透传进产物，逐盘发 tip 备查——没有它，"输入缺声明却 rc=0"无从解释。仅提示，不阻断（2026-12-07） |

### 预设/配置（→ exit 6，部分 warning）

| Code | Level | 说明 |
|---|---|---|
| PRESETS_MISSING | error | system presets 加载失败（干净失败；历史上配 --skip-preset-substitution 会崩，见 P-09，该参数已移除） |
| PROCESS_SUBSTITUTED / PROCESS_NOT_SUBSTITUTED | mixed | 工艺预设替换结果 |
| PRINTER_SUBSTITUTED / PRINTER_PRESET_NOT_APPLIED / PRINTER_PRESET_LOAD_ERROR | mixed | 打印机预设 |
| PRINTER_MODEL_MISSING / PRINTER_MODEL_UNSUPPORTED | error | 非 Snapmaker U1 拒绝 |
| FILAMENT_SUBSTITUTED / FILAMENT_ROLLED_BACK / FILAMENT_UNKNOWN / FILAMENT_UNKNOWN_ANCESTOR / FILAMENT_NO_OFFICIAL_ANCESTOR / FILAMENT_CIRCULAR_INHERITS / FILAMENT_UNSUPPORTED_VENDOR | mixed | 耗材预设替换/回退链 |
| FILAMENT_TEMP_MIXING | error | 高低温耗材混用 |
| FILAMENT_BED_GESP_ADHESION / FILAMENT_BED_PEI_ADHESION / FILAMENT_BED_PEI_TPU_STICKING | warning | 床面粘附提示 |
| FILAMENT_NOZZLE_MISMATCH / BED_FILAMENT_MISMATCH | warning | 喷嘴/床面耗材匹配 |
| CONFIG_SUBSTITUTION / CONFIG_UNRECOGNIZED | warning | 配置键替换/未识别 |
| CONFIG_INVALID_<key> | warning | 动态拼接：非法配置值（键名后缀可变，勿做精确枚举断言） |

### 几何预检（全 warning，不阻断 — P-12）

GEOM_SELF_INTERSECT / GEOM_MULTI_COMPONENT / GEOM_ZERO_VOLUME /
GEOM_NON_MANIFOLD / GEOM_INVERTED / GEOM_EMPTY / GEOM_DEGENERATE；
GEOM_SELF_INTERSECT_CHECK_FAILED（检查器自身失败/崩溃，非检出缺陷，
2026-11-06 起 JSON 可见）；
OBJECT_BELOW_BED_ADJUSTED（全沉床自动抬升）、
OBJECT_INTENTIONALLY_BELOW_BED（有意下沉保留）。

### build-volume / 校验阻断（→ exit 6）

BUILD_VOLUME_FULLY_OUTSIDE（error）、PRINT_BY_OBJECT_CAUTION（U1 禁逐件
打印，盘级覆盖可救）、TIMELAPSE_BY_OBJECT / TIMELAPSE_SPIRAL_VASE、
ORGANIC_SUPPORT_VARIABLE_LAYER_HEIGHT / PRIME_TOWER_VARIABLE_LAYER_HEIGHT。

### 切片（→ exit 4）

SLICING_ERROR / SLICING_EXCEPTION / SLICING_FATAL_ERROR /
SLICING_TIMEOUT / SLICING_CANCELLED / PRINT_EMPTY_GCODE_LAYERS /
PRINT_GCODE_OVERLAP / WIPE_TOWER_TOOLCHANGE_ERROR / PRINT_WARNING(_CRITICAL)。

`WIPE_TOWER_SHRUNK`（warning，不阻断，rc=0）：塔足迹深度向越界被自动收缩
（2026-11-18，P-08 族治本）。发射点 apply_wipe_tower_shrink（切片后导出前，
真实首层 corners 复测通过时）；消息含原始→收缩后键值（minimal_purge /
prime_volume / extra_spacing）。注意级别必须是 warning：本引擎契约里
serious_warning 计入 plate_has_error（assemble_plate_stats）→ rc=6，与
"收缩后仍交付"的产品决策相悖。范围：仅深度向越界；近端 brim 下探、宽度向、
旋转塔（corners() 与实际 gcode 变换 α≠0 分歧）、塔-对象 CONFLICT 不收缩，
维持原 rc=7 路径。下限：minimal_purge ≥ 15 / prime_volume ≥ 45（原值低于
默认时不放大）。收缩值经 print.config() 自然进入 gcode 回显与输出 3MF。

### 导出/后处理（→ exit 5 / 7）

GCODE_EXPORT_ERROR / PACKAGE_EXPORT_ERROR（exit 5）；
TOOLPATH_OUTSIDE / TOOL_HEIGHT_OUTSIDE / TOOLPATH_CONFLICT /
SPIRAL_LIFT_NEAR_BOUNDARY（exit 7）；
PRINT_NEED_SUPPORT_ON（exit 7，2026-11-18：悬空几何 + 生效支撑关 →
交付错误，collect_print_warnings 把 fork 的 SlicingNeedSupportOn 警告
升级为 error；详见 test_need_support_on.cpp 头注）。

### 安全/其他

USER_CONTENT_CLEARED（tip：用户 notes/外链剥离）、INTERNAL_ERROR /
INTERNAL_FATAL（引擎内部缺陷，出现即 bug）。

## 契约规则

1. 新增 code 需同步本表 + 历史变更记录；renamed code 视同 breaking
   change。（独立 CHANGELOG.md 已删除，变更记录职责移入各契约文档自身，
   见 json-output.md 同款机制。）
2. code → exit 映射由发射点所在阶段决定（上表为实测归纳），断言以实测
   为准（fixture 文件名编码预期，见 tests/fixtures/）。
3. `plate_id` 全局级 issue 为 -1，盘级 1-based（json-output.md）。

*LOAD_3MF_ERROR 为本文归纳名，实现处为动态 code（SliceEngine.cpp:447）。

## 历史变更记录（防漂移）

| 版本 | 变更 |
|---|---|
| 2.2.2 (2026-12-07) | 新增 `PLATE_THUMBNAIL_MISSING`（error，exit 6，模型站缩略图前校验：非空盘在约定名采纳后仍无主缩略图，逐盘发、日志每盘一行、消息区分两种缺失）与 `PLATE_THUMBNAIL_ADOPTED`（tip，`<plate>` 块未声明 `thumbnail_file` 而归档内有约定名 `Metadata/plate_N.png` 时按约定名采纳，仅提示不阻断）。全表 73→75。入参与输出字段侧的变更见 json-output.md 同版本行 |
| 2.2.1 (2026-11-18 追加) | 新增 `WIPE_TOWER_SHRUNK`（warning，rc=0，塔深度向越界自动收缩，P-08 族治本）与 `PRINT_NEED_SUPPORT_ON`（error，exit 7，欠账补登记——code 于同日早些时候落地但未同步本表，违反契约规则 1，本次一并补上）。全表 71→73 |
| 2.2.1 (2026-11-12) | rc=2 行修正为「保留未发射」：文档漂移对齐实测——缺文件落 rc=3 `LOAD_3MF_ERROR`（SliceEngine.cpp 加载 catch 折叠），决策不补发射点（方案 A：修文档而非加检查，B/C 已评估弃置）。行为零变更 |
| 2.2.0 (2026-10-19 追加) | 退出码值与语义零变更；P-28 收窄"无 JSON 文件"场景语义注记（见顶部引注）：显式 json_output_path 下引擎执行过的失败（含 rc=3/6）均落盘报告文件 |
| 2.2.0 (2026-10-10) | 新增 `NO_PLATES_PRODUCED`（error）、`PLATE_MEMBERSHIP_REBUILT`（tip）、`INSTANCE_NOT_ON_ANY_PLATE`（warning），新设"盘选择与归属"分组（P-19/P-23/P-24），全表 68→71；`PLATE_NOT_FOUND` 自"输入/加载（exit 3）"组移入该组并修正为 exit 6（文档分组修正，发射点行为未变）。本周期同含 P-19 语义：`NO_PRINTABLE_OBJECTS` 定级 warning 良性跳过、新增 `EMPTY_PLATE`、零产物兜底 exit 6 |
| v02.01.07 (2026-09-24) | 新增 `PLATE_DATA_SYNTHESIZED`（tip）、`PLATELESS_NO_PRINTABLE_INSTANCES`（error）（P-22，版本号后 bump 为 2.2.0，随 2.2.0 发布） |
