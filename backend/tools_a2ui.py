"""
AIDEN x Google A2UI v0.9/v1.0 Engine (Express DSL Compiler, Validator & Builders).

Compiles token-efficient A2UI Express DSL (or legacy flat component arrays) into
declarative, catalog-allowlisted A2UI JSON surfaces for the native Direct2D HUD
(`a2ui_renderer.cpp`) and React renderer (`A2UISurface.tsx`).
Zero raw HTML/JS and zero `eval()` are ever executed; all components are validated
against `aiden.glass.v1`.
"""

import ast
import json
import re
import threading
import time
from typing import Any, Dict, List, Optional, Tuple

A2UI_VERSION = "v0.9"
A2UI_CATALOG_ID = "aiden.glass.v1"
MAX_NODES = 40
MAX_DEPTH = 7
MAX_ROW_CHILDREN = 4

_PENDING_LOCK = threading.Lock()
_PENDING_SURFACES: List[Dict[str, Any]] = []


def clear_pending_surfaces() -> None:
    """Clears any queued per-turn A2UI surfaces at the start of a new turn."""
    with _PENDING_LOCK:
        _PENDING_SURFACES.clear()


def enqueue_pending_surface(envelope: Dict[str, Any]) -> None:
    """Queues a validated A2UI surface to be auto-mounted on stream_end for this turn."""
    if not isinstance(envelope, dict):
        return
    with _PENDING_LOCK:
        # Cap to 2 surfaces per turn to keep the 466px pill crisp
        if len(_PENDING_SURFACES) >= 2:
            _PENDING_SURFACES.pop(0)
        _PENDING_SURFACES.append(envelope)


def pop_pending_surfaces() -> List[Dict[str, Any]]:
    """Pops and returns all validated A2UI surfaces queued during the current turn."""
    with _PENDING_LOCK:
        items = list(_PENDING_SURFACES)
        _PENDING_SURFACES.clear()
        return items

ALLOWED_CATALOG = frozenset(
    {
        "Card",
        "Column",
        "Row",
        "Text",
        "Badge",
        "Divider",
        "Button",
        "TextField",
        "CheckBox",
        "ChoiceChips",
        "Slider",
        "Tabs",
        "Metric",
        "Progress",
        "ListItem",
    }
)

_SURFACE_SEQ = 0


def _next_surface_id(prefix: str = "s_a2ui") -> str:
    global _SURFACE_SEQ
    _SURFACE_SEQ += 1
    clean_prefix = re.sub(r"[^a-zA-Z0-9_-]", "", prefix or "s_a2ui")[:24] or "s_a2ui"
    return f"{clean_prefix}_{int(time.time() * 1000) % 100000}_{_SURFACE_SEQ}"


def _sanitize_props(props: Any) -> Dict[str, Any]:
    """Keeps JSON-safe primitive/list/dict props and strips overly large values."""
    if not isinstance(props, dict):
        return {}
    out: Dict[str, Any] = {}
    for k, v in props.items():
        key = str(k)[:48]
        if key.lower() in ("dangerouslysetinnerhtml", "innerhtml", "onclick", "onerror", "script"):
            continue
        if isinstance(v, (bool, int, float)) or v is None:
            out[key] = v
        elif isinstance(v, str):
            out[key] = v[:1200]
        elif isinstance(v, list):
            clean_list = []
            for item in v[:20]:
                if isinstance(item, (str, int, float, bool)):
                    clean_list.append(item if not isinstance(item, str) else item[:240])
                elif isinstance(item, dict):
                    clean_list.append(_sanitize_props(item))
            out[key] = clean_list
        elif isinstance(v, dict):
            out[key] = _sanitize_props(v)
    return out


def _sanitize_data_model(data: Any) -> Dict[str, Any]:
    if not isinstance(data, dict):
        return {}
    out: Dict[str, Any] = {}
    for idx, (k, v) in enumerate(data.items()):
        if idx >= 60:
            break
        key = str(k)[:64]
        if isinstance(v, (bool, int, float)) or v is None:
            out[key] = v
        elif isinstance(v, str):
            out[key] = v[:1500]
        elif isinstance(v, list):
            out[key] = [
                x[:240] if isinstance(x, str) else x
                for x in v[:24]
                if isinstance(x, (str, int, float, bool))
            ]
        elif isinstance(v, dict):
            out[key] = _sanitize_data_model(v)
    return out


