// Offline selftest of the pure key-command logic (keycmd_logic.cpp). No Cubase. Exit code 0 = all passed.
#include <cstdio>
#include <string>
#include "keycmd_logic.h"

using namespace cucu::keycmd;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static const char* kXml = R"(<?xml version="1.0" encoding="utf-8"?>
<KeyCommands>
   <list name="Categories" type="list">
      <item>
         <string name="Name" value="Edit"/>
         <list name="Commands" type="list">
            <item>
               <string name="Name" value="cuantify.togglePitchLock"/>
               <string name="Key" value="F14" wide="true"/>
            </item>
         </list>
      </item>
      <item>
         <string name="Name" value="Cubays"/>
         <list name="Commands" type="list">
            <item>
               <string name="Name" value="cuantify.togglePitchLock"/>
               <string name="Key" value="F15" wide="true"/>
            </item>
            <item>
               <string name="Name" value="probe.cleared"/>
            </item>
            <item>
               <string name="Name" value="probe.two&amp;keys"/>
               <list name="Key" type="string">
                  <item>
                     <string name="Name" value="NotACommand"/>
                  </item>
               </list>
            </item>
         </list>
      </item>
   </list>
   <list name="Macros" type="list">
      <item>
         <string name="Name" value="Cubays"/>
         <list name="Commands" type="list">
            <item>
               <string name="Name" value="macro.step"/>
            </item>
         </list>
      </item>
   </list>
</KeyCommands>
)";

