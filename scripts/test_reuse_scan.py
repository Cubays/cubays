"""Tests of reuse_scan.py with synthetic tables, offline. Run:  python -I test_reuse_scan.py
The last test reads the real core map (loader/src/symbols.cpp) when this folder sits in the Cubays source; it is skipped
otherwise."""
import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import reuse_scan as rs  # noqa: E402

CORE_CPP = r'''
// a comment with F("Not::Real", 0x1, "00") in it
static void fill(Map& m)
{
    auto F = [&](const char* n, uint32_t rva, const char* sig, int adj = 0) {};
    F("Core::alpha", 0x1000, "48 89 5C 24 08 "   // joined
                             "57 48 83 EC 20");
    F("Core::alias", 0x2000, "40 53 48 83 EC 20", 4);
    /* block comment F("Hidden", 0x3, "00") */
    F("Core::hooked", 0x3000, "48 8B C4 48 89 58 08");
    C("Core::callSite", 0x4000, "E8 ? ? ? ? 48 8B D8", 0);
    G("Core::global", 0x5000, "48 8B 05 ? ? ? ?", 0, 3, 7);
    m.build = "16.0.10.208";
    m.offsets = {
        { "Wheel.size", 0x40 },
        { "Wheel.vslot.spin", 12 },
        { "Port.draw", 136 },
    };
}
'''

GUIDE = '''# Guide

### Cubase functions the core hooks

Some prose.

| Cubase function | Hook | Use instead |
|---|---|---|
| `Core::hooked` | own hook | `service` |
| `Other::fn`, `Other::fn2` | chained | `event` |

### Next section
| `Not::AHook` | own hook | x |

## Cubase functions mods touch

Nothing generated here: the list is a file of its own.
'''

LIST = '''# Cubase functions the mods touch

Prose before.

<!-- reuse-scan:begin: generated -->
old
<!-- reuse-scan:end -->

Prose after.
'''


def run_main(args):
    """rs.main with its output and error text swallowed; returns the exit code."""
    with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
        return rs.main(args)


def mod_json(ident, symbols=None, offsets=None, patches=None, vtables=None, classes=None):
    d = {"mod": ident, "build": "16.0.10.208", "symbols": symbols or {}}
    if offsets:
        d["offsets"] = offsets
    if patches:
        d["patches"] = patches
    if vtables:
        d["vtables"] = vtables
    if classes:
        d["classes"] = classes
    return d


def sym(rva, sig, use, cat, kind="func"):
    return {"rva": rva, "sig": sig, "kind": kind, "use": use, "categories": [cat]}


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        (self.dir / "symbols.cpp").write_text(CORE_CPP, encoding="utf-8")
        (self.dir / "MODS.md").write_text(GUIDE, encoding="utf-8")
        (self.dir / "LIST.md").write_text(LIST, encoding="utf-8")

    def tearDown(self):
        self.tmp.cleanup()

    def scan(self, *mods):
        files = []
        for i, d in enumerate(mods):
            f = self.dir / ("m%d" % i) / "cubase.json"
            f.parent.mkdir()
            f.write_text(json.dumps(d), encoding="utf-8")
            files.append(f)
        core = rs.load_core_map(self.dir / "symbols.cpp")
        hooks = rs.load_core_hooks(self.dir / "MODS.md")
        return rs.Report([rs.load_mod_json(f) for f in files], core, hooks)

    def names(self, rep):
        return {(g, n) for g, n, _ in rep.touched}


