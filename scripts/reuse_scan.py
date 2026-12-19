#!/usr/bin/env python3
"""reuse_scan: find reuse between the Cubase touchpoint tables of Cubays mods, offline.

A mod that reaches into Cubase keeps one touchpoint table, as `cubase.json` beside its `mod.json` (the guide, "Merge-ready
internals"). This tool reads the core's symbol map, the functions the core hooks and any number of those tables, and reports
where mods repeat each other or the core, so that a second copy becomes a core service proposal instead.

  python reuse_scan.py my-mod/cubase.json              check one table (also against the published list of the mods)
  python reuse_scan.py --mods-dir ../../mods           compare every <dir>/<mod>/cubase.json (official mods, monorepo)
  python reuse_scan.py --mods-dir ../../mods --markdown   the same as the generated list (markdown)
  python reuse_scan.py --mods-dir ../../mods --update-md   rewrite the generated list in docs/MOD-TOUCHPOINTS.md (only the block)
  python reuse_scan.py --mods-dir ../../mods --check       exit 1 when that list is stale

What it reports (plain text for a terminal, markdown for the guide):
  1. a Cubase function touched by two or more mods, by name, and the kind of touch (hook, patch, call, read);
  2. the same function or site under different names (same address, same byte signature, same vtable slot, same field);
  3. an entry a mod defines that the core map already has under another name or value (a duplicate to remove), or under the
     same name with another value (a conflict); an entry that only names a core-map entry is a reference and is fine;
  4. categories used by two or more mods;
  5. a function a mod hooks (or patches) that the core hooks too.

Inputs: the core map (loader/src/symbols.cpp of the Cubays source, or a maps/<version>.json file), the table of the guide
"Cubase functions the core hooks", the generated list (read back as the mods already published) and the cubase.json files. Nothing is uploaded; nothing but these files is read.
Python 3, standard library only. Exit code: 0 done, 1 --check found the list stale (or --strict found a duplicate, a
conflict or a hook the core also has), 2 usage or unreadable input.
"""
import argparse
import json
import re
import sys
from collections import OrderedDict, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT_CORE_MAP = HERE.parent / "loader" / "src" / "symbols.cpp"
DEFAULT_GUIDE = HERE.parent / "docs" / "MODS.md"
DEFAULT_LIST = HERE.parent / "docs" / "MOD-TOUCHPOINTS.md"
BLOCK_BEGIN = "<!-- reuse-scan:begin"
BLOCK_END = "<!-- reuse-scan:end -->"
HOOKS_HEADING = "### Cubase functions the core hooks"

USES = ("hook", "patch", "call", "read", "touch")     # the order a touch is written in; "touch": a table that does not say how


class ScanError(Exception):
    """An input that cannot be read; the message names the file and what is wrong."""


def hexs(n):
    return "0x%X" % n


def norm_sig(sig):
    """A byte signature in one spelling: upper case, single spaces, one ? per wildcard."""
    return " ".join(("?" if t == "??" else t.upper()) for t in str(sig or "").split())


def natural(name):
    return (name.lower(), name)


# ---------------------------------------------------------------------------------------------------------------------
# The core map

class CoreMap:
    """Symbols (name -> rva, signature, kind) and numbers (field offsets, sizes, vtable slots, flags) of the core."""

    def __init__(self):
        self.build = ""
        self.symbols = OrderedDict()
        self.numbers = OrderedDict()
        self.source = ""

    def index(self):
        self.by_rva = defaultdict(list)
        self.by_sig = defaultdict(list)
        self.by_norm = defaultdict(list)
        for name, d in self.symbols.items():
            if d["rva"]:
                self.by_rva[d["rva"]].append(name)
            if d["sig"]:
                self.by_sig[norm_sig(d["sig"])].append(name)
        for name, v in self.numbers.items():
            self.by_norm[norm_number_name(name)].append((name, v))
        return self


def norm_number_name(name):
    """Class.member without namespace qualifiers of the class and without case: 'GTK::PortDevice.draw' = 'portdevice.draw'."""
    head, dot, tail = name.partition(".")
    head = re.sub(r"(?:[A-Za-z_][A-Za-z0-9_]*::)+", "", head)
    return (head + dot + tail).lower()


def tokenize_cpp(text):
    """Tokens (kind, value, line) of C++ source: identifiers, numbers, strings (escapes decoded) and one-char punctuation.
    Comments are dropped. Only what symbols.cpp needs."""
    toks = []
    i, n, line = 0, len(text), 1
    while i < n:
        c = text[i]
        if c == "\n":
            line += 1
            i += 1
        elif c.isspace():
            i += 1
        elif text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            line += text.count("\n", i, j)
            i = j
        elif c == '"':
            out, j = [], i + 1
            while j < n and text[j] != '"':
                if text[j] == "\\" and j + 1 < n:
                    esc = text[j + 1]
                    out.append({"n": "\n", "t": "\t", "r": "\r", "0": "\0"}.get(esc, esc))
                    j += 2
                else:
                    out.append(text[j])
                    j += 1
            toks.append(("s", "".join(out), line))
            i = j + 1
        elif c == "'":
            j = i + 1
            while j < n and text[j] != "'":
                j += 2 if text[j] == "\\" else 1
            i = j + 1
        elif c.isalpha() or c == "_":
            j = i
            while j < n and (text[j].isalnum() or text[j] == "_"):
                j += 1
            toks.append(("i", text[i:j], line))
            i = j
        elif c.isdigit():
            j = i
            while j < n and (text[j].isalnum() or text[j] == "'"):
                j += 1
            raw = text[i:j].replace("'", "").rstrip("uUlL")
            try:
                toks.append(("n", int(raw, 0), line))
            except ValueError:
                toks.append(("n", 0, line))
            i = j
        else:
            toks.append(("p", c, line))
            i += 1
    return toks


