# orca-slice-engine

静态切片引擎。将 `main.c`（C 语言命令行前端）与引擎 C++ 源码一同编译为单个 `orca-slice-engine` 二进制，**静态链接 libslic3r 及全部捆绑依赖**（CGAL、OCCT、Boost、OpenCV、TBB）。运行时仅标准系统库保持动态链接（`readelf -d` → libstdc++、libexpat、libfontconfig、libz、libm、libgcc_s、libc、ld-linux）；不含任何项目专属的 `.so`/`.dll`。仅支持 Linux。

## 项目文档

- [CHARTER.md](CHARTER.md) — 为何存在、边界、宪法级设计决策
- [METHODOLOGY.md](METHODOLOGY.md) — 工作方法论原则
- [docs/requirements/](docs/requirements/) — 需求与验收（版本变更见 fix-requirements-*.md，版本以 `ENGINE_VERSION` 为准）
- [docs/precedents/](docs/precedents/) — 行为判例库（已实测确认的行为契约与根因）

**架构：**

```
orca-slice-engine（单一静态二进制，Linux）
  ├── main.c                 ← C 命令行前端（纯 C，#include "slic3r_c_api.h"）
  ├── slic3r_c_api.{h,cpp}   ← ABI 边界：8 个纯 C 导出函数，零 C++ 类型泄漏
  ├── SliceEngine*.cpp + 引擎源码（JsonReport / GeometryCheck / Utils / PresetRollback）
  │     （按领域拆分类：core / Load / Presets / Geometry / Plate / Output）
  └── 静态链接：libslic3r.a + CGAL + OCCT + Boost + OpenCV + TBB
```

## 前置条件

- CMake ≥ 3.13
- **Linux** 上的 C11 + C++17 工具链（GCC 或 Clang）
- 一份完整构建好的 **Snapmaker Orca** 源码树（`ORCA_ROOT`）。本项目并不自带
  （vendor）libslic3r，而是链接从 Snapmaker Orca 构建产物中提取的 `libslic3r.a`
  及其他静态库；预设目录 `resources/` 改为从子模块获取。

## 获取静态库

`scripts/gen_static_libs.sh` 会检查一份现成的 Snapmaker Orca 构建，并生成
`cmake/StaticConfig.cmake`；该文件定义了权威的库列表（`ORCA_STATIC_LIBS`）、
头文件包含目录（`ORCA_STATIC_INCLUDES`）与编译宏定义（`ORCA_STATIC_DEFINES`）：

```bash
ORCA_ROOT=/path/to/snapmaker-orca scripts/gen_static_libs.sh
```

你还需要预设 `resources/` 目录在运行时可用（通过 `ORCA_RESOURCES` 或
`-r` 设置）——它是一个 git 子模块（`snapmaker-profiles`，检出在
`resources/profiles`）。仓库目录树本身已具备运行时布局，因此可将
`ORCA_RESOURCES` 直接指向仓库的 `resources/`；打包步骤会将其复制到
`package/resources`。

## 构建（ORCA_STATIC —— 唯一模式）

```bash
git clone https://github.com/iesteem/orca-slice-engine.git
cd orca-slice-engine
git submodule update --init

# 1. 从构建好的 Snapmaker Orca 源码树生成 cmake/StaticConfig.cmake
ORCA_ROOT=/path/to/snapmaker-orca scripts/gen_static_libs.sh

# 2. 配置并构建单一静态二进制
cmake -S . -B build-static -DORCA_STATIC=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-static -j
```

输出：`build-static/orca-slice-engine` —— 单一静态可执行文件。所有引擎
与第三方库均已内置；运行时仅有的 `.so` 依赖是标准系统库（libstdc++、
libgcc_s、libc、libm、libz、libexpat、libfontconfig、ld-linux ——
`readelf -d` 共 8 个 `NEEDED` 条目）。

## 运行

```bash
export ORCA_RESOURCES="$(pwd)/resources"   # 仓库目录树可直接使用；打包后则指向 package/resources
./build-static/orca-slice-engine model.3mf -v
```

预设 `resources/` 目录在运行时必须可用（通过 `ORCA_RESOURCES` 或 `-r`
设置）。

## 更新预设子模块

父仓库将 `resources/profiles` 固定在 `snapmaker-profiles` 的某个特定提交
上。要将该固定提交推进到更新的版本：

```bash
cd resources/profiles
git fetch origin
git checkout origin/main        # 或某个特定提交 / 标签
cd ../..
git add resources/profiles      # 暂存新的 gitlink（固定到的提交）
git commit -m "chore: bump snapmaker-profiles to <version>"
```

该父仓库提交落地后，新预设版本即对所有人生效；新克隆的仓库会通过
`git submodule update --init` 自动获取。

## CLI 参考

```
orca-slice-engine <input.3mf> [选项]

  -o, --output <path>   输出路径（不含扩展名；默认：由输入推导）
  -f, --format <fmt>    必须为 "gcode.3mf"（即默认值）。"gcode" 已移除：
                        引擎始终输出 .gcode.3mf 包
  -r, --resources <dir> 资源目录（或设置 ORCA_RESOURCES 环境变量）
  -t, --timeout <sec>   切片超时秒数（0 = 不限制）。注意：超时在板件之间
                        强制生效——当前板件总会完成切片以保留其诊断
                        信息；被跳过的板件报告 SLICING_TIMEOUT。
  --max-size <mb>       输入文件大小上限（MB，0 = 不限制）
  --cancel-file <file>  供外部取消使用的看门狗文件
  --log [file]          日志文件路径（默认：由输出路径自动推导）
  -j, --json [file]     JSON 统计输出路径（默认：自动推导）
  -v, --verbose         详细输出
  -h, --help            显示此帮助
```

