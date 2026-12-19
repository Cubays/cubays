// Offline selftest for loader/src/color_logic.cpp (no Cubase).
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "color_logic.h"

using namespace cucu::colorlogic;

namespace {

int g_run = 0;
int g_fail = 0;

void check(bool ok, const char* expr, int line)
{
    ++g_run;
    if (!ok) {
        ++g_fail;
        std::printf("FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

void testGtkConversion()
{
    const uint32_t argb = 0xFF12AB34u;
    const uint64_t gtk = argbToGtkColor(argb);
    CHECK(gtkColorToArgb(gtk) == argb);
    CHECK(gtkColorToArgb(argbToGtkColor(0xFF000000u)) == 0xFF000000u);
    CHECK(gtkColorToArgb(argbToGtkColor(0xFFFFFFFFu)) == 0xFFFFFFFFu);
}

void testPickerPlan()
{
    PickerModelPlan p = planPickerModelWrite(0x00112233u, 210, 66, 20, false);
    CHECK(p.count == 7);
    CHECK(p.writes[0].tag == 4 && p.writes[0].value == 210);
    CHECK(p.writes[1].tag == 5 && p.writes[1].value == 66);
    CHECK(p.writes[2].tag == 6 && p.writes[2].value == 20);
    CHECK(p.writes[3].tag == 1 && p.writes[3].value == 0x11);
    CHECK(p.writes[4].tag == 2 && p.writes[4].value == 0x22);
    CHECK(p.writes[5].tag == 3 && p.writes[5].value == 0x33);
    CHECK(p.writes[6].tag == 8 && static_cast<uint32_t>(p.writes[6].value) == 0xFF112233u);
    CHECK(p.hueActive && p.satActive);

    PickerModelPlan pw = planPickerModelWrite(0xFF808080u, 0, 0, 50, true);
    CHECK(pw.count == 8);
    CHECK(pw.writes[6].tag == 7 && static_cast<uint32_t>(pw.writes[6].value) == 0xFF808080u);
    CHECK(pw.writes[7].tag == 8 && static_cast<uint32_t>(pw.writes[7].value) == 0xFF808080u);
    CHECK(!pw.hueActive && pw.satActive);

    PickerModelPlan pb = planPickerModelWrite(0xFF000000u, 0, 0, 0, false);
    CHECK(!pb.hueActive && !pb.satActive);
}

void testPopupClassifyAndApply()
{
    int a = 0, t = 0, e = 0, s = 0, u = 0;
    CHECK(classifyEntryByVtable(nullptr, &a, &t, &e, &s) == PopupKind::None);
    CHECK(classifyEntryByVtable(&a, &a, &t, &e, &s) == PopupKind::Apply);
    CHECK(classifyEntryByVtable(&t, &a, &t, &e, &s) == PopupKind::Track);
    CHECK(classifyEntryByVtable(&e, &a, &t, &e, &s) == PopupKind::Event);
    CHECK(classifyEntryByVtable(&s, &a, &t, &e, &s) == PopupKind::Select);
    CHECK(classifyEntryByVtable(&u, &a, &t, &e, &s) == PopupKind::None);

    CHECK(applyPathOfEntry(PopupKind::Apply) == ApplyPath::ApplyIndex);
    CHECK(applyPathOfEntry(PopupKind::Track) == ApplyPath::SetIndexRaisingMax);
    CHECK(applyPathOfEntry(PopupKind::Event) == ApplyPath::SetIndexRaisingMax);
    CHECK(applyPathOfEntry(PopupKind::Select) == ApplyPath::SetIndex);
    CHECK(applyPathOfEntry(PopupKind::None) == ApplyPath::None);

    CHECK(shouldRaiseIndexMax(true, 10, 127));
    CHECK(shouldRaiseIndexMax(false, 128, 127));
    CHECK(!shouldRaiseIndexMax(false, 127, 127));
    CHECK(raisedIndexMax(128, 129) == 128);
    CHECK(raisedIndexMax(128, 132) == 131);
    CHECK(raisedIndexMax(130, 128) == 130);
    CHECK(shouldRaiseMaxOnOpen(129, 127));
    CHECK(!shouldRaiseMaxOnOpen(128, 127));
    CHECK(!shouldRaiseMaxOnOpen(0, -1));
}

void testPaletteAndRemap()
{
    int p1 = 0, p2 = 0;
    CHECK(popupPaletteMatchesActive(nullptr, &p1));
    CHECK(popupPaletteMatchesActive(&p1, &p1));
    CHECK(!popupPaletteMatchesActive(&p1, &p2));

    CHECK(paletteNamesEqualAscii("#ff8800", "#FF8800"));
    CHECK(!paletteNamesEqualAscii("#ff8800", "#FF8801"));
    CHECK(!paletteNamesEqualAscii("a", "ab"));

    CHECK(remapIndexAfterDelete(-1, 128) == -1);
    CHECK(remapIndexAfterDelete(127, 128) == 127);
    CHECK(remapIndexAfterDelete(128, 128) == -1);
    CHECK(remapIndexAfterDelete(129, 128) == 128);
    CHECK(remapIndexAfterDelete(135, 128) == 134);
    CHECK(remapIndexAfterDelete(128, -1) == 128);

    CHECK(insertIndexForUndoDelete(128, 128) == 128);
    CHECK(insertIndexForUndoDelete(128, 130) == 128);
    CHECK(insertIndexForUndoDelete(131, 130) == -1);
    CHECK(insertIndexForUndoDelete(-1, 130) == -1);

    CHECK(canRemoveSlotAt(0, 1));
    CHECK(!canRemoveSlotAt(-1, 1));
    CHECK(!canRemoveSlotAt(1, 1));
    CHECK(canReplaceSlotAt(128, 129));
    CHECK(!canReplaceSlotAt(129, 129));

    CHECK(slotMatchesExpected(0x00112233u, u"#112233", 0xFF112233u, u"#112233"));
    CHECK(!slotMatchesExpected(0xFF112233u, u"#112233", 0xFF112234u, u"#112233"));
    CHECK(!slotMatchesExpected(0xFF112233u, u"#112233", 0xFF112233u, u"#112234"));

    char16_t buf[4]{};
    // High surrogate at boundary must not be split
    const std::u16string withSurrogate = { u'a', u'b', static_cast<char16_t>(0xD83Du), static_cast<char16_t>(0xDE00u) };
    CHECK(copyUtf16Truncated(withSurrogate, buf, 4) == 2);
    CHECK(buf[0] == u'a' && buf[1] == u'b' && buf[2] == u'\0');

    // UTF-8 names (CuColorSlot::name): a cut never splits a code point.
    char out[16];
    std::memset(out, 'x', sizeof out);
    CHECK(copyUtf8Truncated("abc", out, 8) == 3 && std::strcmp(out, "abc") == 0);          // fits
    CHECK(copyUtf8Truncated("abcdef", out, 4) == 3 && std::strcmp(out, "abc") == 0);       // ASCII: cap - 1 bytes
    CHECK(copyUtf8Truncated("", out, 4) == 0 && out[0] == '\0');
    const std::string cjk = "\xE4\xBD\xA0\xE5\xA5\xBD\xE5\x90\x97";                          // 3 x 3 bytes (U+4F60 U+597D U+5417)
    CHECK(copyUtf8Truncated(cjk, out, 10) == 9 && cjk == out);                              // exactly fits
    CHECK(copyUtf8Truncated(cjk, out, 8) == 6 && std::strcmp(out, "\xE4\xBD\xA0\xE5\xA5\xBD") == 0);   // cut at byte 7: 2nd byte of char 3
    CHECK(copyUtf8Truncated(cjk, out, 7) == 6 && std::strcmp(out, "\xE4\xBD\xA0\xE5\xA5\xBD") == 0);   // cut on the boundary
    CHECK(copyUtf8Truncated(cjk, out, 6) == 3 && std::strcmp(out, "\xE4\xBD\xA0") == 0);                // cut at byte 5: inside char 2
    CHECK(copyUtf8Truncated(cjk, out, 3) == 0 && out[0] == '\0');                                       // not even one whole char
    const std::string emoji = "ab\xF0\x9F\x98\x80";                                          // 'a' 'b' U+1F600 (4 bytes)
    CHECK(copyUtf8Truncated(emoji, out, 5) == 2 && std::strcmp(out, "ab") == 0);            // cut inside the 4-byte char
    CHECK(copyUtf8Truncated(emoji, out, 7) == 6 && emoji == out);
    CHECK(copyUtf8Truncated("abc", out, 1) == 0 && out[0] == '\0');
    CHECK(copyUtf8Truncated("abc", out, 0) == 0);
    CHECK(copyUtf8Truncated("abc", nullptr, 4) == 0);
    // The name field of CuColorSlot holds 383 bytes + NUL: 128 CJK chars (384 bytes) lose the last char, not half of it.
    const std::string longName(128 * 3, 'x');
    std::string longCjk;
    for (int i = 0; i < 128; ++i) longCjk += "\xE4\xBD\xA0";
    char slot[384];
    CHECK(copyUtf8Truncated(longName, slot, sizeof slot) == 383);
    CHECK(copyUtf8Truncated(longCjk, slot, sizeof slot) == 381 && std::strlen(slot) == 381);
}

void testViewportGeometry()
{
    int32_t dx = 0, dy = 0;
    CHECK(clientPxToDip(120, 60, 240, 120, 200, 100, dx, dy));
    CHECK(dx == 100 && dy == 50);
    CHECK(!clientPxToDip(10, 10, 0, 100, 100, 100, dx, dy));

    const DipRect root{ 0, 0, 300, 400 };
    const int32_t frame[4] = { 10, 20, 210, 320 };
    const int32_t bounds[4] = { 0, -50, 200, 250 };
    int32_t cx = 0, cy = 0;
    const DipRect vp = computeNodeViewport(0, 0, frame, bounds, root, cx, cy);
    CHECK(vp.left == 10 && vp.top == 20 && vp.right == 210 && vp.bottom == 320);
    CHECK(cx == 10 && cy == -30);
    CHECK(rectContains(vp, 10, 20));
    CHECK(!rectContains(vp, 210, 20));
    CHECK(!rectContains(vp, 10, 320));
}

void testTeardownOrder()
{
    std::vector<std::string> log;
    TeardownEnv env;
    env.disarmPopupCallbacks = [&](const std::string& o, bool f) { log.push_back("1:disarm:" + o + (f ? ":F" : ":ok")); };
    env.restorePreviews = [&](const std::string& o, bool f) { log.push_back("2:restore:" + o + (f ? ":F" : ":ok")); };
    env.detachWatchers = [&](const std::string& o, bool f) { log.push_back("3:detach:" + o + (f ? ":F" : ":ok")); };
    env.releasePopupsAndPickers = [&](const std::string& o, bool f) { log.push_back("4:release:" + o + (f ? ":F" : ":ok")); };

    runTeardownOwner(env, "custom", true);
    CHECK(log.size() == 4);
    CHECK(log[0] == "1:disarm:custom:F");
    CHECK(log[1] == "2:restore:custom:F");
    CHECK(log[2] == "3:detach:custom:F");
    CHECK(log[3] == "4:release:custom:F");
}

} // namespace

int main()
{
    testGtkConversion();
    testPickerPlan();
    testPopupClassifyAndApply();
    testPaletteAndRemap();
    testViewportGeometry();
    testTeardownOrder();
    std::printf("color selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
