#!/usr/bin/env python3
"""
3MF 模型切片复杂度评估工具

解析 3MF 文件中的 mesh 数据和配置，输出复杂度评分报告。

用法:
    python 3mf_score.py model.3mf                    # 文本报告
    python 3mf_score.py model.3mf --json             # JSON 输出
    python 3mf_score.py model.3mf --threshold 13     # 仅返回 exit code
"""

from __future__ import annotations

import argparse
import json
import math
import os
import sys
import zipfile
from xml.etree.ElementTree import iterparse

# 同目录模块
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from model_complexity import score_model, score_geometry


# ── XML 辅助 ──────────────────────────────────────────────────

NS_3MF = "http://schemas.microsoft.com/3dmanufacturing/core/2015/02"

def _ns(tag):
    return f"{{{NS_3MF}}}{tag}"

def _tag_local(elem):
    return elem.tag.split("}")[-1] if "}" in elem.tag else elem.tag


# ── 配置解析 ──────────────────────────────────────────────────

# 层高合法窗口（mm）。低于下界按脏数据处理（h/lh 会把层数除成天文数字，
# 内存风险直接误判 critical）；高于上界无现实喷嘴可达，同样视为配置损坏。
# 两类都回退默认层高 0.2，与"键缺失"同路径。
_LAYER_HEIGHT_WINDOW_MM = (0.01, 2.0)
DEFAULT_LAYER_HEIGHT_MM = 0.2


def _parse_layer_height(raw) -> float | None:
    """解析 project_settings.config 的 layer_height；垃圾值/越界返回 None。

    该键是字符串标量（"0.08"），但 3MF 由客户端生成，字段可能是列表、
    空值或非数字字符串——float() 失败与窗口外一律按"缺失"处理，
    不让病态输入改变估算路径。
    """
    # JSON 布尔会被 float(True) 静默转成 1.0mm——先于数值转换拒绝
    if isinstance(raw, bool):
        return None
    try:
        lh = float(raw)
    except (TypeError, ValueError):
        return None
    if not (_LAYER_HEIGHT_WINDOW_MM[0] <= lh <= _LAYER_HEIGHT_WINDOW_MM[1]):
        return None
    return lh


def _parse_config(zf: zipfile.ZipFile) -> dict:
    """从 Metadata/project_settings.config 提取切片配置。"""
    try:
        raw = zf.read("Metadata/project_settings.config").decode("utf-8", errors="replace")
        config = json.loads(raw)
    except (KeyError, json.JSONDecodeError):
        return {}
    # 3MF 是不可信输入：JSON 顶层不是对象（数组/字符串）时 .get 会 AttributeError
    # 直接崩溃整个工具，先做形状校验再取键。
    if not isinstance(config, dict):
        return {}

    result = {}

    def _as_str(value, default):
        # 不可信 JSON 的值可能是列表/数字；三个消费 .lower()/.rstrip() 的
        # 姊妹键与 layer_height 同边界，类型不符按缺失走文档化默认值
        return value if isinstance(value, str) else default

    # 支撑
    support_enabled = str(config.get("enable_support", "0"))
    if support_enabled == "1":
        st = _as_str(config.get("support_type"), "normal(auto)")
        if "tree" in st.lower():
            result["support_type"] = "tree"
        elif "normal" in st.lower():
            result["support_type"] = "normal"
        else:
            result["support_type"] = "normal"
    else:
        result["support_type"] = "none"

    # 熨烫
    ironing = _as_str(config.get("ironing_type"), "no ironing")
    result["ironing_enabled"] = "no ironing" not in ironing.lower()

    # 填充密度
    infill_str = _as_str(config.get("sparse_infill_density"), "15%").rstrip("%")
    try:
        result["infill_density_pct"] = float(infill_str)
    except ValueError:
        result["infill_density_pct"] = 15.0

    result["mmu_painted"] = False
    result["layer_height_mm"] = _parse_layer_height(config.get("layer_height"))
    return result


