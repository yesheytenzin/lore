#!/usr/bin/env python3
"""Deterministic inventory of width/arity-suffixed public stdlib APIs.

Scans `stdlib/*.lore` for `pub fn` declarations whose names carry a concrete
type-width/type token (`_i32`, `_u64`, `_f64`, `_bool`, ...) or a trailing
fixed-arity digit (`concat3`, `format_row1`, `array2`, ...). Every match must
be either:

  * a `@deprecated` compatibility wrapper with a recorded migration path, or
  * an active API matched by a reviewed justification family below.

The script fails loudly on an unclassified match. It can emit deterministic
JSON and update/check the generated table embedded in `docs/stdlib.md`.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
STDLIB = ROOT / "stdlib"
DOC = ROOT / "docs" / "stdlib.md"
BEGIN_MARKER = "<!-- BEGIN stdlib-api-inventory -->"
END_MARKER = "<!-- END stdlib-api-inventory -->"

WIDTH_RE = re.compile(
    r"(?:^|_)(i8|i16|i32|i64|u8|u16|u32|u64|usize|isize|f32|f64|"
    r"str|bytes|bool)(?:_|$)"
)
ARITY_RE = re.compile(r"^[a-z][a-z0-9_]*[a-z]([1-9])$")
DEPRECATED_RE = re.compile(
    r"^\s*@deprecated(?:\((?P<replacement>[A-Za-z0-9_]+)\))?\s*$"
)
FN_RE = re.compile(r"^\s*pub fn (?P<name>[A-Za-z0-9_]+)\b")

# Migration paths for deprecated wrappers whose call shape changes (and so
# cannot use a name-only `@deprecated(REPLACEMENT)` rewrite).
MIGRATIONS = {
    "format.concat3": "`format::concat_slice` with a local `str[3]` and count `3`",
    "csv.format_row1": "`csv::format_row` with a local `str[1]` and count `1`",
    "csv.format_row2": "`csv::format_row` with a local `str[2]` and count `2`",
    "csv.format_row3": "`csv::format_row` with a local `str[3]` and count `3`",
    "json.array1": "`json::array_values` with a local `str[1]` and count `1`",
    "json.array2": "`json::array_values` with a local `str[2]` and count `2`",
    "json.array3": "`json::array_values` with a local `str[3]` and count `3`",
    "json.object1": "`json::object_entries` with local `str[1]` key/value arrays and count `1`",
    "json.object2": "`json::object_entries` with local `str[2]` key/value arrays and count `2`",
    "toml.inline_table1": "`toml::inline_table_entries` with local `str[1]` key/value arrays and count `1`",
    "toml.inline_table2": "`toml::inline_table_entries` with local `str[2]` key/value arrays and count `2`",
}

# Reviewed justification families, checked in order. Each entry is
# (module or '*', name regex, category, justification).
RULES: list[tuple[str, str, str, str]] = [
    (
        "collections",
        r"^(sum|min|max|contains|count|index_of|reverse)_(i32|i64)_(4|8)$",
        "fixed-array-kernel",
        "Fixed-array kernel over a concrete element type and length; array "
        "lengths are distinct types and slice views carry no length query, so "
        "element width and arity stay explicit.",
    ),
    (
        "collections",
        r"^(vec_i32|vec_i64|vec_u32|map_i32|map_string|set_i32)_",
        "legacy-fixed-container",
        "Monomorphic fixed-capacity compatibility container API; generic "
        "`HeapVec[T]`/`HeapMap[K,V]`/`HeapSet[T]`/`Arena[T]` are canonical. "
        "Wrappers stay accepted until callers migrate.",
    ),
    (
        "collections",
        r"^(heap_|arena_i32_)",
        "legacy-heap-container",
        "Monomorphic heap/arena compatibility wrapper; the canonical generic "
        "heap container APIs (`HeapVec[T]`/`HeapMap[K,V]`/`HeapSet[T]`/"
        "`Arena[T]`) exist. Retained for existing callers and typed chunk "
        "aliases.",
    ),
    (
        "math",
        r"^(mul_mod_u64|pow_mod_u64)$",
        "overflow-safe-u64-kernel",
        "Overflow-safe modular arithmetic is defined on the full `u64` range "
        "with wrap-safe doubling; narrower or generic widths do not share the "
        "same overflow contract.",
    ),
    (
        "math",
        r"^isqrt_(u64|i32)$",
        "integer-sqrt-kernel",
        "Width-specific loop arithmetic avoids generic ownership reuse of "
        "shifted operands; both `u64` and signed `i32` domains keep explicit "
        "input/return ranges and negative-input behavior.",
    ),
    (
        "math",
        r"^f64_",
        "ieee-float-kernel",
        "`f64` is the only floating-point type; these helpers define IEEE "
        "edge behavior (NaN ordering, signed zero, `f64::MIN`-style traps) for "
        "that exact representation.",
    ),
    (
        "format",
        r"^(u64_to_str|u32_to_str|i64_to_str|i32_to_str|bool_to_str)$",
        "typed-formatting",
        "Type-specialized value-to-string conversion; the frontend has no "
        "generic `Display`/formatting trait, so signed/unsigned/bool handling "
        "and decimal range are explicit per type.",
    ),
    (
        "format",
        r"^hex_(u32|u64)$",
        "fixed-width-hex",
        "Fixed-width lowercase hex output (8/16 digits, zero padded); the "
        "digit count is the API contract, not an implementation detail.",
    ),
    (
        "format",
        r"^f64_",
        "ieee-float-formatting",
        "IEEE-754 `f64` finite/fixed-decimal formatting; only `f64` exists "
        "and rounding/edge behavior is representation-specific.",
    ),
    (
        "json",
        r"^(number_i64|number_i32|number_u64|bool_value|bool_at|"
        r"extract_bool|extract_i64|extract_u64|writer_i64|writer_u64|"
        r"writer_bool|dom_new_bool|dom_array_append_bool|"
        r"dom_object_put_bool|dom_extract_bool|dom_extract_i64|"
        r"dom_extract_u64|dom_total_text_bytes)$",
        "typed-json-value",
        "Typed JSON scalar builder/extraction/writer helper (including the "
        "growable DOM equivalents and its explicit usize byte counter); JSON "
        "syntax is untyped text, so the concrete scalar domain is explicit. "
        "Generic AST/DOM parse/lookup/write APIs remain canonical for dynamic "
        "trees.",
    ),
    (
        "toml",
        r"^(parse_i64|parse_f64|get_i64|get_i64_at|get_f64|get_f64_at|"
        r"get_bool|get_bool_at|get_path_i64|get_path_f64|get_path_bool|"
        r"entry_i64|entry_f64|entry_bool|entry_str|entry_multiline_str|"
        r"entry_hex_i64|entry_oct_i64|entry_bin_i64|format_hex_i64|"
        r"format_oct_i64|format_bin_i64|dom_total_text_bytes|"
        r"dom_table_put_bool|dom_array_append_bool)$",
        "typed-toml-value",
        "Typed TOML parse/accessor/serializer helper; TOML scalar kinds are "
        "concrete (i64/f64/bool/string/integer radix) and the generic AST "
        "(`TomlTree`) is the canonical dynamic representation.",
    ),
    (
        "prelude",
        r"^(unwrap_or_i32|unwrap_or_result_i32|ok_i32)$",
        "bootstrap-enum-shim",
        "Concrete `OptionI32`/`ResultI32` bootstrap compatibility shim; "
        "canonical generic `option_unwrap_or`/`result_unwrap_or`/`result_ok` "
        "operate on `Option[T]`/`Result[T,E]`, so migration changes the enum "
        "type and is documented in `docs/stdlib.md` (tracked under task #30).",
    ),
    (
        "proptest",
        r"^(sample_|shrink_|assert_|receipt_|strategy_|exhaust_|check_)",
        "typed-generator-domain",
        "Deterministic typed generator/strategy/shrinker/exhaustive domain "
        "helper keyed by concrete scalar/byte/string/option type; generic "
        "callback/property combinators remain blocked on function values, so "
        "typed domains stay explicit.",
    ),
    (
        "net",
        r"^(parse|format|resolve)_ipv(4|6)$",
        "ip-address-parser",
        "IPv4 dotted-quad and IPv6 colon-hex parser/formatters/resolvers; the `4`/`6` is the address-family width, not fixed arity, and DNS names are explicitly unsupported by the strict numeric parsers.",
    ),
    (
        "net",
        r"^(socket|bind|connect|send_to|recv_from)_v6$|^dns_config_add_server_v6$",
        "ipv6-socket-family",
        "Explicit AF_INET6/dual-stack socket or nameserver family variant; the `v6` suffix names the address family rather than an arity, and the existing IPv4 APIs remain unchanged.",
    ),
    (
        "sync",
        r".",
        "concurrency-builtin-wrapper",
        "Thin monomorphic wrapper over generic compiler concurrency builtins "
        "(`chan[T]`, `mutex[T]`, `rwlock[T]`, `atomic[T]`) with stable result "
        "structs and named orderings; generic builtins are canonical and these "
        "wrappers stay compatible for existing callers.",
    ),
    (
        "tasks",
        r".",
        "task-join-wrapper",
        "`join_value` writes a typed out-parameter, so joins are instantiated "
        "per concrete `Task[T]`; concrete result/Option wrappers stay explicit "
        "while `Task[T]`/scope builtins remain canonical.",
    ),
    (
        "testing",
        r".",
        "typed-assertion-diagnostic",
        "Deterministic per-type expected/actual/diff diagnostics "
        "(signed/unsigned/f64/bytes/string) require concrete value formatting "
        "and arithmetic; no generic `Display`/`Debug` formatting trait exists "
        "yet, so typed assertion helpers stay explicit.",
    ),
    (
        "verify",
        r".",
        "runtime-verification-kernel",
        "Concrete scalar/slice/container runtime verification helper; "
        "`VerifyResult` stores `i64` operands and slice-view checks take an "
        "explicit count because views expose no length query.",
    ),
    (
        "io",
        r".",
        "typed-io-wrapper",
        "Typed I/O formatting wrapper over print/buffer primitives; generic "
        "`Read`/`Write` traits cover framework dispatch while concrete scalar "
        "writers avoid a generic formatting trait.",
    ),
    (
        "hash",
        r".",
        "hash-width-kernel",
        "Fixed-width wrapping/hash arithmetic whose width (32/64-bit modular "
        "semantics) is part of the algorithm contract.",
    ),
    (
        "encoding",
        r"^byte_to_str$",
        "single-byte-conversion",
        "Converts one `u8` byte to a one-byte string; the source type is the "
        "semantic input contract, not an API width family.",
    ),
    (
        "text",
        r"^find_str$",
        "substring-search",
        "Substring search over `str`; the `str` token names the needle type "
        "rather than a width/arity-suffixed variant of another API.",
    ),
]


def classify(module: str, name: str) -> tuple[str, str] | None:
    for rule_module, pattern, category, justification in RULES:
        if rule_module == "*" or rule_module == module:
            if re.search(pattern, name):
                return category, justification
    return None


def scan() -> list[dict]:
    entries: list[dict] = []
    for path in sorted(STDLIB.glob("*.lore")):
        module = path.stem
        pending: str | None = None
        seen_dep = False
        lines = path.read_text(encoding="utf-8").splitlines()
        for lineno, line in enumerate(lines, 1):
            dep = DEPRECATED_RE.match(line)
            if dep:
                pending = dep.group("replacement")
                seen_dep = True
                continue
            fn = FN_RE.match(line)
            if fn:
                name = fn.group("name")
                matched_width = bool(WIDTH_RE.search(name))
                matched_arity = bool(ARITY_RE.match(name))
                if matched_width or matched_arity:
                    kind = "width" if matched_width else "arity"
                    if matched_arity and matched_width:
                        kind = "width+arity"
                    if seen_dep:
                        key = f"{module}.{name}"
                        if pending:
                            status = "deprecated"
                            migration = (
                                f"rename to `{pending}` "
                                "(`lang fix --rule migration`)"
                            )
                            justification = (
                                f"Deprecated wrapper; replacement `{pending}` "
                                "resolved by `lang fix --rule migration`."
                            )
                        else:
                            migration = MIGRATIONS.get(key)
                            if migration is None:
                                raise SystemExit(
                                    f"{path}:{lineno}: deprecated suffixed API "
                                    f"{key} has no migration path"
                                )
                            status = "deprecated"
                            justification = (
                                f"Deprecated arity-suffixed wrapper; migrate to "
                                f"{migration}; no name-only fix because the "
                                "argument shape changes."
                            )
                        entries.append(
                            {
                                "module": module,
                                "name": name,
                                "file": f"stdlib/{path.name}",
                                "line": lineno,
                                "kind": kind,
                                "category": "deprecated-wrapper",
                                "status": status,
                                "replacement": pending if pending else None,
                                "migration": migration,
                                "justification": justification,
                            }
                        )
                    else:
                        classified = classify(module, name)
                        if classified is None:
                            raise SystemExit(
                                f"{path}:{lineno}: unclassified suffixed public "
                                f"API '{name}'; add it to a reviewed rule or "
                                "deprecate it"
                            )
                        category, justification = classified
                        entries.append(
                            {
                                "module": module,
                                "name": name,
                                "file": f"stdlib/{path.name}",
                                "line": lineno,
                                "kind": kind,
                                "category": category,
                                "status": "active-justified",
                                "replacement": None,
                                "migration": None,
                                "justification": justification,
                            }
                        )
                pending = None
                seen_dep = False
                continue
            stripped = line.strip()
            if not stripped or stripped.startswith("//"):
                continue
            # Any other declaration or statement clears a pending attribute.
            pending = None
            seen_dep = False
    entries.sort(key=lambda e: (e["module"], e["name"]))
    return entries


def build_report(entries: list[dict]) -> dict:
    public_count = 0
    for path in sorted(STDLIB.glob("*.lore")):
        for line in path.read_text(encoding="utf-8").splitlines():
            if FN_RE.match(line):
                public_count += 1
    deprecated = [e for e in entries if e["status"] == "deprecated"]
    active = [e for e in entries if e["status"] == "active-justified"]
    modules = sorted({e["module"] for e in entries})
    return {
        "schema_version": 1,
        "scan": {
            "stdlib_files": sorted(p.name for p in STDLIB.glob("*.lore")),
            "public_functions": public_count,
            "matched_suffixed": len(entries),
            "deprecated_wrappers": len(deprecated),
            "active_justified": len(active),
            "modules_with_matches": modules,
        },
        "entries": entries,
    }


def render_markdown(report: dict) -> str:
    scan = report["scan"]
    entries = report["entries"]
    out: list[str] = []
    out.append("### Width/arity-suffixed stdlib API inventory")
    out.append("")
    out.append(
        "Generated deterministically by `scripts/stdlib-api-inventory.py` from "
        "`stdlib/*.lore`; do not edit this block by hand."
    )
    out.append("")
    out.append(
        f"Scanned {len(scan['stdlib_files'])} stdlib modules and "
        f"{scan['public_functions']} public functions: "
        f"{scan['matched_suffixed']} width/arity-suffixed public APIs remain "
        f"in source ({scan['deprecated_wrappers']} deprecated compatibility "
        f"wrappers and {scan['active_justified']} active justified APIs)."
    )
    out.append("")
    out.append("#### Deprecated compatibility wrappers")
    out.append("")
    out.append("| Module | API | Migration |")
    out.append("| --- | --- | --- |")
    for e in sorted(
        (x for x in entries if x["status"] == "deprecated"),
        key=lambda x: (x["module"], x["name"]),
    ):
        out.append(
            f"| `{e['module']}` | `{e['name']}` | {e['migration']} |"
        )
    out.append("")
    out.append("#### Remaining active justified APIs")
    out.append("")
    out.append("| Module | Category | APIs | Justification |")
    out.append("| --- | --- | --- | --- |")
    groups: dict[tuple[str, str, str], list[str]] = {}
    for e in entries:
        if e["status"] != "active-justified":
            continue
        groups.setdefault(
            (e["module"], e["category"], e["justification"]), []
        ).append(e["name"])
    for (module, category, justification), names in sorted(groups.items()):
        api_list = ", ".join(f"`{n}`" for n in sorted(names))
        out.append(
            f"| `{module}` | `{category}` | {api_list} | {justification} |"
        )
    out.append("")
    return "\n".join(out)


def update_doc(path: Path, markdown: str) -> None:
    text = path.read_text(encoding="utf-8")
    if BEGIN_MARKER not in text or END_MARKER not in text:
        raise SystemExit(f"{path}: missing inventory markers")
    start = text.index(BEGIN_MARKER) + len(BEGIN_MARKER)
    end = text.index(END_MARKER)
    block = "\n" + markdown.rstrip("\n") + "\n"
    new = text[:start] + block + text[end:]
    path.write_text(new, encoding="utf-8")


def check_doc(path: Path, markdown: str) -> bool:
    text = path.read_text(encoding="utf-8")
    if BEGIN_MARKER not in text or END_MARKER not in text:
        return False
    start = text.index(BEGIN_MARKER) + len(BEGIN_MARKER)
    end = text.index(END_MARKER)
    expected = "\n" + markdown.rstrip("\n") + "\n"
    return text[start:end] == expected


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", metavar="PATH")
    parser.add_argument("--update-doc", metavar="PATH", type=Path)
    parser.add_argument("--check-doc", metavar="PATH", type=Path)
    parser.add_argument("--markdown", action="store_true")
    args = parser.parse_args()

    entries = scan()
    report = build_report(entries)
    markdown = render_markdown(report)

    if args.json:
        out = Path(args.json)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(
            json.dumps(report, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
    if args.update_doc:
        update_doc(args.update_doc, markdown)
    if args.check_doc:
        if not check_doc(args.check_doc, markdown):
            print(
                f"stdlib-api-inventory: {args.check_doc} is stale; run "
                "scripts/stdlib-api-inventory.py --update-doc "
                f"{args.check_doc}",
                file=sys.stderr,
            )
            return 1
    if args.markdown or not (args.json or args.update_doc or args.check_doc):
        sys.stdout.write(markdown)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
