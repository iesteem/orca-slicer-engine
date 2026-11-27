#!/usr/bin/env python3
"""3mf_score.py 层数估算回归测试。

2026-11-27 超时批复测（证据与校准数字见 docs/reviews/2026-11-27-timeout-study-8-models.md）：
estimated_layers 原按 0.2mm 硬编码估算，0.08mm 层高的浮雕族层数低估约
2.5 倍，ddb 类高塔模型的内存风险从应为 "high"（32GB pod 建议）误判为
"medium"。本测试钉死修复行为：真实层高解析、变层高 ranges 分段积分、
垃圾/越界/对抗输入回退（层高窗口逃逸、inf 坐标、多对象并排重复 ranges）、
每层密度特征输出、CLI 契约（--json / --threshold / 无 mesh rc=2）。

运行: python3 tools/test_3mf_score.py   （stdlib only，无 pytest 依赖）
真实模型断言依赖 ~/Downloads 下的超时批 3MF；缺失时该组 SKIP。
"""

import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import zipfile

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))

_spec = importlib.util.spec_from_file_location("three_mf_score", os.path.join(TOOLS_DIR, "3mf_score.py"))
score_tool = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(score_tool)

FAILURES = []


def check(name, cond, detail=""):
    status = "PASS" if cond else "FAIL"
    print(f"  [{status}] {name}" + (f"  ({detail})" if detail and not cond else ""))
    if not cond:
        FAILURES.append(f"{name}: {detail}")


def run_cli(path):
    return subprocess.run(
        [sys.executable, "-X", "utf8", os.path.join(TOOLS_DIR, "3mf_score.py"), "--json", path],
        capture_output=True, text=True, timeout=60,
        env={**os.environ, "PYTHONIOENCODING": "utf-8"},
    )


# ── 合成 3MF 构造 ──────────────────────────────────────────────

def cube_vertices(h):
    return [
        (0, 0, 0), (10, 0, 0), (10, 10, 0), (0, 10, 0),
        (0, 0, h), (10, 0, h), (10, 10, h), (0, 10, h),
    ]


def make_model_xml(h, tri_count):
    verts = "".join(
        f'<vertex x="{x}" y="{y}" z="{z}"/>' for x, y, z in cube_vertices(h)
    )
    tris = "".join('<triangle v1="0" v2="1" v3="2"/>' for _ in range(tri_count))
    return (
        '<?xml version="1.0" encoding="UTF-8"?>'
        "<model><resources><object id=\"1\" type=\"model\"><mesh>"
        f"<vertices>{verts}</vertices>"
        f"<triangles>{tris}</triangles>"
        "</mesh></object></resources>"
        "<build><item objectid=\"1\"/></build></model>"
    )


def make_ranges_xml(ranges, n_objects=1):
    body = ""
    for min_z, max_z, lh in ranges:
        body += (
            f'<range min_z="{min_z}" max_z="{max_z}">'
            f'<option opt_key="layer_height">{lh}</option></range>'
        )
    obj = f"<object id=\"1\">{body}</object>"
    # 多对象并排形态：N 个对象各带相同 ranges（盘级积分只应计一次）
    objs = "".join(f'<object id="{i + 2}">{body}</object>' for i in range(n_objects - 1))
    return (
        '<?xml version="1.0" encoding="utf-8"?>'
        f"<objects>{obj}{objs}</objects>"
    )


def make_3mf(path, h, tri_count=300, layer_height="__absent__", ranges=None,
             n_range_objects=1, extra_config=None):
    members = {"3D/3dmodel.model": make_model_xml(h, tri_count)}
    if layer_height != "__absent__":
        cfg = {"layer_height": layer_height, "enable_support": "0"}
        if extra_config:
            cfg.update(extra_config)
        members["Metadata/project_settings.config"] = json.dumps(cfg)
    elif extra_config:
        members["Metadata/project_settings.config"] = json.dumps(extra_config)
    if ranges is not None:
        members["Metadata/layer_config_ranges.xml"] = make_ranges_xml(ranges, n_range_objects)
    with zipfile.ZipFile(path, "w") as zf:
        for name, data in members.items():
            zf.writestr(name, data)