def _sanitize_computed(computed: Any) -> Dict[str, Dict[str, Any]]:
    """Sanitizes optional safe declarative formula bindings for reactive calculators/checklists."""
    if not isinstance(computed, dict):
        return {}
    out: Dict[str, Dict[str, Any]] = {}
    for idx, (k, spec) in enumerate(computed.items()):
        if idx >= 24:
            break
        key = str(k).lstrip("/")[:64]
        if not key:
            continue
        if isinstance(spec, str):
            out[key] = {"expr": spec[:200]}
        elif isinstance(spec, dict) and isinstance(spec.get("expr"), str):
            entry: Dict[str, Any] = {"expr": spec["expr"][:200]}
            if isinstance(spec.get("prefix"), str):
                entry["prefix"] = spec["prefix"][:16]
            if isinstance(spec.get("suffix"), str):
                entry["suffix"] = spec["suffix"][:24]
            if isinstance(spec.get("decimals"), int) and 0 <= spec["decimals"] <= 6:
                entry["decimals"] = spec["decimals"]
            out[key] = entry
    return out


def normalize_a2ui_payload(
    components: List[Dict[str, Any]],
    data_model: Optional[Dict[str, Any]] = None,
    computed: Optional[Dict[str, Any]] = None,
    surface_id: str = "",
    root_id: str = "root",
) -> Dict[str, Any]:
    """
    Validates & normalizes a raw component list into an A2UI v0.9 wire envelope
    governed by `aiden.glass.v1` catalog guardrails.
    """
    sid = surface_id.strip() if isinstance(surface_id, str) and surface_id.strip() else _next_surface_id()
    raw_list = components if isinstance(components, list) else []

    clean_components: List[Dict[str, Any]] = []
    seen_ids = set()
    dropped: List[str] = []

    for item in raw_list:
        if len(clean_components) >= MAX_NODES:
            break
        if not isinstance(item, dict):
            continue
        cid = str(item.get("id") or "").strip()[:64]
        comp_name = str(item.get("component") or "").strip()
        if not cid or cid in seen_ids:
            continue
        if comp_name not in ALLOWED_CATALOG:
            dropped.append(f"{comp_name}#{cid}")
            continue

        node: Dict[str, Any] = {
            "id": cid,
            "component": comp_name,
        }
        props = _sanitize_props(item.get("props"))
        if props:
            node["props"] = props

        children = item.get("children")
        if isinstance(children, list):
            clean_children = [str(c).strip()[:64] for c in children if isinstance(c, str) and c.strip()]
            if comp_name == "Row" and len(clean_children) > MAX_ROW_CHILDREN:
                # Keep all children valid (Row wraps cleanly in CSS), capped at 8 for pill safety
                clean_children = clean_children[:8]
            if clean_children:
                node["children"] = clean_children

        seen_ids.add(cid)
        clean_components.append(node)

    # Resolve rootId cleanly if caller omitted "root"
    resolved_root = str(root_id or "root").strip()
    if resolved_root not in seen_ids and clean_components:
        resolved_root = clean_components[0]["id"]

    # Prune references to dropped/non-existent children
    for node in clean_components:
        if "children" in node:
            node["children"] = [c for c in node["children"] if c in seen_ids]

    envelope: Dict[str, Any] = {
        "version": A2UI_VERSION,
        "createSurface": {
            "surfaceId": sid,
            "catalogId": A2UI_CATALOG_ID,
        },
        "updateDataModel": {
            "surfaceId": sid,
            "data": _sanitize_data_model(data_model),
        },
        "updateComponents": {
            "surfaceId": sid,
            "rootId": resolved_root,
            "components": clean_components,
        },
    }

    clean_computed = _sanitize_computed(computed)
    if clean_computed:
        envelope["computed"] = clean_computed

    if dropped:
        print(f"🛡️ [A2UI GUARDRAIL] Dropped disallowed component(s): {', '.join(dropped)}")

    return envelope


