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