# ── 单元级：_parse_layer_height 退化输入 ───────────────────────

print("unit: _parse_layer_height")
check("valid string", score_tool._parse_layer_height("0.08") == 0.08)
check("valid int-ish", score_tool._parse_layer_height("0.2") == 0.2)
check("absent key -> None", score_tool._parse_layer_height(None) is None)
check("garbage -> None", score_tool._parse_layer_height("abc") is None)
check("zero -> None", score_tool._parse_layer_height(0) is None)
check("below window -> None", score_tool._parse_layer_height("0.001") is None)
check("above window -> None", score_tool._parse_layer_height("5") is None)
check("list value -> None", score_tool._parse_layer_height(["0.1"]) is None)
check("nan -> None", score_tool._parse_layer_height("nan") is None)
check("inf -> None", score_tool._parse_layer_height("inf") is None)
check("bool True -> None", score_tool._parse_layer_height(True) is None)

# ── 单元级：_estimate_layers 盘级积分语义 ──────────────────────

print("unit: _estimate_layers")
check("plain h/lh", score_tool._estimate_layers(3.0, 0.1, []) == 30)
check("empty h -> 0", score_tool._estimate_layers(0, 0.1, []) == 0)
check("非 finite h -> 0（inf 顶点不崩）", score_tool._estimate_layers(float("inf"), 0.2, []) == 0)
r = [(0.0, 0.6, 0.1), (0.6, 2.44, 0.08)]
check("ranges 分段积分 (efff 形态)", score_tool._estimate_layers(2.44, 0.2, r) == 29)
check("ranges + 头尾未覆盖段", score_tool._estimate_layers(3.0, 0.2, r) == 32)
check("ranges 超出 bbox 钳制（引擎真值 28）", score_tool._estimate_layers(2.4, 0.2, r) == 28)
# 多对象并排携带相同 ranges：分段积分只计一次（旧实现 8 对象算 16000 层）
check("8 对象同 ranges 不按 N 放大", score_tool._estimate_layers(100, 0.2, [(0, 100, 0.05)] * 8) == 2000)
# 粗 ranges 不得压低细全局网格（危险低估方向，取 max 兜底）
check("粗 ranges + 细全局取 max", score_tool._estimate_layers(100, 0.08, [(0, 100, 0.4)]) == 1250)
# 重叠区间取最细层高
check("重叠区间 min-lh", score_tool._estimate_layers(10, 0.2, [(0, 10, 0.4), (0, 4, 0.1)]) == 55)
check("区间 z 越界钳制", score_tool._estimate_layers(10, 0.2, [(-50, 500, 0.1)]) == 100)

# ── 单元级：_parse_layer_ranges 对抗输入（信任边界）────────────

print("unit: _parse_layer_ranges")


def ranges_from_xml(xml):
    with tempfile.NamedTemporaryFile(suffix=".zip", delete=False) as tf:
        with zipfile.ZipFile(tf.name, "w") as zf:
            zf.writestr("Metadata/layer_config_ranges.xml", xml)
        path = tf.name
    try:
        with zipfile.ZipFile(path) as zf:
            return score_tool._parse_layer_ranges(zf)
    finally:
        os.remove(path)


OK_HEAD = '<?xml version="1.0" encoding="utf-8"?><objects><object id="1">'
OK_TAIL = "</object></objects>"


def one_range(min_z, max_z, lh):
    return (f"{OK_HEAD}<range min_z=\"{min_z}\" max_z=\"{max_z}\">"
            f'<option opt_key="layer_height">{lh}</option></range>{OK_TAIL}')