## Snapmaker Orca 变更时的更新

本项目对 libslic3r 是**静态链接**，因此任何 Snapmaker Orca 变更都需要重新
生成静态库配置并从源码重建——不存在可在运行时“替换”的 DLL：

```
┌────────────────────────────────────────────┐
│  你的仓库（main.c + 引擎 C++ 源码）        │
│  依赖：slic3r_c_api.h（8 个 C 函数）       │
├────────────────────────────────────────────┤
│  slic3r_c_api.h（ABI 边界）                │  ← 若稳定则无需重编译
├────────────────────────────────────────────┤
│  libslic3r.a + CGAL + OCCT + Boost（静态） │  ← 从 Snapmaker Orca 提取
└────────────────────────────────────────────┘
```

### 变更影响与应对

| 上游变更 | 影响 | 应对 |
|---------|------|------|
| libslic3r 内部实现 | 需要重建 | 重新生成 StaticConfig 并重建 |
| libslic3r 头文件 API 变化 | SliceEngine.cpp 可能编译失败 | 更新引擎源码并重建 |
| `slic3r_c_api.h` 签名变化 | 调用方需要重编译 | 更新头文件并重建 |
| `resources/` 格式变化 | 运行时可能失败 | 替换 resources 目录 |

### 更新流程

```
1. 重建 Snapmaker Orca → 得到新的 libslic3r.a 及依赖
2. ORCA_ROOT=<新的 snapmaker-orca 路径> scripts/gen_static_libs.sh
3. cmake --build build-static -j
4. slic3r_c_api.h 是否有变更？
   - 有 → 将新头文件复制到 src/ 并重建
   - 无 → 引擎无需改动，只需重新链接
```

C API 按 ABI 稳定设计，因此大多数小规模更新只需第 1–3 步。

## C API

| 函数 | 用途 |
|------|------|
| `slic3r_create(resources_dir)` | 初始化预设，返回不透明句柄 |
| `slic3r_slice(ctx, 3mf, output, params, stats)` | 完整切片流水线 |
| `slic3r_destroy(ctx)` | 清理释放 |
| `slic3r_get_error(ctx)` | 最近一次错误的字符串 |
| `slic3r_version()` | 版本字符串 |
| `slic3r_cancel(ctx)` | 异步取消 |
| `slic3r_is_cancelled(ctx)` | 查询取消标志 |
| `slic3r_get_last_stats(ctx, out, size)` | 最近一次切片的完整 JSON 统计（从不截断） |

完整文档见 `src/slic3r_c_api.h`。

## 安全说明（不可信输入）

2026-11-13 外部评审的风险决策（分诊提交 `5ca414b`）：

- **逐层自定义 G-code 按设计原样直通（已接受的风险）。**
  `strip_user_content()` 会清除配置级的自定义 G-code 键，但模型级通道
  （3MF 内的 `Metadata/custom_gcode_per_layer.xml`）被有意保留：高度区间
  换色——一项产品功能——共用同一存储，且 TOOL_HEIGHT_OUTSIDE 归因
  流水线（Case 37）依赖它。若向引擎投喂不可信的上传内容，云端前端必须
  在切片前剥离或按白名单过滤逐层自定义 G-code；引擎本身不做这件事。
- **缩略图解码受像素预算约束**（`SliceEngineGeometry.cpp`）：当 PNG 的
  IHDR 尺寸超过单轴 4096 像素 / 单图 4M 像素 / 单次运行累计 16M 像素时，
  会在解码前被拒绝——通过了 4 MB 文件大小防护的压缩炸弹无法膨胀为
  数百 MB 的解码缓冲区。
- **超时按板件粒度设计**：`--timeout` 只在板件边界检查；单个病态板件
  会一直运行到完成。云端 worker 必须在外部（看门狗）强制执行总时长
  上限。
- **每任务临时目录由 RAII 管理**（`TaskTempDirGuard`）：仅在调用方参数
  校验通过后创建，并在所有退出路径上删除。
- **C API 上下文共享进程级 libslic3r 状态**（2026-12-02 记录，smell E4）：
  resources/data/temp 目录与日志核心均为进程级；每次成功的
  `slic3r_create()` 都会为整个进程重新绑定它们。请每个进程只使用一个
  resources 根目录——第二个上下文若指向不同的根目录，会静默改变第一个
  上下文的运行时环境。
- 输出路径冲突检查并非原子操作（先检查后写入）：并发运行多个任务的
  调用方必须为每个任务指定各自的输出目录。

## 构建模式

本项目只有**一种构建模式：ORCA_STATIC**——静态链接 libslic3r 及全部
依赖的单一静态可执行文件。确切命令见上文[构建](#构建orca_static--唯一模式)
一节。此前的 Consumer 模式（链接预构建的 `slic3r.dll`）已移除。