def _arg_value(arg, what, line):
    """The value of one call argument: strings joined (adjacent literals), or an integer (optional minus sign)."""
    if arg and all(t[0] == "s" for t in arg):
        return "".join(t[1] for t in arg)
    if len(arg) == 1 and arg[0][0] == "n":
        return arg[0][1]
    if len(arg) == 2 and arg[0] == ("p", "-", arg[0][2]) and arg[1][0] == "n":
        return -arg[1][1]
    raise ScanError("%s: line %d: an argument of %s is not a plain string or number" % (what, line, what))


def parse_symbols_cpp(text, source="symbols.cpp"):
    """The built-in map of the core: F / C / G calls (symbols) and the m.offsets table (numbers). Every call must be plain
    (strings and numbers only): anything else stops the scan with the line number instead of being skipped."""
    cm = CoreMap()
    cm.source = source
    toks = tokenize_cpp(text)
    n = len(toks)
    k = 0
    while k < n:
        kind, val, line = toks[k]
        # F("name", rva, "sig" [, adjust]) / C(..., adjust) / G(..., adjust, dispAt, len)
        if (kind == "i" and val in ("F", "C", "G") and k + 2 < n and toks[k + 1][:2] == ("p", "(") and toks[k + 2][0] == "s"):
            depth, j, args, cur = 1, k + 2, [], []
            while j < n and depth:
                t = toks[j]
                if t[:2] == ("p", "(") or t[:2] == ("p", "{"):
                    depth += 1
                    cur.append(t)
                elif t[:2] == ("p", ")") or t[:2] == ("p", "}"):
                    depth -= 1
                    if depth:
                        cur.append(t)
                elif t[:2] == ("p", ",") and depth == 1:
                    args.append(cur)
                    cur = []
                else:
                    cur.append(t)
                j += 1
            if cur:
                args.append(cur)
            vals = [_arg_value(a, "%s()" % val, line) for a in args]
            need = {"F": (3, 4), "C": (4, 4), "G": (6, 6)}[val]
            if not need[0] <= len(vals) <= need[1] or not isinstance(vals[0], str) or not isinstance(vals[1], int) \
                    or not isinstance(vals[2], str):
                raise ScanError("%s: line %d: %s(...) does not have the shape of the map's entries" % (source, line, val))
            name = vals[0]
            if name in cm.symbols:
                raise ScanError("%s: line %d: %s is in the map twice" % (source, line, name))
            cm.symbols[name] = {"rva": vals[1], "sig": vals[2], "kind": {"F": "func", "C": "call", "G": "global"}[val],
                                "adjust": vals[3] if len(vals) > 3 else 0}
            k = j
            continue
        # m.build = "16.0.10.208";
        if kind == "i" and val == "m" and k + 4 < n and toks[k + 1][:2] == ("p", ".") and toks[k + 2][:2] == ("i", "build") \
                and toks[k + 3][:2] == ("p", "=") and toks[k + 4][0] == "s":
            cm.build = toks[k + 4][1]
        # m.offsets = { { "Class.field", 0x10 }, ... };
        if kind == "i" and val == "m" and k + 5 < n and toks[k + 1][:2] == ("p", ".") and toks[k + 2][:2] == ("i", "offsets") \
                and toks[k + 3][:2] == ("p", "=") and toks[k + 4][:2] == ("p", "{"):
            j = k + 5
            while j < n and toks[j][:2] != ("p", "}"):
                if toks[j][:2] == ("p", ","):
                    j += 1
                    continue
                if toks[j][:2] != ("p", "{") or j + 4 >= n or toks[j + 1][0] != "s" or toks[j + 2][:2] != ("p", ","):
                    raise ScanError("%s: line %d: an entry of m.offsets is not { \"name\", number }" % (source, toks[j][2]))
                neg = toks[j + 3][:2] == ("p", "-")
                num = toks[j + 4 if neg else j + 3]
                end = toks[j + 5 if neg else j + 4]
                if num[0] != "n" or end[:2] != ("p", "}"):
                    raise ScanError("%s: line %d: the value of %s is not a plain number" % (source, toks[j][2], toks[j + 1][1]))
                if toks[j + 1][1] in cm.numbers:
                    raise ScanError("%s: line %d: %s is in m.offsets twice" % (source, toks[j][2], toks[j + 1][1]))
                cm.numbers[toks[j + 1][1]] = -num[1] if neg else num[1]
                j += 6 if neg else 5
            k = j
        k += 1
    if not cm.symbols:
        raise ScanError("%s: no F / C / G map entries found: not the core's symbols.cpp?" % source)
    return cm.index()