def serialize_a2ui_card_tag(envelope: Dict[str, Any]) -> str:
    """Serializes an A2UI envelope into a collision-safe `::a2ui-card[...]::` embed tag."""
    raw_json = json.dumps(envelope, ensure_ascii=False, separators=(",", ":"))
    # Prevent accidental early match if any string value literally contains `]::`
    safe_json = raw_json.replace("]::", r"\u005d::")
    return f"::a2ui-card[{safe_json}]::"


_EXPRESS_ALIASES: Dict[str, str] = {
    "card": "Card",
    "column": "Column",
    "vstack": "Column",
    "row": "Row",
    "hstack": "Row",
    "text": "Text",
    "badge": "Badge",
    "divider": "Divider",
    "button": "Button",
    "textfield": "TextField",
    "input": "TextField",
    "checkbox": "CheckBox",
    "choicechips": "ChoiceChips",
    "chips": "ChoiceChips",
    "slider": "Slider",
    "tabs": "Tabs",
    "metric": "Metric",
    "progress": "Progress",
    "listitem": "ListItem",
}

_NODE_REF_KEY = "__a2ui_node_id__"
_TAB_SPEC_KEY = "__a2ui_tab__"


def _strip_express_wrapper(raw: str) -> str:
    """Strips optional markdown code fences or <a2ui>...</a2ui> tags."""
    s = (raw or "").strip()
    if s.startswith("```"):
        s = re.sub(r"^```[a-zA-Z0-9_-]*\s*\n?", "", s)
        s = re.sub(r"\n?```\s*$", "", s).strip()
    m = re.match(r"^<a2ui(?:[-_]express)?>([\s\S]*)</a2ui(?:[-_]express)?>$", s, flags=re.IGNORECASE)
    if m:
        s = m.group(1).strip()
    return s


def _normalize_bind(val: Any) -> str:
    s = str(val or "").strip()
    if s and not s.startswith("/"):
        s = "/" + s
    return s


def _is_node_ref(val: Any) -> bool:
    return isinstance(val, dict) and _NODE_REF_KEY in val


def _is_tab_spec(val: Any) -> bool:
    return isinstance(val, dict) and _TAB_SPEC_KEY in val