# ── 层数估算（层高 + 变层高 ranges）─────────────────────────────

# ranges 成员解压上限（字节）。正常 ranges XML 远小于 1MB；该检查读的是
# zip 中央目录里"声明"的解压大小——撒谎的 zip 头不在此防护内（与本文件
# 其他 zf.read 的基线姿态一致），仅拦住不撒谎的巨型成员。
_RANGES_MEMBER_MAX_BYTES = 4 * 1024 * 1024


def _parse_layer_ranges(zf: zipfile.ZipFile) -> tuple:
    """解析 Metadata/layer_config_ranges.xml → (ranges, member_present)。

    ranges 元素形如 <range min_z max_z><option opt_key="layer_height">0.1</option>，
    option 值是元素文本而非 value 属性——与 model_settings.config 的属性
    风格不同。返回 ([(min_z, max_z, layer_height_mm), ...], 成员是否存在)。

    刻意不做对象映射：ranges 的 object id 是 1-based 导入序号，与 3D model
    XML 的 mesh object id 不是同一编号空间，映射需复刻导入器顺序；盘级
    估算交给 _estimate_layers 的区间语义。

    不可信输入校验（与全局层高同边界，对称）：层高过 _LAYER_HEIGHT_WINDOW_MM
    窗口（lh=Infinity 单键把内存门控翻向 low、lh=1e-9 制造百亿层假 critical，
    均为对抗审查 2026-11-27 实测复现的逃逸）；min_z/max_z 非 finite 直接弃
    该 range（inf 坐标会让 span/lh 溢出并 OverflowError 崩 CLI）；成员声明
    大小超上限按不存在处理。被弃 range 的 z 段自然落入全局层高兜底。
    """
    try:
        info = zf.getinfo("Metadata/layer_config_ranges.xml")
    except KeyError:
        return [], False
    if info.file_size > _RANGES_MEMBER_MAX_BYTES:
        print(f"警告: layer_config_ranges.xml 声明解压大小 {info.file_size} 字节"
              f"超过 {_RANGES_MEMBER_MAX_BYTES}，按无 ranges 处理", file=sys.stderr)
        return [], True
    import xml.etree.ElementTree as ET
    try:
        root = ET.fromstring(zf.read("Metadata/layer_config_ranges.xml"))
    except ET.ParseError:
        return [], True
    ranges = []
    for obj in root.findall("object"):
        for rng in obj.findall("range"):
            try:
                min_z = float(rng.get("min_z"))
                max_z = float(rng.get("max_z"))
            except (TypeError, ValueError):
                continue
            if not (math.isfinite(min_z) and math.isfinite(max_z)):
                continue
            lh = None
            for opt in rng.findall("option"):
                if opt.get("opt_key") == "layer_height":
                    try:
                        lh = float(opt.text)
                    except (TypeError, ValueError):
                        lh = None
                    break
            if lh is None:
                continue
            if not (_LAYER_HEIGHT_WINDOW_MM[0] <= lh <= _LAYER_HEIGHT_WINDOW_MM[1]):
                continue
            ranges.append((min_z, max_z, lh))
    return ranges, True


