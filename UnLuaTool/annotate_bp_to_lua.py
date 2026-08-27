#!/usr/bin/env python3
"""
Lua 蓝图注释生成器 (annotate_bp_to_lua.py)

读取 FUnLuaBlueprintExportHelper 导出的 JSON 文件，
为对应的 Lua 文件生成 EmmyLua 格式的蓝图注释。

功能概要:
  1. 自动生成/更新 Lua 文件头部的 ---@class / ---@field 注释块
  2. 注释块使用 start/end 标记精准定位，支持增量更新
  3. @field 注释附带 replicated / push_model / Tooltip 额外信息
  4. LuaModule 为空或 DefinesGetModuleName 为 false 时，Lua 文件输出到 JSON 同目录
  5. Lua 文件不存在或缺少 UE4.Class 时，自动生成初始模板代码
  6. 多个蓝图绑定同一 Lua 时，按父类优先策略去重

JSON 数据结构 (由 FUnLuaBlueprintExportHelper 生成):
{
    "Blueprints": [
        {
			"Name": "BP_ChestPVE_Lift_Box_Base",
			"AssetPath": "/Game/Feature/ChestPVE/Blueprints/Interactives/Lift/BP_ChestPVE_Lift_Box_Base.BP_ChestPVE_Lift_Box_Base",
			"ClassName": "BP_ChestPVE_Lift_Box_Base_C",
			"ParentClass": "MoePlaceableActor",
			"LuaModule": "Feature.ChestPVE.Script.Logic.Interactive.Lift.BP_ChestPVE_Lift_Box_Base",
			"DefinesGetModuleName": true,
            "Properties": [
				{
					"Name": "LevelMask",
					"Type": "int32",
					"Category": "DS",
					"IsReplicated": true,
					"IsPushModelEnable": true,
					"Tooltip": "可以到达的楼层的 bit mask",
					"Editable": true,
					"BlueprintVisible": true,
					"BlueprintReadOnly": false,
					"IsDelegate": false
				}
            ],
            "Functions": [ { "Name": "xxx", "Parameters": [...], "ReturnType": "bool", ... } ],
            "Events": [ { "Name": "xxx", "EventType": "BlueprintImplementableEvent", ... } ],
            "Components": [ { "Name": "xxx", "Class": "UBoxComponent", ... } ]
        }
    ]
}

使用方式:
    # 预览模式
    python annotate_bp_to_lua.py --json export.json --dry-run

    # 实际写入
    python annotate_bp_to_lua.py --json export.json --real

    # 强制覆盖已有注释
    python annotate_bp_to_lua.py --json export.json --real --force

    # 只处理特定玩法目录
    python annotate_bp_to_lua.py --json export.json --real --content-dir ".../Feature/ChestPVE"

Changelog:
    2026-04-09  v2.0  新增 start/end 注释块标记; @field 附带 replicated/push_model/Tooltip;
                      LuaModule 为空回退到 JSON 同目录; 新建/无 UE4.Class 的 Lua 自动生成模板;
                      LUA_TEMPLATE 定义为顶部常量字符串方便修改。
"""

import json
import re
import sys
from pathlib import Path
from datetime import datetime
from typing import Dict, List, Any, Optional, Tuple

# ============================================================================
# 路径配置
# ============================================================================

# 通过向上查找 LetsGo.uproject 来定位项目根目录（避免符号链接导致的路径问题）
def _find_project_root():
    """向上遍历查找包含 LetsGo/LetsGo.uproject 的目录"""
    import os
    # 从多个起点尝试: __file__ 原始路径、resolve 后路径、当前工作目录
    starts = [Path(__file__).parent, Path(__file__).resolve().parent, Path(os.getcwd())]
    for start in starts:
        p = start
        for _ in range(10):
            if (p / "LetsGo" / "LetsGo.uproject").exists():
                return p
            p = p.parent
    raise RuntimeError("找不到项目根目录 (LetsGo/LetsGo.uproject)")

PROJECT_ROOT = _find_project_root()
CONTENT_DIR = PROJECT_ROOT / "LetsGo" / "Content"