def compile_a2ui_express(express: str) -> Tuple[List[Dict[str, Any]], str]:
    """
    Safely compiles a compact A2UI Express DSL string into a flat adjacency list of
    `aiden.glass.v1` component dicts and a resolved root_id.

    Uses Python's `ast.parse` strictly as a static syntax parser (zero `eval`/`exec`).
    Supports both nested tree calls:
        Card(Row(Text("Title", "title"), Badge("Ready", "emerald"), spread=true), ...)
    and multi-line variable assignments:
        t1 = Column(Metric("Price", "$99"))
        root = Card(Tabs("/tab", [("a", "Option A", t1)]))
    as well as inline `Tab(id, label, *children)` sugar inside `Tabs(...)`.
    """
    code = _strip_express_wrapper(express)
    if not code:
        raise ValueError("Empty A2UI Express string.")
    if len(code) > 12000:
        raise ValueError("A2UI Express payload exceeds 12,000 char safety limit.")

    try:
        tree = ast.parse(code, mode="exec")
    except SyntaxError as exc:
        raise ValueError(f"Syntax error at line {exc.lineno}: {exc.msg}") from exc

    components: List[Dict[str, Any]] = []
    used_ids: set = set()
    seq = [0]

    def alloc_id(preferred: Optional[str] = None) -> str:
        if preferred:
            clean = re.sub(r"[^a-zA-Z0-9_-]", "", preferred)[:48]
            if clean and clean not in used_ids:
                used_ids.add(clean)
                return clean
        while True:
            cid = f"n{seq[0]}"
            seq[0] += 1
            if cid not in used_ids:
                used_ids.add(cid)
                return cid

    def eval_expr(node: ast.AST, env: Dict[str, Any], depth: int, preferred_id: Optional[str] = None) -> Any:
        if depth > MAX_DEPTH + 4:
            raise ValueError(f"Nesting exceeds max depth ({MAX_DEPTH}).")

        if isinstance(node, ast.Constant):
            return node.value

        if isinstance(node, ast.UnaryOp) and isinstance(node.op, (ast.USub, ast.UAdd)):
            inner = eval_expr(node.operand, env, depth + 1)
            if isinstance(inner, (int, float)):
                return -inner if isinstance(node.op, ast.USub) else +inner
            raise ValueError("Unary +/- is only valid on numbers.")

        if isinstance(node, ast.Name):
            low = node.id.lower()
            if low == "true":
                return True
            if low == "false":
                return False
            if low in ("null", "none"):
                return None
            if node.id in env:
                return env[node.id]
            raise ValueError(f"Unknown identifier '{node.id}' (quote strings and /paths).")

        if isinstance(node, (ast.List, ast.Tuple)):
            return [eval_expr(el, env, depth + 1) for el in node.elts]

        if isinstance(node, ast.Dict):
            out: Dict[str, Any] = {}
            for k_node, v_node in zip(node.keys, node.values):
                if k_node is None:
                    continue
                k_val = eval_expr(k_node, env, depth + 1)
                out[str(k_val)] = eval_expr(v_node, env, depth + 1)
            return out

        if isinstance(node, ast.Call):
            return compile_call(node, env, depth + 1, preferred_id=preferred_id)

        raise ValueError(f"Unsupported expression node '{type(node).__name__}'.")

    def compile_call(call: ast.Call, env: Dict[str, Any], depth: int, preferred_id: Optional[str] = None) -> Any:
        if not isinstance(call.func, ast.Name):
            raise ValueError("Only direct component calls like Card(...), Text(...) are allowed.")

        raw_name = call.func.id
        low_name = raw_name.lower()

        # Inline Tab(id, label, *children) helper for ergonomic Tabs(...)
        if low_name == "tab":
            args = [eval_expr(a, env, depth + 1) for a in call.args]
            kwargs = {kw.arg: eval_expr(kw.value, env, depth + 1) for kw in call.keywords if kw.arg}
            tab_id = str(kwargs.get("id") or (args[0] if len(args) >= 1 and not _is_node_ref(args[0]) else f"t{len(components)}"))
            tab_lbl = str(kwargs.get("label") or (args[1] if len(args) >= 2 and not _is_node_ref(args[1]) else tab_id))
            child_refs: List[str] = []
            for a in args[2:]:
                if _is_node_ref(a):
                    child_refs.append(a[_NODE_REF_KEY])
                elif isinstance(a, list):
                    for sub in a:
                        if _is_node_ref(sub):
                            child_refs.append(sub[_NODE_REF_KEY])
            if "child" in kwargs and _is_node_ref(kwargs["child"]):
                child_refs.append(kwargs["child"][_NODE_REF_KEY])
            if "childId" in kwargs and isinstance(kwargs["childId"], str):
                child_id = kwargs["childId"]
            elif len(child_refs) == 1:
                child_id = child_refs[0]
            elif len(child_refs) > 1:
                col_id = alloc_id()
                components.append({"id": col_id, "component": "Column", "props": {"gap": 8}, "children": child_refs})
                child_id = col_id
            else:
                child_id = ""
            return {_TAB_SPEC_KEY: {"id": tab_id, "label": tab_lbl, "childId": child_id}}

        comp_name = raw_name if raw_name in ALLOWED_CATALOG else _EXPRESS_ALIASES.get(low_name)
        if not comp_name:
            raise ValueError(
                f"Unknown component '{raw_name}'. Allowed: {', '.join(sorted(ALLOWED_CATALOG))}."
            )

        if len(components) >= MAX_NODES:
            raise ValueError(f"Component limit exceeded (max {MAX_NODES} nodes).")

        # Allocate node ID early so container stays in clean order, then append after children
        explicit_id = None
        eval_kwargs: Dict[str, Any] = {}
        for kw in call.keywords:
            if not kw.arg:
                continue
            val = eval_expr(kw.value, env, depth + 1)
            if kw.arg == "id" and isinstance(val, str):
                explicit_id = val
            else:
                eval_kwargs[kw.arg] = val

        node_id = alloc_id(explicit_id or preferred_id)
        eval_args = [eval_expr(a, env, depth + 1) for a in call.args]

        props: Dict[str, Any] = {}
        children: List[str] = []

        if comp_name in ("Card", "Column", "Row"):
            for a in eval_args:
                if _is_node_ref(a):
                    children.append(a[_NODE_REF_KEY])
                elif isinstance(a, list):
                    for sub in a:
                        if _is_node_ref(sub):
                            children.append(sub[_NODE_REF_KEY])
            props.update(eval_kwargs)

        elif comp_name == "Text":
            if len(eval_args) >= 1:
                props["text"] = eval_args[0]
            if len(eval_args) >= 2:
                props["variant"] = eval_args[1]
            props.update(eval_kwargs)

        elif comp_name == "Badge":
            if len(eval_args) >= 1:
                props["text"] = eval_args[0]
            if len(eval_args) >= 2:
                props["tone"] = eval_args[1]
            props.update(eval_kwargs)

        elif comp_name == "Divider":
            props.update(eval_kwargs)

        elif comp_name == "Button":
            if len(eval_args) >= 1:
                props["label"] = eval_args[0]
            if len(eval_args) >= 2:
                props["variant"] = eval_args[1]
            if len(eval_args) >= 3:
                props["actionId"] = eval_args[2]
            props.update(eval_kwargs)

        elif comp_name == "TextField":
            if len(eval_args) >= 1:
                if isinstance(eval_args[0], str) and eval_args[0].startswith("/"):
                    props["bind"] = eval_args[0]
                    if len(eval_args) >= 2:
                        props["placeholder"] = eval_args[1]
                else:
                    props["label"] = eval_args[0]
                    if len(eval_args) >= 2:
                        props["bind"] = eval_args[1]
                    if len(eval_args) >= 3:
                        props["placeholder"] = eval_args[2]
            props.update(eval_kwargs)

        elif comp_name == "CheckBox":
            if len(eval_args) >= 1:
                props["label"] = eval_args[0]
            if len(eval_args) >= 2:
                props["bind"] = eval_args[1]
            if len(eval_args) >= 3:
                props["strikeOnCheck"] = bool(eval_args[2])
            if "strike" in eval_kwargs and "strikeOnCheck" not in eval_kwargs:
                eval_kwargs["strikeOnCheck"] = bool(eval_kwargs.pop("strike"))
            props.update(eval_kwargs)

        elif comp_name == "ChoiceChips":
            if len(eval_args) >= 1:
                if isinstance(eval_args[0], str) and eval_args[0].startswith("/"):
                    props["bind"] = eval_args[0]
                    if len(eval_args) >= 2:
                        props["options"] = eval_args[1]
                else:
                    props["label"] = eval_args[0]
                    if len(eval_args) >= 2:
                        props["bind"] = eval_args[1]
                    if len(eval_args) >= 3:
                        props["options"] = eval_args[2]
            props.update(eval_kwargs)
            if isinstance(props.get("options"), list):
                norm_opts = []
                for opt in props["options"]:
                    if isinstance(opt, list) and len(opt) >= 2:
                        norm_opts.append({"value": str(opt[0]), "label": str(opt[1])})
                    else:
                        norm_opts.append(opt)
                props["options"] = norm_opts

        elif comp_name == "Slider":
            if len(eval_args) >= 1:
                props["label"] = eval_args[0]
            if len(eval_args) >= 2:
                props["bind"] = eval_args[1]
            if len(eval_args) >= 3:
                props["min"] = eval_args[2]
            if len(eval_args) >= 4:
                props["max"] = eval_args[3]
            if len(eval_args) >= 5:
                props["step"] = eval_args[4]
            props.update(eval_kwargs)

        elif comp_name == "Metric":
            if len(eval_args) >= 1:
                props["label"] = eval_args[0]
            if len(eval_args) >= 2:
                props["value"] = eval_args[1]
            if len(eval_args) >= 3:
                props["sub"] = eval_args[2]
            props.update(eval_kwargs)

        elif comp_name == "Progress":
            if len(eval_args) == 1:
                props["value"] = eval_args[0]
            elif len(eval_args) >= 2:
                first = eval_args[0]
                is_val_first = isinstance(first, (int, float, dict)) or (
                    isinstance(first, str) and ("{{" in first or first.startswith("/"))
                )
                if is_val_first and len(eval_args) == 2:
                    props["value"] = first
                    props["tone"] = eval_args[1]
                else:
                    props["label"] = first
                    props["value"] = eval_args[1]
                    if len(eval_args) >= 3:
                        props["tone"] = eval_args[2]
            props.update(eval_kwargs)

        elif comp_name == "ListItem":
            if len(eval_args) >= 1:
                props["left"] = eval_args[0]
            if len(eval_args) >= 2:
                props["right"] = eval_args[1]
            if len(eval_args) >= 3:
                props["tone"] = eval_args[2]
            props.update(eval_kwargs)

        elif comp_name == "Tabs":
            tab_entries: List[Dict[str, str]] = []
            arg_idx = 0
            if eval_args and isinstance(eval_args[0], str):
                props["bind"] = eval_args[0]
                arg_idx = 1

            raw_tabs: List[Any] = []
            for a in eval_args[arg_idx:]:
                if _is_tab_spec(a):
                    raw_tabs.append(a[_TAB_SPEC_KEY])
                elif isinstance(a, list):
                    raw_tabs.extend(a)
            if isinstance(eval_kwargs.get("tabs"), list):
                raw_tabs.extend(eval_kwargs.pop("tabs"))

            for item in raw_tabs:
                if _is_tab_spec(item):
                    tab_entries.append(item[_TAB_SPEC_KEY])
                elif isinstance(item, dict):
                    cid_val = item.get("childId") or item.get("child") or ""
                    if _is_node_ref(cid_val):
                        cid_val = cid_val[_NODE_REF_KEY]
                    tab_entries.append({
                        "id": str(item.get("id") or f"t{len(tab_entries)}"),
                        "label": str(item.get("label") or item.get("id") or f"Tab {len(tab_entries) + 1}"),
                        "childId": str(cid_val),
                    })
                elif isinstance(item, list) and len(item) >= 3:
                    cid_val = item[2][_NODE_REF_KEY] if _is_node_ref(item[2]) else str(item[2])
                    tab_entries.append({
                        "id": str(item[0]),
                        "label": str(item[1]),
                        "childId": cid_val,
                    })

            props["tabs"] = tab_entries
            props.update(eval_kwargs)

        # Normalize bind path to leading '/' for cross-renderer consistency
        if "bind" in props and isinstance(props["bind"], str):
            props["bind"] = _normalize_bind(props["bind"])

        node_dict: Dict[str, Any] = {"id": node_id, "component": comp_name}
        if props:
            node_dict["props"] = props
        if children:
            node_dict["children"] = children
        components.append(node_dict)
        return {_NODE_REF_KEY: node_id}

    env: Dict[str, Any] = {}
    last_node_id: Optional[str] = None
    explicit_root_id: Optional[str] = None

    for idx, stmt in enumerate(tree.body):
        is_last = idx == len(tree.body) - 1
        if isinstance(stmt, ast.Assign) and len(stmt.targets) == 1 and isinstance(stmt.targets[0], ast.Name):
            var_name = stmt.targets[0].id
            val = eval_expr(stmt.value, env, 0, preferred_id=var_name)
            env[var_name] = val
            if _is_node_ref(val):
                last_node_id = val[_NODE_REF_KEY]
                if var_name == "root":
                    explicit_root_id = last_node_id
        elif isinstance(stmt, ast.Expr):
            pref = "root" if (is_last and "root" not in used_ids) else None
            val = eval_expr(stmt.value, env, 0, preferred_id=pref)
            if _is_node_ref(val):
                last_node_id = val[_NODE_REF_KEY]
        else:
            raise ValueError(f"Unsupported top-level statement '{type(stmt).__name__}'.")

    resolved_root = explicit_root_id or last_node_id or (components[-1]["id"] if components else "root")
    # Put root first for clean readability
    components.sort(key=lambda c: 0 if c["id"] == resolved_root else 1)
    return components, resolved_root