def _estimate_layers(height_mm: float, layer_height_mm: float, ranges: list) -> int:
    """盘级层数估算契约：height<=0/非 finite → 0（内存风险走 unknown）；
    无可用 ranges → height/全局层高；有 ranges → z 分段积分后与
    height/全局层高取 max，结果下限 1 层，不出负层数。"""
    if not math.isfinite(height_mm) or height_mm <= 0:
        return 0
    global_layers = height_mm / layer_height_mm
    if not ranges:
        return max(1, round(global_layers))
    # 区间先钳制到 [0, height]：±inf/越界 ranges 的 span 不超过模型高度
    clipped = []
    for min_z, max_z, lh in ranges:
        lo, hi = max(0.0, min_z), min(height_mm, max_z)
        if hi > lo:
            clipped.append((lo, hi, lh))
    if not clipped:
        return max(1, round(global_layers))
    # 分段积分：每个 z 基本段的层密度 = 覆盖它的 ranges 中最细层高的倒数。
    # 引擎按对象各自切层后取 print-z 并集——最细网格支配盘级层数，因此
    # 多对象并排携带相同 ranges 时同一段只计一次（旧实现对 8 个并排对象
    # 会算出 16000 层 vs 引擎真值 2000，对抗审查 2026-11-27 实测）。
    # 未覆盖段（头/尾/区间间隙）按全局层高。
    points = sorted({p for lo, hi, _ in clipped for p in (lo, hi)})
    layers = points[0] / layer_height_mm
    for a, b in zip(points, points[1:]):
        if b <= a:
            continue
        covering = [lh for lo, hi, lh in clipped if lo <= a and hi >= b]
        layers += (b - a) / (min(covering) if covering else layer_height_mm)
    layers += (height_mm - points[-1]) / layer_height_mm
    # 取 max：对象 A 带粗 ranges、对象 B 用细全局层高时，盘级层数由最细
    # 网格（B）决定——不取 max 会把估计压到 A 的粗网格（5x 低估，恰好
    # 是内存门控的危险方向）；代价是"全对象皆粗 ranges"时保守高估。
    return max(1, round(max(layers, global_layers)))


# ── 3MF 模型解析 (最小化，仅统计三角面片) ─────────────────────

def _parse_model_names(zf: zipfile.ZipFile) -> dict:
    """解析 Metadata/model_settings.config → {object_id: name}。"""
    try:
        raw = zf.read("Metadata/model_settings.config").decode("utf-8", errors="replace")
    except KeyError:
        return {}
    import xml.etree.ElementTree as ET
    try:
        root = ET.fromstring(raw)
    except ET.ParseError:
        return {}
    names = {}
    for obj in root.findall("object"):
        oid = obj.get("id")
        if oid is None:
            continue
        for meta in obj.findall("metadata"):
            if meta.get("key") == "name":
                names[oid] = meta.get("value", "")
    return names


def _parse_mesh_objects(file_obj) -> dict:
    """
    解析单个 .model 文件的 <resources> 段。
    返回: {object_id: {"type": "mesh"|"container", "triangles": N, "vertices": N,
                      "bbox": {min_x, max_x, ...}, "components": [...]}}
    """
    objects = {}
    current_obj = None
    in_triangles = False
    in_vertices = False
    v_count = 0
    vx = vy = vz = None

    for event, elem in iterparse(file_obj, events=("start", "end")):
        t = _tag_local(elem) if event == "start" else None

        if event == "start" and t == "object":
            current_obj = elem.get("id")
            objects[current_obj] = {
                "type": "unknown",
                "triangles": 0,
                "vertices": 0,
                "bbox": None,
                "components": [],
            }
            v_count = 0
            vx = vy = vz = None

        if event == "start" and t == "mesh" and current_obj:
            objects[current_obj]["type"] = "mesh"

        if event == "start" and t == "vertices":
            in_vertices = True

        if event == "start" and t == "vertex" and in_vertices and current_obj:
            v_count += 1
            try:
                x = float(elem.get("x", "0"))
                y = float(elem.get("y", "0"))
                z = float(elem.get("z", "0"))
                if vx is None:
                    vx = [x, x]
                    vy = [y, y]
                    vz = [z, z]
                else:
                    if x < vx[0]: vx[0] = x
                    if x > vx[1]: vx[1] = x
                    if y < vy[0]: vy[0] = y
                    if y > vy[1]: vy[1] = y
                    if z < vz[0]: vz[0] = z
                    if z > vz[1]: vz[1] = z
            except (ValueError, TypeError):
                pass

        if event == "end" and _tag_local(elem) == "vertices":
            in_vertices = False
            if current_obj and v_count > 0:
                objects[current_obj]["vertices"] = v_count
                objects[current_obj]["bbox"] = {
                    "min_x": vx[0], "max_x": vx[1],
                    "min_y": vy[0], "max_y": vy[1],
                    "min_z": vz[0], "max_z": vz[1],
                }

        if event == "start" and t == "triangles":
            in_triangles = True

        if event == "end" and _tag_local(elem) == "triangle" and in_triangles and current_obj:
            objects[current_obj]["triangles"] += 1

        if event == "end" and _tag_local(elem) == "triangles":
            in_triangles = False

        if event == "start" and t == "components" and current_obj:
            objects[current_obj]["type"] = "container"

        if event == "end" and _tag_local(elem) == "component" and current_obj:
            comp_oid = elem.get("objectid")
            # 检测 production extension 子文件路径
            sub_path = None
            for k, v in elem.attrib.items():
                if k.endswith("}path") or k == "path":
                    sub_path = v
                    break
            objects[current_obj]["components"].append({
                "objectid": comp_oid,
                "sub_path": sub_path,
            })

        if event == "end" and _tag_local(elem) == "resources":
            elem.clear()
            return objects

        if event == "end":
            elem.clear()

    return objects