# LuaModule 前缀 → Lua 文件根目录的映射
# UnLua 的 GetModuleName() 返回形如 "Feature.CHASE.Script.Modplay.xxx" 的路径，
# 对应磁盘上 LetsGo/Content/Feature/CHASE/Script/Modplay/xxx.lua
# 也有部分返回 "LetsGo.Script.xxx"，对应 LetsGo/Content/Script/xxx.lua
LUA_MODULE_ROOTS = {
    "Feature.": CONTENT_DIR / "Feature",
    "LetsGo.": CONTENT_DIR,
}


# ============================================================================
# C++ → Lua 类型映射
# ============================================================================

CPP_TO_LUA_TYPE = {
    # 基本类型
    "bool": "boolean",
    "int8": "int8",
    "int16": "int16",
    "int32": "int32",
    "int64": "int64",
    "uint8": "uint8",
    "uint16": "uint16",
    "uint32": "uint32",
    "uint64": "uint64",
    "float": "number",
    "double": "number",
    "FString": "string",
    "FName": "string",
    "FText": "string",
    # 容器
    "TArray": "table",
    "TMap": "table",
    "TSet": "table",
    # 数学
    "FVector": "FVector",
    "FRotator": "FRotator",
    "FTransform": "FTransform",
    "FVector2D": "FVector2D",
    "FLinearColor": "FLinearColor",
    "FColor": "FColor",
    # UE 框架类型
    "FPointerToUberGraphFrame": None,  # 内部类型，跳过
    "FTimerHandle": "FTimerHandle",
}


def map_cpp_type(cpp_type: str) -> Optional[str]:
    """将 C++ 类型字符串映射为 Lua/EmmyLua 类型"""
    if not cpp_type:
        return "any"

    cpp_type = cpp_type.strip()

    # 精确匹配
    if cpp_type in CPP_TO_LUA_TYPE:
        return CPP_TO_LUA_TYPE[cpp_type]

    # 指针类型 "UBoxComponent*" → "UBoxComponent"
    if cpp_type.endswith("*"):
        base = cpp_type[:-1].strip()
        return base if base else "UObject"

    # TArray<T>
    m = re.match(r"TArray<(.+)>", cpp_type)
    if m:
        inner = map_cpp_type(m.group(1))
        return f"{inner}[]" if inner else "table"

    # TSubclassOf<T>
    m = re.match(r"TSubclassOf<(.+)>", cpp_type)
    if m:
        return f"TSubclassOf<{m.group(1).strip()}>"

    # TSoftObjectPtr<T>, TSoftClassPtr<T>
    m = re.match(r"TSoft(?:Object|Class)Ptr<(.+)>", cpp_type)
    if m:
        return m.group(1).strip()

    # 枚举 (通常是单个标识符)
    if cpp_type.startswith("E") and cpp_type[1:2].isupper():
        return cpp_type  # 保留枚举名

    # F 开头的结构体
    if cpp_type.startswith("F") and cpp_type[1:2].isupper():
        return cpp_type

    # U/A 开头的 UObject 类
    if cpp_type.startswith(("U", "A")) and cpp_type[1:2].isupper():
        return cpp_type

    return cpp_type


# ============================================================================
# Lua 文件路径解析
# ============================================================================

def resolve_lua_path(lua_module: str) -> Optional[Path]:
    """
    根据 LuaModule 解析对应的 Lua 文件路径

    例如:
        "Feature.CHASE.Script.Modplay.Core.GameMode.Games.MCG.MCGFirewall"
        → LetsGo/Content/Feature/CHASE/Script/Modplay/Core/GameMode/Games/MCG/MCGFirewall.lua
    """
    if not lua_module:
        return None

    for prefix, root_dir in LUA_MODULE_ROOTS.items():
        if lua_module.startswith(prefix):
            relative = lua_module[len(prefix):]
            rel_path = relative.replace(".", "/") + ".lua"
            full_path = root_dir / rel_path
            return full_path

    # 如果没有匹配的前缀，尝试直接替换点号
    rel_path = lua_module.replace(".", "/") + ".lua"
    return CONTENT_DIR / rel_path


# ============================================================================
# 注释块标记 & Lua 模板
# ============================================================================