class CoreMapParsing(Base):
    def test_symbols_offsets_and_build(self):
        cm = rs.load_core_map(self.dir / "symbols.cpp")
        self.assertEqual(cm.build, "16.0.10.208")
        self.assertEqual(list(cm.symbols), ["Core::alpha", "Core::alias", "Core::hooked", "Core::callSite", "Core::global"])
        self.assertEqual(cm.symbols["Core::alpha"]["sig"], "48 89 5C 24 08 57 48 83 EC 20")   # literals joined, comment gone
        self.assertEqual(cm.symbols["Core::alias"]["adjust"], 4)
        self.assertEqual(cm.symbols["Core::callSite"]["kind"], "call")
        self.assertEqual(cm.symbols["Core::global"]["kind"], "global")
        self.assertEqual(cm.numbers, {"Wheel.size": 0x40, "Wheel.vslot.spin": 12, "Port.draw": 136})

    def test_comments_do_not_count(self):
        cm = rs.load_core_map(self.dir / "symbols.cpp")
        self.assertNotIn("Not::Real", cm.symbols)
        self.assertNotIn("Hidden", cm.symbols)

    def test_a_computed_argument_stops_the_scan(self):
        bad = CORE_CPP.replace('F("Core::alias", 0x2000,', 'F("Core::alias", base + 0x2000,')
        with self.assertRaises(rs.ScanError):
            rs.parse_symbols_cpp(bad)

    def test_a_name_twice_stops_the_scan(self):
        with self.assertRaises(rs.ScanError):
            rs.parse_symbols_cpp(CORE_CPP.replace('"Core::alias"', '"Core::alpha"'))

    def test_not_a_map(self):
        with self.assertRaises(rs.ScanError):
            rs.parse_symbols_cpp("int main() { return 0; }")

    def test_map_json(self):
        text = json.dumps({"build": "1", "symbols": {"A::b": {"rva": "0x10", "sig": "AA BB", "kind": "func"}}, "offsets": {"X.y": 4}})
        cm = rs.parse_map_json(text, "m.json")
        self.assertEqual(cm.symbols["A::b"]["rva"], 16)
        self.assertEqual(cm.numbers["X.y"], 4)

    def test_core_hooks_table(self):
        hooks = rs.load_core_hooks(self.dir / "MODS.md")
        self.assertEqual(hooks, {"Core::hooked": "own hook", "Other::fn": "chained", "Other::fn2": "chained"})


class Overlaps(Base):
    def test_overlap_by_name_with_kinds(self):
        a = mod_json("alpha", {"Shared::fn": sym("0x9000", "AA BB CC", ["hook"], "paint")})
        b = mod_json("beta", {"Shared::fn": sym("0x9000", "AA BB CC", ["call", "hook"], "paint"), "Only::beta": sym("0x9100", "DD EE", ["call"], "other")})
        rep = self.scan(a, b)
        self.assertIn(("function", "Shared::fn"), self.names(rep))
        self.assertNotIn(("function", "Only::beta"), self.names(rep))
        text = rep.function_rows()
        row = [r for r in text if r[0] == "Shared::fn"][0]
        self.assertEqual({m: set(u) for m, u in row[1].items()}, {"alpha": {"hook"}, "beta": {"call", "hook"}})
        self.assertEqual(rep.same_value, [])         # one name, one value: not a second finding
        self.assertEqual([c for c, ids in rep.categories if len(ids) >= 2], ["paint"])

    def test_overlap_by_value_under_different_names(self):
        a = mod_json("alpha", {"Mine::pen": sym("0x9000", "AA BB CC", ["call"], "paint")},
                     offsets={"Port.draw": 136, "GTK::Port.size": 8})
        b = mod_json("beta", {"Theirs::makePen": sym("0x9000", "AA BB CC", ["call"], "paint"),
                              "Theirs::sameBytes": sym("0x9500", "11 22 33", ["call"], "x")},
                     offsets={"GTK::Port.draw": 136, "Port.size": 9})
        a["symbols"]["Mine::otherAddr"] = sym("0x9600", "11 22 33", ["call"], "x")
        rep = self.scan(a, b)
        basis = {(b_, str(k)) for b_, k, _ in rep.same_value}
        self.assertIn(("address", str(0x9000)), basis)
        self.assertIn(("signature", "11 22 33"), basis)
        self.assertIn(("number", str(("port.draw", 136))), basis)
        self.assertNotIn(("number", str(("port.size", 8))), basis)      # same field, other value: not the same site
        self.assertEqual(self.names(rep), set())                       # no name is shared

    def test_hook_on_a_function_the_core_hooks(self):
        a = mod_json("alpha", {"Core::hooked": sym("0x3000", "48 8B C4 48 89 58 08", ["hook"], "x"),
                               "Other::fn": sym("0x7000", "AA", ["call"], "x"),
                               "Renamed::hooked": sym("0x3000", "48 8B C4 48 89 58 08", ["patch"], "x")})
        rep = self.scan(a)
        hits = {(e.name, hn, how) for e, hn, kind, how in rep.hook_hits}
        self.assertEqual(hits, {("Core::hooked", "Core::hooked", "by name"), ("Renamed::hooked", "Core::hooked", "by address")})

    def test_hook_overlap_with_a_published_mod(self):
        a = mod_json("alpha", {"Shared::fn": sym("0x9000", "AA BB CC", ["hook"], "paint")})
        rep = self.scan(a)
        guide = self.dir / "LIST.md"
        # a list that already names beta as a mod hooking Shared::fn joins the scan as names only
        guide.write_text(LIST.replace("old", "**All functions touched**\n\n| Cubase function | Mods: how | Core |\n|---|---|---|\n"
                                       "| `Shared::fn` | beta: hook | map |\n\n**Categories**\n\n| Category | Mods |\n|---|---|\n| `paint` | `beta` |\n"),
                         encoding="utf-8")
        mods = [rs.load_mod_json(self.dir / "m0" / "cubase.json")]
        mods += rs.published_mods(guide)
        rep = rs.Report(mods, rep.core, rs.load_core_hooks(self.dir / "MODS.md"))
        self.assertIn(("function", "Shared::fn"), self.names(rep))
        self.assertEqual([c for c, ids in rep.categories if len(ids) >= 2], ["paint"])

    def test_patches_over_the_same_bytes(self):
        a = mod_json("alpha", patches={"P1": {"symbol": "Fn::x", "offset": 0x10, "expect": "74 05", "replace": "EB 05", "category": "c"}})
        b = mod_json("beta", patches={"P9": {"symbol": "Fn::x", "offset": 0x11, "expect": "05 90", "replace": "90 90", "category": "c"}})
        rep = self.scan(a, b)
        self.assertEqual([fn for fn, _ in rep.patch_overlaps], ["Fn::x"])
        self.assertIn(("function", "Fn::x"), self.names(rep))