def _parse_all_objects(zf: zipfile.ZipFile) -> dict:
    """解析主模型及所有外部子模型文件。"""
    # 主模型
    try:
        f = zf.open("3D/3dmodel.model")
        main = _parse_mesh_objects(f)
        f.close()
    except KeyError:
        return {"main": {}, "external": {}}

    # 收集外部子文件路径
    sub_paths = set()
    for obj in main.values():
        for comp in obj.get("components", []):
            if comp.get("sub_path"):
                sub_paths.add(comp["sub_path"].lstrip("/"))

    # 解析子文件
    external = {}
    for sp in sub_paths:
        try:
            f = zf.open(sp)
            sub_objs = _parse_mesh_objects(f)
            f.close()
            for oid, oobj in sub_objs.items():
                external[(sp, oid)] = oobj
        except (KeyError, Exception):
            pass

    return {"main": main, "external": external}


def _parse_build_items(zf: zipfile.ZipFile) -> list:
    """解析 <build> 段。返回 [(objectid, printable_bool), ...]"""
    items = []
    try:
        f = zf.open("3D/3dmodel.model")
    except KeyError:
        return items

    in_build = False
    for event, elem in iterparse(f, events=("start", "end")):
        if event == "start" and _tag_local(elem) == "build":
            in_build = True
        if event == "end" and _tag_local(elem) == "item" and in_build:
            oid = elem.get("objectid")
            printable = elem.get("printable", "1")
            items.append((oid, printable != "0"))
        if event == "end" and _tag_local(elem) == "build":
            elem.clear()
            f.close()
            return items
        if event == "end":
            elem.clear()
    f.close()
    return items


def _find_object(oid, all_objects, sub_path=None):
    """在合并的对象字典中查找。"""
    main = all_objects["main"]
    ext = all_objects["external"]

    if oid in main:
        return main[oid]
    if sub_path:
        key = (sub_path.lstrip("/"), oid)
        if key in ext:
            return ext[key]
    for (sp, eoid), eobj in ext.items():
        if eoid == oid:
            return eobj
    return None


def _count_leaf_triangles(root_oid, all_objects, sub_path=None) -> int:
    """递归展开对象链，累加所有 leaf mesh 的三角面片数。"""
    obj = _find_object(root_oid, all_objects, sub_path)
    if obj is None:
        return 0

    if obj["type"] == "container":
        total = 0
        for comp in obj.get("components", []):
            total += _count_leaf_triangles(
                comp["objectid"], all_objects, comp.get("sub_path")
            )
        return total
    else:
        return obj["triangles"]