def parse_map_json(text, source):
    """A maps/<version>.json file: {"build", "symbols": {name: {rva, sig, kind, adjust}}, "offsets": {name: number}}."""
    try:
        d = json.loads(text)
    except ValueError as e:
        raise ScanError("%s: not JSON (%s)" % (source, e))
    cm = CoreMap()
    cm.source = source
    cm.build = str(d.get("build", ""))
    for name, s in (d.get("symbols") or {}).items():
        cm.symbols[name] = {"rva": parse_int(s.get("rva", 0), source, name), "sig": str(s.get("sig", "")),
                            "kind": str(s.get("kind", "func")), "adjust": int(s.get("adjust", 0))}
    for name, v in (d.get("offsets") or {}).items():
        cm.numbers[name] = parse_int(v, source, name)
    return cm.index()


def load_core_map(path):
    path = Path(path)
    try:
        text = path.read_text(encoding="utf-8")
    except OSError as e:
        raise ScanError("cannot read the core map %s (%s); pass --core-map" % (path, e.strerror or e))
    if path.suffix.lower() == ".json":
        return parse_map_json(text, str(path))
    return parse_symbols_cpp(text, str(path))


def parse_int(v, source="", name=""):
    if isinstance(v, bool):
        raise ScanError("%s: %s: a number was expected" % (source, name))
    if isinstance(v, int):
        return v
    try:
        return int(str(v), 0)
    except ValueError:
        raise ScanError("%s: %s: %r is not a number" % (source, name, v))


# ---------------------------------------------------------------------------------------------------------------------
# The functions the core hooks (the table of the guide)

def load_core_hooks(guide_path):
    """{function: 'own hook' | 'chained' | ...} from the table under "Cubase functions the core hooks" in the guide."""
    path = Path(guide_path)
    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError as e:
        raise ScanError("cannot read the guide %s (%s); pass --guide" % (path, e.strerror or e))
    hooks = OrderedDict()
    inside = False
    for ln in lines:
        if ln.startswith("#"):
            if inside:
                break
            inside = ln.strip() == HOOKS_HEADING
            continue
        if not inside or not ln.startswith("|"):
            continue
        cells = [c.strip() for c in ln.strip().strip("|").split("|")]
        if len(cells) < 2 or set(cells[0]) <= set("-: "):
            continue
        names = re.findall(r"`([^`]+)`", cells[0])
        kind = "chained" if cells[1].lower().startswith("chained") else "own hook"
        for nm in names:
            hooks[nm] = kind
    return hooks


# ---------------------------------------------------------------------------------------------------------------------
# The mods' tables

class Entry:
    """One thing a mod touches. group: function, vtable, class, number or raw."""

    def __init__(self, mod, group, name):
        self.mod = mod
        self.group = group
        self.name = name
        self.uses = set()
        self.categories = []
        self.rva = None
        self.sig = ""
        self.kind = ""
        self.number = None
        self.rtti = ""
        self.offset = 0
        self.slot = None
        self.holds = ""
        self.holds_rva = None
        self.patches = []           # [(offset into the function, byte count)]
        self.note = ""

    def add_categories(self, cats):
        for c in cats:
            if c and c not in self.categories:
                self.categories.append(c)


class Mod:
    def __init__(self, ident, source=""):
        self.id = ident
        self.source = source
        self.builds = []
        self.entries = []
        self.published = False      # read from the generated list, not from a cubase.json: names only, no values
        self.published_categories = []

    def functions(self):
        return [e for e in self.entries if e.group == "function"]


def _cats(d):
    c = d.get("categories", d.get("category"))
    if isinstance(c, str):
        return [c]
    return [str(x) for x in (c or [])]


def _builds(d):
    b = d.get("builds", [])
    return [b] if isinstance(b, str) else [str(x) for x in b]


def class_of_rtti(rtti):
    """'.?AVValue@Binding@Steinberg@@' -> 'Binding::Value' (the namespace Steinberg left out)."""
    m = re.match(r"^\.\?A[UV](.+?)@@$", rtti or "")
    if not m:
        return rtti or ""
    parts = [p for p in m.group(1).split("@") if p and p != "Steinberg"]
    return "::".join(reversed(parts))