valid, present = ranges_from_xml(one_range(0, 2, 0.1))
check("valid range 解析", present and valid == [(0.0, 2.0, 0.1)], f"{valid},{present}")
for label, mz, xz, lh in [
    ("lh=1e-9 窗口拒绝", "0", "2", "1e-9"),
    ("lh=Infinity 窗口拒绝", "0", "2", "Infinity"),
    ("lh 缺失", "0", "2", None),
    ("max_z=1e999 非finite拒绝", "0", "1e999", "0.1"),
    ("min_z=nan 拒绝", "nan", "2", "0.1"),
]:
    xml = (f'{OK_HEAD}<range min_z="{mz}" max_z="{xz}">'
           + (f'<option opt_key="layer_height">{lh}</option>' if lh is not None else "")
           + f"</range>{OK_TAIL}")
    got, p = ranges_from_xml(xml)
    check(f"{label} -> 零可用+成员在场", got == [] and p is True, f"{got},{p}")
_, absent = ranges_from_xml(one_range(0, 2, 0.1).replace("layer_config_ranges", "x"))
# 上一行构造的是同名成员，改用空 zip 验证缺席路径
with tempfile.NamedTemporaryFile(suffix=".zip", delete=False) as tf:
    with zipfile.ZipFile(tf.name, "w") as zf:
        zf.writestr("3D/3dmodel.model", "<model/>")
    empty_zip = tf.name
try:
    with zipfile.ZipFile(empty_zip) as zf:
        got, p = score_tool._parse_layer_ranges(zf)
    check("成员缺席 -> ([], False)", got == [] and p is False, f"{got},{p}")
finally:
    os.remove(empty_zip)

# ── 集成级：合成 3MF 全链路 ────────────────────────────────────

