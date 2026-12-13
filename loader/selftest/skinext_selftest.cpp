// Offline selftest of the pure skin-extension logic (skinext_logic.cpp). No Cubase. Exit code 0 = all passed.
#include <cstdio>
#include <string>
#include <vector>
#include <cubays/cubays.h>
#include "skinext_logic.h"

using namespace cucu::skinext::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main()
{
    // Validation helpers
    CHECK(validTemplateName("ColorSelectorPopupPanel"));
    CHECK(!validTemplateName(nullptr) && !validTemplateName("") && !validTemplateName("a b") && !validTemplateName("a<b>"));
    CHECK(validAnchor("<container>") && validAnchor("<variant condition=\"hasDefault\">"));
    CHECK(!validAnchor(nullptr) && !validAnchor("") && !validAnchor("container") && !validAnchor("</container>"));
    CHECK(validXmlFragment("<view name=\"m.A\" size=\"0,0,10,10\"/>"));
    CHECK(!validXmlFragment(nullptr) && !validXmlFragment("") && !validXmlFragment("<text title=\"\xE4\xB8\xAD\"/>"));
    CHECK(validViewName("custom", "custom.Picker") && validViewName("custom", "custom.Row.1"));
    CHECK(!validViewName("custom", "other.Picker") && !validViewName("custom", "custom.") &&
          !validViewName("custom", "customPicker") && !validViewName("custom", nullptr));

    // Skin template scanning and extraction (including comments and extra attributes)
    const std::string kSkin =
        "<skin>\n"
        "  <!-- <template name=\"CommentedOut\"><view/></template> -->\n"
        "  <template name=\"SettingsPageHeader\" view-style=\"allowStripping\">\n"
        "    <container>\n"
        "      <exposure name=\"Category::Key Commands\" id=\"Search::Key Commands\">\n"
        "        <view size=\"0,0,0,0\"/>\n"
        "      </exposure>\n"
        "    </container>\n"
        "  </template>\n"
        "  <template name=\"ColorSelectorPopupPanel\">\n"
        "    <popup-titled-frame id=\"titleFrame\" title=\"Colorize\">\n"
        "      <locale unit-size=\"10,1\">\n"
        "        <container>\n"
        "          <flow-layout preset=\"column\"/>\n"
        "          <container id=\"inner\">\n"
        "            <view name=\"Grid\"/>\n"
        "          </container>\n"
        "          <variant condition=\"hasDefault\">\n"
        "            <horiz-sub-divider unit-size=\"10,0.25\"/>\n"
        "            <push-switch name=\"useDefault\" title=\"Default\"/>\n"
        "          </variant>\n"
        "        </container>\n"
        "      </locale>\n"
        "    </popup-titled-frame>\n"
        "  </template>\n"
        "</skin>\n";

    auto names = scanTemplateNames(kSkin);
    CHECK(names.size() == 2 && names[0] == "SettingsPageHeader" && names[1] == "ColorSelectorPopupPanel");
    CHECK(extractTemplate(kSkin, "CommentedOut").empty());
    CHECK(extractTemplate(kSkin, "NoSuchTemplate").empty());

    std::string panel = extractTemplate(kSkin, "ColorSelectorPopupPanel");
    CHECK(!panel.empty() && panel.find("<template name=\"ColorSelectorPopupPanel\">") == 0);
    CHECK(isWellFormedXml(panel));

    // Rename preserves extra attributes
    std::string header = extractTemplate(kSkin, "SettingsPageHeader");
    CHECK(!header.empty());
    CHECK(renameTemplate(header, "SettingsPageHeader", copyTemplateName("SettingsPageHeader", 1)));
    CHECK(header.find("<template name=\"cubays.SettingsPageHeader.1\" view-style=\"allowStripping\">") == 0);
    CHECK(!renameTemplate(header, "SettingsPageHeader", "cubays.SettingsPageHeader.2")); // already renamed
    CHECK(copyTemplateName("ColorSelectorPopupPanel", 2) == "cubays.ColorSelectorPopupPanel.2");

    // BEFORE / AFTER / FIRST_CHILD / LAST_CHILD
    {
        std::string t = panel;
        CHECK(applyOne(t, "<variant condition=\"hasDefault\">", CU_SKIN_BEFORE, "<view name=\"m.Before\"/>") == kOk);
        CHECK(t.find("<view name=\"m.Before\"/><variant condition=\"hasDefault\">") != std::string::npos);

        CHECK(applyOne(t, "<variant condition=\"hasDefault\">", CU_SKIN_AFTER, "<view name=\"m.After\"/>") == kOk);
        CHECK(t.find("</variant><view name=\"m.After\"/>") != std::string::npos);

        CHECK(applyOne(t, "<variant condition=\"hasDefault\">", CU_SKIN_FIRST_CHILD, "<view name=\"m.First\"/>") == kOk);
        CHECK(t.find("<variant condition=\"hasDefault\"><view name=\"m.First\"/>") != std::string::npos);

        CHECK(applyOne(t, "<variant condition=\"hasDefault\">", CU_SKIN_LAST_CHILD, "<view name=\"m.Last\"/>") == kOk);
        CHECK(t.find("<view name=\"m.Last\"/></variant>") != std::string::npos);
        CHECK(isWellFormedXml(t));

        // Self-closing element: BEFORE/AFTER ok, FIRST_CHILD/LAST_CHILD -> kNoAnchor
        std::string s = panel;
        CHECK(applyOne(s, "<push-switch name=\"useDefault\"", CU_SKIN_FIRST_CHILD, "<view/>") == kNoAnchor);
        CHECK(applyOne(s, "<push-switch name=\"useDefault\"", CU_SKIN_LAST_CHILD, "<view/>") == kNoAnchor);
        CHECK(applyOne(s, "<push-switch name=\"useDefault\"", CU_SKIN_AFTER, "<view name=\"m.AfterBtn\"/>") == kOk);
        CHECK(s.find("title=\"Default\"/><view name=\"m.AfterBtn\"/>") != std::string::npos);
    }

    // WRAP_ROW: nested anchor (outer <container> contains inner <container id="inner">)
    {
        std::string t = panel;
        int rc = applyOne(t, "<container>", CU_SKIN_WRAP_ROW, "<view name=\"custom.Picker\" size=\"0,0,253,516\"/>");
        CHECK(rc == kOk);
        CHECK(isWellFormedXml(t));
        // The fragment must sit AFTER the outer </container> (which follows </variant>), NOT after inner's </container>
        size_t posVariantEnd = t.find("</variant>");
        size_t posPicker = t.find("<view name=\"custom.Picker\" size=\"0,0,253,516\"/>");
        CHECK(posVariantEnd != std::string::npos && posPicker != std::string::npos && posPicker > posVariantEnd);
        CHECK(t.find("<container>\n<flow-layout preset=\"row\"/>\n<container>") != std::string::npos);
    }

    // WRAP_ROW: missing end tag -> kNoAnchor (-3), template untouched
    {
        const std::string broken =
            "<template name=\"Broken\">\n"
            "  <container>\n"
            "    <container id=\"unclosed\">\n"
            "      <view name=\"x\"/>\n"
            "  </container>\n"
            "</template>";
        std::string t = broken;
        int rc = applyOne(t, "<container>", CU_SKIN_WRAP_ROW, "<view name=\"m.P\"/>");
        CHECK(rc == kNoAnchor);
        CHECK(t == broken);
    }

    // WRAP_ROW: malformed fragment / malformed result -> kMergeFailed (-4), template untouched
    {
        std::string t = panel;
        CHECK(applyOne(t, "<container>", CU_SKIN_WRAP_ROW, "<view name=\"unclosed\">") == kMergeFailed);
        CHECK(t == panel);
        CHECK(applyOne(t, "<container>", CU_SKIN_WRAP_ROW, "</container><view/>") == kMergeFailed);
        CHECK(t == panel);
        CHECK(applyOne(t, "<container>", CU_SKIN_WRAP_ROW, "<view name=\"bad\" attr=\"unclosed/>") == kMergeFailed);
        CHECK(t == panel);
        CHECK(applyOne(t, "<container>", CU_SKIN_AFTER, "<view></other>") == kMergeFailed);
        CHECK(t == panel);
    }

    // WRAP_ROW + later extension anchored inside the wrapped element
    {
        std::vector<ExtSpec> exts = {
            { 1, 0, "custom", "<container>", CU_SKIN_WRAP_ROW, "<view name=\"custom.Picker\" size=\"0,0,253,516\"/>" },
            { 2, 1, "modb",   "<variant condition=\"hasDefault\">", CU_SKIN_LAST_CHILD, "<view name=\"modb.Extra\" size=\"0,0,100,20\"/>" },
        };
        auto r = compose(panel, "ColorSelectorPopupPanel", copyTemplateName("ColorSelectorPopupPanel", 1), exts);
        CHECK(r.ok);
        CHECK(r.applied.size() == 2 && r.skipped.empty());
        CHECK(r.xml.find("<template name=\"cubays.ColorSelectorPopupPanel.1\">") != std::string::npos);
        size_t posExtra = r.xml.find("<view name=\"modb.Extra\" size=\"0,0,100,20\"/>");
        size_t posVariantEnd = r.xml.find("</variant>");
        size_t posPicker = r.xml.find("<view name=\"custom.Picker\" size=\"0,0,253,516\"/>");
        CHECK(posExtra != std::string::npos && posVariantEnd != std::string::npos && posPicker != std::string::npos);
        CHECK(posExtra < posVariantEnd && posVariantEnd < posPicker);
        CHECK(isWellFormedXml(r.xml));
    }

    // Compose: mod load order (ownerOrder, then handle) + skip missing anchor without breaking others
    {
        std::vector<ExtSpec> exts = {
            // Registered in reverse ownerOrder: mod2 (order 2) registered before mod1 (order 1)
            { 10, 2, "mod2", "<variant condition=\"hasDefault\">", CU_SKIN_AFTER, "<view name=\"mod2.Second\"/>" },
            { 11, 0, "bad",  "<nonexistent name=\"missing\"/>",    CU_SKIN_AFTER, "<view name=\"bad.Skip\"/>" },
            { 12, 1, "mod1", "<variant condition=\"hasDefault\">", CU_SKIN_AFTER, "<view name=\"mod1.First\"/>" },
            { 13, 1, "mod1", "<variant condition=\"hasDefault\">", CU_SKIN_AFTER, "<view name=\"mod1.FirstB\"/>" },
        };
        auto r = compose(panel, "ColorSelectorPopupPanel", copyTemplateName("ColorSelectorPopupPanel", 3), exts);
        CHECK(r.ok);
        CHECK(r.applied.size() == 3);
        CHECK(r.applied[0] == 12 && r.applied[1] == 13 && r.applied[2] == 10);
        CHECK(r.skipped.size() == 1 && r.skipped[0].handle == 11 && r.skipped[0].code == kNoAnchor);
        // Each AFTER inserts right after </variant>, so later ones precede earlier ones right after </variant>;
        // verify all three applied and XML is well-formed and renamed to .3
        CHECK(r.xml.find("cubays.ColorSelectorPopupPanel.3") != std::string::npos);
        CHECK(r.xml.find("mod1.First") != std::string::npos && r.xml.find("mod1.FirstB") != std::string::npos &&
              r.xml.find("mod2.Second") != std::string::npos);
        CHECK(r.xml.find("bad.Skip") == std::string::npos);
        CHECK(isWellFormedXml(r.xml));

        // Verify BEFORE order explicitly: mod1 (order 1) precedes mod2 (order 2)
        std::vector<ExtSpec> ordBefore = {
            { 20, 2, "mod2", "<variant condition=\"hasDefault\">", CU_SKIN_BEFORE, "<view name=\"mod2.B\"/>" },
            { 21, 1, "mod1", "<variant condition=\"hasDefault\">", CU_SKIN_BEFORE, "<view name=\"mod1.A\"/>" },
        };
        auto rb = compose(panel, "ColorSelectorPopupPanel", copyTemplateName("ColorSelectorPopupPanel", 4), ordBefore);
        CHECK(rb.ok);
        size_t pA = rb.xml.find("mod1.A"), pB = rb.xml.find("mod2.B");
        CHECK(pA != std::string::npos && pB != std::string::npos && pA < pB);
    }

    // All extensions skipped -> compose returns ok=false (leave stock template)
    {
        std::vector<ExtSpec> exts = {
            { 1, 0, "m", "<missing/>", CU_SKIN_AFTER, "<view/>" },
        };
        auto r = compose(panel, "ColorSelectorPopupPanel", copyTemplateName("ColorSelectorPopupPanel", 5), exts);
        CHECK(!r.ok && r.applied.empty() && r.skipped.size() == 1);
    }

    // ViewSlotTable: normal register, duplicate active, unregister + reuse, L2 clash retirement, L4 deactivateAll, slot limit
    {
        auto dummyFactoryA = [](void*, const CuSkinViewSite*) -> CuView { return reinterpret_cast<CuView>(0x1001); };
        auto dummyFactoryB = [](void*, const CuSkinViewSite*) -> CuView { return reinterpret_cast<CuView>(0x1002); };

        ViewSlotTable vt;
        int bindCalls = 0;
        int slot = -1;
        ViewRegOutcome outcome = ViewRegOutcome::BadArg;

        // 1. Fresh registration binds slot 0
        int h1 = vt.registerView("modA", "modA.View1", dummyFactoryA, (void*)1,
                                 [&](int) { ++bindCalls; return true; }, &slot, &outcome);
        CHECK(h1 == 1 && slot == 0 && outcome == ViewRegOutcome::Ok && bindCalls == 1);

        // 2. Duplicate active registration refused without rebinding
        int hDup = vt.registerView("modA", "modA.View1", dummyFactoryB, (void*)2,
                                   [&](int) { ++bindCalls; return true; }, &slot, &outcome);
        CHECK(hDup == kBadArg && slot == 0 && outcome == ViewRegOutcome::AlreadyActive && bindCalls == 1);

        // 3. Unregister + hot-reload re-register reuses slot 0 without calling bindInHost again
        std::string removedName;
        CHECK(vt.unregisterView("modA", h1, &removedName) && removedName == "modA.View1");
        std::string o, n; CuSkinViewFactory f = nullptr; void* u = nullptr;
        CHECK(!vt.copyActive(0, o, n, f, u));
        int h2 = vt.registerView("modA", "modA.View1", dummyFactoryB, (void*)2,
                                 [&](int) { ++bindCalls; return true; }, &slot, &outcome);
        CHECK(h2 == 2 && slot == 0 && outcome == ViewRegOutcome::Ok && bindCalls == 1);
        CHECK(vt.copyActive(0, o, n, f, u) && o == "modA" && n == "modA.View1" && f == dummyFactoryB && u == (void*)2);

        // 4. L2: Cubase registerNamedView returns false (name clash) -> fail registration and retire slot 1 permanently
        int clashSlot = -1;
        int hClash = vt.registerView("modA", "modA.Clashed", dummyFactoryA, (void*)3,
                                     [&](int) { ++bindCalls; return false; }, &clashSlot, &outcome);
        CHECK(hClash == kUnavailable && clashSlot == 1 && outcome == ViewRegOutcome::RetiredOnBindFail && bindCalls == 2);
        CHECK(vt.slots[1].occupied && vt.slots[1].burned && !vt.slots[1].active && vt.slots[1].name == "modA.Clashed");
        CHECK(!vt.copyActive(1, o, n, f, u));

        // 4b. Next distinct name MUST get slot 2 (never share retired slot 1 with the clashing name)
        int freshSlot = -1;
        int hFresh = vt.registerView("modB", "modB.Fresh", dummyFactoryA, (void*)4,
                                     [&](int) { ++bindCalls; return true; }, &freshSlot, &outcome);
        CHECK(hFresh == 3 && freshSlot == 2 && outcome == ViewRegOutcome::Ok && bindCalls == 3);

        // 4c. Retrying the clashing name also fails without re-calling bindInHost
        int retrySlot = -1;
        int hRetry = vt.registerView("modA", "modA.Clashed", dummyFactoryA, (void*)5,
                                     [&](int) { ++bindCalls; return true; }, &retrySlot, &outcome);
        CHECK(hRetry == kUnavailable && retrySlot == 1 && outcome == ViewRegOutcome::PreviouslyRetired && bindCalls == 3);
        CHECK(!vt.copyActive(1, o, n, f, u));

        // 5. L4: deactivateOwner drops only modA; deactivateAll drops everything (e.g. Cubase shutdown)
        vt.deactivateOwner("modA");
        CHECK(!vt.copyActive(0, o, n, f, u));
        CHECK(vt.copyActive(2, o, n, f, u) && o == "modB");
        vt.deactivateAll();
        CHECK(!vt.copyActive(2, o, n, f, u));

        // 6. Exhaust remaining slots up to kMaxViewSlots; next distinct name fails with SlotLimit
        for (int i = 3; i < kMaxViewSlots; ++i) {
            std::string vn = "modB.S" + std::to_string(i);
            int hs = vt.registerView("modB", vn.c_str(), dummyFactoryA, nullptr,
                                     [](int) { return true; }, &slot, &outcome);
            CHECK(hs > 0 && slot == i && outcome == ViewRegOutcome::Ok);
        }
        int hOver = vt.registerView("modB", "modB.Overflow", dummyFactoryA, nullptr,
                                    [](int) { return true; }, &slot, &outcome);
        CHECK(hOver == kUnavailable && slot == -1 && outcome == ViewRegOutcome::SlotLimit);
    }

    // DeclinedNodeStack: single accept/decline, nested skinCreateView combinations, mismatch/null, defensive unwind
    {
        int nodeA = 1, nodeB = 2, nodeC = 3, otherNode = 4;
        DeclinedNodeStack st;

        // Empty stack / null node cannot be marked
        CHECK(!st.markDeclined(&nodeA));
        CHECK(!st.markDeclined(nullptr));

        // 1. Accepted view: not marked declined
        DeclinedNodeFrame f1;
        st.push(f1, &nodeA);
        CHECK(!st.markDeclined(&otherNode));   // mismatched node ignored
        CHECK(!st.markDeclined(nullptr));
        CHECK(!st.pop(f1) && st.top == nullptr);

        // 2. Declined view, then accepted view on the same shared FViewNode (different controllers in one session)
        DeclinedNodeFrame fDecl, fAcc;
        st.push(fDecl, &nodeA);
        CHECK(st.markDeclined(&nodeA));
        CHECK(st.pop(fDecl) && st.top == nullptr);
        st.push(fAcc, &nodeA);
        CHECK(!st.pop(fAcc) && st.top == nullptr);

        // 3. Nested skinCreateView: inner declines, outer succeeds -> only inner declined
        DeclinedNodeFrame outer, inner;
        st.push(outer, &nodeA);
        st.push(inner, &nodeB);
        CHECK(!st.markDeclined(&nodeA));       // outer is not on top while inner is active
        CHECK(st.markDeclined(&nodeB));
        CHECK(st.pop(inner) && st.top == &outer);
        CHECK(!st.pop(outer) && st.top == nullptr);

        // 4. Nested skinCreateView: inner succeeds, then outer declines -> only outer declined
        st.push(outer, &nodeA);
        st.push(inner, &nodeB);
        CHECK(!st.pop(inner) && st.top == &outer);
        CHECK(st.markDeclined(&nodeA));
        CHECK(st.pop(outer) && st.top == nullptr);

        // 5. Nested skinCreateView: both inner and outer decline independently
        st.push(outer, &nodeA);
        st.push(inner, &nodeB);
        CHECK(st.markDeclined(&nodeB));
        CHECK(st.pop(inner) && st.top == &outer);
        CHECK(st.markDeclined(&nodeA));
        CHECK(st.pop(outer) && st.top == nullptr);

        // 6. Defensive unwind: outer pop restores stack even if an inner frame was skipped
        DeclinedNodeFrame fOut, fMid, fIn;
        st.push(fOut, &nodeA);
        st.push(fMid, &nodeB);
        st.push(fIn, &nodeC);
        CHECK(st.markDeclined(&nodeC));
        CHECK(!st.pop(fOut) && st.top == nullptr);

        // 7. clear() resets top safely; popping a cleared frame does not corrupt top
        st.push(fOut, &nodeA);
        CHECK(st.markDeclined(&nodeA));
        st.clear();
        CHECK(st.top == nullptr);
        CHECK(st.pop(fOut) && st.top == nullptr);
    }

    std::printf("skinext selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