int main()
{
    // ids and names
    CHECK(validId("togglePitchLock"));
    CHECK(validId("a.b-c_9"));
    CHECK(!validId(""));
    CHECK(!validId("with space"));
    CHECK(!validId("ümlaut"));
    CHECK(!validId(std::string(65, 'a')));
    CHECK(validId(std::string(64, 'a')));
    CHECK(commandName("cuantify", "togglePitchLock") == "cuantify.togglePitchLock");
    CHECK(displayText("Cuantify", "Toggle pitch lock", "开关音高锁定", true) == "Cuantify - 开关音高锁定");
    CHECK(displayText("Cuantify", "Toggle pitch lock", "开关音高锁定", false) == "Cuantify - Toggle pitch lock");
    CHECK(displayText("Cuantify", "Toggle pitch lock", "", true) == "Cuantify - Toggle pitch lock");
    CHECK(displayText("M", "", "仅中文", false) == "M - 仅中文");

    // which mods register commands: on and made for this Cubase build, nothing else
    CHECK(commandsWanted(true, true));
    CHECK(!commandsWanted(false, true));     // switched off (or off after a crash)
    CHECK(!commandsWanted(true, false));     // refused: "cubase" pin does not match the running build
    CHECK(!commandsWanted(false, false));
    CHECK(commandsWanted(true, true, false));
    CHECK(!commandsWanted(true, true, true));      // built for a newer host API: refused when its manifest is read, so at Cubase start too
    CHECK(!commandsWanted(false, true, true));
    {
        // A refused (newer API) mod's bindings are frozen like an incompatible one's: not captured while its commands are not wanted
        const std::map<std::string, std::string> modOf{ { "new.cmd", "new" }, { "ok.cmd", "ok" } };
        const std::set<std::string> wantedMods{ commandsWanted(true, true, true) ? "new" : "", "ok" };
        std::set<std::string> w2;
        for (auto& id : wantedMods) if (!id.empty()) w2.insert(id);
        auto cap = capturable(modOf, w2, nullptr);
        CHECK(!cap.count("new.cmd") && cap.count("ok.cmd"));
    }
    {
        // A mod off for a session is not declared: Cubase drops its binding from the file at quit, the shadow keeps it
        // (entries of undeclared commands stay) and puts it back once the mod is declared again and the file lacks it.
        Shadow sh;
        sh["a.cmd"] = { 0x01960066u };
        std::map<std::string, std::vector<uint32_t>> live;                  // session with the mod off: nothing live
        CHECK(!mergeLive(sh, std::set<std::string>{}, live, false));
        CHECK(sh.count("a.cmd") && sh["a.cmd"].size() == 1 && sh["a.cmd"][0] == 0x01960066u);
        auto plan = restorePlan(sh, std::set<std::string>{}, std::set<std::string>{ "a.cmd" });   // next session: on again
        CHECK(plan.size() == 1 && plan[0].first == "a.cmd" && plan[0].second == 0x01960066u);
        CHECK(restorePlan(sh, std::set<std::string>{}, std::set<std::string>{}).empty());          // still off: nothing put back
    }

    // The owner's rules for a mod's kept bindings (2026-12-19).
    {
        // 2: kept while the mod is off, whatever the dialog shows. A command whose mod is off (or refused, or uninstalled) is
        // left out of the capture, so a binding the user edits in the dialog meanwhile never reaches the kept copy.
        std::map<std::string, std::string> modOf{ { "a.one", "a" }, { "a.two", "a" }, { "b.x", "b" } };
        auto cap = capturable(modOf, std::set<std::string>{ "b" });                 // mod a is off, b is on
        CHECK(cap.size() == 1 && cap.count("b.x"));
        CHECK(capturable(modOf, std::set<std::string>{}).empty());
        CHECK(capturable(modOf, std::set<std::string>{ "a", "b" }).size() == 3);
        Shadow sh;
        sh["a.one"] = { 0x079A006Au };
        sh["b.x"] = { 0x0100006Bu };
        std::map<std::string, std::vector<uint32_t>> live{ { "a.one", { 0x0100006Cu } }, { "b.x", {} } };   // dialog edits
        CHECK(mergeLive(sh, cap, live, false));
        CHECK(sh["a.one"].size() == 1 && sh["a.one"][0] == 0x079A006Au);               // a: as when it was turned off
        CHECK(sh["b.x"].empty());                                                      // b: cleared by the user, recorded
        // 3: on again (the file does not list it any more): the kept key is put back
        auto plan = restorePlan(sh, std::set<std::string>{}, std::set<std::string>{ "a.one" });
        CHECK(plan.size() == 1 && plan[0].second == 0x079A006Au);
        // ... and a binding the user cleared stays cleared
        CHECK(restorePlan(sh, std::set<std::string>{}, std::set<std::string>{ "b.x" }).empty());
        // 4: an uninstall deletes the mod's kept bindings, nothing else
        CHECK(forgetCommands(sh, std::set<std::string>{ "a.one", "a.two" }));
        CHECK(!sh.count("a.one") && sh.count("b.x"));
        CHECK(!forgetCommands(sh, std::set<std::string>{ "a.one" }));                  // nothing left to delete
        CHECK(restorePlan(sh, std::set<std::string>{}, std::set<std::string>{ "a.one" }).empty());
        // 5: a key that now belongs to another command is not restored, and is reported
        CHECK(keyVerdict("", "a.one") == KeyVerdict::Free);
        CHECK(keyVerdict("Cubays/a.one", "a.one") == KeyVerdict::Ours);
        CHECK(keyVerdict("Edit/Undo", "a.one") == KeyVerdict::Other);
        CHECK(keyVerdict("Cubays/a.two", "a.one") == KeyVerdict::Other);
    }
    // Rework 2. H1: a mod switched off live keeps its bindings across any number of restarts, whatever Cubase's file lists.
    {
        Shadow sh;
        sh["m.cmd"] = { 0x079A006Au };
        Marks mk;
        mk.held.insert("m.cmd");                                                       // modSwitchedOff wrote the mark
        mk.owner["m.cmd"] = "m";
        // session 1 went on without the mod; its quit saved the command without a key (the user cleared it or gave K away):
        // the file lists it. Without the mark nothing is put back (the bug); with it the kept key is.
        const std::set<std::string> listed{ "m.cmd" }, declared{ "m.cmd" };
        CHECK(restorePlan(sh, listed, declared).empty());
        auto plan = restorePlan(sh, listed, declared, &mk.held);
        CHECK(plan.size() == 1 && plan[0].first == "m.cmd" && plan[0].second == 0x079A006Au);
        // a held command is left out of the capture: a refused restore keeps what was kept
        std::map<std::string, std::string> modOf{ { "m.cmd", "m" } };
        CHECK(capturable(modOf, std::set<std::string>{ "m" }, &mk.held).empty());
        CHECK(capturable(modOf, std::set<std::string>{ "m" }).size() == 1);
        // restart 1 and restart 2 with the mod still off: the file round-trips the mark, the keys and the owner, nothing is put back
        std::string j1 = shadowToJson(sh, &mk);
        Shadow s1; Marks m1;
        CHECK(shadowFromJson(j1, s1, &m1) && s1 == sh && m1.held == mk.held && m1.owner == mk.owner);
        CHECK(restorePlan(s1, listed, std::set<std::string>{}, &m1.held).empty());       // off: not declared
        Shadow s2; Marks m2;
        CHECK(shadowFromJson(shadowToJson(s1, &m1), s2, &m2) && s2 == sh && m2.held.count("m.cmd"));
        // switched on live in session 3: the plan has K again; once restored the mark goes and the file says so
        auto plan3 = restorePlan(s2, listed, declared, &m2.held);
        CHECK(plan3.size() == 1 && plan3[0].second == 0x079A006Au);
        m2.held.erase("m.cmd");
        Marks m3;
        Shadow s3;
        CHECK(shadowFromJson(shadowToJson(s2, &m2), s3, &m3) && m3.held.empty() && s3 == sh);
        CHECK(restorePlan(s3, listed, declared, &m3.held).empty());                      // listed again: the file speaks
        // the key was taken meanwhile: the plan still has it (the owner check then reports it, nothing is bound)
        CHECK(keyVerdict("Edit/Undo", "m.cmd") == KeyVerdict::Other);
        // an old file without the extra lists reads fine, and writing without marks stays the old shape
        Shadow so; Marks mo;
        CHECK(shadowFromJson("{\"version\":1,\"bindings\":{\"a.b\":[\"079A006A\"]}}", so, &mo) && mo.held.empty() && mo.owner.empty() && so.size() == 1);
        CHECK(shadowToJson(sh).find("held") == std::string::npos);
    }
    // L4 / uninstall: the entries of the mod itself, never another mod's (the "a.b"+"c" / "a"+"b.c" clash)
    {
        Shadow sh{ { "a.b.c", { 1 } }, { "a.b", { 2 } }, { "x.y", { 3 } }, { "old.cmd", { 4 } } };
        Marks mk;
        mk.owner["a.b.c"] = "a";                                                        // mod "a", command "b.c"
        mk.owner["a.b"] = "a.b";                                                        // mod "a.b", command ... (own entry)
        mk.owner["x.y"] = "x";
        std::map<std::string, std::string> none;
        auto n1 = namesOfMod("a", sh, mk, none);
        CHECK(n1.size() == 1 && n1.count("a.b.c"));
        auto n2 = namesOfMod("a.b", sh, mk, none);
        CHECK(n2.size() == 1 && n2.count("a.b"));
        // a file from before owners were recorded: the prefix names the entries, unless another mod registered the name this session
        auto n3 = namesOfMod("old", sh, mk, none);
        CHECK(n3.size() == 1 && n3.count("old.cmd"));
        std::map<std::string, std::string> reg{ { "old.cmd", "other" } };
        CHECK(namesOfMod("old", sh, mk, reg).empty());
        CHECK(namesOfMod("nobody", sh, mk, none).empty());
        mk.held.insert("a.b.c");                                                        // held names count, too
        CHECK(namesOfMod("a", sh, mk, none).size() == 1);
        // forgotten + owners + held round-trip
        mk.forgotten.insert("z.q");
        Shadow sr; Marks mr;
        CHECK(shadowFromJson(shadowToJson(sh, &mk), sr, &mr) && mr.forgotten.count("z.q") && mr.owner == mk.owner && mr.held == mk.held);
    }
    // L6: a file that does not parse falls back to the last good copy; neither parsing: start empty, nothing is invented
    {
        Shadow good{ { "m.cmd", { 0x079A006Au } } };
        Marks gm;
        gm.held.insert("m.cmd");
        const std::string goodText = shadowToJson(good, &gm);
        Shadow out; Marks om; int how = -1;
        CHECK(chooseShadow(&goodText, nullptr, out, om, &how) && how == 0 && out == good && om.held.count("m.cmd"));
        const std::string torn = goodText.substr(0, goodText.size() / 2);                 // a write cut short
        CHECK(chooseShadow(&torn, &goodText, out, om, &how) && how == 1 && out == good && om.held.count("m.cmd"));
        const std::string empty;
        CHECK(chooseShadow(&empty, &goodText, out, om, &how) && how == 1 && out == good);
        CHECK(!chooseShadow(&torn, &torn, out, om, &how) && how == 2 && out.empty() && om.held.empty());
        CHECK(!chooseShadow(&torn, nullptr, out, om, &how) && how == 2 && out.empty());
        CHECK(chooseShadow(nullptr, &goodText, out, om, &how) && how == 2 && out.empty());   // no file at all: a first start
    }
    // The uninstall keeps by default: kept bindings of an uninstalled mod stay in the file, held, so a reinstall puts them back
    // whatever the file says; "Delete" removes the entries and records them forgotten (a reinstall brings nothing back).
    {
        Shadow sh{ { "m.cmd", { 0x079A006Au } }, { "n.cmd", { 0x079B006Bu } } };
        Marks mk;
        mk.owner["m.cmd"] = "m"; mk.owner["n.cmd"] = "n";
        mk.held.insert("m.cmd");                                                        // uninstalled with Keep
        const std::set<std::string> listedMissing{ "m.cmd" };
        auto plan = restorePlan(sh, listedMissing, std::set<std::string>{ "m.cmd" }, &mk.held);   // reinstall
        CHECK(plan.size() == 1 && plan[0].second == 0x079A006Au);
        std::map<std::string, std::string> none;
        auto del = namesOfMod("m", sh, mk, none);                                          // uninstalled with Delete
        CHECK(forgetCommands(sh, del));
        CHECK(!sh.count("m.cmd") && sh.count("n.cmd"));
        CHECK(restorePlan(sh, std::set<std::string>{}, std::set<std::string>{ "m.cmd" }, &mk.held).empty());
    }
    // "Delete key commands" while keycommands.json cannot be read: nothing was deleted, so the choice waits for a later start
    CHECK(keyDeletionWaits(true, false));
    CHECK(!keyDeletionWaits(true, true));            // applied
    CHECK(!keyDeletionWaits(false, true));           // kept (the default): nothing waits
    CHECK(!keyDeletionWaits(false, false));
    // keyText: the text of Cubase's Key Commands dialog. Raw values below are the ones read back from keycommands.json on Cubase
    // 16.0.10 after binding the key in the dialog (live), with the dialog's own text beside them.
    CHECK(keyText(0x079A006Au) == "Ctrl+Alt+Shift+J");
    CHECK(keyText(0x052C0000u) == "Ctrl+Shift+F5");                                    // live: F-key
    CHECK(keyText(0x07280000u) == "Ctrl+Alt+Shift+F1");
    CHECK(keyText(0x060B0000u) == "Ctrl+Alt+Left");                                    // live: arrow ("Left", not the table's "Left Arrow")
    CHECK(keyText(0x070C0000u) == "Ctrl+Alt+Shift+Up");
    CHECK(keyText(0x070D0000u) == "Ctrl+Alt+Shift+Right");
    CHECK(keyText(0x070E0000u) == "Ctrl+Alt+Shift+Down");
    CHECK(keyText(0x071D0000u) == "Ctrl+Alt+Shift+Num 5");                             // live: numpad
    CHECK(keyText(0x0722002Au) == "Ctrl+Alt+Shift+Num *");
    CHECK(keyText(0x0723002Bu) == "Ctrl+Alt+Shift+Num +");
    CHECK(keyText(0x0725002Du) == "Ctrl+Alt+Shift+Num -");
    CHECK(keyText(0x0726002Eu) == "Ctrl+Alt+Shift+Num .");
    CHECK(keyText(0x0727002Fu) == "Ctrl+Alt+Shift+Num /");
    CHECK(keyText(0x0700002Cu) == "Ctrl+Alt+Shift+,");                                 // live: punctuation (byte 2 = 0, the character below)
    CHECK(keyText(0x0700002Eu) == "Ctrl+Alt+Shift+.");
    CHECK(keyText(0x0700003Du) == "Ctrl+Alt+Shift+=");
    CHECK(keyText(0x0700002Du) == "Ctrl+Alt+Shift+-");
    CHECK(keyText(0x0700002Fu) == "Ctrl+Alt+Shift+/");
    CHECK(keyText(0x0700005Bu) == "Ctrl+Alt+Shift+[");
    CHECK(keyText(0x07010000u) == "Ctrl+Alt+Shift+Backspace");                         // live: the named keys
    CHECK(keyText(0x07020000u) == "Ctrl+Alt+Shift+Tab");
    CHECK(keyText(0x07040000u) == "Ctrl+Alt+Shift+Return");
    CHECK(keyText(0x07050000u) == "Ctrl+Alt+Shift+Pause");
    CHECK(keyText(0x07060000u) == "Ctrl+Alt+Shift+Esc");
    CHECK(keyText(0x07070020u) == "Ctrl+Alt+Shift+Space");
    CHECK(keyText(0x07090000u) == "Ctrl+Alt+Shift+End");
    CHECK(keyText(0x070A0000u) == "Ctrl+Alt+Shift+Home");
    CHECK(keyText(0x070F0000u) == "Ctrl+Alt+Shift+Page Up");
    CHECK(keyText(0x07100000u) == "Ctrl+Alt+Shift+Page Down");
    CHECK(keyText(0x07160000u) == "Ctrl+Alt+Shift+Del");
    CHECK(keyText(0x07170000u) == "Ctrl+Alt+Shift+Help");
    CHECK(keyText(0x073A0000u) == "Ctrl+Alt+Shift+AppKey");
    CHECK(keyText(0x03930063u) == "Alt+Shift+C");                                      // modifier order: Ctrl, Alt, Shift (live: Alt+Shift+F1)
    CHECK(keyText(0x03280000u) == "Alt+Shift+F1");
    CHECK(keyText(0x01810031u) == "Shift+1");
    CHECK(keyText(0x00910041u) == "A");
    CHECK(keyText(0x0400FFFFu) == "key 0x0400FFFF");                                   // not a key this knows: still named, never guessed
    CHECK(keyText(0x082C0000u) == "key 0x082C0000");                                   // a modifier bit the dialog was not seen to name
    CHECK(keyText(0x004E0000u) == "key 0x004E0000");                                   // past the table, below the characters
    {
        // every table index gives a name; every character from '!' to '~' gives itself (letters upper-cased); every modifier
        // combination 0..7 gives its words in Cubase's order
        for (unsigned i = 1; i <= 77; ++i) {
            std::string t = keyText(i << 16);
            CHECK(!t.empty() && t.compare(0, 3, "key") != 0);
        }
        for (unsigned ch = 0x21; ch <= 0x7E; ++ch) {
            const unsigned want = (ch >= 'a' && ch <= 'z') ? ch - 0x20 : ch;
            std::string t = keyText((ch + 0x50) << 16), p = keyText(ch);
            CHECK(t.size() == 1 && (unsigned)(unsigned char)t[0] == want);
            CHECK(p.size() == 1 && (unsigned)(unsigned char)p[0] == want);
        }
        const char* mods[8] = { "", "Shift+", "Alt+", "Alt+Shift+", "Ctrl+", "Ctrl+Shift+", "Ctrl+Alt+", "Ctrl+Alt+Shift+" };
        for (unsigned m = 0; m < 8; ++m) CHECK(keyText((m << 24) | (0x28u << 16)) == std::string(mods[m]) + "F1");
    }
    {
        ConflictText en = conflictText("Insert Rack - Toggle window", "Ctrl+J", false);
        CHECK(en.title == "Key not restored" && en.lines.size() == 2);
        CHECK(en.lines[0] == "Insert Rack - Toggle window: Ctrl+J was not restored");
        CHECK(en.lines[1] == "The key is now used by another command.");
        ConflictText zhs = conflictText("Insert Rack - 打开/关闭窗口", "Ctrl+J", true);
        CHECK(zhs.title == "快捷键未恢复" && zhs.lines.size() == 2);
        CHECK(zhs.lines[0].find("Insert Rack - 打开/关闭窗口") == 0 && zhs.lines[0].find("Ctrl+J") != std::string::npos);
    }

    // Key Commands.xml scan: only the Cubays category of Categories, any key form, not Macros, not other categories
    bool ok = false;
    auto l = listedCommands(kXml, kCategory, &ok);
    CHECK(ok);
    CHECK(l.size() == 3);
    CHECK(l.count("cuantify.togglePitchLock"));
    CHECK(l.count("probe.cleared"));
    CHECK(l.count("probe.two&keys"));
    CHECK(!l.count("NotACommand"));
    CHECK(!l.count("macro.step"));
    auto e = listedCommands(kXml, "Edit", &ok);
    CHECK(e.size() == 1 && e.count("cuantify.togglePitchLock"));
    listedCommands("<html></html>", kCategory, &ok);
    CHECK(!ok);
    CHECK(listedCommands("<?xml version=\"1.0\"?>\n<KeyCommands>\n</KeyCommands>\n", kCategory, &ok).empty() && ok);

    // shadow round trip
    Shadow s{ { "cuantify.togglePitchLock", { 0x430000u } }, { "probe.two", { 0x1u, 0x80002Au } }, { "probe.cleared", {} } };
    Shadow r;
    CHECK(shadowFromJson(shadowToJson(s), r));
    CHECK(r == s);
    CHECK(shadowFromJson(shadowToJson(Shadow{}), r) && r.empty());
    CHECK(!shadowFromJson("not json", r));
    CHECK(!shadowFromJson("{\"version\":1}", r));

    // restore plan: declared and not listed only; a listed command (bound or cleared) is never restored
    Shadow sh{ { "a.listed", { 1 } }, { "a.dropped", { 2, 3 } }, { "a.cleared", {} }, { "gone.mod", { 4 } } };
    auto plan = restorePlan(sh, { "a.listed" }, { "a.listed", "a.dropped", "a.cleared" });
    CHECK(plan.size() == 2);
    CHECK(plan.size() == 2 && plan[0].first == "a.dropped" && plan[0].second == 2 && plan[1].second == 3);
    CHECK(restorePlan(sh, {}, {}).empty());

    // live merge: declared commands follow the live state (cleared -> empty entry), others are kept
    Shadow m{ { "a.x", { 1 } }, { "other.y", { 9 } } };
    CHECK(mergeLive(m, { "a.x", "a.new" }, { { "a.new", { 5 } } }));
    CHECK(m["a.x"].empty() && m["a.new"] == std::vector<uint32_t>{ 5 } && m["other.y"] == std::vector<uint32_t>{ 9 });
    CHECK(!mergeLive(m, { "a.x", "a.new" }, { { "a.new", { 5 } } }));
    Shadow n;
    CHECK(!mergeLive(n, { "a.never" }, {}));                      // never bound: nothing recorded
    CHECK(n.empty());
    Shadow kb{ { "a.x", { 1 } }, { "a.y", { 2 } } };              // file unreadable: bindings are never cleared
    CHECK(mergeLive(kb, { "a.x", "a.y" }, { { "a.y", { 3 } } }, true));
    CHECK(kb["a.x"] == std::vector<uint32_t>{ 1 } && kb["a.y"] == std::vector<uint32_t>{ 3 });

    // once per press
    constexpr unsigned kDown = 0x100, kUp = 0x101, kSysDown = 0x104, kSysUp = 0x105, kTimer = 0x113, kPosted = 0x8001;
    const intptr_t kRepeat = intptr_t(1) << 30;
    const uintptr_t vkF15 = 0x7E, vkA = 0x41;
    KeyState k;
    FireState f;
    observe(k, kDown, vkF15, 0x00570001);
    CHECK(shouldFire(k, f));                                       // fresh press
    CHECK(!shouldFire(k, f));                                      // same message again
    observe(k, kDown, vkF15, 0x00570001 | kRepeat);
    CHECK(!shouldFire(k, f));                                      // auto-repeat
    observe(k, kDown, vkF15, kRepeat);
    CHECK(!shouldFire(k, f));
    observe(k, kUp, vkF15, 0xC0570001);
    observe(k, kDown, vkF15, 0x00570001);
    CHECK(shouldFire(k, f));                                       // released and pressed again
    observe(k, kSysDown, vkA, 0x20380001);
    CHECK(shouldFire(k, f));                                       // Alt+key
    observe(k, kSysDown, vkA, 0x20380001 | kRepeat);
    CHECK(!shouldFire(k, f));
    observe(k, kSysUp, vkA, 0xE0380001);
    observe(k, kTimer, 0, 0);
    CHECK(shouldFire(k, f));                                       // macro / remote: no key held, always fires
    CHECK(shouldFire(k, f));

    // posted-action mode: the command runs from a later posted message, one per key-down incl. repeats
    KeyState p;
    FireState g;
    observe(p, kDown, vkF15, 0x00570001);                          // fresh press: no call yet
    observe(p, kPosted, 0, 0);
    CHECK(shouldFire(p, g));                                       // first PerformAction of the press
    observe(p, kDown, vkF15, 0x00570001 | kRepeat);
    observe(p, kPosted, 0, 0);
    CHECK(!shouldFire(p, g));                                      // repeat's PerformAction, key still down
    observe(p, kDown, vkF15, 0x00570001 | kRepeat);
    observe(p, kPosted, 0, 0);
    CHECK(!shouldFire(p, g));
    observe(p, kUp, 0x41, 0xC0380001);                             // another key's key-up: still held
    observe(p, kPosted, 0, 0);
    CHECK(!shouldFire(p, g));
    observe(p, kUp, vkF15, 0xC0570001);
    observe(p, kPosted, 0, 0);
    CHECK(shouldFire(p, g));                                       // after the key-up: a macro / late action fires
    observe(p, kDown, vkF15, 0x00570001);
    observe(p, kPosted, 0, 0);
    CHECK(shouldFire(p, g));                                       // next press
    observe(p, kUp, vkF15, 0xC0570001);
    observe(p, kDown, vkF15, 0x00570001);                          // quick: down, up, then both actions
    observe(p, kUp, vkF15, 0xC0570001);
    observe(p, kPosted, 0, 0);
    CHECK(shouldFire(p, g));
    observe(p, kDown, vkF15, 0x00570001);                          // held, then Alt+Tab away: the key-up never comes
    observe(p, kPosted, 0, 0);
    CHECK(shouldFire(p, g));
    observe(p, kTimer, 0, 0);
    CHECK(!shouldFire(p, g, true));                                // Windows still says down: same press
    CHECK(shouldFire(p, g, false));                                // released elsewhere: remote / macro fire again
    CHECK(shouldFire(p, g, false));

    std::printf("keycmd selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