class TextReport(Base):
    def test_titles_count_findings_not_lines(self):
        a = mod_json("alpha", {"Shared::fn": sym("0x9000", "AA BB CC", ["hook"], "paint"), "Shared::two": sym("0x9100", "DD", ["call"], "paint")})
        b = mod_json("beta", {"Shared::fn": sym("0x9000", "AA BB CC", ["hook"], "paint"), "Shared::two": sym("0x9100", "DD", ["call"], "paint")})
        text = rs.render_text(self.scan(a, b))
        self.assertIn("Cubase functions touched by two or more mods (2)", text)
        self.assertIn("      core: not in map", text)
        self.assertIn("Categories used by two or more mods (1)", text)
        self.assertIn("alpha          hook", text)

    def test_focus_limits_the_findings(self):
        a = mod_json("alpha", {"Shared::fn": sym("0x9000", "AA", ["hook"], "x")})
        b = mod_json("beta", {"Shared::fn": sym("0x9000", "AA", ["hook"], "x")})
        c = mod_json("gamma", {"Own::fn": sym("0x9900", "BB", ["hook"], "y")})
        rep = self.scan(a, b, c)
        self.assertIn("(1)", rs.render_text(rep, "alpha").split("\n")[2])
        self.assertIn("(0)", rs.render_text(rep, "gamma").split("\n")[2])