def _collect_leaf_bbox(oid, all_objects, sub_path=None):
    """Recursively collect merged bounding box across all leaf meshes."""
    obj = _find_object(oid, all_objects, sub_path)
    if obj is None:
        return None

    if obj["type"] == "container":
        merged = None
        for comp in obj.get("components", []):
            child_bb = _collect_leaf_bbox(comp["objectid"], all_objects, comp.get("sub_path"))
            if child_bb is not None:
                if merged is None:
                    merged = dict(child_bb)
                else:
                    for k in ("min_x", "min_y", "min_z"):
                        merged[k] = min(merged[k], child_bb[k])
                    for k in ("max_x", "max_y", "max_z"):
                        merged[k] = max(merged[k], child_bb[k])
        return merged
    else:
        return obj.get("bbox")


def _collect_leaf_vertices(oid, all_objects, sub_path=None):
    """Recursively sum vertex count across all leaf meshes."""
    obj = _find_object(oid, all_objects, sub_path)
    if obj is None:
        return 0
    if obj["type"] == "container":
        total = 0
        for comp in obj.get("components", []):
            total += _collect_leaf_vertices(comp["objectid"], all_objects, comp.get("sub_path"))
        return total
    else:
        return obj.get("vertices", 0)


def _collect_mesh_info(zf: zipfile.ZipFile, layer_height_mm: float = DEFAULT_LAYER_HEIGHT_MM) -> dict:
    """从 3MF 中收集所有可打印 mesh 的几何特征。

    layer_height_mm 由调用方从 project_settings.config 解析后传入
    （见 _parse_layer_height）；默认 0.2 仅在配置缺失/损坏时兜底。
    """
    all_objects = _parse_all_objects(zf)
    build_items = _parse_build_items(zf)
    model_names = _parse_model_names(zf)

    objects = []
    total_triangles = 0
    total_vertices = 0
    merged_bbox = None
    mesh_count = 0

    for oid, printable in build_items:
        if not printable:
            continue

        tri_count = _count_leaf_triangles(oid, all_objects)
        vert_count = _collect_leaf_vertices(oid, all_objects)
        obj_bbox = _collect_leaf_bbox(oid, all_objects)

        # Count this as a mesh shell
        obj = _find_object(oid, all_objects)
        if obj and obj["type"] == "mesh":
            mesh_count += 1
        elif obj and obj["type"] == "container":
            # Count leaf mesh sub-objects as shells
            for comp in obj.get("components", []):
                child = _find_object(comp["objectid"], all_objects, comp.get("sub_path"))
                if child and child["type"] == "mesh":
                    mesh_count += 1

        # Merge bounding box
        if obj_bbox is not None:
            if merged_bbox is None:
                merged_bbox = dict(obj_bbox)
            else:
                for k in ("min_x", "min_y", "min_z"):
                    merged_bbox[k] = min(merged_bbox[k], obj_bbox[k])
                for k in ("max_x", "max_y", "max_z"):
                    merged_bbox[k] = max(merged_bbox[k], obj_bbox[k])

        obj_name = model_names.get(oid, f"object_{oid}")
        objects.append({
            "name": obj_name,
            "triangles": tri_count,
            "vertices": vert_count,
            "bbox": obj_bbox,
        })
        total_triangles += tri_count
        total_vertices += vert_count

    # Compute derived features
    bbox_dims = None
    estimated_layers = 0
    ranges, ranges_member_present = _parse_layer_ranges(zf)
    if ranges_member_present and not ranges:
        # 成员在场但零可用 range（损坏/越界/超大/全部被窗口拒绝）：
        # 静默降级会无声复活"低估层数"的旧 bug，必须留下可观测信号
        print("警告: layer_config_ranges.xml 存在但无可用区间，层数估算回退全局层高",
              file=sys.stderr)
    if merged_bbox is not None:
        w = merged_bbox["max_x"] - merged_bbox["min_x"]
        d = merged_bbox["max_y"] - merged_bbox["min_y"]
        h = merged_bbox["max_z"] - merged_bbox["min_z"]
        bbox_dims = {"w": round(w, 1), "d": round(d, 1), "h": round(h, 1)}
        # 变层高 ranges 优先于全局层高：0.08mm 类浮雕模型若带 ranges，
        # h/全局层高会把层数低估 2 倍以上（efff 实测 12 vs 28）
        estimated_layers = _estimate_layers(h, layer_height_mm, ranges)

    return {
        "objects": objects,
        "total_triangles": total_triangles,
        "total_vertices": total_vertices,
        "object_count": len(objects),
        "shell_count": mesh_count,
        "bounding_box_mm": bbox_dims,
        "estimated_layers": estimated_layers,
        # 每层密度：超时相关性最强的单特征（2026-11-27 超时批复测
        # Spearman +0.76，总分仅 +0.22）；浮雕族 3-6 万/层 vs 常规模型
        # 数十到数千/层，供调用方做队列路由
        "tris_per_layer": total_triangles // max(estimated_layers, 1),
        "layer_height_mm": layer_height_mm,
        # ranges 实际参与估算的信号：此时 layer_height_mm 是"全局声明值"
        # 而非生效值，消费方据此区分两种估算路径
        "layer_ranges_applied": bool(ranges),
    }