def render_a2ui_surface(
    express: str = "",
    components: Optional[List[Dict[str, Any]]] = None,
    data_model: Optional[Dict[str, Any]] = None,
    computed: Optional[Dict[str, Any]] = None,
    surface_id: str = "",
    root_id: str = "root",
) -> str:
    """
    Core Tool: Compiles A2UI Express DSL (preferred, 3-4x fewer tokens) or validates
    legacy flat `components` JSON into a declarative A2UI surface queued automatically
    directly below AIDEN's short intro sentence.
    """
    resolved_components: List[Dict[str, Any]] = []
    resolved_root = root_id

    if isinstance(express, str) and express.strip():
        try:
            resolved_components, resolved_root = compile_a2ui_express(express)
            print(
                f"⚡ [A2UI EXPRESS] Compiled {len(resolved_components)} nodes "
                f"from {len(express)} chars (~{max(1, len(express) // 4)} tok)"
            )
        except ValueError as err:
            return (
                f"Error compiling A2UI Express DSL: {err}\n"
                "Fix the syntax and retry `render_a2ui_surface`. Example: "
                "Card(Row(Text('Title', 'title'), Badge('Ready', 'emerald'), spread=true), "
                "CheckBox('Item 1', '/c1', true))"
            )
    elif isinstance(components, list) and components:
        resolved_components = components
    else:
        return (
            "Error: Provide `express` (preferred compact DSL string) or `components` array. "
            f"Allowed components: {', '.join(sorted(ALLOWED_CATALOG))}."
        )

    envelope = normalize_a2ui_payload(
        components=resolved_components,
        data_model=data_model,
        computed=computed,
        surface_id=surface_id,
        root_id=resolved_root,
    )
    comps = envelope["updateComponents"]["components"]
    if not comps:
        return (
            "Error: No valid components from catalog `aiden.glass.v1` were provided. "
            f"Allowed components: {', '.join(sorted(ALLOWED_CATALOG))}."
        )

    enqueue_pending_surface(envelope)
    sid = envelope["createSurface"]["surfaceId"]
    return (
        f"[A2UI SURFACE QUEUED AUTOMATICALLY - {sid} ({len(comps)} nodes)]\n"
        "The interactive glass card is already validated and queued to render automatically directly below your message.\n"
        "Do NOT write any JSON, code blocks, or `::a2ui-card` tags in your reply — just reply with ONE short, "
        "natural conversational sentence introducing the card!"
    )