# 注释块首尾标记，用于在 Lua 文件中精准定位自动生成的注释区域
ANNOTATION_BLOCK_START = "------------------ gen-by-annotate_bp_to_lua.py start ----------------------"
ANNOTATION_BLOCK_END   = "------------------ gen-by-annotate_bp_to_lua.py end ----------------------"

# 旧版标记（兼容已有文件）
_LEGACY_ANNOTATION_MARKER_END = "-" * 80

# 新建 Lua 文件时的初始代码模板
# 占位符 {Name} 会被替换为蓝图名称（如 BP_ChestPVE_Lift_Base）
LUA_TEMPLATE = """\
---@class {Name} : {Name}_C
local {Name} = UE4.Class()
local TAG = "{Name}"

local function print_log(...)
    _MOE.Logger.Log(TAG, ...)
end

local function print_warn(...)
    _MOE.Logger.LogWarning(TAG, ...)
end

local function print_error(...)
    _MOE.Logger.LogError(TAG, ...)
end

-- C++ bind 时会调用 Initialize 方法，可以在这里做一些 Lua 侧的初始化工作。可以当成时构造函数来使用。
function {Name}:Initialize()
end

return {Name}
"""


def generate_annotation(bp: Dict[str, Any]) -> str:
    """
    从蓝图数据生成完整的 EmmyLua 注释（包含 start/end 标记）

    Args:
        bp: 单个蓝图的数据字典

    Returns:
        完整的注释字符串
    """
    name = bp.get("Name", "Unknown")
    class_name = bp.get("ClassName", f"{name}_C")
    parent_class = bp.get("ParentClass", "")
    asset_path = bp.get("AssetPath", "")
    lua_module = bp.get("LuaModule", "")

    properties = bp.get("Properties", [])
    functions = bp.get("Functions", [])
    events = bp.get("Events", [])
    components = bp.get("Components", [])

    lines = []

    # --- start 标记 ---
    lines.append(f"-- {ANNOTATION_BLOCK_START}")

    # --- @class 声明 ---
    if parent_class:
        lines.append(f"---@class {class_name} : {parent_class}")
    else:
        lines.append(f"---@class {class_name}")
    lines.append("---")

    # --- 基本信息 ---
    lines.append(f"--- [Blueprint] {name}")
    # 只取 AssetPath 中包名部分（去掉 .ClassName 后缀）
    display_path = asset_path.split(".")[0] if "." in asset_path else asset_path
    lines.append(f"--- Path: {display_path}")
    if lua_module:
        lines.append(f"--- LuaModule: {lua_module}")
    lines.append("---")

    # --- Properties (过滤掉内部属性，以及已在 Components 中出现的同名字段) ---
    component_names = {comp.get("Name", "") for comp in components}
    visible_props = [
        p for p in properties
        if p.get("Name") != "UberGraphFrame"
        and (p.get("BlueprintVisible") or p.get("Editable"))
        and p.get("Name", "") not in component_names
    ]
    if visible_props:
        lines.append("--- [Blueprint Properties]")
        for prop in visible_props:
            prop_name = prop.get("Name", "")
            prop_type_raw = prop.get("Type", "any")
            lua_type = map_cpp_type(prop_type_raw)
            if lua_type is None:
                continue  # 跳过内部类型

            # 构建 @ 后缀的额外信息
            extras = []

            category = prop.get("Category", "")
            if category:
                extras.append(f"[{category}]")

            is_readonly = prop.get("BlueprintReadOnly", False)
            if is_readonly:
                extras.append("(ReadOnly)")

            # replicated / push_model 标签
            is_replicated = prop.get("IsReplicated", False)
            is_push_model = prop.get("IsPushModelEnable", False)
            if is_replicated or is_push_model:
                rep_tags = []
                if is_replicated:
                    rep_tags.append("replicated")
                if is_push_model:
                    rep_tags.append("push_model")
                extras.append(f"[{'+'.join(rep_tags)}]")

            # Tooltip
            tooltip = prop.get("Tooltip", "").strip()
            if tooltip:
                extras.append(tooltip)

            suffix = " @ " + " ".join(extras) if extras else ""
            lines.append(f"---@field {prop_name} {lua_type}{suffix}")
        lines.append("---")

    # --- Components ---
    if components:
        lines.append("--- [Blueprint Components]")
        for comp in components:
            comp_name = comp.get("Name", "")
            comp_class = comp.get("Class", "UActorComponent")
            # 蓝图组件类名通常带 _C 后缀（如 BP_Xxx_C），去掉以保持简洁
            if comp_class.endswith("_C"):
                comp_class = comp_class[:-2]
            is_root = comp.get("IsRoot", False)
            root_mark = " (Root)" if is_root else ""
            lines.append(f"---@field {comp_name} {comp_class}{root_mark}")
        lines.append("---")

    # --- Events ---
    if events:
        lines.append("--- [Blueprint Events]")
        for evt in events:
            evt_name = evt.get("Name", "")
            evt_type = evt.get("EventType", "")
            params = evt.get("Parameters", [])

            param_names = [p.get("Name", "") for p in params]
            params_str = ", ".join(param_names)

            type_tag = ""
            if "NativeEvent" in evt_type:
                type_tag = "[Native] "
            elif "Delegate" in evt_type:
                type_tag = "[Delegate] "

            lines.append(f"---   {type_tag}{evt_name}({params_str})")
        lines.append("---")

    # --- Functions ---
    if functions:
        lines.append("--- [Blueprint Functions]")
        for func in functions:
            func_name = func.get("Name", "")
            is_pure = func.get("IsPure", False)
            is_static = func.get("IsStatic", False)
            return_type_raw = func.get("ReturnType", "")
            params = func.get("Parameters", [])

            # 参数
            param_strs = []
            for param in params:
                p_name = param.get("Name", "")
                p_type_raw = param.get("Type", "any")
                p_lua_type = map_cpp_type(p_type_raw) or "any"
                is_out = param.get("IsOutput", False)
                if is_out:
                    param_strs.append(f"&{p_name}: {p_lua_type}")
                else:
                    param_strs.append(f"{p_name}: {p_lua_type}")

            params_str = ", ".join(param_strs)

            # 返回值
            return_str = ""
            if return_type_raw:
                return_lua = map_cpp_type(return_type_raw) or "any"
                return_str = f": {return_lua}"

            # 标签
            tags = []
            if is_pure:
                tags.append("Pure")
            if is_static:
                tags.append("Static")
            tag_str = f"[{','.join(tags)}] " if tags else ""

            lines.append(f"---   {tag_str}{func_name}({params_str}){return_str}")

        lines.append("---")

    # --- end 标记 ---
    lines.append(f"-- {ANNOTATION_BLOCK_END}")

    return "\n".join(lines)