def load_mod_json(path):
    path = Path(path)
    try:
        d = json.loads(path.read_text(encoding="utf-8"))
    except OSError as e:
        raise ScanError("cannot read %s (%s)" % (path, e.strerror or e))
    except ValueError as e:
        raise ScanError("%s is not valid JSON (%s)" % (path, e))
    if not isinstance(d, dict):
        raise ScanError("%s: a JSON object was expected" % path)
    ident = d.get("mod")
    if not ident:
        mj = path.parent / "mod.json"
        try:
            ident = json.loads(mj.read_text(encoding="utf-8")).get("id")
        except (OSError, ValueError):
            ident = None
    mod = Mod(str(ident or path.parent.name or path.stem), str(path))
    src = str(path)
    top_builds = [str(d["build"])] if d.get("build") else []
    mod.builds = list(top_builds)
    probes = d.get("probes") or {}
    by_name = {}

    def new(group, name, section_data):
        key = (group, name)
        if key in by_name:
            return by_name[key]
        e = Entry(mod.id, group, name)
        mod.entries.append(e)
        by_name[key] = e
        e.add_categories(_cats(section_data))
        e.add_categories(_cats(probes.get(name) or {}))
        for b in _builds(section_data) + _builds(probes.get(name) or {}):
            if b not in mod.builds:
                mod.builds.append(b)
        return e

    for name, s in (d.get("symbols") or {}).items():
        e = new("function", name, s)
        for u in (s.get("use") or ["touch"]):
            e.uses.add(str(u))
        e.rva = parse_int(s["rva"], src, name) if s.get("rva") not in (None, "") else None
        e.sig = norm_sig(s.get("sig"))
        e.kind = str(s.get("kind", ""))
        e.note = str(s.get("note", ""))
    for name, p in (d.get("patches") or {}).items():
        sym = str(p.get("symbol", ""))
        if not sym:
            raise ScanError("%s: patch %s names no symbol" % (src, name))
        e = new("function", sym, p)
        e.uses.add("patch")
        e.add_categories(_cats(p))
        count = len(str(p.get("expect", "")).split()) or 1
        e.patches.append((parse_int(p.get("offset", 0), src, name), count))
    for name, v in (d.get("vtables") or {}).items():
        e = new("vtable", name, v)
        e.rtti = str(v.get("rtti", ""))
        e.offset = parse_int(v.get("offset", 0), src, name)
        e.slot = parse_int(v["slot"], src, name) if v.get("slot") is not None else None
        e.holds = str(v.get("holds", ""))
        e.holds_rva = parse_int(v["holdsRva"], src, name) if v.get("holdsRva") else None
        e.uses.add("call" if e.slot is not None else "read")
        e.note = str(v.get("note", ""))
    for name, v in (d.get("classes") or {}).items():
        e = new("class", name, v)
        e.uses.add("read")
        e.note = str(v.get("note", ""))
    for name, v in (d.get("offsets") or {}).items():
        e = new("number", name, {})
        e.number = parse_int(v, src, name)
        e.uses.add("read")
    for name, v in (d.get("raw") or {}).items():
        e = new("raw", name, v)
        e.rva = parse_int(v["rva"], src, name)
        e.uses.add("read")
    return mod


def find_mod_files(paths, mods_dir):
    files = []
    for p in paths:
        pp = Path(p)
        if pp.is_dir():
            if not (pp / "cubase.json").is_file():
                raise ScanError("%s has no cubase.json" % pp)
            files.append(pp / "cubase.json")
        else:
            files.append(pp)
    if mods_dir:
        md = Path(mods_dir)
        if not md.is_dir():
            raise ScanError("%s is not a folder" % md)
        files += sorted(md.glob("*/cubase.json"))
    return files


# ---------------------------------------------------------------------------------------------------------------------
# The published list (the generated block of its own docs file), read back as mods with names only

def extract_block(text):
    """(before, block, after) around the marker block; block is None when the text has none."""
    a = text.find(BLOCK_BEGIN)
    if a < 0:
        return text, None, ""
    b = text.find(BLOCK_END, a)
    if b < 0:
        raise ScanError("the list file has %s but no %s" % (BLOCK_BEGIN, BLOCK_END))
    b += len(BLOCK_END)
    return text[:a], text[a:b], text[b:]


def _table_rows(block, title):
    """Rows (cell lists) of the table that follows the bold line `**title**`."""
    rows, inside = [], False
    for ln in block.splitlines():
        if ln.strip().startswith("**"):
            inside = ln.strip().strip("*").strip().startswith(title)
            continue
        if inside and ln.startswith("|"):
            cells = [c.strip() for c in ln.strip().strip("|").split("|")]
            if set(cells[0]) <= set("-: ") or cells[0] in ("Cubase function", "Class", "Category"):
                continue
            rows.append(cells)
    return rows


def _how(cell):
    """'cuantify: hook; currentern: call, hook' -> {'cuantify': {'hook'}, 'currentern': {'call', 'hook'}}"""
    out = OrderedDict()
    for part in cell.split(";"):
        mod, _, kinds = part.partition(":")
        mod = mod.strip().strip("`")
        if mod:
            out[mod] = {k.strip() for k in kinds.split(",") if k.strip()}
    return out


def published_mods(list_path, skip_ids=()):
    """Mods named in the generated list file, with their function and class names (no values)."""
    try:
        text = Path(list_path).read_text(encoding="utf-8")
    except OSError:
        return []
    _, block, _ = extract_block(text)
    if not block:
        return []
    mods = OrderedDict()

    def mod_of(i):
        if i not in mods:
            m = Mod(i, "the published list")
            m.published = True
            mods[i] = m
        return mods[i]

    for cells in _table_rows(block, "All functions"):
        if len(cells) < 2:
            continue
        for ident, kinds in _how(cells[1]).items():
            e = Entry(ident, "function", cells[0].strip("`"))
            e.uses = set(kinds)
            mod_of(ident).entries.append(e)
    for cells in _table_rows(block, "Classes"):
        if len(cells) < 2:
            continue
        for ident, kinds in _how(cells[1]).items():
            e = Entry(ident, "class", cells[0].strip("`"))
            e.uses = {"read"}
            e.note = ",".join(sorted(kinds))
            mod_of(ident).entries.append(e)
    for cells in _table_rows(block, "Categories"):
        if len(cells) < 2:
            continue
        for ident in re.findall(r"`([^`]+)`", cells[1]):
            mod_of(ident).published_categories.append(cells[0].strip("`"))
    return [m for i, m in mods.items() if i not in skip_ids]