print("integration: synthetic 3mf")
tmp = tempfile.mkdtemp(prefix="score_test_")
try:
    p1 = os.path.join(tmp, "lh_config.3mf")
    make_3mf(p1, 3.0, 300, layer_height="0.1")
    with zipfile.ZipFile(p1) as zf:
        info = score_tool._collect_mesh_info(zf, layer_height_mm=0.1)
    check("estimated_layers = 30", info["estimated_layers"] == 30, str(info["estimated_layers"]))
    check("tris_per_layer = 10", info["tris_per_layer"] == 10, str(info["tris_per_layer"]))
    check("layer_ranges_applied = False", info["layer_ranges_applied"] is False)

    p2 = os.path.join(tmp, "lh_absent.3mf")
    make_3mf(p2, 3.0, 300)
    with zipfile.ZipFile(p2) as zf:
        info = score_tool._collect_mesh_info(zf)
    check("无配置回退 0.2mm -> 15 层", info["estimated_layers"] == 15, str(info["estimated_layers"]))

    p3 = os.path.join(tmp, "ranges.3mf")
    make_3mf(p3, 2.44, 300, layer_height="0.2", ranges=r)
    with zipfile.ZipFile(p3) as zf:
        info = score_tool._collect_mesh_info(zf, layer_height_mm=0.2)
    check("ranges 全链路 = 29 层", info["estimated_layers"] == 29, str(info["estimated_layers"]))
    check("layer_ranges_applied = True", info["layer_ranges_applied"] is True)

    # CLI e2e：--json 契约——batch_benchmark.py 走 subprocess 解析该 JSON
    # （.get+默认值，estimated_layers/layer_factor/memory_risk 是其现役消费键，
    # 新增键必须保持 additive）；tris_per_layer/layer_height_* 目前无仓内消费方
    out = run_cli(p1)
    ok = out.returncode == 0 and out.stdout.strip()
    check("CLI --json rc=0", ok, out.stderr[:200])
    if ok:
        rep = json.loads(out.stdout)
        geom = rep["breakdown"]["geometry"]
        check("JSON estimated_layers=30", geom.get("estimated_layers") == 30)
        check("JSON tris_per_layer=10", geom.get("tris_per_layer") == 10)
        check("JSON layer_height_mm=0.1", geom.get("layer_height_mm") == 0.1)
        check("JSON layer_height_source=config",
              geom.get("layer_height_source") == "project_settings.config")
        check("JSON layer_ranges_applied=false", geom.get("layer_ranges_applied") is False)

    out2 = run_cli(p2)
    if out2.returncode == 0 and out2.stdout.strip():
        rep2 = json.loads(out2.stdout)
        g2 = rep2["breakdown"]["geometry"]
        check("JSON 缺配置 estimated_layers=15", g2.get("estimated_layers") == 15)
        check("JSON 缺配置 source=default",
              str(g2.get("layer_height_source", "")).startswith("default"))
    else:
        check("CLI 缺配置 rc=0", False, out2.stderr[:200])

    # 非法 layer_height 与非 dict 顶层 JSON 均须走回退而非崩溃
    p4 = os.path.join(tmp, "lh_garbage.3mf")
    make_3mf(p4, 3.0, 300, layer_height="not-a-number")
    out3 = run_cli(p4)
    check("垃圾层高不崩溃 rc=0", out3.returncode == 0, out3.stderr[:200])
    if out3.returncode == 0 and out3.stdout.strip():
        g3 = json.loads(out3.stdout)["breakdown"]["geometry"]
        check("垃圾层高回退 15 层", g3.get("estimated_layers") == 15)

    p4b = os.path.join(tmp, "lh_bool.3mf")
    make_3mf(p4b, 3.0, 300, layer_height=True)
    out3b = run_cli(p4b)
    check("布尔层高不崩溃且回退 rc=0", out3b.returncode == 0, out3b.stderr[:200])
    if out3b.returncode == 0 and out3b.stdout.strip():
        g3b = json.loads(out3b.stdout)["breakdown"]["geometry"]
        check("布尔层高回退 15 层", g3b.get("estimated_layers") == 15)

    p5 = os.path.join(tmp, "cfg_array.3mf")
    with zipfile.ZipFile(p5, "w") as zf:
        zf.writestr("3D/3dmodel.model", make_model_xml(3.0, 300))
        zf.writestr("Metadata/project_settings.config", '["not", "a", "dict"]')
    out4 = run_cli(p5)
    check("JSON 顶层非对象不崩溃 rc=0", out4.returncode == 0, out4.stderr[:200])

    # 姊妹键列表化（support_type/ironing_type/sparse_infill_density）不崩
    p5b = os.path.join(tmp, "sibling_lists.3mf")
    make_3mf(p5b, 3.0, 300, extra_config={
        "support_type": ["tree"], "ironing_type": ["x"],
        "sparse_infill_density": ["y"], "layer_height": "0.1",
    })
    out4b = run_cli(p5b)
    check("姊妹键列表化不崩溃 rc=0", out4b.returncode == 0, out4b.stderr[:200])
    if out4b.returncode == 0 and out4b.stdout.strip():
        g4 = json.loads(out4b.stdout)["breakdown"]["geometry"]
        check("姊妹键列表化回退正常层数", g4.get("estimated_layers") == 30)

    # 对抗 ranges：窗口外层高 / inf 坐标 / 多对象并排——全部走回退或积分
    for label, ranges_kw in [
        ("ranges lh=1e-9 窗口逃逸被拦", dict(ranges=[(0, 3.0, "1e-9")], layer_height="0.1")),
        ("ranges lh=Infinity 逃逸被拦", dict(ranges=[(0, 3.0, "Infinity")], layer_height="0.1")),
        ("ranges inf 坐标不崩", dict(ranges=[(0, "1e999", "0.1")], layer_height="0.1")),
    ]:
        p6 = os.path.join(tmp, f"adv_{label[:12]}.3mf")
        make_3mf(p6, 3.0, 300, **ranges_kw)
        out5 = run_cli(p6)
        check(f"{label} rc=0", out5.returncode == 0, out5.stderr[:200])
        if out5.returncode == 0 and out5.stdout.strip():
            g5 = json.loads(out5.stdout)["breakdown"]["geometry"]
            check(f"{label} 回退全局层高 30 层", g5.get("estimated_layers") == 30,
                  str(g5.get("estimated_layers")))
            check(f"{label} 降级告警可见", "警告" in out5.stderr, out5.stderr[:80])

    p7 = os.path.join(tmp, "multi_obj_ranges.3mf")
    make_3mf(p7, 100.0, 300, layer_height="0.2",
             ranges=[(0, 100, 0.05)], n_range_objects=8)
    out6 = run_cli(p7)
    if out6.returncode == 0 and out6.stdout.strip():
        g6 = json.loads(out6.stdout)["breakdown"]["geometry"]
        check("8 对象并排 ranges 盘级只计 2000 层", g6.get("estimated_layers") == 2000,
              str(g6.get("estimated_layers")))
    else:
        check("8 对象并排 ranges rc=0", False, out6.stderr[:200])

    # CLI 契约：--threshold 退出码（评分 300 面片 → score 1）
    for thr, want_rc in [(1, 1), (2, 0)]:
        out7 = subprocess.run(
            [sys.executable, "-X", "utf8", os.path.join(TOOLS_DIR, "3mf_score.py"),
             p1, "--threshold", str(thr)],
            capture_output=True, text=True, timeout=60,
            env={**os.environ, "PYTHONIOENCODING": "utf-8"},
        )
        check(f"--threshold {thr} rc={want_rc}", out7.returncode == want_rc,
              f"rc={out7.returncode}")

    # CLI 契约：无可打印 mesh → rc=2
    p8 = os.path.join(tmp, "no_mesh.3mf")
    make_3mf(p8, 3.0, 0)
    out8 = run_cli(p8)
    check("零面片 rc=2", out8.returncode == 2, f"rc={out8.returncode}")