# ============================================================================
# Lua 文件更新
# ============================================================================

def has_existing_annotation(content: str) -> bool:
    """检查 Lua 文件是否已有蓝图注释（支持新旧两种标记格式）"""
    # 优先检测新标记
    if ANNOTATION_BLOCK_START in content:
        return True
    # 兼容旧标记
    markers = [
        "---@class ",
        "--- [Blueprint]",
        "--- [蓝图文档]",
        "--- 【蓝图文档】",
        "--- [Blueprint Documentation]",
    ]
    first_500 = content[:500]
    return any(m in first_500 for m in markers)


def remove_existing_annotation(content: str) -> str:
    """移除已有的蓝图注释块（优先用新标记精准定位，回退旧逻辑）"""
    lines = content.split("\n")

    # ── 策略 1: 新标记 start/end 精准定位 ──
    start_idx = None
    end_idx = None
    for i, line in enumerate(lines):
        stripped = line.strip()
        if ANNOTATION_BLOCK_START in stripped:
            start_idx = i
        elif ANNOTATION_BLOCK_END in stripped:
            end_idx = i
            break  # 只处理第一个注释块

    if start_idx is not None and end_idx is not None and end_idx >= start_idx:
        remaining = lines[:start_idx] + lines[end_idx + 1:]
        # 去除首部连续空行
        while remaining and not remaining[0].strip():
            remaining.pop(0)
        return "\n".join(remaining)

    # ── 策略 2: 旧格式兼容（从文件开头到 80 个 - 分隔线） ──
    block_end = -1
    separator = _LEGACY_ANNOTATION_MARKER_END

    for i, line in enumerate(lines):
        stripped = line.strip()
        if stripped == separator:
            block_end = i
        elif stripped and not stripped.startswith("---") and not stripped.startswith("--"):
            break  # 遇到非注释行即停止扫描

    if block_end >= 0:
        remaining = lines[block_end + 1:]
        while remaining and not remaining[0].strip():
            remaining.pop(0)
        return "\n".join(remaining)

    return content