# ---------------------------------------------------------------------------------------------------------------------
# The analysis

def vtable_key(e):
    return (e.rtti, e.offset, e.slot) if e.slot is not None else None


class Report:
    def __init__(self, mods, core, hooks):
        self.mods = mods
        self.core = core
        self.hooks = hooks
        self.touched = []        # [(group, name, [Entry])]: the same name in two or more mods
        self.same_value = []     # [(basis, key, [Entry])]: different names, one function / site / slot / field
        self.core_findings = []  # [(Entry, 'duplicate' | 'conflict', text)]
        self.references = defaultdict(int)       # mod id -> entries that only name a core-map entry
        self.categories = []     # [(category, [mod ids])]
        self.hook_hits = []      # [(Entry, hooked name, 'own hook' | 'chained', 'by name' | 'by address')]
        self.map_aliases = []    # [(rva, [names])]: one address under two names in the core map
        self.patch_overlaps = [] # [(function, [(mod, offset, count)])]
        self.analyse()

    # -- helpers
    def entries(self, group=None):
        for m in self.mods:
            for e in m.entries:
                if group is None or e.group == group:
                    yield e

    def analyse(self):
        core, hooks = self.core, self.hooks
        # 1. the same name in two or more mods
        for group in ("function", "vtable", "class", "number", "raw"):
            by_name = defaultdict(list)
            for e in self.entries(group):
                by_name[e.name].append(e)
            for name in sorted(by_name, key=natural):
                es = by_name[name]
                if len({e.mod for e in es}) >= 2:
                    self.touched.append((group, name, es))
        # 2. different names, one value
        self._same_value()
        # 3. against the core map
        for m in self.mods:
            if m.published:
                continue
            for e in m.entries:
                self._against_core(e)
        # 4. categories
        cats = defaultdict(list)
        for m in self.mods:
            seen = set()
            for e in m.entries:
                seen.update(e.categories)
            seen.update(m.published_categories)
            for c in seen:
                cats[c].append(m.id)
        self.categories = [(c, sorted(set(ids))) for c, ids in sorted(cats.items(), key=lambda kv: natural(kv[0]))]
        # 5. functions the core hooks
        hooked_rva = {}
        for hn in hooks:
            d = core.symbols.get(hn)
            if d:
                hooked_rva.setdefault(d["rva"], hn)
        for e in self.entries("function"):
            if not (e.uses & {"hook", "patch"}):
                continue
            if e.name in hooks:
                self.hook_hits.append((e, e.name, hooks[e.name], "by name"))
            elif e.rva is not None and e.rva in hooked_rva:
                self.hook_hits.append((e, hooked_rva[e.rva], hooks[hooked_rva[e.rva]], "by address"))
        # the core map's own aliases (information)
        for rva, names in sorted(core.by_rva.items()):
            if len(names) > 1:
                self.map_aliases.append((rva, names))

    def _same_value(self):
        def multi(groups, basis):
            for key, es in groups:
                names = {e.name for e in es}
                if len(names) >= 2 and len({e.mod for e in es}) >= 2:
                    self.same_value.append((basis, key, es))

        by_rva, by_sig, by_slot = defaultdict(list), defaultdict(list), defaultdict(list)
        by_num = defaultdict(list)
        for e in self.entries():
            if e.group in ("function", "raw") and e.rva is not None:
                by_rva[e.rva].append(e)
            if e.group == "function" and e.sig:
                by_sig[e.sig].append(e)
            if e.group == "vtable" and vtable_key(e):
                by_slot[vtable_key(e)].append(e)
            if e.group == "number":
                by_num[(norm_number_name(e.name), e.number)].append(e)
        multi(sorted(by_rva.items()), "address")
        seen = {id(e) for _, _, es in self.same_value for e in es}
        multi([(k, [e for e in es]) for k, es in sorted(by_sig.items()) if not all(id(e) in seen for e in es)], "signature")
        multi(sorted(by_slot.items(), key=lambda kv: str(kv[0])), "vtable slot")
        multi(sorted(by_num.items(), key=lambda kv: str(kv[0])), "number")
        # patches that cover the same bytes of one function
        by_fn = defaultdict(list)
        for e in self.entries("function"):
            for off, cnt in e.patches:
                by_fn[e.name].append((e.mod, off, cnt))
        for fn, ps in sorted(by_fn.items(), key=lambda kv: natural(kv[0])):
            hit = [p for p in ps if any(q[0] != p[0] and q[1] < p[1] + p[2] and p[1] < q[1] + q[2] for q in ps)]
            if hit:
                self.patch_overlaps.append((fn, sorted(set(hit))))

    def _against_core(self, e):
        core = self.core
        if e.group == "function":
            d = core.symbols.get(e.name)
            if d is not None:
                if e.rva is not None and d["rva"] and e.rva != d["rva"]:
                    self.core_findings.append((e, "conflict", "the core map has %s at %s, this table at %s"
                                               % (e.name, hexs(d["rva"]), hexs(e.rva))))
                elif e.sig and d["sig"] and e.sig != norm_sig(d["sig"]):
                    self.core_findings.append((e, "conflict", "the core map has another signature for %s" % e.name))
                elif e.kind and d["kind"] and e.kind != d["kind"]:
                    self.core_findings.append((e, "conflict", "the core map has %s as kind %s, this table says %s" % (e.name, d["kind"], e.kind)))
                else:
                    self.references[e.mod] += 1
                return
            same = [n for n in core.by_rva.get(e.rva, []) if e.rva is not None]
            how = "address"
            if not same and e.sig:
                same, how = list(core.by_sig.get(e.sig, [])), "signature"
            if same:
                self.core_findings.append((e, "duplicate", "the core map has the same %s as %s: use that name" % (how, ", ".join(same))))
            return
        if e.group == "number":
            if e.name in core.numbers:
                if core.numbers[e.name] == e.number:
                    self.references[e.mod] += 1
                else:
                    self.core_findings.append((e, "conflict", "the core map has %s = %d, this table %d" % (e.name, core.numbers[e.name], e.number)))
                return
            for nm, v in core.by_norm.get(norm_number_name(e.name), []):
                if v == e.number:
                    self.core_findings.append((e, "duplicate", "the core map has the same field as %s (%d): use that name" % (nm, v)))
                else:
                    self.core_findings.append((e, "conflict", "the core map has %s = %d, this table %s = %d" % (nm, v, e.name, e.number)))
                return
            return
        if e.group == "vtable":
            if e.slot is not None and e.name in core.numbers:
                if core.numbers[e.name] == e.slot:
                    self.references[e.mod] += 1
                else:
                    self.core_findings.append((e, "conflict", "the core map has %s = slot %d, this table %d" % (e.name, core.numbers[e.name], e.slot)))
                return
            if e.holds_rva is not None and core.by_rva.get(e.holds_rva):
                self.core_findings.append((e, "duplicate", "the slot's raw address is the core-map function %s: name it in \"holds\""
                                           % ", ".join(core.by_rva[e.holds_rva])))
            return
        if e.group == "raw" and e.rva is not None and core.by_rva.get(e.rva):
            self.core_findings.append((e, "duplicate", "the core map has the same address as %s: use that name" % ", ".join(core.by_rva[e.rva])))

    # -- the question the guide asks
    def function_rows(self):
        """[(name, {mod: uses}, categories, core status)] for every function touched, sorted by name."""
        rows = OrderedDict()
        for e in self.entries("function"):
            r = rows.setdefault(e.name, {"mods": OrderedDict(), "cats": set()})
            r["mods"].setdefault(e.mod, set()).update(e.uses)
            r["cats"].update(e.categories)
        out = []
        for name in sorted(rows, key=natural):
            out.append((name, rows[name]["mods"], sorted(rows[name]["cats"]), self.core_status(name)))
        return out

    def core_status(self, name):
        if name in self.hooks:
            return "hooked"
        if name in self.core.symbols:
            return "map"
        return "not in map"

    def class_rows(self):
        """[(class, {mod: kinds})]: FObject class names (type check) and RTTI classes (vtable)."""
        rows = OrderedDict()
        for e in self.entries():
            if e.group == "class":
                kinds = {k for k in e.note.split(",") if k} if self._is_published(e.mod) else {"type check"}
                rows.setdefault(e.name, OrderedDict()).setdefault(e.mod, set()).update(kinds)
            elif e.group == "vtable" and e.rtti:
                rows.setdefault(class_of_rtti(e.rtti), OrderedDict()).setdefault(e.mod, set()).add("vtable")
        return [(c, rows[c]) for c in sorted(rows, key=natural)]

    def _is_published(self, ident):
        return any(m.id == ident and m.published for m in self.mods)

    def counts(self, mod):
        fns = {e.name for e in mod.entries if e.group == "function"}
        patches = sum(len(e.patches) for e in mod.entries if e.group == "function")
        return {"functions": len(fns), "patches": patches,
                "vtable slots": sum(1 for e in mod.entries if e.group == "vtable" and e.slot is not None),
                "classes": len({class_of_rtti(e.rtti) if e.group == "vtable" else e.name for e in mod.entries
                                if e.group == "class" or (e.group == "vtable" and e.rtti)}),
                "numbers": sum(1 for e in mod.entries if e.group in ("number", "raw"))}