finally:
    for root, _, files in os.walk(tmp):
        for f in files:
            try:
                os.remove(os.path.join(root, f))
            except OSError:
                pass
    try:
        os.rmdir(tmp)
    except OSError:
        pass

# ── 真实模型断言（存在才跑）────────────────────────────────────

print("real models (SKIP if absent)")
DL = os.path.expanduser("~/Downloads")
REAL = {
    # hash: (expected_layers, expected_mem_risk or None)
    # efff: 真实 ranges 是 5 段（0-0.6@0.1 + 4 段 0.08），分段积分
    # 6+1+3+7+11.5 = 28.5+浮点尾差 → 工具确定性输出 29；引擎实测 28
    # （差 1 层来自边界半层的舍入口径，±2 容差内——工具钉输出，注释记真值）
    "efff9f400af79305": (29, None),
    "ddb583638781cc5b": (2109, "high"),      # 修复前 medium(843 层误判)
    "850e2cd64b694d79": (67, None),          # 0.16mm 精确整除
    # 断言钉工具的确定性输出 32（2.6/0.08=32.5，banker's 舍入到偶数 32）；
    # 引擎实测 31——差 1 层来自首层 0.16 与浮点尾差，在 ±2 精度内
    "2ba85142ef16d912": (32, None),
}
for h, (exp_layers, exp_risk) in REAL.items():
    path = os.path.join(DL, f"{h}.3mf")
    if not os.path.isfile(path):
        print(f"  [SKIP] {h}: 文件不存在")
        continue
    out = subprocess.run(
        [sys.executable, "-X", "utf8", os.path.join(TOOLS_DIR, "3mf_score.py"), "--json", path],
        capture_output=True, text=True, timeout=120,
        env={**os.environ, "PYTHONIOENCODING": "utf-8"},
    )
    if out.returncode != 0 or not out.stdout.strip():
        check(f"{h} 评分运行", False, out.stderr[:200])
        continue
    rep = json.loads(out.stdout)
    geom = rep["breakdown"]["geometry"]
    check(f"{h} estimated_layers={exp_layers}", geom.get("estimated_layers") == exp_layers,
          str(geom.get("estimated_layers")))
    if exp_risk:
        check(f"{h} memory_risk={exp_risk}", rep["memory_risk"].get("risk") == exp_risk,
              str(rep["memory_risk"]))

print()
if FAILURES:
    print(f"FAILED: {len(FAILURES)}")
    for f in FAILURES:
        print(" -", f)
    sys.exit(1)
print("ALL PASS")