# ── 输出格式化 ──────────────────────────────────────────────────

def _format_text_report(path: str, result: dict, mesh_info: dict) -> str:
    score = result["score"]
    level = result["level"]
    b = result["breakdown"]
    g = b["geometry"]
    c = b["config"]
    ly = b.get("layers", {})
    objects = mesh_info.get("objects", [])
    mem = result.get("memory_risk", {})

    bar_len = 20
    filled = round(score / 20 * bar_len)
    bar = "█" * filled + "░" * (bar_len - filled)

    lines = [
        f"模型: {os.path.basename(path)}",
        "─" * 54,
        f"复杂度评分: {score}/20  [{bar}]",
        f"等级: {level} — {result['level_desc']}",
        "─" * 54,
        f"几何得分:   {g['score']:<5}  ({g['total_triangles']:,} 面片)",
    ]

    # Layer info
    est_layers = ly.get("estimated_layers", 0)
    if est_layers > 0:
        bb = mesh_info.get("bounding_box_mm", {})
        h_str = f"{bb['h']:.0f}mm" if bb and bb.get("h") else "?"
        lines.append(f"预估层数:   {est_layers} 层 (Z≈{h_str}) ×{ly.get('factor', 1.0):.2f}")
        lh = mesh_info.get("layer_height_mm")
        src = mesh_info.get("layer_height_source", "")
        ranged = "，含变层高 ranges" if mesh_info.get("layer_ranges_applied") else ""
        lines.append(f"估算层高:   {lh}mm ({src}{ranged})")
        tpl = mesh_info.get("tris_per_layer", 0)
        lines.append(f"面片/层密度: {tpl:,} 面片/层")

    if c["multiplier"] > 1.0:
        factors_str = ", ".join(f["label"] for f in c["factors"])
        lines.append(f"配置系数:   ×{c['multiplier']}  ({factors_str})")
    else:
        lines.append(f"配置系数:   ×{c['multiplier']}  (无额外开销)")

    # Memory risk
    if mem.get("risk") != "unknown":
        risk_icon = {"low": "✓", "medium": "△", "high": "▲", "critical": "✗"}.get(mem.get("risk"), "?")
        lines.append(f"导出内存风险: {risk_icon} {mem.get('risk')} (index={mem.get('index', 0):,})")

    lines.append("─" * 54)

    if len(objects) > 1:
        lines.append("对象明细:")
        max_name = max(len(o["name"]) for o in objects) if objects else 0
        for obj in objects:
            obj_score = score_geometry(obj["triangles"])
            obj_bar_len = 14
            obj_filled = round(obj_score / 20 * obj_bar_len)
            obj_bar = "█" * obj_filled + "░" * (obj_bar_len - obj_filled)
            lines.append(
                f"  {obj['name']:<{max_name}}  {obj['triangles']:>8,} △  [{obj_bar}] {obj_score:.1f}"
            )

    lines.append("─" * 54)
    time_map = {
        "trivial": "<5 秒",
        "normal": "10秒内",
        "moderate": "10–30秒",
        "long": "30–60秒",
        "extreme": "60秒+",
    }
    lines.append(f"预估耗时: {time_map.get(level, '未知')}")
    return "\n".join(lines)


