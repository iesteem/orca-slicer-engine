# P-37: 全绘制多色网格在 mmu segmentation 阶段 OOM——剥离 paint_color 即愈，网格/支撑本身无辜

**状态：** 未修复（fork 上游继承行为 + 引擎无内存护栏；部署层缓解同
P-34 口径）
**fixture：** `/home/joyx/Downloads/Viking-Warrior-01_u1_1plate.3mf`
（65MB，md5 `0bc017ad8a3443d3f413c2c6cc2cea4d`，未入库；文件由桌面端
准备，含 plate 元数据与缩略图；创建日 2026-11-30）

## 现象（15GiB VM，三次运行一致）

进入 `[Progress] 5% - Slicing mesh` 后 25–39s 内 RSS 以 ~350MB/s 单调
上涨至 ~13GB 被内核 OOM-kill（shell 137 = SIGKILL），无 gcode、无 json
（OOM 类杀死不保证 json 落盘，同 P-34 观察）。8 核与 `taskset -c 0,1`
两核同样爆；**单核钉扎可活（见绕行）**——并发度 ≥2 即叠加爆，并发 1
即锯齿通过（2026-11-30 18:43 实测）。

## 模型画像

- 网格：2,430,630 三角 / 1,215,130 顶点（436MB 原始 XML，来自
  model.glb 导入）；assemble 缩放 ×2.5
- **绘制覆盖 100%**：全部 2.43M 三角带 `paint_color` 属性，4 色
  （前 300MB 采样：`0C` 184203 / `4` 143507 / `1C` 77229 / `8` 43365，
  另每 300MB 约 6–9K 条深层拆分树字符串如 17 hex 字符）
- 工程层：`support_type=tree(auto)` + 4 色料槽，layer 0.2mm

## 根因（gdb 中断抓栈实证，非推测）

RSS 8.5GB 处 SIGINT 中断，栈定位（fork 符号未剥离）：

```
multi_material_segmentation_by_painting            (MultiMaterialSegmentation.cpp)
 └ tbb::parallel_for(1, num_facets_states)          ← 每颜色状态一个任务(:2052)
    └ FacetsAnnotation::get_facets(mv, state)       (Model.cpp:3743)
       ├ TriangleSelector selector(mv.mesh())       ← 整网格 selector
       ├ selector.deserialize(m_data)               (TriangleSelector.cpp:2365)
       │  └ perform_split → push_triangle           ← 分配热点
```

触发条件 `PrintObjectSlice.cpp:5326`：任一体积
`mmu_segmentation_facets` 非空。每个颜色状态**各自重建整个 2.4M 三角
网格的 TriangleSelector 并反序列化拆分树**（m_triangles/m_vertices
`next_highest_power_of_2` 扩容），多状态并发叠加成 13GB+。

## 验证（A/B 对照，2026-11-30）

- **B 路（剥离）**：流式剥掉全部 `paint_color` 属性重打包（27MB
  副本）→ 同引擎 rc=0：**峰值 RSS 3GB**、80s 完成、13:23:51 /
  213.08g / 71442.82mm——网格切片、树状支撑、G-code 生成全程健康。
- A 路即原文件三次 OOM。根因链闭合：**爆点只在 mmu 分割，不在网格
  规模**。

## 已证伪的推测

- "网格 2.4M 太重切不动"——同一网格剥色后 3GB 切完
- "与线程数无关"——**2 核爆但 1 核活**：并发 selector 生存期叠加才是
  爆法（8 核/2 核 ≥2 并发均 13GB 爆；单核串行为锯齿单峰）
- "树状支撑吃内存"——死于 5%，支撑生成在后段
- "cgroup 限内存可优雅失败"——MemoryMax 触发的是 cgroup 级 OOM
  SIGKILL，无 bad_alloc 无栈（本次诊断实际用 gdb+RSS 中断才抓到）

## 绕行（QA 口径，均已实测）

1. **单核钉扎（多色保留，15GiB 机器可活）**：`taskset -c 0` 启动
   引擎。机制：颜色状态 parallel_for 的并发 chunk 降到 1，selector
   生命周期不再叠加，内存呈锯齿（单峰 ~8–11.6GB 后释放再涨）。
   2026-11-30 实测：峰值 11.6GB（贴 12GB 可用线，属擦线通过，
   复现时机器负载波动可能翻车）、全程 13min11s、rc=0 产出 66MB
   gcode.3mf（937 层 / 4 色 555.27g / 46:51:40）。**代价**：全程
   单核（8 核机器上慢 ~5×），且峰值余量小。
2. 单色可接受时：剥 `paint_color`（一次性流式重打包）→ 峰值仅 3GB、
   80s（8 核）完成。
3. 多色 + 快速 + 稳余量：≥32GB 内存。
4. 云端：同 P-34——引擎外 cgroup 上限 + 看门狗，OOM-kill 按失败
   用例处理（无 json 落盘）。

## 附带观察（2026-11-30 成品）

本例成品 JSON 另有 4 条几何 warning（GEOM_NON_MANIFOLD /
DEGENERATE / SELF_INTERSECT / MULTI_COMPONENT）——GLB 来源扫描
件的已知形态，引擎按 warning 放行不阻断，与 57 条 "missing Voronoi
vertex" 旋转重试日志同属噪音级。多色成品 46:51:40 打印时长 / 555g
vs 单色 13:23 / 213g——4 色单喷嘴换色冲刷的正常代价，非引擎异常。

## 修复候选（待批，fork 级）

`Model.cpp:3752` 已有多状态重载 `get_facets(mv, facets_per_type)`
（**一次** deserialize 提取全部状态）——segmentation 的
`MultiMaterialSegmentation.cpp:2055` 每状态循环调用的正是单状态版。
改调多状态版可把 N 次全网格重建降为 1 次（内存峰值近似 ÷N）。
注：三角形数不变时单 selector 内 `next_highest_power_of_2` 扩容仍在，
但并发叠加消失。属上游继承设计，改动须对照桌面端行为。

## 与既有判例的关系

- P-34 同族（引擎无内存护栏）但**不同阶段**：P-34 在 G-code 生成段
  （病态 infill），本例在切片前段的 mmu 分割——两个独立的无界内存
  入口，护栏须按"全程"设计，不能只盖某一阶段。
- 与 [[bbl-special-key-array-config]]（P-36）同为 2026-11-30 生产文件
  触发，互不相干，同批记录。
