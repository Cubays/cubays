#include <windows.h>
#include <cstdio>
#include <string>
#include "modtext_logic.h"

namespace {

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const char* expr, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failed;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

} // namespace

int main()
{
    using namespace cucu::modtext;

    // 1. Audit item 69: localized mod error strings.
    {
        CHECK(localizeModError("LoadLibrary failed 126", false) == "LoadLibrary failed 126");
        std::string zhLoad = localizeModError("LoadLibrary failed 126", true);
        CHECK(zhLoad.find("126") != std::string::npos);
        CHECK(zhLoad.find("LoadLibrary failed") == std::string::npos);

        std::string zhCopy = localizeModError("cannot copy DLL (32)", true);
        CHECK(zhCopy.find("32") != std::string::npos && zhCopy.find("cannot copy") == std::string::npos);

        std::string zhExp = localizeModError("no CubaysModMain export", true);
        CHECK(zhExp.find("CubaysModMain") != std::string::npos && zhExp.find("no ") == std::string::npos);

        std::string zhApi = localizeModError("built for host API 5, this Cubays has 4", true);
        CHECK(zhApi.find("5") != std::string::npos && zhApi.find("4") != std::string::npos &&
              zhApi.find("built for") == std::string::npos);

        std::string zhSkin = localizeModError("skin XML did not parse: mods/foo/bar.xml", true);
        CHECK(zhSkin.find("mods/foo/bar.xml") != std::string::npos && zhSkin.find("did not parse") == std::string::npos);

        std::string zhEntry = localizeModError("entry returned -2", true);
        CHECK(zhEntry.find("-2") != std::string::npos && zhEntry.find("entry returned") == std::string::npos);

        CHECK(localizeModError("mod opted out of hot reload", true).find("opted out") == std::string::npos);
        CHECK(localizeModError("changed on disk; restart Cubase to load the new version", true).find("changed on disk") == std::string::npos);
        CHECK(localizeModError("Cubays is in safe mode: restart Cubase normally to run mods", true).find("safe mode") == std::string::npos);

        std::string zhCrash = localizeModError(
            "crashed in paint: exception c0000005 at x.dll+0x1 - in Cubase code, so Cubase was put into its unstable mode: save, then restart Cubase",
            true);
        CHECK(zhCrash.find("crashed in") == std::string::npos);
        CHECK(zhCrash.find("x.dll+0x1") != std::string::npos);
        CHECK(zhCrash.find("so Cubase was put") == std::string::npos);
    }

    // 2. Audit item 41: Lower Zone placeholder text (localized + mod display name + optional error).
    {
        std::string en = formatZonePlaceholder("Insert Rack", "", false);
        CHECK(en.find("Insert Rack") != std::string::npos);
        CHECK(en.find("Settings > Mods") != std::string::npos);

        std::string zh = formatZonePlaceholder("\xE6\x8F\x92\xE5\x85\xA5\xE6\x9C\xBA\xE6\x9E\xB6", "", true);
        CHECK(zh.find("\xE6\x8F\x92\xE5\x85\xA5\xE6\x9C\xBA\xE6\x9E\xB6") != std::string::npos);
        CHECK(zh.find("is not loaded") == std::string::npos);
        CHECK(zh.find("Mods") != std::string::npos);

        std::string zhErr = formatZonePlaceholder("Insert Rack", "LoadLibrary failed 126", true);
        CHECK(zhErr.find("Insert Rack") != std::string::npos);
        CHECK(zhErr.find("126") != std::string::npos);
        CHECK(zhErr.find("LoadLibrary failed") == std::string::npos);

        CHECK(formatZonePlaceholder("", "", false).rfind("mod ", 0) == 0);
    }

    // 3. Audit item 70: CJK/Latin line breaking (U+200B break opportunities, kinsoku & ASCII untouched).
    {
        const std::string ascii = "Hot reload is on: rebuild or replace a mod's files.";
        CHECK(prepareBlockText(ascii) == ascii);

        // Mixed CJK/Latin: "它改写了 Cubase 的内部函数（Hook），运行中"
        const std::string mixed = "\xE5\xAE\x83\xE6\x94\xB9\xE5\x86\x99\xE4\xBA\x86 Cubase \xE7\x9A\x84\xE5\x86\x85\xE9\x83\xA8\xE5\x87\xBD\xE6\x95\xB0\xEF\xBC\x88Hook\xEF\xBC\x89\xEF\xBC\x8C\xE8\xBF\x90\xE8\xA1\x8C\xE4\xB8\xAD";
        const std::string prep = prepareBlockText(mixed);
        // Must preserve "Cubase" and "Hook" unbroken.
        CHECK(prep.find("Cubase") != std::string::npos);
        CHECK(prep.find("Hook") != std::string::npos);
        // Must NOT break between opening bracket "（" and "H", nor between "k" and closing bracket "）", nor before "，".
        CHECK(prep.find("\xEF\xBC\x88\xE2\x80\x8B" "H") == std::string::npos);
        CHECK(prep.find("k\xE2\x80\x8B\xEF\xBC\x89") == std::string::npos);
        CHECK(prep.find("\xEF\xBC\x89\xE2\x80\x8B\xEF\xBC\x8C") == std::string::npos);
        // Must insert U+200B between CJK characters and before "（" / after "，".
        CHECK(prep.find("\xE5\xAE\x83\xE2\x80\x8B\xE6\x94\xB9") != std::string::npos);
        CHECK(prep.find("\xE6\x95\xB0\xE2\x80\x8B\xEF\xBC\x88Hook\xEF\xBC\x89\xEF\xBC\x8C\xE2\x80\x8B\xE8\xBF\x90") != std::string::npos);
        // Direct CJK-Latin transition without space: "打开Cubase后" -> "打\u200B开\u200BCubase\u200B后"
        const std::string tight = "\xE6\x89\x93\xE5\xBC\x80" "Cubase" "\xE5\x90\x8E";
        const std::string tightPrep = prepareBlockText(tight);
        CHECK(tightPrep == "\xE6\x89\x93\xE2\x80\x8B\xE5\xBC\x80\xE2\x80\x8B" "Cubase" "\xE2\x80\x8B\xE5\x90\x8E");
    }

    // 4. Audit item 73: Unicode search tokenization (full-width space U+3000, tab, Unicode/full-width case fold) & count.
    {
        auto toks = splitSearchTokens(foldForSearch("alpha\tbeta\xE3\x80\x80gamma  \xE3\x80\x80 delta"));
        CHECK(toks.size() == 4);
        CHECK(toks[0] == L"alpha" && toks[1] == L"beta" && toks[2] == L"gamma" && toks[3] == L"delta");

        // Full-width space between Chinese and Latin words.
        CHECK(searchMatches("\xE6\x8F\x92\xE5\x85\xA5\xE6\x9C\xBA\xE6\x9E\xB6", "Cubays", "insert-rack", "VST3 rack",
                            "\xE6\x9C\xBA\xE6\x9E\xB6\xE3\x80\x80" "vst3"));
        // Full-width uppercase Latin ("ＲＡＣＫ") folds to "rack".
        CHECK(searchMatches("Insert Rack", "Cubays", "insert-rack", "", "\xEF\xBC\xB2\xEF\xBC\xA1\xEF\xBC\xA3\xEF\xBC\xAB"));
        // Non-ASCII accented Latin case folding ("Éditeur" matched by "éditeur" and "ÉDITEUR").
        CHECK(searchMatches("\xC3\x89" "diteur", "Author", "ed", "", "\xC3\xA9" "diteur"));
        CHECK(searchMatches("\xC3\xA9" "diteur", "Author", "ed", "", "\xC3\x89" "DITEUR"));
        // Unmatched token fails.
        CHECK(!searchMatches("Insert Rack", "Cubays", "insert-rack", "", "rack\xE3\x80\x80missing"));
        // Whitespace-only query matches everything.
        CHECK(searchMatches("Any", "", "any", "", " \t\xE3\x80\x80 "));

        CHECK(formatModCount(2, 5, true, false) == "2 / 5");
        CHECK(formatModCount(5, 5, false, true) == "5 / 5");
        CHECK(formatModCount(0, 5, true, true) == "0 / 5");
    }

    printf("modtext selftest: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