# ---------------------------------------------------------------------------------------------------------------------
# Output

def use_text(uses):
    known = [u for u in USES if u in uses]
    return ", ".join(known + sorted(set(uses) - set(USES))) or "touch"


def how_text(mods_uses):
    return "; ".join("%s: %s" % (m, use_text(u)) for m, u in mods_uses.items())


def render_text(rep, focus=None):
    """The terminal report. focus: a mod id; only findings that involve it are listed."""
    mine = (lambda ids: True) if not focus else (lambda ids: focus in ids)
    out = []
    names = ", ".join("%s%s" % (m.id, " (published list)" if m.published else "") for m in rep.mods)
    out.append("reuse-scan: core map %s (%d symbols, %d numbers), %d functions hooked by the core; mods: %s"
               % (rep.core.build or "?", len(rep.core.symbols), len(rep.core.numbers), len(rep.hooks), names or "none"))

    def section(title, entries):
        """entries: one list of lines per finding, so that the count in the title is the number of findings."""
        out.append("")
        out.append("%s (%d)" % (title, len(entries)))
        if not entries:
            out.append("  none")
        for lines in entries:
            out.extend(lines)

    items = []
    for group, name, es in rep.touched:
        if group != "function" or not mine({e.mod for e in es}):
            continue
        lines = ["  %s" % name]
        for e in es:
            lines.append("      %-14s %-14s %s" % (e.mod, use_text(e.uses), ", ".join(e.categories)))
        lines.append("      core: %s" % rep.core_status(name))
        items.append(lines)
    section("Cubase functions touched by two or more mods", items)

    items = []
    for group, name, es in rep.touched:
        if group == "function" or not mine({e.mod for e in es}):
            continue
        detail = ""
        if group == "number":
            vals = sorted({e.number for e in es})
            detail = " = %s" % (", ".join(str(v) for v in vals) if len(vals) == 1 else "DIFFERENT: " + ", ".join(str(v) for v in vals))
        items.append(["  [%s] %s%s   (%s)" % (group, name, detail, ", ".join(e.mod for e in es))])
    section("Classes, vtable slots, numbers and raw addresses named alike in two or more mods", items)

    items = []
    for basis, key, es in rep.same_value:
        if not mine({e.mod for e in es}):
            continue
        shown = hexs(key) if basis == "address" else (key if basis != "signature" else key[:48] + ("..." if len(key) > 48 else ""))
        lines = ["  same %s %s" % (basis, shown if basis != "number" else "%s = %s" % key)]
        for e in es:
            lines.append("      %-14s %s  (%s)" % (e.mod, e.name, use_text(e.uses)))
        if basis == "address":
            cn = rep.core.by_rva.get(key)
            if cn:
                lines.append("      core map names: %s" % ", ".join(cn))
        items.append(lines)
    for fn, ps in rep.patch_overlaps:
        if mine({p[0] for p in ps}):
            items.append(["  patches over the same bytes of %s: %s" % (fn, "; ".join("%s +0x%X (%d bytes)" % p for p in ps))])
    section("The same function, site, slot or field under different names (by value)", items)

    items = []
    for e, kind, text in rep.core_findings:
        if mine({e.mod}):
            items.append(["  %-9s %-14s [%s] %s: %s" % (kind, e.mod, e.group, e.name, text)])
    section("Entries that repeat the core map (duplicate: remove or rename; conflict: one of the two is wrong)", items)

    items = [["  %-22s %s" % (c, ", ".join(ids))] for c, ids in rep.categories if len(ids) >= 2 and mine(set(ids))]
    section("Categories used by two or more mods", items)

    items = []
    for e, hn, kind, how in rep.hook_hits:
        if mine({e.mod}):
            items.append(["  %s %s %s: the core hooks %s (%s, %s)" % (e.mod, use_text(e.uses & {"hook", "patch"}), e.name, hn, kind, how)])
    section("Functions a mod hooks or patches that the core also hooks", items)

    if rep.map_aliases:
        out.append("")
        out.append("For information: one address under two names in the core map (%d)" % len(rep.map_aliases))
        for rva, ns in rep.map_aliases:
            out.append("  %s  %s" % (hexs(rva), " = ".join(ns)))

    out.append("")
    out.append("Per mod")
    for m in rep.mods:
        c = rep.counts(m)
        out.append("  %-14s %s; %d entries only name a core-map entry" % (
            m.id, ", ".join("%d %s" % (v, k) for k, v in c.items()) if not m.published else "names from the published list",
            rep.references.get(m.id, 0)))
    return "\n".join(out) + "\n"