def _generate_lua_template(bp_name: str) -> str:
    """使用 LUA_TEMPLATE 生成初始 Lua 代码（填充蓝图名称）"""
    return LUA_TEMPLATE.replace("{Name}", bp_name)


def update_lua_file(
    lua_path: Path,
    annotation: str,
    force: bool = False,
    dry_run: bool = True,
    bp_name: str = "",
) -> Tuple[str, str]:
    """
    更新 Lua 文件的注释

    Args:
        lua_path: Lua 文件路径
        annotation: 生成的注释字符串
        force: 强制覆盖已有注释
        dry_run: 预览模式
        bp_name: 蓝图名称（用于生成初始模板）

    Returns:
        (status, message) - status: "updated" | "skipped" | "created" | "error"
    """
    if not lua_path.exists():
        # ── 文件不存在: 创建新文件（注释 + 模板） ──
        template = _generate_lua_template(bp_name) if bp_name else ""
        new_content = annotation + "\n\n" + template

        if dry_run:
            return "created", f"[预览] 将创建: {lua_path.name}"

        try:
            lua_path.parent.mkdir(parents=True, exist_ok=True)
            with open(lua_path, "w", encoding="utf-8") as f:
                f.write(new_content)
            return "created", f"已创建: {lua_path.name}"
        except Exception as e:
            return "error", f"创建失败: {e}"

    # ── 文件已存在 ──
    try:
        with open(lua_path, "r", encoding="utf-8-sig") as f:
            content = f.read()
    except Exception as e:
        return "error", f"读取失败: {e}"

    # 双重保险：剥离可能残留的 BOM 字符
    if content.startswith("\ufeff"):
        content = content[1:]

    has_annotation = has_existing_annotation(content)

    if has_annotation and not force:
        return "skipped", f"已有注释 (使用 --force 覆盖): {lua_path.name}"

    if has_annotation:
        content = remove_existing_annotation(content)

    # 检查是否需要插入初始模板（文件存在但没有 UE4.Class 调用）
    need_template = bp_name and "UE4.Class" not in content
    if need_template:
        template = _generate_lua_template(bp_name)
        new_content = annotation + "\n\n" + template + content.lstrip("\n")
    else:
        new_content = annotation + "\n\n" + content.lstrip("\n")

    if dry_run:
        return "updated", f"[预览] 将更新: {lua_path.name}"

    try:
        with open(lua_path, "w", encoding="utf-8") as f:
            f.write(new_content)
        return "updated", f"已更新: {lua_path.name}"
    except Exception as e:
        return "error", f"写入失败: {e}"


# ============================================================================
# 批量处理
# ============================================================================

def _resolve_filter_prefixes(content_dir: str = None) -> Optional[List[str]]:
    """
    根据玩法 Content 目录路径，生成对应的 LuaModule 前缀列表。

    例如:
        "d:/UGit/LetsGoDevelop/LetsGo/Content/Feature/Chest"
        → ["Feature.Chest."]

        "d:/UGit/LetsGoDevelop/LetsGo/Content/Feature/Chest/Script/System"
        → ["Feature.Chest.Script.System."]

    Args:
        content_dir: 玩法目录的绝对路径

    Returns:
        LuaModule 前缀列表，或 None（不过滤）
    """
    if not content_dir:
        return None

    content_path = Path(content_dir).resolve()

    # 在路径中查找 "Content" 目录，提取其后的相对部分
    parts = content_path.parts
    content_idx = None
    for i, part in enumerate(parts):
        if part.lower() == "content":
            content_idx = i
            break

    if content_idx is None:
        # 也尝试从 CONTENT_DIR 开始做相对路径
        try:
            rel = content_path.relative_to(CONTENT_DIR)
            prefix = ".".join(rel.parts) + "."
            print(f"[INFO] 过滤前缀: {prefix}")
            return [prefix]
        except ValueError:
            print(f"[WARN] 无法从路径解析 LuaModule 前缀: {content_dir}")
            return None

    # Content 之后的部分组成 LuaModule 前缀
    after_content = parts[content_idx + 1:]
    if not after_content:
        return None  # 传入的就是 Content 目录本身，不过滤

    prefix = ".".join(after_content) + "."
    print(f"[INFO] 过滤前缀: {prefix}")
    return [prefix]