def _format_json_report(path: str, result: dict, mesh_info: dict) -> str:
    geom = result["breakdown"]["geometry"]
    geom["total_vertices"] = mesh_info.get("total_vertices", 0)
    geom["object_count"] = mesh_info.get("object_count", 0)
    geom["shell_count"] = mesh_info.get("shell_count", 0)
    geom["bounding_box_mm"] = mesh_info.get("bounding_box_mm")
    geom["estimated_layers"] = mesh_info.get("estimated_layers", 0)
    # additive JSON fields：下游消费方（batch_benchmark.py）以 .get+默认值
    # 解析本 JSON——新增键安全，改名/删除键会破坏其解析
    geom["tris_per_layer"] = mesh_info.get("tris_per_layer", 0)
    geom["layer_height_mm"] = mesh_info.get("layer_height_mm")
    geom["layer_height_source"] = mesh_info.get("layer_height_source")
    geom["layer_ranges_applied"] = mesh_info.get("layer_ranges_applied", False)

    report = {
        "file": os.path.basename(path),
        "score": result["score"],
        "level": result["level"],
        "level_desc": result["level_desc"],
        "memory_risk": result.get("memory_risk", {}),
        "breakdown": {
            "geometry": geom,
            "layers": result["breakdown"].get("layers", {}),
            "config": result["breakdown"]["config"],
            "objects": mesh_info.get("objects", []),
        },
        "time_estimate": {
            "trivial": "<5s",
            "normal": "<10s",
            "moderate": "10-30s",
            "long": "30-60s",
            "extreme": "60s+",
        }.get(result["level"], "unknown"),
    }
    return json.dumps(report, ensure_ascii=False, indent=2)


# ── CLI ──────────────────────────────────────────────────────

def main():
    parser = argparse.ArgumentParser(description="3MF 模型切片复杂度评估工具")
    parser.add_argument("input", help="输入的 .3mf 文件路径")
    parser.add_argument("--json", action="store_true", help="以 JSON 格式输出")
    parser.add_argument(
        "-t", "--threshold", type=int, default=None,
        help="阈值模式：评分 >= 阈值时 exit code=1",
    )
    args = parser.parse_args()

    if not os.path.isfile(args.input):
        print(f"错误: 文件不存在: {args.input}", file=sys.stderr)
        sys.exit(2)

    with zipfile.ZipFile(args.input, "r") as zf:
        config = _parse_config(zf)
        # 层高从配置进、评分配置出：layer_height_mm 不是 score_config 的
        # 乘数因子，pop 出来避免混入配置字典
        lh_cfg = config.pop("layer_height_mm", None)
        layer_height = lh_cfg if lh_cfg is not None else DEFAULT_LAYER_HEIGHT_MM
        mesh_info = _collect_mesh_info(zf, layer_height_mm=layer_height)
        mesh_info["layer_height_source"] = (
            "project_settings.config" if lh_cfg is not None
            else f"default({DEFAULT_LAYER_HEIGHT_MM}mm)"
        )

    if mesh_info["total_triangles"] == 0:
        print("错误: 3MF 中没有找到可打印的 mesh 数据", file=sys.stderr)
        sys.exit(2)

    result = score_model(
        mesh_info["total_triangles"],
        config,
        estimated_layers=mesh_info.get("estimated_layers", 0),
        object_count=mesh_info.get("object_count", 1),
    )

    if args.threshold is not None:
        sys.exit(1 if result["score"] >= args.threshold else 0)

    if args.json:
        print(_format_json_report(args.input, result, mesh_info))
    else:
        print(_format_text_report(args.input, result, mesh_info))


if __name__ == "__main__":
    main()