def render_markdown(rep):
    """The generated list (the block of the list file): markers, then tables of names only (no addresses, no byte signatures)."""
    mods = [m for m in rep.mods if not m.published]
    builds = sorted({b for m in mods for b in m.builds})
    out = [BLOCK_BEGIN + ": generated by reuse_scan.py from the cubase.json of the mods named here; do not edit by hand -->", ""]
    out.append("Mods covered: %s. Cubase build%s: %s." % (", ".join("`%s`" % m.id for m in mods), "s" if len(builds) > 1 else "",
                                                           ", ".join("`%s`" % b for b in builds) or "not stated"))
    out.append("")
    out.append("| Mod | Functions | Code patches | Vtable slots | Classes | Other numbers |")
    out.append("|---|---|---|---|---|---|")
    for m in mods:
        c = rep.counts(m)
        out.append("| `%s` | %d | %d | %d | %d | %d |" % (m.id, c["functions"], c["patches"], c["vtable slots"], c["classes"], c["numbers"]))
    rows = rep.function_rows()
    out.append("")
    out.append("**Shared functions** (touched by two or more mods)")
    out.append("")
    out.append("| Cubase function | Mods: how | Core |")
    out.append("|---|---|---|")
    shared = [r for r in rows if len(r[1]) >= 2]
    for name, mu, cats, core in shared:
        out.append("| `%s` | %s | %s |" % (name, how_text(mu), core))
    if not shared:
        out.append("| (none) | | |")
    same = [x for x in rep.same_value if x[0] in ("address", "signature")]
    if same:
        out.append("")
        out.append("The same function under different names: " + "; ".join(
            " = ".join("`%s` (%s)" % (n, ", ".join(sorted({e.mod for e in es if e.name == n}))) for n in sorted({e.name for e in es}, key=natural))
            for _, _, es in same) + ".")
    out.append("")
    out.append("**Categories**")
    out.append("")
    out.append("| Category | Mods |")
    out.append("|---|---|")
    for c, ids in rep.categories:
        out.append("| `%s` | %s |" % (c, ", ".join("`%s`" % i for i in ids)))
    out.append("")
    out.append("**All functions touched**")
    out.append("")
    out.append("| Cubase function | Mods: how | Core |")
    out.append("|---|---|---|")
    for name, mu, cats, core in rows:
        out.append("| `%s` | %s | %s |" % (name, how_text(mu), core))
    out.append("")
    out.append("**Classes touched** (type check = `isTypeOf` on the class name, vtable = lookup by RTTI name or a slot call)")
    out.append("")
    out.append("| Class | Mods: how |")
    out.append("|---|---|")
    for cls, mu in rep.class_rows():
        out.append("| `%s` | %s |" % (cls, how_text(mu)))
    out.append("")
    nums = [t for t in rep.touched if t[0] == "number"]
    out.append("Core: *hooked* = the core hooks the function (see above), *map* = it is in the core's symbol map, *not in map* = the mod "
               "brings its own address. Field offsets, sizes, flags and slot numbers are not listed here; the scanner's text report "
               "lists the ones several mods use (%d now)." % len(nums))
    out.append(BLOCK_END)
    return "\n".join(out)