def _match_filter(lua_module: str, filter_prefixes: Optional[List[str]]) -> bool:
    """
    检查 LuaModule 是否匹配过滤前缀。
    使用精确前缀匹配，例如 "Feature.Chest." 不会匹配 "Feature.ChestPVE."
    """
    if filter_prefixes is None:
        return True
    return any(lua_module.startswith(p) for p in filter_prefixes)


def _deduplicate_by_parent_priority(
    blueprints: List[Dict[str, Any]],
    filter_prefixes: Optional[List[str]] = None,
) -> Dict[str, Dict[str, Any]]:
    """
    对绑定同一个 LuaModule 的多个蓝图进行去重，优先保留父类蓝图。

    策略：
    1. 按 LuaModule 分组
    2. 对每组蓝图，构建继承关系树
    3. 选择继承层级最浅的蓝图（即最接近根类的父类）
    4. 如果层级相同，选择属性/事件/函数信息最丰富的

    Args:
        blueprints: 全部蓝图列表
        filter_prefixes: LuaModule 前缀列表（精确前缀匹配）

    Returns:
        {LuaModule: 选中的蓝图} 字典
    """
    # 第一步：按 LuaModule 分组，同时应用过滤
    # 跳过 LuaModule 为空或 DefinesGetModuleName 为 false 的蓝图（它们会输出到 JSON 同目录）
    module_groups: Dict[str, List[Dict[str, Any]]] = {}
    for bp in blueprints:
        lua_module = bp.get("LuaModule", "")
        if not lua_module:
            continue
        if not bp.get("DefinesGetModuleName", True):
            continue
        if not _match_filter(lua_module, filter_prefixes):
            continue
        module_groups.setdefault(lua_module, []).append(bp)

    # 第二步：构建 ClassName → 蓝图 的索引，用于解析继承关系
    class_to_bp: Dict[str, Dict[str, Any]] = {}
    for bp in blueprints:
        class_name = bp.get("ClassName", "")
        if class_name:
            class_to_bp[class_name] = bp

    def _get_inheritance_depth(bp: Dict[str, Any]) -> int:
        """
        计算蓝图的继承深度（在本次导出数据中的深度）。
        深度越小，越接近根类（父类优先）。
        """
        depth = 0
        visited = set()
        current = bp
        while current:
            class_name = current.get("ClassName", "")
            if class_name in visited:
                break  # 防止循环
            visited.add(class_name)

            parent_class = current.get("ParentClass", "")
            if not parent_class:
                break

            # 尝试在导出数据中找到父类蓝图
            parent_bp = class_to_bp.get(parent_class)
            if parent_bp:
                depth += 1
                current = parent_bp
            else:
                break  # 父类不在导出数据中，说明到顶了

        return depth

    def _get_info_richness(bp: Dict[str, Any]) -> int:
        """计算蓝图信息丰富程度（属性+函数+事件+组件数量之和）"""
        return (
            len(bp.get("Properties", []))
            + len(bp.get("Functions", []))
            + len(bp.get("Events", []))
            + len(bp.get("Components", []))
        )

    # 第三步：为每个 LuaModule 选择最佳蓝图
    result: Dict[str, Dict[str, Any]] = {}
    dedup_count = 0

    for lua_module, group in module_groups.items():
        if len(group) == 1:
            result[lua_module] = group[0]
            continue

        # 多个蓝图绑定同一个 Lua：优先父类（继承深度最小的）
        # 继承深度相同时，优先信息最丰富的
        candidates = []
        for bp in group:
            depth = _get_inheritance_depth(bp)
            richness = _get_info_richness(bp)
            candidates.append((depth, -richness, bp))

        # 按 (depth ASC, -richness ASC) 排序 → 深度最浅、信息最丰富的排在最前
        candidates.sort(key=lambda x: (x[0], x[1]))
        selected = candidates[0][2]
        result[lua_module] = selected

        # 日志
        dedup_count += 1
        selected_name = selected.get("Name", "?")
        others = [bp.get("Name", "?") for bp in group if bp is not selected]
        print(f"  [去重] {lua_module}: 选择 {selected_name} (父类), 跳过子类: {', '.join(others)}")

    if dedup_count > 0:
        print(f"[INFO] 去重处理: {dedup_count} 个 LuaModule 有多个蓝图绑定，已按父类优先策略去重")

    return result