def build_antigravity_plan_a2ui_tag(job: Dict[str, Any]) -> str:
    """
    Deterministic Python builder for the Antigravity 2-Stage Plan Gate A2UI card.
    Displays Stage 1 read-only discovery findings + Stage 2 action plan, an inline
    optional adjustments field (Adjust & Run in one shot), and Approve & Run / Cancel.
    """
    job_id = str(job.get("job_id") or "agy-1")
    plan = job.get("plan") or {}
    summary = str(plan.get("summary") or "Execution plan prepared.").strip()
    findings = [str(f).strip() for f in (plan.get("findings") or []) if str(f).strip()][:4]
    steps = [str(s).strip() for s in (plan.get("steps") or []) if str(s).strip()][:5]
    paths = [str(p).strip() for p in (plan.get("paths_affected") or []) if str(p).strip()][:4]
    risks = str(plan.get("serious_harm_or_risks") or "").strip()
    risk_level = str(plan.get("risk_level") or "low").strip().lower()

    risk_tone = "rose" if risk_level == "high" else ("amber" if risk_level == "medium" else "emerald")
    risk_badge = f"{risk_level.upper()} RISK"

    root_children: List[str] = ["hdr", "summary"]
    components: List[Dict[str, Any]] = [
        {"id": "root", "component": "Card", "children": root_children},
        {"id": "hdr", "component": "Row", "props": {"spread": True, "gap": 8}, "children": ["title", "status_badge"]},
        {
            "id": "title",
            "component": "Text",
            "props": {
                "text": f"Antigravity Plan · {max(1, len(steps))} Step{'s' if len(steps) != 1 else ''}",
                "variant": "title",
            },
        },
        {
            "id": "status_badge",
            "component": "Badge",
            "props": {"text": {"path": "/statusLabel"}, "tone": {"path": "/statusTone"}},
        },
        {"id": "summary", "component": "Text", "props": {"text": summary[:320], "variant": "subtitle"}},
    ]

    if findings:
        root_children.append("div_findings")
        components.append({"id": "div_findings", "component": "Divider"})
        finding_ids: List[str] = ["findings_hdr"]
        components.append(
            {
                "id": "findings_hdr",
                "component": "Text",
                "props": {"text": "Key Findings", "variant": "caption"},
            }
        )
        for idx, finding in enumerate(findings):
            fid = f"finding_{idx}"
            finding_ids.append(fid)
            components.append(
                {
                    "id": fid,
                    "component": "Text",
                    "props": {"text": f"• {finding[:200]}", "variant": "body"},
                }
            )
        root_children.append("findings_col")
        components.append({"id": "findings_col", "component": "Column", "props": {"gap": 4}, "children": finding_ids})

    if steps:
        root_children.append("div_steps")
        components.append({"id": "div_steps", "component": "Divider"})
        step_ids: List[str] = []
        for idx, step in enumerate(steps):
            sid = f"step_{idx}"
            step_ids.append(sid)
            components.append(
                {
                    "id": sid,
                    "component": "Text",
                    "props": {"text": f"{idx + 1}. {step[:180]}", "variant": "body"},
                }
            )
        root_children.append("steps_col")
        components.append({"id": "steps_col", "component": "Column", "props": {"gap": 4}, "children": step_ids})

    if paths:
        root_children.append("div_paths")
        components.append({"id": "div_paths", "component": "Divider"})
        path_ids: List[str] = []
        for idx, p in enumerate(paths):
            pid = f"path_{idx}"
            path_ids.append(pid)
            short_p = p.replace("\\", "/")
            if len(short_p) > 46:
                short_p = "..." + short_p[-43:]
            components.append(
                {
                    "id": pid,
                    "component": "ListItem",
                    "props": {"left": short_p, "right": "Scope", "tone": "sky"},
                }
            )
        root_children.append("paths_col")
        components.append({"id": "paths_col", "component": "Column", "props": {"gap": 5}, "children": path_ids})

    if risks and risks.lower() not in ("none", "none stated", "no serious risks"):
        root_children.append("risk_row")
        components.append(
            {
                "id": "risk_row",
                "component": "Row",
                "props": {"gap": 7},
                "children": ["risk_chip", "risk_note"],
            }
        )
        components.append({"id": "risk_chip", "component": "Badge", "props": {"text": risk_badge, "tone": risk_tone}})
        components.append({"id": "risk_note", "component": "Text", "props": {"text": risks[:200], "variant": "caption"}})

    root_children.extend(["div_actions", "steer_input", "actions"])
    components.extend(
        [
            {"id": "div_actions", "component": "Divider"},
            {
                "id": "steer_input",
                "component": "TextField",
                "props": {
                    "bind": "/instructions",
                    "placeholder": "Optional adjustments before running (revises & runs in 1 step)...",
                    "disableWhen": "/locked",
                },
            },
            {
                "id": "actions",
                "component": "Row",
                "props": {"gap": 8, "stretch": True},
                "children": ["btn_approve", "btn_cancel"],
            },
            {
                "id": "btn_approve",
                "component": "Button",
                "props": {
                    "label": "Approve & Run",
                    "variant": "emerald",
                    "actionId": "agy_approve_plan",
                    "disableWhen": "/locked",
                    "lockOnClick": True,
                    "resolvedLabel": "✓ Approved · Launching",
                    "resolvedTone": "emerald",
                },
            },
            {
                "id": "btn_cancel",
                "component": "Button",
                "props": {
                    "label": "Cancel",
                    "variant": "danger",
                    "actionId": "agy_cancel_plan",
                    "disableWhen": "/locked",
                    "lockOnClick": True,
                    "resolvedLabel": "Cancelled",
                    "resolvedTone": "rose",
                },
            },
        ]
    )

    envelope = normalize_a2ui_payload(
        components=components,
        data_model={
            "job_id": job_id,
            "task": str(job.get("task") or "")[:200],
            "instructions": "",
            "statusLabel": "Awaiting Approval",
            "statusTone": risk_tone if risk_level == "high" else "amber",
            "locked": False,
        },
        surface_id=f"s_agy_plan_{job_id}",
        root_id="root",
    )
    enqueue_pending_surface(envelope)
    return serialize_a2ui_card_tag(envelope)


A2UI_TOOLS = {
    "render_a2ui_surface": render_a2ui_surface,
}