def update_list(list_path, block, check_only):
    """True when the list file already has this block; else rewrites the block (not with check_only) and returns False."""
    path = Path(list_path)
    try:
        text = path.read_text(encoding="utf-8")
    except OSError as e:
        raise ScanError("cannot read the list file %s (%s); pass --list" % (path, e.strerror or e))
    before, old, after = extract_block(text)
    if old is None:
        raise ScanError("%s has no %s ... %s block: add the two marker lines where the list belongs" % (path, BLOCK_BEGIN, BLOCK_END))
    if old == block:
        return True
    if not check_only:
        path.write_bytes((before + block + after).encode("utf-8"))
    return False


# ---------------------------------------------------------------------------------------------------------------------

def main(argv=None):
    ap = argparse.ArgumentParser(description="Compare the Cubase touchpoint tables (cubase.json) of mods with each other and with the core.",
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__.split("\n\n", 1)[1])
    ap.add_argument("tables", nargs="*", help="cubase.json files, or mod folders that contain one")
    ap.add_argument("--mods-dir", help="compare every <dir>/<mod>/cubase.json")
    ap.add_argument("--core-map", default=str(DEFAULT_CORE_MAP), help="symbols.cpp of the core, or a maps/<version>.json (default: next to this script)")
    ap.add_argument("--guide", default=str(DEFAULT_GUIDE), help="MODS.md: the table of functions the core hooks (default: next to this script)")
    ap.add_argument("--list", default=str(DEFAULT_LIST), help="the docs file that holds the generated list (default: next to this script)")
    ap.add_argument("--focus", metavar="MOD", help="list only findings that involve this mod id")
    ap.add_argument("--no-published", action="store_true", help="do not read the generated list as further mods")
    ap.add_argument("--markdown", action="store_true", help="print the generated list (the block of the list file) instead of the text report")
    ap.add_argument("--update-md", action="store_true", help="rewrite the generated block of the list file (nothing else in the file)")
    ap.add_argument("--check", "--check-md", dest="check_md", action="store_true", help="exit 1 when the generated block of the list file is not what this scan gives")
    ap.add_argument("--strict", action="store_true", help="exit 1 when there is a duplicate, a conflict or a hook the core also has")
    args = ap.parse_args(argv)
    try:
        files = find_mod_files(args.tables, args.mods_dir)
        if not files and not (args.update_md or args.check_md):
            ap.error("give at least one cubase.json (or --mods-dir)")
        if (args.update_md or args.check_md) and not files:
            ap.error("--update-md and --check need the tables of the mods the list covers: use --mods-dir")
        core = load_core_map(args.core_map)
        hooks = load_core_hooks(args.guide)
        mods = [load_mod_json(f) for f in files]
        ids = [m.id for m in mods]
        if len(set(ids)) != len(ids):
            raise ScanError("two tables name the same mod: %s" % ", ".join(sorted({i for i in ids if ids.count(i) > 1})))
        if not (args.update_md or args.check_md or args.markdown or args.no_published):
            mods += published_mods(args.list, skip_ids=set(ids))
        rep = Report(mods, core, hooks)
        if args.update_md or args.check_md or args.markdown:
            block = render_markdown(rep)
            if args.markdown and not (args.update_md or args.check_md):
                sys.stdout.write(block + "\n")
            else:
                same = update_list(args.list, block, check_only=args.check_md)
                if args.check_md:
                    print("the list in %s is %s" % (args.list, "current" if same else "STALE: run reuse_scan.py --update-md"))
                    return 0 if same else 1
                print("the list in %s %s" % (args.list, "was already current" if same else "was rewritten"))
            return 0
        sys.stdout.write(render_text(rep, args.focus))
        if args.strict and (rep.core_findings or rep.hook_hits):
            return 1
        return 0
    except ScanError as e:
        sys.stderr.write("reuse_scan: %s\n" % e)
        return 2


if __name__ == "__main__":
    sys.exit(main())