def process_all(
    json_path: Path,
    dry_run: bool = True,
    force: bool = False,
    content_dir: str = None,
) -> dict:
    """
    处理所有蓝图，为对应 Lua 文件生成注释

    策略: 当多个蓝图绑定同一个 Lua 文件时，优先使用父类蓝图的信息。
    LuaModule 为空或 DefinesGetModuleName 为 false 的蓝图输出到 JSON 同目录，文件名使用 Name。

    Args:
        json_path: FUnLuaBlueprintExportHelper 导出的 JSON 文件
        dry_run: 预览模式
        force: 强制覆盖已有注释
        content_dir: 玩法 Content 目录路径（精确前缀匹配，避免 Chest 匹配 ChestPVE）

    Returns:
        统计信息字典
    """
    # 加载 JSON
    with open(json_path, "r", encoding="utf-8") as f:
        data = json.load(f)

    blueprints = data.get("Blueprints", [])
    print(f"[INFO] 加载 {len(blueprints)} 个蓝图")

    # 解析过滤前缀
    filter_prefixes = _resolve_filter_prefixes(content_dir)

    # ★ 去重：多个蓝图绑定同一个 Lua 时，优先父类
    module_to_bp = _deduplicate_by_parent_priority(blueprints, filter_prefixes)
    print(f"[INFO] 去重后待处理: {len(module_to_bp)} 个 LuaModule")

    # 收集 LuaModule 为空 或 DefinesGetModuleName 为 false 的蓝图（--content-dir 启用时跳过）
    no_module_bps = [
        bp for bp in blueprints
        if not bp.get("LuaModule", "") or not bp.get("DefinesGetModuleName", True)
    ]
    if filter_prefixes is not None and no_module_bps:
        print(f"[WARN] --content-dir 已启用，跳过 {len(no_module_bps)} 个无 LuaModule / 无 GetModuleName 的蓝图")
        no_module_bps = []

    # 统计：有 LuaModule 且 DefinesGetModuleName 为 true，但被 filter 或去重跳过的数量
    has_module_count = len([
        bp for bp in blueprints
        if bp.get("LuaModule", "") and bp.get("DefinesGetModuleName", True)
    ])
    filtered_and_deduped = has_module_count - len(module_to_bp)

    stats = {
        "total": len(blueprints),
        "filtered_or_deduplicated": filtered_and_deduped,
        "to_process": len(module_to_bp) + len(no_module_bps),
        "updated": 0,
        "created": 0,
        "skipped_no_file": 0,
        "skipped_has_annotation": 0,
        "no_module": len(no_module_bps),
        "errors": 0,
    }

    # ── 处理有 LuaModule 的蓝图 ──
    total_items = len(module_to_bp) + len(no_module_bps)
    processed = 0

    for lua_module, bp in module_to_bp.items():
        processed += 1
        bp_name = bp.get("Name", "Unknown")

        # 解析 Lua 文件路径
        lua_path = resolve_lua_path(lua_module)
        if not lua_path:
            stats["skipped_no_file"] += 1
            continue

        # 生成注释
        annotation = generate_annotation(bp)

        # 更新文件
        status, message = update_lua_file(
            lua_path, annotation, force=force, dry_run=dry_run, bp_name=bp_name
        )

        if status == "updated":
            stats["updated"] += 1
        elif status == "created":
            stats["created"] += 1
        elif status == "skipped":
            stats["skipped_has_annotation"] += 1
        elif status == "error":
            stats["errors"] += 1
            print(f"  [ERROR] {message}")

        if processed % 100 == 0 or processed == total_items:
            print(f"  [进度] {processed}/{total_items}")

    # ── 处理无 LuaModule / 无 GetModuleName 的蓝图（输出到 JSON 同目录） ──
    for bp in no_module_bps:
        processed += 1
        bp_name = bp.get("Name", "Unknown")
        lua_path = json_path.parent / f"{bp_name}.lua"

        annotation = generate_annotation(bp)
        status, message = update_lua_file(
            lua_path, annotation, force=force, dry_run=dry_run, bp_name=bp_name
        )

        if status == "updated":
            stats["updated"] += 1
        elif status == "created":
            stats["created"] += 1
        elif status == "skipped":
            stats["skipped_has_annotation"] += 1
        elif status == "error":
            stats["errors"] += 1
            print(f"  [ERROR] {message}")

        reason = "无LuaModule" if not bp.get("LuaModule", "") else "无GetModuleName"
        print(f"  [{reason}] {bp_name} → {lua_path}")

        if processed % 100 == 0 or processed == total_items:
            print(f"  [进度] {processed}/{total_items}")

    # 打印统计
    print("\n" + "=" * 80)
    print("[统计]")
    print(f"  蓝图总数: {stats['total']}")
    print(f"  过滤/去重跳过: {stats['filtered_or_deduplicated']}")
    print(f"  实际处理: {stats['to_process']}")
    print(f"  已更新: {stats['updated']}")
    print(f"  已创建: {stats['created']}")
    print(f"  无LuaModule/无GetModuleName (输出到JSON同目录): {stats['no_module']}")
    print(f"  跳过 (文件不存在): {stats['skipped_no_file']}")
    print(f"  跳过 (已有注释): {stats['skipped_has_annotation']}")
    print(f"  错误: {stats['errors']}")
    print("=" * 80)

    return stats