class AgainstTheCoreMap(Base):
    def kinds(self, rep):
        return {(e.name, k) for e, k, _ in rep.core_findings}

    def test_duplicate_of_a_core_entry_under_another_name(self):
        a = mod_json("alpha", {"My::alpha": sym("0x1000", "AA", ["call"], "c"),                          # core address
                               "My::alias": sym("0x8888", "40 53 48 83 EC 20", ["call"], "c")},           # core signature
                     offsets={"Wheel.slot.spin": 12, "Wheel.vslot.spin": 12, "Port.draw": 136})
        rep = self.scan(a)
        found = self.kinds(rep)
        self.assertIn(("My::alpha", "duplicate"), found)
        self.assertIn(("My::alias", "duplicate"), found)
        self.assertNotIn(("Wheel.vslot.spin", "duplicate"), found)    # same name, same value: a reference
        self.assertNotIn(("Port.draw", "duplicate"), found)
        self.assertEqual(rep.references["alpha"], 2)

    def test_reference_by_name_is_fine(self):
        a = mod_json("alpha", {"Core::alpha": sym("0x1000", "48 89 5C 24 08 57 48 83 EC 20", ["hook"], "c")},
                     offsets={"Wheel.size": 0x40})
        rep = self.scan(a)
        self.assertEqual(rep.core_findings, [])
        self.assertEqual(rep.references["alpha"], 2)

    def test_same_name_other_value_is_a_conflict(self):
        a = mod_json("alpha", {"Core::alpha": sym("0x1234", "AA", ["call"], "c")}, offsets={"Wheel.size": 0x41})
        rep = self.scan(a)
        self.assertEqual(self.kinds(rep), {("Core::alpha", "conflict"), ("Wheel.size", "conflict")})

    def test_a_kind_that_differs_from_the_core_map_is_a_conflict(self):
        a = mod_json("alpha", {"Core::alpha": sym("0x1000", "48 89 5C 24 08 57 48 83 EC 20", ["call"], "c", kind="call"),
                               "Core::callSite": sym("0x4000", "E8 ? ? ? ? 48 8B D8", ["call"], "c", kind="call")})
        rep = self.scan(a)
        self.assertEqual(self.kinds(rep), {("Core::alpha", "conflict")})
        self.assertIn("kind func", [t for _, _, t in rep.core_findings][0])

    def test_a_slot_that_holds_a_mapped_function_by_raw_address(self):
        a = mod_json("alpha", vtables={"Cls.vtable.slot": {"rtti": ".?AVCls@@", "offset": 0, "slot": 3, "holdsRva": "0x2000"}})
        rep = self.scan(a)
        self.assertEqual(self.kinds(rep), {("Cls.vtable.slot", "duplicate")})


class CleanTable(Base):
    def test_a_clean_table_reports_nothing(self):
        a = mod_json("alpha", {"Mine::one": sym("0x9000", "AA BB CC", ["hook"], "alpha_only"), "Mine::two": sym("0x9100", "DD EE FF", ["call"], "alpha_only")},
                     offsets={"Mine.size": 4}, classes={"MyClass": {"category": "alpha_only"}})
        b = mod_json("beta", {"Beta::one": sym("0xA000", "01 02 03", ["call"], "beta_only")})
        rep = self.scan(a, b)
        self.assertEqual(rep.touched, [])
        self.assertEqual(rep.same_value, [])
        self.assertEqual(rep.core_findings, [])
        self.assertEqual(rep.hook_hits, [])
        self.assertEqual([c for c, ids in rep.categories if len(ids) >= 2], [])
        self.assertEqual(run_main(["--core-map", str(self.dir / "symbols.cpp"), "--guide", str(self.dir / "MODS.md"), "--list", str(self.dir / "LIST.md"), "--strict",
                                  str(self.dir / "m0" / "cubase.json"), str(self.dir / "m1" / "cubase.json")]), 0)

    def test_strict_fails_on_a_duplicate(self):
        a = mod_json("alpha", {"My::alpha": sym("0x1000", "AA", ["call"], "c")})
        self.scan(a)
        self.assertEqual(run_main(["--core-map", str(self.dir / "symbols.cpp"), "--guide", str(self.dir / "MODS.md"), "--list", str(self.dir / "LIST.md"), "--strict",
                                  str(self.dir / "m0" / "cubase.json")]), 1)