def main():
    import argparse

    parser = argparse.ArgumentParser(
        description="为 Lua 文件生成蓝图注释 (基于 FUnLuaBlueprintExportHelper 导出的 JSON)",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
示例:
  # 预览
  python annotate.py --json export.json --dry-run

  # 实际写入
  python annotate.py --json export.json --real

  # 强制覆盖
  python annotate.py --json export.json --real --force

  # 只处理特定玩法目录（精确匹配，Chest 不会匹配 ChestPVE）
  python annotate.py --json export.json --real --content-dir "D:/UGit/LetsGoDevelop/LetsGo/Content/Feature/Chest"
""",
    )

    parser.add_argument("--json", required=True, help="FUnLuaBlueprintExportHelper 导出的 JSON 文件路径")

    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--dry-run", action="store_true", help="预览模式 (不修改文件)")
    mode.add_argument("--real", action="store_true", help="实际写入模式")

    parser.add_argument("--force", action="store_true", help="强制覆盖已有注释")
    parser.add_argument("--content-dir", help="玩法 Content 目录路径（精确前缀匹配，例如 .../Feature/Chest）")

    args = parser.parse_args()

    json_path = Path(args.json)
    if not json_path.exists():
        print(f"[ERROR] JSON 文件不存在: {json_path}")
        sys.exit(1)

    mode_str = "预览模式" if args.dry_run else "写入模式"
    force_str = " (强制覆盖)" if args.force else ""
    filter_str = f"\n过滤目录: {args.content_dir}" if args.content_dir else ""
    print("=" * 80)
    print(f"Lua Blueprint Annotator - {mode_str}{force_str}")
    print(f"数据源: {json_path}{filter_str}")
    print("=" * 80)

    stats = process_all(
        json_path=json_path,
        dry_run=args.dry_run,
        force=args.force,
        content_dir=args.content_dir,
    )

    if args.dry_run:
        print(f"\n[提示] 这是预览模式。使用 --real 实际写入文件。")

    sys.exit(0 if stats["errors"] == 0 else 1)


if __name__ == "__main__":
    main()