class GuideBlock(Base):
    def run_scan(self, *flags):
        return run_main(["--core-map", str(self.dir / "symbols.cpp"), "--guide", str(self.dir / "MODS.md"), "--list", str(self.dir / "LIST.md"),
                        str(self.dir / "m0" / "cubase.json"), str(self.dir / "m1" / "cubase.json")] + list(flags))

    def setUp(self):
        super().setUp()
        self.scan(mod_json("alpha", {"Shared::fn": sym("0x9000", "AA BB CC", ["hook"], "paint")}),
                  mod_json("beta", {"Shared::fn": sym("0x9000", "AA BB CC", ["call"], "paint")}))

    def test_check_finds_a_stale_block_and_update_fixes_only_the_block(self):
        self.assertEqual(self.run_scan("--check"), 1)
        before = (self.dir / "LIST.md").read_text(encoding="utf-8")
        guide = (self.dir / "MODS.md").read_text(encoding="utf-8")
        self.assertEqual(self.run_scan("--update-md"), 0)
        after = (self.dir / "LIST.md").read_text(encoding="utf-8")
        self.assertEqual((self.dir / "MODS.md").read_text(encoding="utf-8"), guide)       # the guide itself is not touched
        self.assertEqual(after.split(rs.BLOCK_BEGIN)[0], before.split(rs.BLOCK_BEGIN)[0])
        self.assertEqual(after.split(rs.BLOCK_END)[1], before.split(rs.BLOCK_END)[1])
        self.assertIn("`Shared::fn` | alpha: hook; beta: call", after)
        self.assertEqual(self.run_scan("--check"), 0)

    def test_a_changed_table_makes_the_block_stale_again(self):
        self.run_scan("--update-md")
        (self.dir / "m1" / "cubase.json").write_text(json.dumps(mod_json("beta", {"Shared::fn": sym("0x9000", "AA BB CC", ["hook"], "paint")})),
                                                      encoding="utf-8")
        self.assertEqual(self.run_scan("--check"), 1)

    def test_the_block_is_read_back_as_names(self):
        self.run_scan("--update-md")
        mods = {m.id: m for m in rs.published_mods(self.dir / "LIST.md")}
        self.assertEqual(set(mods), {"alpha", "beta"})
        self.assertEqual({e.name for e in mods["alpha"].entries}, {"Shared::fn"})
        self.assertEqual(mods["beta"].published_categories, ["paint"])

    def test_the_list_without_markers_is_an_error(self):
        (self.dir / "LIST.md").write_text("# List\n", encoding="utf-8")
        self.assertEqual(self.run_scan("--check"), 2)

    def test_the_block_has_no_addresses_or_signatures(self):
        block = rs.render_markdown(rs.Report([rs.load_mod_json(self.dir / "m0" / "cubase.json"), rs.load_mod_json(self.dir / "m1" / "cubase.json")],
                                             rs.load_core_map(self.dir / "symbols.cpp"), rs.load_core_hooks(self.dir / "MODS.md")))
        self.assertNotIn("0x9000", block)
        self.assertNotIn("AA BB CC", block)


class BadInput(Base):
    def test_unreadable_table(self):
        f = self.dir / "bad.json"
        f.write_text("{ not json", encoding="utf-8")
        self.assertEqual(run_main(["--core-map", str(self.dir / "symbols.cpp"), "--guide", str(self.dir / "MODS.md"), "--list", str(self.dir / "LIST.md"), str(f)]), 2)

    def test_missing_core_map(self):
        f = self.dir / "t.json"
        f.write_text("{}", encoding="utf-8")
        self.assertEqual(run_main(["--core-map", str(self.dir / "nope.cpp"), "--guide", str(self.dir / "MODS.md"), "--list", str(self.dir / "LIST.md"), str(f)]), 2)


class RealCoreMap(unittest.TestCase):
    def test_real_symbols_cpp(self):
        path = rs.DEFAULT_CORE_MAP
        if not path.is_file():
            self.skipTest("not inside the Cubays source")
        text = path.read_text(encoding="utf-8")
        cm = rs.parse_symbols_cpp(text, str(path))
        # every F( / C( / G( call of the map file was read: count the call openings the tokenizer sees
        toks = rs.tokenize_cpp(text)
        calls = sum(1 for i, t in enumerate(toks[:-2]) if t[0] == "i" and t[1] in ("F", "C", "G") and toks[i + 1][1] == "(" and toks[i + 2][0] == "s")
        self.assertEqual(len(cm.symbols), calls)
        self.assertGreater(len(cm.symbols), 300)
        self.assertGreater(len(cm.numbers), 300)


if __name__ == "__main__":
    unittest.main()
